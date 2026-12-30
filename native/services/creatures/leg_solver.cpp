// SPDX-License-Identifier: MIT
// gate: binder creatureState (client planned feet, docs/re/leg-solver.md)
#include <limits>
#include "leg_frame.h"
#include "leg_walk.h"
#include "../owner_retire.h"
#include "game_functions/combat.g.h"
#include "game_functions/creatures.g.h"
#include "services/kiln_caps.h"

namespace kcr::legs {
namespace {
namespace gf = kiln::gate::functions;
using Sample = gf::creatures::genericFeetRaycast::tap_footResult;
using Commit = gf::combat::graphEval::tap_poseReady;
constexpr char row[] = "creatures.leg_solver";

// Private tail of kiln.internal.foot_lead v1. All input arrays copied at load.
struct LegRow {
    uint32_t count, ankle, group, side, sprawling;
    float rest, minimum, maximum, hip, clearance, ahead, rate, enter, leave, pitch, roll, distal;
    // The managed side reserves NaN for omission. Zero is an explicit value.
    static constexpr float omitted = std::numeric_limits<float>::quiet_NaN();
    float max_extra_lift_m = omitted, lift_threshold_m = omitted, land_threshold_m = omitted;
    float target_smooth_rate = omitted, lock_phase = omitted, max_fold_deg_per_s = omitted, max_foot_deg_per_s = omitted;
    float level_deadzone_m = omitted, max_target_up_m = omitted, max_target_down_m = omitted;
    float ray_start_above_m = omitted, ray_max_down_m = omitted, stance_xz_lock = omitted, max_stance_pull_m = omitted;
    float foot_smooth_rate = omitted, stance_ground_rate = omitted, max_ground_delta_m = omitted;
    float swing_arc_smooth = omitted, crest_lift_taper = omitted, stance_release_phase = omitted;
    float foot_align_phase = omitted, foot_slope_weight = omitted, clip_fold_speed_share = omitted;
    float min_fold_deg_per_s = omitted, max_fold_delta_deg = omitted;
};
struct Link { int32_t index; HingeLimit hinge; };
struct Target { Guid guid; Vec3d point; Vec3 normal; uint32_t state; float blend, swing_phase; };
struct Table {
    KilnServiceHeader header;
    KilnResult(KILN_CALL* set)(KilnOwner, const Guid*, uint32_t, uint32_t, const LegRow*, uint32_t, const Link*, uint32_t,
                              const Quat*, uint32_t, const uint32_t*, uint32_t);
    KilnResult(KILN_CALL* get)(KilnEntity, Target*, uint32_t, uint32_t*);
    void(KILN_CALL* forget)(KilnOwner);
    uint32_t row_size;
    float default_lift, default_land;  // validate a single supplied threshold against its native counterpart
};
// kiln-game-value: not a game value: private Kiln.Blocks interop structures.
static_assert(sizeof(LegRow) == 168 && sizeof(Link) == 28 && sizeof(Target) == 64 && sizeof(Table) == 48);

// The ground a creature looked up a moment ago. Above 60 pictures a second the pictures in between stand on the surfaces the
// last look hit, so the rays follow the time and not the number of pictures. The caller still gets an answer for each query.
struct Looks {
    static constexpr int64_t again_ns = 12000000;   // new rays after this long: every picture up to 83 a second
    static constexpr int64_t worker_ns = 50000000;  // a picture for which the game asks no ground can stand on them this long
    static constexpr int room = 2 * kMaxRaysPerFrame;
    struct Entry { double x, top, z; GroundSample hit; float span; } entries[room];
    int count = 0, known = 0;  // known: from earlier pictures. Two legs of one picture never share a ray
    int64_t ns = -1;
    uint64_t seen = 0;
    void begin(int64_t now, uint64_t tick) {
        if (ns < 0 || now < ns || now - ns >= again_ns || tick - seen > 1) {
            ns = now;
            seen = tick;
            count = 0;
        }
        known = count;
    }
    void end() { known = count; }
    bool find(double x, double top, double z, float span, GroundSample& out) const {
        double best = 1;
        for (int i = 0; i < known; ++i) {
            const auto& e = entries[i];
            const double dx = x - e.x, dz = z - e.z, dt = top - e.top, far = dx*dx + dz*dz;
            if (far > 0.0625 || std::abs(dt) > 0.5 || far + dt*dt >= best) continue;
            GroundSample hit = e.hit;
            if (hit.status == GroundStatus::Hit) {
                hit.y -= (dx*hit.normal.x + dz*hit.normal.z) / hit.normal.y;
                if (hit.y > top || hit.y < top - span) continue;
            } else {
                // Empty space has no plane to extrapolate. Only the segment actually tested is known empty.
                if (far != 0 || dt > 0 || top - span < e.top - e.span) continue;
            }
            best = far + dt*dt;
            out = hit;
        }
        return best < 1;
    }
    void add(double x, double top, double z, float span, const GroundSample& hit) {
        if (count < room && (hit.status == GroundStatus::Miss ||
                             (hit.status == GroundStatus::Hit && unit(hit.normal) && hit.normal.y > 0.5f &&
                              hit.y <= top + 0.005 && hit.y >= top - span - 0.005)))
            entries[count++] = {x, top, z, hit, span};
    }
};

// One writer per track, from reservation to return. Only the identity, reservation
// and publication fields are shared under mu. A racing retirement clears identity,
// never reuses scratch storage until the worker gives it back.
struct Track {
    KilnEntity entity{};
    Guid guid{};
    uint32_t leg_count{};
    // step counts this creature's own pictures. epoch counts client steps, which are fewer above 60 pictures a second and
    // more below. shown, published_at and touched are epochs.
    uint64_t generation{}, record{}, instance{}, step{}, sampled{}, consumed{}, shown{}, published_at{}, touched{};
    uint32_t counter{};  // the animation's own update counter and clock in that picture
    int64_t ns{};
    bool busy{}, pending{};
    StepOutput published{};
    float published_weight[kMaxLegs]{};
    Stamp hierarchy_key{};
    Work work{};
    Plan previous{}, candidate{};
    Looks looks{};
};
constexpr size_t capacity = 128;
constexpr uint64_t landing_steps = 15;  // a landing stays for client steps without a picture, as long as a plan can go on
using Pool = std::array<Track, capacity>;
std::unique_ptr<Pool> pool;
std::mutex admin, mu;
Build build{};
bool mapped = false;
std::atomic<bool> failed{false};
std::atomic<uint64_t> solvers{}, templates{}, entities{};
std::map<Guid, std::shared_ptr<const Setup>> requests;
uint64_t generation = 0, epoch = 1;
gf::Subscription sample_hook, commit_hook;
KilnHandle tick = 0, worlds = 0;
uint64_t bit(uint32_t id) { return uint64_t{1} << (id & 63); }
uint64_t guid_bit(const Guid& g) { return bit(fnv1a({reinterpret_cast<const char*>(g.data()), g.size()})); }

void fault(const char* why) {
    if (failed.exchange(true)) return;
    KC_W("planned legs off: %s", why);
    const auto* caps = static_cast<const KilnCapsApi*>(g_api->service(kstr(KILN_CAPS_SERVICE), KILN_CAPS_VERSION));
    if (g_api->feature(kstr(row)) && caps && caps->header.size >= offsetof(KilnCapsApi, report) + sizeof(caps->report) &&
        caps->report) caps->report(g_owner, kstr(row), KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_FAULTED, kstr(why));
}
void refresh() {
    uint64_t solver_mask = 0, template_mask = 0;
    for (auto& entry : requests) {
        solver_mask |= bit(entry.second->solver);
        template_mask |= guid_bit(entry.first);
    }
    templates.store(template_mask);
    solvers.store(solver_mask);
}
void retire(uint64_t id) {
    if (pool) for (auto& t : *pool) if (!id || t.generation == id) t.entity = 0;
}

// An entity number can be reused even for the same template. Keep only an equality token for its record.
uint64_t record_of(uintptr_t world, uint32_t entity, Guid& guid) {
    if (!world) return 0;
    const auto record = record_read::record_of(foot_job::read_bytes, build.records, world, entity);
    uintptr_t info;
    if (!record || !read(record + build.template_offset, info) || !read(info, guid)) return 0;
    return identity(record);
}

enum class Phase { Parents, SampleFeet, Final };
struct Job {
    std::shared_ptr<const Setup> setup;
    Track* track{};
    Stamp key{};
    uint64_t record{};
    bool fresh{}, sampled{};
    bool identify(uint32_t entity, Guid& guid) {
        record = record_of(g_api->world(KILN_WORLD_CLIENT), entity, guid);
        return record != 0;
    }
    bool current() const { // mu held
        return !failed.load() && key.step == track->step && track->entity == key.entity && track->generation == key.generation &&
               !kiln::retire::down() && !kiln::retire::gone(setup->owner);
    }
    // key holds the stamp of the instance. A picture begins with an update counter or a time the track has not seen, in
    // whichever phase that is: the client steps and the pictures do not go one to one.
    bool take(const Guid& guid, uint32_t entity, Phase phase, uint32_t solver = 0) {
        const bool sampling = phase == Phase::SampleFeet;
        std::lock_guard lock(mu);
        const auto it = requests.find(guid);
        if (it == requests.end() || !pool || failed.load()) return false;
        setup = it->second;
        if (sampling && setup->solver != solver) return false;
        Track* free = nullptr;
        for (auto& t : *pool) {
            if (!free && !t.busy && !t.entity) free = &t;
            if (t.entity != entity) continue;
            if (t.busy) return false;
            if (t.generation != setup->generation || t.record != record) {
                t.entity = 0;
                free = &t;
            } else track = &t;
            break;
        }
        // The same creature drawn once more by another instance (a portrait) gets no turn in this plan, unless the
        // instance that owns it has gone.
        const bool replaced = track && track->instance != key.instance;
        if (replaced && (phase != Phase::Parents || epoch - track->touched <= 2)) return false;
        if (!track) {
            if (phase != Phase::Parents || !free) return false;
            track = free;
            track->entity = entity;
            track->record = record;
            track->guid = guid;
            track->leg_count = static_cast<uint32_t>(setup->rig.config.leg_count);
            track->generation = setup->generation;
            track->step = track->sampled = track->consumed = track->shown = track->published_at = 0;
            track->pending = track->previous.committed = false;
            track->published = {};
            track->hierarchy_key = {};
            entities.fetch_or(bit(entity));
        }
        auto& t = *track;
        if (replaced || !t.step) {
            t.looks.ns = -1;
            t.previous.committed = false;
            t.shown = t.published_at = 0;
        }
        if (replaced || !t.step || t.counter != key.counter || key.ns < t.ns || key.ns - t.ns >= 1000000) {
            ++t.step;
            t.pending = false;
            t.instance = key.instance;
            t.counter = key.counter;
            t.ns = key.ns;
        }
        // The last pose may be asked for twice and gets the same turns. Nothing else runs twice in a picture.
        if (phase != Phase::Final && (t.consumed == t.step || t.sampled == t.step ||
                                      (phase == Phase::Parents && t.hierarchy_key.step == t.step))) return false;
        key.entity = entity;
        key.generation = setup->generation;
        key.step = t.step;
        t.busy = true;
        t.touched = epoch;
        if (sampling) {
            t.sampled = t.step;
        } else if (phase == Phase::Final) {
            t.consumed = t.step;
            t.shown = epoch;
            sampled = t.sampled == t.step;
            fresh = t.pending;
        }
        t.pending = false;
        return true;
    }
};

using Cast = bool (*)(void*, const Ray&, Hit&);
struct Query {
    Ray ray;
    Cast cast;  // none: only the ground already looked up
    void* context;
    Looks* looks = nullptr;
    static GroundSample ground(void* raw, double x, double y, double z, float span) {
        const auto& q = *static_cast<Query*>(raw);
        GroundSample hit;
        if (q.looks->find(x, y, z, span, hit)) return hit;
        if (!q.cast || q.looks->count == Looks::room) return {};
        hit = down(raw, x, y, z, span);
        q.looks->add(x, y, z, span, hit);
        return hit;
    }
    static GroundSample down(void* raw, double x, double y, double z, float span) {
        const auto& q = *static_cast<Query*>(raw);
        Ray ray = q.ray;
        ray.foot = {static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)};
        ray.down = {0, -1, 0};
        ray.above = 0;
        ray.below = span;
        Hit hit{};
        if (!q.cast(q.context, ray, hit) || hit.updated != 1) return {};
        if (!hit.valid) return {GroundStatus::Miss};
        if (hit.valid != 1 || !foot_lead::finite(hit.point) || std::abs(hit.point.x - ray.foot.x) > 0.01f ||
            std::abs(hit.point.z - ray.foot.z) > 0.01f) return {};
        Vec3 n{hit.normal.x, hit.normal.y, hit.normal.z};
        // Renormalize small float/voxel normal drift; genuinely malformed normals still fail Budget::down.
        const float len2 = dot(n, n);
        if (std::abs(len2 - 1.f) <= 0.05f) n = mul(n, 1.f / std::sqrt(len2));
        return {GroundStatus::Hit, hit.point.y, n};
    }
};
// One line in the log per registration when its legs first run. After 600 frames without a single plan one line says why.
enum class Why : uint8_t { Runs, Layout, Query, Off, NoPlan, NotWritten };
void note(const Setup& s, Why why) {
    if (why == Why::Runs) {
        if (s.told.load(std::memory_order_relaxed) != 2 && s.told.exchange(2) != 2)
            KC_I("planned legs run on %s (%d legs)", guid_text(s.guid.data()).c_str(), s.rig.config.leg_count);
        return;
    }
    uint8_t silent = 0;
    if (why == Why::Off || s.told.load(std::memory_order_relaxed) || s.tries.fetch_add(1, std::memory_order_relaxed) < 600 ||
        !s.told.compare_exchange_strong(silent, 1)) return;
    KC_W("planned legs on %s: no plan in 600 frames (%s), the game's own pose shows", guid_text(s.guid.data()).c_str(),
         why == Why::Layout ? "the creature's bones, pose or scale do not fit the plan"
         : why == Why::Query ? "no physics to look for ground, or the creature jumps about"
         : why == Why::NoPlan ? "no ground below, or the turns were outside the limits" : "the pose did not take it");
}
void sample(const Sample::Event& ev, Cast cast, void* context) {
    const auto mask = solvers.load();
    if (!mask || failed.load() || !ev.frame || !ev.definition || !ev.instance || !ev.count || ev.index != ev.count-1)
        return;
    const auto def = reinterpret_cast<uintptr_t>(ev.definition), inst = reinterpret_cast<uintptr_t>(ev.instance);
    const auto stack = reinterpret_cast<uintptr_t>(ev.frame);
    uint32_t solver, entity;
    if (!read(def, solver) || !(mask & bit(solver)) || !matches(build, inst, entity)) return;
    Query q{{}, cast, context};
    Guid guid;
    Job job;
    FrameInput frame;
    if (!job.identify(entity, guid) || !stamp(build, inst, job.key, frame) ||
        !job.take(guid, entity, Phase::SampleFeet, solver)) return;
    auto& t = *job.track;
    auto& s = *job.setup;
    Span mixed;
    auto& w = t.work;
    uintptr_t node = 0;
    // Reject mismatched ownership or counts even if a prior pose could otherwise fade.
    const bool guards = ev.count == t.leg_count && stack > 0x58 &&
                        // kiln-game-value: sigdb anim/FootResult and @anim/GenericFeetRaycast.node pin both RBP locals.
                        read(stack - 0x20, q.ray) && q.ray.entity == entity && read(stack - 0x58, node) && node &&
                        layout(build, s, inst, def) &&
                        same_rig(t.hierarchy_key, job.key) && mixed_pose(build, s.rig, inst, w, mixed) &&
                        valid_input(s.rig, frame, w.mixed);
    const bool ready = guards && q.ray.physics && t.hierarchy_key == job.key;
    // A new run starts from the current clip and fresh ground, including on the first picture after a warp.
    const bool goes_on = t.previous.committed && continuous(t.previous, job.key, frame.body_pos);
    if (ready && t.previous.committed && !goes_on) t.looks.ns = -1;
    // The animation's clock stands still in this picture: the last turns stay, no ground to look for.
    const bool still = ready && goes_on && job.key.ns == t.previous.key.ns;
    const bool on = ready && !still && enabled(build, s, inst, node, frame, false, job.key.counter);
    q.looks = &t.looks;
    if (on) t.looks.begin(job.key.ns, t.touched);
    const bool ok = on && propose(s.rig, job.key, frame, w.mixed, w.scratch, t.previous, t.candidate, &Query::ground, &q,
                                  &kiln::leg_walk::step);
    if (on) t.looks.end();
    if (!still) note(s, ok ? Why::NotWritten : on ? Why::NoPlan : ready ? Why::Off : guards ? Why::Query : Why::Layout);
    std::lock_guard lock(mu);
    if (job.current()) {
        if (!guards) {
            t.previous.committed = false;
            t.looks.ns = -1;
        }
        t.pending = ok;
    }
    t.busy = false;
}
void on_result(const Sample::Event& ev) {
    sample(ev, [](void*, const Ray& ray, Hit& hit) {
        if (build.ground.physics) return ground::cast(build.ground, ray, hit);
        return gf::creatures::footRay::call(g_owner, &hit, &ray, -1.f).ok();
    }, nullptr);
}

bool prepare_commit(Job& job, FrameInput& frame, uintptr_t inst, uintptr_t stack, uintptr_t graph, uintptr_t& top) {
    auto& t = *job.track;
    auto& w = t.work;
    const auto& s = *job.setup;
    Span mixed;
    // Look up the node afresh in this evaluation. The event lends the definition
    // only for this call. Bound all indirect reads, including signed displacements.
    using Walk = anim_time::Walk<decltype(read_bytes)>;
    const Walk walk{build.nodes, read_bytes, inst, graph, 64u << 20};
    Walk::Node node;
    uint16_t parents[max_joints];
    if (!walk.node(s.solver, &node) || !layout(build, s, inst, node.def) ||
        !hierarchy_of(build, s.rig, inst, parents) ||
        (t.hierarchy_key.step == job.key.step && std::memcmp(parents, w.parents, s.rig.count * sizeof(uint16_t)))) return false;
    std::copy_n(parents, s.rig.count, w.parents);
    if (!mixed_pose(build, s.rig, inst, w, mixed) || !valid_input(s.rig, frame, w.mixed)) return false;
    const bool running = enabled(build, s, inst, node.state, frame, true, job.key.counter);
    const bool goes_on = t.previous.committed && continuous(t.previous, job.key, frame.body_pos);
    // The game did not ask for ground in this picture. The legs go on over the ground they know.
    if (!job.sampled && running && goes_on && t.previous.output.active && job.key.ns > t.previous.key.ns &&
        t.looks.ns >= 0 && job.key.ns >= t.looks.ns && job.key.ns - t.looks.ns <= Looks::worker_ns &&
        t.touched - t.looks.seen <= 3) {
        Query q{{}, nullptr, nullptr, &t.looks};
        job.fresh = propose(s.rig, job.key, frame, w.mixed, w.scratch, t.previous, t.candidate, &Query::ground, &q,
                            &kiln::leg_walk::step);
    }
    if (!top_frame(build, s.rig, stack, mixed, w, top) || !valid_input(s.rig, frame, w.scratch)) return false;
    const auto& candidate = t.candidate;
    const bool accepted = job.fresh && candidate.key == job.key && running && frame.state_id == candidate.frame.state_id &&
                          frame.weight == candidate.frame.weight && frame.body_rot.x == candidate.frame.body_rot.x &&
                          frame.body_rot.y == candidate.frame.body_rot.y && frame.body_rot.z == candidate.frame.body_rot.z &&
                          frame.body_rot.w == candidate.frame.body_rot.w && frame.body_scale.x == candidate.frame.body_scale.x &&
                          frame.body_scale.y == candidate.frame.body_scale.y && frame.body_scale.z == candidate.frame.body_scale.z &&
                          candidate.frame.body_pos.x == frame.body_pos.x && candidate.frame.body_pos.y == frame.body_pos.y &&
                          candidate.frame.body_pos.z == frame.body_pos.z;
    if (t.previous.committed && !goes_on && !accepted) return false;
    if (goes_on && job.key.ns == t.previous.key.ns) {
        if (t.previous.output.active && (!running || frame.state_id != t.previous.frame.state_id ||
                                         frame.weight != t.previous.frame.weight)) return false;
        repeat(job.key, t.previous, t.candidate);
        return true;
    }
    return finish(s.rig, job.key, frame, t.previous, t.candidate, w.mixed, w.scratch, accepted);
}
void on_pose(const Commit::Event& ev) {
    if (ev.pass > 1 || !solvers.load() || failed.load() || !ev.instance || !ev.graph || !ev.poseStack) return;
    const auto inst = reinterpret_cast<uintptr_t>(ev.instance), stack = reinterpret_cast<uintptr_t>(ev.poseStack);
    uint32_t entity;
    Guid guid;
    if (stack != inst + build.stack || !matches(build, inst, entity)) return;
    Job job;
    FrameInput frame;
    if (ev.pass == 0) {
        // The job clears stack[0] after the first pass (27410447, 0x94e5f8).
        // Copy only parent indices while the hierarchy is live. No pose edits here.
        Span chains;
        if (!read(inst + build.chains, chains) || !chains.data || !chains.count || chains.count > UINT8_MAX ||
            !job.identify(entity, guid) || !(templates.load() & guid_bit(guid)) ||
            !stamp(build, inst, job.key, frame) || !job.take(guid, entity, Phase::Parents)) return;
        auto& t = *job.track;
        const bool good = hierarchy_of(build, job.setup->rig, inst, t.work.parents);
        std::lock_guard lock(mu);
        if (job.current()) {
            t.hierarchy_key = good ? job.key : Stamp{};
            if (!good) {
                t.previous.committed = false;
                t.looks.ns = -1;
            }
        }
        t.busy = false;
        return;
    }
    if (!(entities.load() & bit(entity)) || !job.identify(entity, guid) ||
        !(templates.load() & guid_bit(guid)) || !stamp(build, inst, job.key, frame) ||
        !job.take(guid, entity, Phase::Final)) return;
    uintptr_t top = 0;
    const bool ready = prepare_commit(job, frame, inst, stack, reinterpret_cast<uintptr_t>(ev.graph), top);
    bool broken = false, runs = false;
    {
        std::lock_guard lock(mu);
        auto& t = *job.track;
        if (job.current()) {
            t.previous.committed = false;
            if (!ready) t.looks.ns = -1;
            if (ready) {
                // The lock serializes only the guarded copies with retirement, never a game call.
                broken = !write_turns(job.setup->rig, top, t.work, t.candidate);
                if (!broken) t.previous = t.candidate;
                runs = !broken && t.previous.output.active;
            }
        }
        t.busy = false;
    }
    if (broken) fault("could not write the client pose stack");
    else if (runs) note(*job.setup, Why::Runs);
}

void disarm() {
    sample_hook.reset();
    commit_hook.reset();
    if (tick) g_api->unsubscribe(tick);
    if (worlds) g_api->unsubscribe(worlds);
    tick = worlds = 0;
}
void KILN_CALL post(const KilnTickInfo* info, void*) {
    const auto world = solvers.load() ? g_api->world(KILN_WORLD_CLIENT) : 0;
    {
        std::lock_guard lock(mu);
        // A slow picture has just one Post even when the game's 60 Hz clock advanced several ticks.
        // Date work completed in that picture at the end of the interval.
        const auto now = epoch + (info && info->clock_delta ? info->clock_delta - 1 : 0);
        uint64_t mask = 0;
        if (pool) for (auto& t : *pool) {
            if (!t.entity) continue;
            Guid guid;
            if (t.busy || record_of(world, t.entity, guid) != t.record || guid != t.guid) {
                t.entity = 0;
                continue;
            }
            if (t.touched == epoch) t.touched = now;
            if (t.looks.seen == epoch) t.looks.seen = now;
            if (t.shown == epoch) t.shown = now;
            // A culled graph can resume with exactly the old stamp. Expire the plan and ground with the snapshot.
            if (now - (t.shown ? t.shown : t.touched) >= landing_steps) {
                t.entity = 0;
                continue;
            }
            // A step without a picture says nothing about the plan. It goes on, and its landings stay for a moment.
            if (t.shown == now) {
                t.published_at = now;
                t.published = t.previous.committed ? t.previous.output : StepOutput{};
                for (uint32_t i = 0; i < t.leg_count; ++i)
                    t.published_weight[i] = t.previous.committed ? t.previous.blend_weight[i] : 0;
            }
            mask |= bit(t.entity);
        }
        entities.store(mask);
        epoch = now + 1;
    }
    if (solvers.load() && !failed.load()) return;
    std::unique_lock lock(admin, std::try_to_lock);
    if (lock && (!solvers.load() || failed.load())) disarm();
}
void KILN_CALL world_event(const KilnWorldEvent* ev, void*) {
    if (!ev || ev->kind != KILN_WORLD_CLIENT) return;
    std::lock_guard lock(mu);
    ++epoch;
    retire(0);
    entities.store(0);
}

bool arm() {
    if (sample_hook && commit_hook) return true;
    if (!mapped) {
        if (!g_api->feature(kstr(row)) || !Sample::is_resolved() || !Commit::is_resolved() ||
            !gf::creatures::footRay::is_resolved() || !resolve_fields(build) ||
            g_api->size < offsetof(KilnApi, subscribe_world) + sizeof(g_api->subscribe_world) || !g_api->subscribe_world_tick ||
            !g_api->subscribe_world || !g_api->world || !g_api->unsubscribe) return false;
        mapped = true;
    }
    if (g_api->subscribe_world_tick(g_owner, KILN_WORLD_CLIENT, KILN_TICK_POST, &post, nullptr, &tick) != KILN_OK ||
        g_api->subscribe_world(g_owner, &world_event, nullptr, &worlds) != KILN_OK) return false;
    sample_hook = Sample::observe<&on_result>(g_owner, 0, 0, "creatures/LegSample", [](KilnHandle) { fault("foot tap disabled"); });
    commit_hook = Commit::observe<&on_pose>(g_owner, 0, 0, "creatures/LegCommit", [](KilnHandle) { fault("pose tap disabled"); });
    return sample_hook && commit_hook;
}

// Each row starts from LiveTuning's own initializers, including after a re-registration.
void tune_leg(LiveTuning& t, const LegRow& row_in) {
    t.plan_ahead_s = row_in.ahead;
    t.swing_clearance_m = row_in.clearance;
    t.max_aim_deg_per_s = row_in.rate;
    t.blend_in_s = row_in.enter;
    t.blend_out_s = row_in.leave;
    const auto apply = [](float& field, float value) {
        if (!std::isnan(value)) field = value;
    };
    apply(t.max_extra_lift_m, row_in.max_extra_lift_m);
    apply(t.lift_threshold_m, row_in.lift_threshold_m);
    apply(t.land_threshold_m, row_in.land_threshold_m);
    apply(t.target_smooth_rate, row_in.target_smooth_rate);
    apply(t.lock_phase, row_in.lock_phase);
    apply(t.max_fold_deg_per_s, row_in.max_fold_deg_per_s);
    apply(t.max_foot_deg_per_s, row_in.max_foot_deg_per_s);
    apply(t.level_deadzone_m, row_in.level_deadzone_m);
    apply(t.max_target_up_m, row_in.max_target_up_m);
    apply(t.max_target_down_m, row_in.max_target_down_m);
    apply(t.ray_start_above_m, row_in.ray_start_above_m);
    apply(t.ray_max_down_m, row_in.ray_max_down_m);
    apply(t.stance_xz_lock, row_in.stance_xz_lock);
    apply(t.max_stance_pull_m, row_in.max_stance_pull_m);
    apply(t.foot_smooth_rate, row_in.foot_smooth_rate);
    apply(t.stance_ground_rate, row_in.stance_ground_rate);
    apply(t.max_ground_delta_m, row_in.max_ground_delta_m);
    apply(t.swing_arc_smooth, row_in.swing_arc_smooth);
    apply(t.crest_lift_taper, row_in.crest_lift_taper);
    apply(t.stance_release_phase, row_in.stance_release_phase);
    apply(t.foot_align_phase, row_in.foot_align_phase);
    apply(t.foot_slope_weight, row_in.foot_slope_weight);
    apply(t.clip_fold_speed_share, row_in.clip_fold_speed_share);
    apply(t.min_fold_deg_per_s, row_in.min_fold_deg_per_s);
    apply(t.max_fold_delta_deg, row_in.max_fold_delta_deg);
}

KilnResult KILN_CALL set(KilnOwner owner, const Guid* guid, uint32_t solver, uint32_t strength, const LegRow* legs,
                         uint32_t count, const Link* links, uint32_t nlinks, const Quat* rest, uint32_t joints,
                         const uint32_t* off, uint32_t noff) {
    if (!owner || !guid || *guid == Guid{} || !solver || !legs || !count || count > kMaxLegs || !links ||
        !nlinks || nlinks > max_turns || !rest || joints > max_joints || noff > kMaxOffStates || (noff && !off))
        return KILN_ERR_INVALID_ARGUMENT;
    auto s = std::make_shared<Setup>();
    s->guid = *guid;
    s->owner = owner;
    s->solver = solver;
    s->strength = strength;
    s->rig.count = static_cast<int>(joints);
    std::copy_n(rest, joints, s->rig.rest);
    auto& c = s->rig.config;
    c.leg_count = static_cast<int>(count);
    c.off_state_count = static_cast<int>(noff);
    if (noff) std::copy_n(off, noff, c.off_states);
    c.per_leg = true;
    uint32_t at = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const auto& row_in = legs[i];
        auto& l = c.legs[i];
        if (row_in.count < 2 || row_in.count > kMaxChainJoints || row_in.count > nlinks-at || row_in.ankle >= row_in.count ||
            row_in.group > 3 || row_in.side > 1 || row_in.sprawling > 1 || !(row_in.pitch >= 0 && row_in.pitch <= 90 &&
            row_in.roll >= 0 && row_in.roll <= 90 && row_in.distal >= 0 && row_in.distal <= 1)) return KILN_ERR_INVALID_ARGUMENT;
        l.joint_count = static_cast<uint8_t>(row_in.count);
        l.ankle_index = static_cast<uint8_t>(row_in.ankle);
        l.pair_group = static_cast<uint8_t>(row_in.group);
        l.side = static_cast<uint8_t>(row_in.side);
        l.sprawling = row_in.sprawling != 0;
        l.rest_foot_height_m = row_in.rest;
        l.min_reach_m = row_in.minimum;
        l.max_reach_m = row_in.maximum;
        l.max_hip_swing_deg = row_in.hip;
        l.max_foot_pitch_deg = row_in.pitch;
        l.max_foot_roll_deg = row_in.roll;
        l.stance_distal_fold_scale = row_in.distal;
        tune_leg(c.leg_tuning[i], row_in);
        for (uint32_t k = 0; k < row_in.count; ++k, ++at) {
            if (links[at].index < 0 || links[at].index >= s->rig.count) return KILN_ERR_INVALID_ARGUMENT;
            l.joints[k] = static_cast<int16_t>(links[at].index);
            l.hinges[k] = links[at].hinge;
        }
    }
    if (at != nlinks || !valid_rig(s->rig)) return KILN_ERR_INVALID_ARGUMENT;
    std::lock_guard control(admin);
    if (failed.load()) return KILN_ERR_UNAVAILABLE;
    {
        std::lock_guard lock(mu);
        if (kiln::retire::gone(owner) || kiln::retire::down()) return KILN_ERR_REVOKED;
        const auto prior = requests.find(*guid);
        if ((prior != requests.end() && prior->second->owner != owner) ||
            foot_job::claimed_by_other(*guid, foot_job::Mode::Planned))
            return KILN_ERR_INVALID_ARGUMENT;
    }
    if (!arm()) {
        disarm();
        fault("this client has no matching foot worker, solver layout or final pose tap");
        return KILN_ERR_UNAVAILABLE;
    }
    KilnResult result = KILN_OK;
    {
        std::lock_guard lock(mu);
        if (kiln::retire::gone(owner) || kiln::retire::down()) result = KILN_ERR_REVOKED;
        else {
            const auto prior = requests.find(*guid);
            if ((prior != requests.end() && prior->second->owner != owner) || !foot_job::claim(*guid, foot_job::Mode::Planned))
                result = KILN_ERR_INVALID_ARGUMENT;
            else {
                if (prior != requests.end()) retire(prior->second->generation);
                if (!pool) pool = std::make_unique<Pool>();
                s->generation = ++generation;
                requests[*guid] = std::move(s);
                refresh();
            }
        }
    }
    if (result != KILN_OK && !solvers.load()) disarm();
    return result;
}
// One locked snapshot for all feet, from the last picture before a client Post. No caller can mix two in a body correction.
KilnResult KILN_CALL get(KilnEntity entity, Target* out, uint32_t room, uint32_t* count) {
    if (!entity || !out || !count) return KILN_ERR_INVALID_ARGUMENT;
    *count = 0;
    std::lock_guard lock(mu);
    if (failed.load() || !pool) return KILN_ERR_UNAVAILABLE;
    for (const auto& t : *pool) {
        if (t.entity != entity || !t.published_at || epoch - t.published_at > landing_steps) continue;
        if (room < t.leg_count) return KILN_ERR_INVALID_ARGUMENT;
        for (uint32_t i = 0; i < t.leg_count; ++i) {
            const auto& leg = t.published.legs[i];
            out[i] = {t.guid, {}, {}, 0, t.published_weight[i], 0};
            if (!t.published.active || !leg.land_valid) continue;  // no plan, or this foot has no ground
            out[i] = {t.guid, leg.land_world, leg.land_normal, leg.planted ? 1u : 2u, t.published_weight[i],
                      leg.planted ? 0.f : leg.swing_phase};
        }
        *count = t.leg_count;
        return KILN_OK;
    }
    return KILN_ERR_NOT_FOUND;
}
void KILN_CALL forget(KilnOwner owner) {
    std::lock_guard lock(mu);
    std::erase_if(requests, [owner](const auto& entry) {
        if (entry.second->owner != owner) return false;
        retire(entry.second->generation);
        foot_job::drop(entry.first);
        return true;
    });
    refresh();
}
}  // namespace
}  // namespace kcr::legs

namespace kcr {
const void* leg_solver_table() {
    constexpr kiln::leg_walk::LiveTuning defaults{};
    static const legs::Table table{{sizeof(legs::Table), 2}, &legs::set, &legs::get, &legs::forget,
                                   sizeof(legs::LegRow), defaults.lift_threshold_m, defaults.land_threshold_m};
    return &table;
}
void leg_solver_release_owner(KilnOwner owner) { legs::forget(owner); }
void leg_solver_unload() {
    using namespace legs;
    std::lock_guard control(admin);
    {
        std::lock_guard lock(mu);
        for (const auto& entry : requests) foot_job::drop(entry.first);
        requests.clear();
        retire(0);
        entities.store(0);
        refresh();
    }
    disarm();
}
}  // namespace kcr
