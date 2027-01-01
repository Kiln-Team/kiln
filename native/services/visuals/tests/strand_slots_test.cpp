// SPDX-License-Identifier: MIT
// Host unit and TSan tests for strand_slots_core.h (namespace kss) against a strict fake game matching LOOK.md:
// - EquipmentWorker rewrites views, colours, blends and handles anew on every visit (RenderEquipment never mutated by Kiln)
// - Poses whose joints initialize late (deferred init), Submit that silently ignores wrong counts or stale generations
// - Intrusive pose linked lists that form a cycle if a released pose still had linked instances (hard failure on any link)
// - Generational pose & instance handles, strict gone-scene guard (zero calls into a destroyed scene)
// - Route resolution & conflict handling, slow/failed/refused loads, same GUID + new pose, hat/hood/haircut, hidden,
//   first person, partial views, variants, dye/gradient/blends/regions, barber female switch, body size, teleport,
//   despawn, missed rows/slices, repeated step numbers, 30/60/144 Hz, Budget (last() on new 102 joints), two characters /
//   two sets / two slots on one set, placed parts with strands, reload/unload, world change, shutdown, Pre watchdog
//   recovery, fault in every game call, legacy regression, and TSan concurrency (--threads-only).
// - Springs (KRG1) in sets with and without strands: beside a ksp::Motion stepped on its own, near and far, from rest without a kick
#include "strand_slots_core.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

int g_checks = 0;
int g_fail = 0;

void check_impl(bool ok, const char* expr, int line) {
    ++g_checks;
    if (!ok) {
        ++g_fail;
        std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, line, expr);
    }
}
#define CHECK(x) check_impl(static_cast<bool>(x), #x, __LINE__)

constexpr float kPi = 3.14159265358979323846f;

kpl::Guid make_guid(uint64_t lo, uint64_t hi = 0x1000) { return kpl::Guid{lo, hi}; }
kop::Uuid make_uuid(uint64_t lo, uint64_t hi = 0x2000) {
    kop::Uuid u{};
    std::memcpy(u.data(), &lo, 8);
    std::memcpy(u.data() + 8, &hi, 8);
    return u;
}

kpl::Transform make_transform(double x, double y, double z, float yaw_deg = 0.0f, float sx = 1.0f, float sy = 1.0f,
                              float sz = 1.0f) {
    kpl::Transform t{};
    constexpr double kScale = 4294967296.0;
    t.xyz[0] = static_cast<int64_t>(std::llround(x * kScale));
    t.xyz[1] = static_cast<int64_t>(std::llround(y * kScale));
    t.xyz[2] = static_cast<int64_t>(std::llround(z * kScale));
    const float h = yaw_deg * kPi / 360.0f;
    t.turn = {0.0f, std::sin(h), 0.0f, std::cos(h)};
    t.scale = {sx, sy, sz};
    return t;
}

bool is_origin_transform(const kpl::Transform& t) {
    return t.xyz[0] == 0 && t.xyz[1] == 0 && t.xyz[2] == 0;
}

ksm::PlayerRest make_player_rest() {
    ksm::PlayerRest r{};
    for (uint32_t i = 0; i < kop::kGameJoints; ++i) {
        r.parents[i] = i == 0 ? 0xffffu : static_cast<uint16_t>(i - 1);
        r.bind[i] = {{0, 0, 0, 1}, {0, 0, 0, 0}, {1, 1, 1, 0}};
    }
    // Realistic humanoid heights for spine/neck/head/shoulders/arms (matching body shapes in FOR-KILN.md).
    r.parents[15] = 0;
    r.bind[15].place[1] = 1.35f;
    r.parents[16] = 15;
    r.bind[16].place[1] = 0.17f;
    r.parents[17] = 16;
    r.bind[17].place[1] = 0.15f;
    r.parents[40] = 15;
    r.bind[40].place[0] = -0.18f;
    r.bind[40].place[1] = 0.10f;
    r.parents[42] = 40;
    r.bind[42].place[0] = -0.15f;
    r.bind[42].place[1] = -0.17f;
    r.parents[70] = 15;
    r.bind[70].place[0] = 0.18f;
    r.bind[70].place[1] = 0.10f;
    r.parents[72] = 70;
    r.bind[72].place[0] = 0.15f;
    r.bind[72].place[1] = -0.17f;
    return r;
}

// The runtime's whole life again with sets that have a rig block (KRG1) and no strands: main() turns this on for a second run.
bool g_rig = false;
bool g_springs = false;  // and for a third, with a spring on their first bone

kst::Spring spring_on(uint16_t joint) {
    kst::Spring s{};
    s.joint = joint;
    s.settings.omega = 16, s.settings.damping = 0.85f, s.settings.inertia = {1, 1, 1};
    s.settings.max_tilt = 10, s.settings.max_squash = 0.05f;
    s.settings.min_offset = {-0.05f, -0.05f, -0.05f}, s.settings.max_offset = {0.05f, 0.05f, 0.05f};
    s.settings.frame = {0, 0, 0, 1};  // the made-up player's joints stand upright
    return s;
}

// The same set as a file with a KRG1 and no KST1 gives it.
void make_rig(kst::File& f, uint8_t flags) {
    f.has_strands = false;
    f.has_rig = true;
    f.ext_version = f.solver_version = 0;
    f.rig_version = kst::kRigVersion;
    f.spring_solver_version = kst::kSpringSolverVersion;
    f.set.bone_flags.assign(f.own(), flags);
    f.set.has_companions = true;
    for (kst::Body& b : f.bodies) b.strands.clear(), b.colliders.clear();
}

// Builds a valid KST1 kst::File with 1 or 2 bodies (distinct female resting bend) and the requested routes.
std::shared_ptr<const kst::File> make_strand_file(uint32_t set_number, const std::string& name, uint64_t skel_id,
                                                  const std::vector<std::pair<kpl::Guid, kpl::Guid>>& routes,
                                                  bool two_bodies = true, uint32_t own = 4, bool invalid_rest_scale = false) {
    auto f = std::make_shared<kst::File>();
    f->has_strands = true;
    f->ext_version = kst::kExtVersion;
    f->solver_version = kst::kSolverVersion;
    f->set.number = set_number;
    f->set.name = name;
    f->set.swings_only = false;
    f->set.skeleton = make_uuid(skel_id, 0x5500);
    f->set.cloth = {};
    f->set.parents.resize(own);
    f->set.swings.assign(own, 0);
    f->set.rest.resize(own);
    f->bind.resize(own);
    f->names.resize(own);

    for (uint32_t i = 0; i < own; ++i) {
        if (invalid_rest_scale && own == 4) {
            // Two 2-bone strands: strand 0 (102..103, tip 103 scaled 25x in rest) and strand 1 (104..105) using collider on 103.
            f->set.parents[i] = (i == 0 || i == 2) ? 17u : static_cast<uint16_t>(102u + i - 1u);
        } else {
            f->set.parents[i] = i == 0 ? 17u : static_cast<uint16_t>(102u + i - 1u);
        }
        f->names[i] = "lock_" + std::to_string(i);
        const kop::Joint bind_j = (f->set.parents[i] == 17u)
                                      ? kop::Joint{{0, 0, 0, 1}, {0.0f, 0.04f, -0.11f - 0.02f * i, 0.0f}, {1, 1, 1, 0}}
                                      : kop::Joint{{0, 0, 0, 1}, {0.0f, -0.09f, -0.02f, 0.0f}, {1, 1, 1, 0}};
        f->bind[i] = bind_j;
        f->set.rest[i] = bind_j;
    }
    if (invalid_rest_scale && own == 4) {
        // Scale only strand 0's tip joint 103 so check() passes and configure() refuses the >= 10 m collider capsule.
        f->set.rest[1].size[0] = f->set.rest[1].size[1] = f->set.rest[1].size[2] = 25.0f;
    }

    auto make_body = [&](bool female) {
        kst::Body b{};
        b.rest = f->set.rest;
        if (female) {
            // Distinct female resting bend (20 deg pitch on root lock).
            const float h = 20.0f * kPi / 360.0f;
            b.rest[0].turn[0] = std::sin(h);
            b.rest[0].turn[3] = std::cos(h);
        }
        auto base_strand = [&](uint16_t root_j, uint16_t tip_j, uint32_t col_mask) {
            kst::Strand st{};
            st.root_joint = root_j;
            st.tip_joint = tip_j;
            st.collider_mask = col_mask;
            st.body_shapes = kst::kAllBodyShapes;
            st.settings_count = static_cast<uint16_t>(kst::kSettingsFloats);
            st.support_kind = kst::kSupportNone;
            st.support_index = 0;
            st.outward = {0.0f, 0.0f, -1.0f};
            st.settings.bend_stiffness = {10.0f, 8.0f, 6.0f};
            st.settings.damping = {4.0f, 4.0f, 4.0f};
            st.settings.lag = {0.5f, 0.6f, 0.7f};
            st.settings.gravity_scale = {1.0f, 1.0f, 1.0f};
            st.settings.inertia = {1.0f, 1.0f, 1.0f};
            st.settings.wind = {0.5f, 0.7f, 1.0f};
            st.settings.radius = {0.015f, 0.015f, 0.015f};
            st.settings.cohesion = {0.0f, 0.0f, 0.0f};
            st.settings.delay = 0.12f;
            st.settings.drag = 0.8f;
            st.settings.angular = 1.0f;
            st.settings.max_slope = 1.5f;
            st.settings.lift = 0.0f;
            st.settings.axis_response = {1.0f, 1.0f, 1.0f};
            return st;
        };
        if (invalid_rest_scale && own == 4) {
            b.strands.push_back(base_strand(102, 103, 0u));
            b.strands.push_back(base_strand(104, 105, 1u));
            kst::Collider col{};
            col.joint_a = 103;
            col.joint_b = 103;
            col.a = {0, 0, 0};
            col.b = {0, 0, 0};
            col.radius = 0.5f;  // times joint 103 rest scale 25.0 = 12.5 m >= 10 m -> configure() refuses!
            b.colliders.push_back(col);
        } else {
            b.strands.push_back(base_strand(102, static_cast<uint16_t>(102 + own - 1), 0u));
        }
        return b;
    };

    f->bodies.push_back(make_body(false));
    if (two_bodies) f->bodies.push_back(make_body(true));

    for (const auto& [src, comp] : routes) {
        kst::Route r{};
        src.put(r.source.data());
        comp.put(r.companion.data());
        f->routes.push_back(r);
    }
    if (g_rig) make_rig(*f, 0);
    if (g_springs)
        for (kst::Body& b : f->bodies) b.springs = {spring_on(102)};
    return f;
}

// Solved visits: with strands the solver's, without them each visit's submitted pose.
uint64_t solves(const kss::Runtime& rt) { return g_rig ? rt.stats().pose_submits : rt.stats().solver_steps; }

// ---- Strict fake game (LOOK.md contract) ----

struct FakeModel {
    kpl::Guid guid;
    int refs = 0;
    int load_delay = 0;  // steps remaining before ready
    bool fail_load = false;
    bool missing = false;
};

struct FakeModelManager {
    std::map<std::pair<uint64_t, uint64_t>, std::unique_ptr<FakeModel>> models;

    FakeModel& get(const kpl::Guid& g) {
        auto& p = models[{g.lo, g.hi}];
        if (!p) p = std::make_unique<FakeModel>(FakeModel{g, 0, 0, false, false});
        return *p;
    }
    void tick_loads() {
        for (auto& [k, m] : models)
            if (m->load_delay > 0) --m->load_delay;
    }
    int total_refs() const {
        int s = 0;
        for (const auto& [k, m] : models) s += m->refs;
        return s;
    }
};

struct FakePose {
    uint32_t generation = 1;
    bool alive = false;
    uint32_t joint_count = 0;
    int init_delay = 0;  // > 0: deferred initialization (locals not allocated yet)
    std::vector<kop::Joint> locals;
    // Intrusive linked list of bound instances (exact LOOK.md 0x114220 / 0x1096e0 semantics).
    uint32_t head = 0;
    uint32_t tail = 0;
    uint32_t count = 0;
};

struct FakeInstance {
    uint32_t generation = 1;
    bool alive = false;
    kpl::Guid model;
    kpl::Transform transform{};
    bool teleported = false;
    uint32_t pose = 0;
    uint32_t prev = 0;
    uint32_t next = 0;
    uint32_t views = kss::kAllViews;
    uint32_t color[3]{};
    uint32_t gradient = 0;
    std::vector<kss::BlendEntry> blends;
};

struct FakeScene {
    uint64_t session = 1;
    bool alive = true;
    std::vector<FakePose> poses;
    std::vector<FakeInstance> instances;

    int pose_creates = 0;
    int pose_submits = 0;
    int pose_releases = 0;
    int wrong_count_submits = 0;
    int stale_submits = 0;
    int release_with_links_errors = 0;
    int cycle_errors = 0;
    int gone_scene_calls = 0;

    bool refuse_pose_create = false;
    int default_pose_init_delay = 0;
    bool force_wrong_pose_count = false;
    bool scene_full = false;
    bool fail_bind_verify = false;

    FakeScene(uint64_t sess = 1) : session(sess) {
        poses.resize(1);      // slot 0 unused
        instances.resize(1);  // slot 0 unused
    }

    static uint32_t pack(uint32_t idx, uint32_t gen) { return (gen << 16) | (idx & 0xffffu); }
    static uint32_t idx_of(uint32_t h) { return h & 0xffffu; }
    static uint32_t gen_of(uint32_t h) { return h >> 16; }

    FakePose* live_pose(uint32_t h) {
        const uint32_t i = idx_of(h), g = gen_of(h);
        if (!i || i >= poses.size()) return nullptr;
        return poses[i].alive && poses[i].generation == g ? &poses[i] : nullptr;
    }
    FakeInstance* live_inst(uint32_t h) {
        const uint32_t i = idx_of(h), g = gen_of(h);
        if (!i || i >= instances.size()) return nullptr;
        return instances[i].alive && instances[i].generation == g ? &instances[i] : nullptr;
    }

    uint32_t create_pose(uint32_t joints) {
        if (!alive) {
            ++gone_scene_calls;
            return 0;
        }
        ++pose_creates;
        if (refuse_pose_create && joints > kop::kGameJoints) return 0;
        uint32_t idx = 0;
        for (uint32_t i = 1; i < poses.size(); ++i) {
            if (!poses[i].alive) {
                idx = i;
                break;
            }
        }
        if (!idx) {
            idx = static_cast<uint32_t>(poses.size());
            poses.emplace_back();
        }
        FakePose& p = poses[idx];
        p.alive = true;
        p.joint_count = (force_wrong_pose_count && joints > kop::kGameJoints) ? (joints + 1) : joints;
        p.init_delay = default_pose_init_delay;
        p.locals.clear();
        if (p.init_delay == 0) {
            p.locals.resize(p.joint_count);
            for (auto& j : p.locals) j = {{0, 0, 0, 1}, {0, 0, 0, 0}, {1, 1, 1, 0}};
        }
        p.head = p.tail = p.count = 0;
        return pack(idx, p.generation);
    }

    void tick_deferred_poses() {
        for (size_t i = 1; i < poses.size(); ++i) {
            FakePose& p = poses[i];
            if (p.alive && p.init_delay > 0) {
                --p.init_delay;
                if (p.init_delay == 0) {
                    p.locals.resize(p.joint_count);
                    for (auto& j : p.locals) j = {{0, 0, 0, 1}, {0, 0, 0, 0}, {1, 1, 1, 0}};
                }
            }
        }
    }

    void submit_pose(uint32_t h, const kop::Joint* j, uint32_t count) {
        if (!alive) {
            ++gone_scene_calls;
            return;
        }
        ++pose_submits;
        FakePose* p = live_pose(h);
        if (!p) {
            ++stale_submits;
            return;
        }
        if (p->init_delay > 0 || p->locals.empty() || p->joint_count != count) {
            ++wrong_count_submits;  // real engine ignores silently!
            return;
        }
        std::memcpy(p->locals.data(), j, static_cast<size_t>(count) * sizeof(kop::Joint));
    }

    bool read_pose_locals(uint32_t h, kop::Joint* out, uint32_t expected_count) {
        if (!alive) {
            ++gone_scene_calls;
            return false;
        }
        FakePose* p = live_pose(h);
        if (!p || p->init_delay > 0 || p->locals.empty() || p->joint_count != expected_count) return false;
        std::memcpy(out, p->locals.data(), static_cast<size_t>(expected_count) * sizeof(kop::Joint));
        return true;
    }

    void release_pose(uint32_t h) {
        if (!alive) {
            ++gone_scene_calls;
            return;
        }
        ++pose_releases;
        FakePose* p = live_pose(h);
        if (!p) return;
        // CRITICAL LOOK.md invariant: releasing a pose with models still linked does NOT detach them!
        if (p->count != 0 || p->head != 0 || p->tail != 0) ++release_with_links_errors;
        p->alive = false;
        p->locals.clear();
        p->generation = (p->generation + 1u) & 0x7fffu;
        if (p->generation == 0) p->generation = 1;
    }

    uint32_t create_instance(FakeModelManager& mgr, const kpl::Guid& g, const kpl::Transform& tf) {
        if (!alive) {
            ++gone_scene_calls;
            return 0;
        }
        if (scene_full) return 0;
        uint32_t idx = 0;
        for (uint32_t i = 1; i < instances.size(); ++i) {
            if (!instances[i].alive) {
                idx = i;
                break;
            }
        }
        if (!idx) {
            idx = static_cast<uint32_t>(instances.size());
            instances.emplace_back();
        }
        ++mgr.get(g).refs;
        FakeInstance& inst = instances[idx];
        inst.alive = true;
        inst.model = g;
        inst.transform = tf;
        inst.teleported = false;
        inst.pose = 0;
        inst.prev = inst.next = 0;
        inst.views = kss::kAllViews;
        inst.color[0] = inst.color[1] = inst.color[2] = 0;
        inst.gradient = 0;
        inst.blends.clear();
        return pack(idx, inst.generation);
    }

    void unlink_if_live(FakeInstance& inst) {
        if (!inst.pose) return;
        FakePose* oldp = live_pose(inst.pose);
        if (!oldp) return;  // Stale old pose: real game skips clearing prev/next!
        if (inst.prev) {
            if (FakeInstance* pv = live_inst(inst.prev)) pv->next = inst.next;
        } else {
            oldp->head = inst.next;
        }
        if (inst.next) {
            if (FakeInstance* nx = live_inst(inst.next)) nx->prev = inst.prev;
        } else {
            oldp->tail = inst.prev;
        }
        --oldp->count;
        inst.prev = inst.next = 0;
        inst.pose = 0;
    }

    void bind_pose(uint32_t h, uint32_t pose) {
        if (!alive) {
            ++gone_scene_calls;
            return;
        }
        FakeInstance* inst = live_inst(h);
        if (!inst || inst->pose == pose) return;
        if (pose != 0 && fail_bind_verify) return;  // simulates stale/rejected bind
        unlink_if_live(*inst);
        if (pose == 0) {
            inst->pose = 0;
            return;
        }
        FakePose* dst = live_pose(pose);
        if (!dst) return;
        if (dst->tail) {
            FakeInstance* t = live_inst(dst->tail);
            if (t) t->next = h;
            inst->prev = dst->tail;
        } else {
            dst->head = h;
        }
        dst->tail = h;
        ++dst->count;
        inst->pose = pose;
    }

    void remove_instance(FakeModelManager& mgr, uint32_t h) {
        if (!alive) {
            ++gone_scene_calls;
            return;
        }
        FakeInstance* inst = live_inst(h);
        CHECK(inst != nullptr);
        if (!inst) return;
        unlink_if_live(*inst);
        --mgr.get(inst->model).refs;
        CHECK(mgr.get(inst->model).refs >= 0);
        inst->alive = false;
        inst->generation = (inst->generation + 1u) & 0x7fffu;
        if (inst->generation == 0) inst->generation = 1;
    }

    void set_visibility(uint32_t h, uint32_t views, bool visible) {
        if (!alive) {
            ++gone_scene_calls;
            return;
        }
        FakeInstance* inst = live_inst(h);
        if (!inst) return;
        if (visible)
            inst->views |= views;
        else
            inst->views &= ~views;
    }

    void walk_poses() {
        for (size_t i = 1; i < poses.size(); ++i) {
            const FakePose& p = poses[i];
            if (!p.alive) continue;
            uint32_t seen = 0;
            std::set<uint32_t> visited;
            for (uint32_t h = p.head; h;) {
                if (!visited.insert(h).second || seen > p.count) {
                    ++cycle_errors;
                    break;
                }
                const FakeInstance* inst = live_inst(h);
                CHECK(inst != nullptr);
                if (!inst) break;
                CHECK(inst->pose == pack(static_cast<uint32_t>(i), p.generation));
                ++seen;
                h = inst->next;
            }
            CHECK(seen == p.count);
        }
    }
};

// Mirrors the game's RenderEquipment component (read-only by Kiln!).
struct FakeRenderEquipment {
    uint32_t handles[kss::kGameSlots]{};
    kpl::Guid last_models[kss::kGameSlots]{};
    uint32_t colors[kss::kGameSlots][3]{};
    uint32_t hide_mask = 0;
    uint32_t blend_mask = 0;
    uint32_t base_pose = 0;
    uint32_t gradients[kss::kGameSlots]{};
    std::vector<kss::BlendEntry> slot_blends[kss::kGameSlots];
    uint32_t slot_views_override[kss::kGameSlots]{};  // 0 -> default (hide_mask); non-zero -> exact view bits
};

struct FakeCharacter {
    uint32_t entity = 0;
    kpl::Transform transform = make_transform(10.0, 2.0, 5.0);
    bool teleport = false;
    FakeRenderEquipment eq{};
    std::vector<kop::Joint> graph_102;
    bool graph_ready = true;
    // Wanted equipment slots (what ResolveEquipmentVisuals returns before worker runs).
    kpl::Guid wanted_models[kss::kGameSlots]{};
    uint32_t wanted_colors[kss::kGameSlots][3]{};
    uint32_t wanted_gradients[kss::kGameSlots]{};
    std::vector<kss::BlendEntry> wanted_blends[kss::kGameSlots];
    uint32_t wanted_hide = 0;
    uint32_t wanted_views[kss::kGameSlots]{};  // 0 -> use wanted_hide; non-zero -> exact views when not hidden
    uint32_t wanted_blend = 0;
    bool first_person = false;
    // Placed parts managed by body_places (REST instances).
    struct PlacedSlot {
        uint32_t place = 0;
        kpl::Guid model{};
        uint32_t handle = 0;
        uint32_t colors[3]{};
        uint32_t gradient = 0;
        bool shown = true;
        int cached_visible = -1;  // mirrors body_places_core.h Drawn::visible!
    };
    std::vector<PlacedSlot> placed;

    FakeCharacter(uint32_t e, const ksm::PlayerRest& rest) : entity(e) {
        graph_102.assign(rest.bind, rest.bind + kop::kGameJoints);
    }
};

// Fake Game adapter implementing kss::Runtime's Game and PoseGame concepts.
struct FakeGame {
    FakeScene* scene = nullptr;
    FakeModelManager* models = nullptr;
    ksm::PlayerRest rest = make_player_rest();
    bool have_player_rest = true;
    int64_t now_ns = 1'000'000'000;
    int64_t step_cost_ns = 0;  // optional fake time added inside clock_ns() for Budget tests
    float wind[3]{0.0f, 0.0f, 0.0f};
    int makes_this_step = 0;
    int max_makes = 4;
    std::map<uint32_t, std::array<float, kop::kGameJoints>> entity_thick;
    std::map<uint32_t, uint32_t> skeleton_own_counts;  // skel_lo -> own
    std::vector<std::pair<uint32_t, uint32_t>> published_thickness;  // (entity, pose)
    const uint8_t* published_flags = nullptr;                        // of the last one
    std::map<uint32_t, kbl::Sizes> sizes;                            // bodies of other proportions
    std::vector<uint16_t> parents = known_parents();                 // the player skeleton's; empty: unknown
    std::function<void()> between_stages;                            // once: what a mod changes after stage 1 made the pose
    kop::Table* kop_table = nullptr;  // optional clips/turns source

    std::string fault_on;
    bool refuse_detach = false;
    bool fault_after_hide = false;
    int builds = 0;
    bool is_faulted = false;
    int calls_after_fault = 0;
    int total_game_calls = 0;

    bool hit(const char* name) {
        if (is_faulted) {
            ++calls_after_fault;
            return true;
        }
        ++total_game_calls;
        if (!fault_on.empty() && fault_on == name) {
            is_faulted = true;
            return true;
        }
        return false;
    }

    bool faulted() const { return is_faulted; }

    uint32_t create_pose(const kop::Uuid& skel, const kop::Uuid&) {
        if (hit("ownpose/Create")) return 0;
        uint64_t lo = 0;
        std::memcpy(&lo, skel.data(), 8);
        const uint32_t own = skeleton_own_counts.count(static_cast<uint32_t>(lo)) ? skeleton_own_counts[static_cast<uint32_t>(lo)] : 4u;
        return scene->create_pose(kop::kGameJoints + own);
    }
    void submit_pose(uint32_t pose, const kop::Joint* joints, uint32_t count) {
        if (hit("ownpose/Submit")) return;
        scene->submit_pose(pose, joints, count);
    }
    void release_pose(uint32_t pose) {
        if (hit("ownpose/Release")) return;
        scene->release_pose(pose);
    }
    bool read_pose_locals(uint32_t pose, kop::Joint* out, uint32_t expected_count) {
        if (hit("read_pose_locals")) return false;
        return scene->read_pose_locals(pose, out, expected_count);
    }
    void publish_pose_thickness(uint32_t entity, uint32_t pose, uint32_t total_joints, const uint16_t*, const uint8_t* own_flags,
                                std::shared_ptr<const void>, uint64_t) {
        published_flags = own_flags;
        const FakePose* fp = scene ? scene->live_pose(pose) : nullptr;
        CHECK(fp != nullptr && total_joints == fp->joint_count && total_joints > kop::kGameJoints);
        published_thickness.emplace_back(entity, pose);
    }
    void build_own_rest(uint32_t entity, const kop::Set& set, const kop::Joint* game_102, const kop::Joint* own_rest,
                        int64_t now_ms, std::vector<kop::Joint>& out) {
        ++builds;
        if (kop_table) {
            kop_table->build_for_entity(entity, set, game_102, own_rest, now_ms, out);
        } else {
            static const kop::Clips kNoClips;
            static const std::vector<kop::ClipRow> kNoClipRows;
            static const std::vector<kop::TurnRow> kNoTurnRows;
            kop::build(game_102, set, kNoClips, kNoClipRows, kNoTurnRows, now_ms, out, own_rest);
        }
    }
    bool entity_sizes(uint32_t entity, kbl::Sizes* out) {
        const auto it = sizes.find(entity);
        if (it == sizes.end() || !it->second.any()) return false;
        *out = it->second;
        return true;
    }
    std::vector<uint16_t> known_parents() const {
        return g_springs ? std::vector<uint16_t>(rest.parents, rest.parents + kop::kGameJoints) : std::vector<uint16_t>{};
    }
    std::vector<kop::ShapeRow> shapes(uint32_t entity, uint32_t set) {
        return kop_table ? kop_table->shapes_of(entity, set) : std::vector<kop::ShapeRow>{};
    }
    float spring_strength(uint32_t set) {
        if (between_stages) std::exchange(between_stages, nullptr)();
        return kop_table ? kop_table->spring_strength(set) : 1.f;
    }
    uint32_t spring_tunings(uint32_t set, uint32_t known, std::vector<kop::TuningRow>& out) {
        return kop_table ? kop_table->spring_tunings(set, known, out) : known;
    }
    bool player_parents(uint16_t out[kop::kGameJoints]) {
        if (parents.size() != kop::kGameJoints) return false;
        std::memcpy(out, parents.data(), kop::kGameJoints * sizeof(uint16_t));
        return true;
    }
    bool entity_thickness(uint32_t entity, float out[kop::kGameJoints]) {
        const auto it = entity_thick.find(entity);
        if (it == entity_thick.end()) return false;
        std::memcpy(out, it->second.data(), kop::kGameJoints * sizeof(float));
        return true;
    }
    const void* acquire_model(const kpl::Guid& g) {
        if (hit("AcquireModel")) return nullptr;
        FakeModel& m = models->get(g);
        if (m.missing) return nullptr;
        ++m.refs;
        return &m;
    }
    void release_model(const void* p) {
        if (hit("ReleaseModel")) return;
        if (!p) return;
        auto* m = const_cast<FakeModel*>(static_cast<const FakeModel*>(p));
        --m->refs;
        CHECK(m->refs >= 0);
    }
    bool model_ready(const void* p, bool* failed) {
        *failed = false;
        if (hit("ModelReady")) return false;
        const auto* m = static_cast<const FakeModel*>(p);
        if (!m) return false;
        if (m->fail_load) {
            *failed = true;
            return false;
        }
        return m->load_delay == 0;
    }
    bool may_make() const { return !is_faulted && makes_this_step < max_makes; }
    uint32_t create_instance(const kpl::Guid& g, const void* tf) {
        if (hit("CreateInstance")) return 0;
        ++makes_this_step;
        kpl::Transform t{};
        if (tf) std::memcpy(&t, tf, sizeof t);
        return scene->create_instance(*models, g, t);
    }
    void remove_instance(uint32_t h) {
        if (hit("RemoveInstances") || refuse_detach) return;
        scene->remove_instance(*models, h);
    }
    void bind_pose(uint32_t h, uint32_t pose) {
        if (hit("InstanceBindPose") || (!pose && refuse_detach)) return;
        scene->bind_pose(h, pose);
        if (pose && fault_on == "after_bind") is_faulted = true;
    }
    bool read_instance_pose(uint32_t h, uint32_t* out_pose) {
        if (hit("InstanceLookup")) return false;
        FakeInstance* inst = scene->live_inst(h);
        if (!inst) return false;
        *out_pose = inst->pose;
        return true;
    }
    bool instance_alive(uint32_t h) {
        if (hit("InstanceLookup")) return false;
        return scene->live_inst(h) != nullptr;
    }
    void place_instance(uint32_t h, const void* tf, bool teleport) {
        if (hit(teleport ? "InstanceTeleport" : "InstanceSetTransforms")) return;
        if (FakeInstance* inst = scene->live_inst(h)) {
            std::memcpy(&inst->transform, tf, sizeof(inst->transform));
            inst->teleported = teleport;
        }
    }
    void set_color(uint32_t h, uint32_t idx, uint32_t val) {
        if (hit("InstanceSetColor")) return;
        if (FakeInstance* inst = scene->live_inst(h); inst && idx < 3) inst->color[idx] = val;
    }
    void set_gradient(uint32_t h, uint32_t tex) {
        if (hit("InstanceSetGradient")) return;
        if (FakeInstance* inst = scene->live_inst(h)) inst->gradient = tex;
    }
    void set_blends(uint32_t h, const kss::BlendEntry* entries, uint32_t count) {
        if (hit("InstanceSetBlendShapes")) return;
        if (FakeInstance* inst = scene->live_inst(h)) {
            inst->blends.assign(entries, entries + count);
        }
    }
    void set_visibility(uint32_t h, uint32_t views, bool visible) {
        if (hit("InstanceSetVisibility")) return;
        scene->set_visibility(h, views, visible);
        if (fault_after_hide && !visible && scene->live_inst(h) &&
            scene->live_inst(h)->model == make_guid(1501)) is_faulted = true;
    }
    bool player_rest(ksm::PlayerRest* out) {
        if (!have_player_rest) return false;
        *out = rest;
        return true;
    }
    int64_t clock_ns() {
        const int64_t v = now_ns;
        now_ns += step_cost_ns;
        return v;
    }
    int64_t clock_ms() const { return now_ns / 1'000'000; }
    void world_wind(float out[3]) const { std::memcpy(out, wind, sizeof wind); }
};

// Runs the fake game's update_animation_graph_pose_2 + EquipmentWorker + body_places REST instances for one character.
void run_game_pose_and_worker(FakeScene& scene, FakeModelManager& mgr, FakeCharacter& ch) {
    if (!ch.eq.base_pose || !scene.live_pose(ch.eq.base_pose)) {
        ch.eq.base_pose = scene.create_pose(kop::kGameJoints);
        // Immediate init for the game's own base pose (as the game initializes it before equipment).
        if (FakePose* bp = scene.live_pose(ch.eq.base_pose)) {
            bp->init_delay = 0;
            bp->locals = ch.graph_102;
        }
    }
    if (ch.graph_ready) scene.submit_pose(ch.eq.base_pose, ch.graph_102.data(), kop::kGameJoints);

    const uint32_t old_base = ch.eq.base_pose;
    const uint32_t eff_hide = ch.first_person ? kss::kAllViews : ch.wanted_hide;
    ch.eq.hide_mask = eff_hide;
    ch.eq.blend_mask = ch.wanted_blend;
    for (uint32_t s = 0; s < kss::kGameSlots; ++s) {
        const kpl::Guid want = ch.wanted_models[s];
        const bool model_changed = want != ch.eq.last_models[s];
        const bool pose_changed = ch.eq.handles[s] != 0 && scene.live_inst(ch.eq.handles[s]) &&
                                  scene.live_inst(ch.eq.handles[s])->pose != old_base;
        if (ch.eq.handles[s] && (model_changed || pose_changed || want.zero())) {
            scene.remove_instance(mgr, ch.eq.handles[s]);
            ch.eq.handles[s] = 0;
        }
        ch.eq.last_models[s] = want;
        if (want.zero()) continue;
        if (!ch.eq.handles[s]) {
            ch.eq.handles[s] = scene.create_instance(mgr, want, ch.transform);
            scene.bind_pose(ch.eq.handles[s], ch.eq.base_pose);
        }
        FakeInstance* inst = scene.live_inst(ch.eq.handles[s]);
        if (!inst) continue;
        inst->transform = ch.transform;
        inst->teleported = ch.teleport;
        for (int c = 0; c < 3; ++c) {
            ch.eq.colors[s][c] = ch.wanted_colors[s][c];
            inst->color[c] = ch.wanted_colors[s][c];
        }
        ch.eq.gradients[s] = ch.wanted_gradients[s];
        inst->gradient = ch.wanted_gradients[s];
        ch.eq.slot_blends[s] = ch.wanted_blends[s];
        inst->blends = ch.wanted_blends[s];
        // LOOK.md 38ebd2: EquipmentWorker ALWAYS writes views anew on every visit, even on retained handles!
        const bool hidden = eff_hide == kss::kAllViews || ((eff_hide >> s) & 1u) != 0;
        if (hidden) {
            inst->views = 0;
        } else {
            inst->views = ch.wanted_views[s] ? ch.wanted_views[s] : kss::kAllViews;
        }
    }
    // Placed parts (mirrors body_places_core.h: only calls visible() when cached_visible changes!).
    for (auto& pl : ch.placed) {
        if (pl.model.zero()) {
            if (pl.handle) {
                scene.remove_instance(mgr, pl.handle);
                pl.handle = 0;
                pl.cached_visible = -1;
            }
            continue;
        }
        if (!pl.handle) {
            pl.handle = scene.create_instance(mgr, pl.model, ch.transform);
            scene.bind_pose(pl.handle, ch.eq.base_pose);
            pl.cached_visible = -1;
        }
        if (FakeInstance* inst = scene.live_inst(pl.handle)) {
            inst->transform = ch.transform;
            inst->teleported = ch.teleport;
            for (int c = 0; c < 3; ++c) inst->color[c] = pl.colors[c];
            inst->gradient = pl.gradient;
            const bool show = pl.shown && !ch.first_person && eff_hide != kss::kAllViews;
            if (pl.cached_visible != (show ? 1 : 0)) {
                scene.set_visibility(pl.handle, kss::kAllViews, show);
                pl.cached_visible = show ? 1 : 0;
            }
        }
    }
}

kss::EntityInput build_entity_input(FakeScene& scene, const FakeCharacter& ch) {
    kss::EntityInput ei{};
    ei.entity = ch.entity;
    ei.base_pose = ch.eq.base_pose;
    ei.blend_mask = ch.eq.blend_mask;
    ei.transform = ch.transform;
    ei.teleport = ch.teleport;
    for (uint32_t s = 0; s < kss::kGameSlots; ++s) {
        if (ch.eq.last_models[s].zero() && ch.eq.handles[s] == 0) continue;
        kss::SlotInput si{};
        si.key = {kss::SlotKind::GameSlot, s};
        si.source_model = ch.eq.last_models[s];
        si.orig_handle = ch.eq.handles[s];
        for (int c = 0; c < 3; ++c) si.colors[c] = ch.eq.colors[s][c];
        si.gradient = ch.eq.gradients[s];
        if (FakeInstance* inst = scene.live_inst(si.orig_handle)) {
            si.intended_views = inst->views;
            si.views_valid = true;
            si.blend_count = static_cast<uint32_t>(std::min<size_t>(inst->blends.size(), kss::kMaxBlends));
            for (uint32_t b = 0; b < si.blend_count; ++b) si.blends[b] = inst->blends[b];
        }
        ei.slots.push_back(si);
    }
    for (const auto& pl : ch.placed) {
        if (!pl.handle) continue;
        kss::SlotInput si{};
        si.key = {kss::SlotKind::PlacedPart, pl.place};
        si.source_model = pl.model;
        si.orig_handle = pl.handle;
        for (int c = 0; c < 3; ++c) si.colors[c] = pl.colors[c];
        si.gradient = pl.gradient;
        const bool show = pl.shown && !ch.first_person && ch.eq.hide_mask != kss::kAllViews;
        si.intended_views = show ? kss::kAllViews : 0u;
        si.views_valid = true;
        ei.slots.push_back(si);
    }
    return ei;
}

// Verifies EVERY iron invariant after a step on every character & slot!
void verify_invariants(FakeScene& scene, const kss::Runtime& rt, const std::vector<FakeCharacter*>& chars,
                       const std::vector<FakeRenderEquipment>& eq_before) {
    CHECK(scene.release_with_links_errors == 0);
    CHECK(scene.cycle_errors == 0);
    CHECK(scene.gone_scene_calls == 0);
    scene.walk_poses();

    for (size_t i = 0; i < chars.size(); ++i) {
        const FakeCharacter& ch = *chars[i];
        // No write to the game's RenderEquipment arrays!
        CHECK(std::memcmp(ch.eq.handles, eq_before[i].handles, sizeof ch.eq.handles) == 0);
        CHECK(std::memcmp(ch.eq.last_models, eq_before[i].last_models, sizeof ch.eq.last_models) == 0);
        CHECK(std::memcmp(ch.eq.colors, eq_before[i].colors, sizeof ch.eq.colors) == 0);
        CHECK(ch.eq.hide_mask == eq_before[i].hide_mask);
        CHECK(ch.eq.blend_mask == eq_before[i].blend_mask);
        CHECK(ch.eq.base_pose == eq_before[i].base_pose);

        const uint32_t eff_hide = ch.first_person ? kss::kAllViews : ch.wanted_hide;
        for (uint32_t s = 0; s < kss::kGameSlots; ++s) {
            const uint32_t orig_h = ch.eq.handles[s];
            const uint32_t comp_h = rt.companion_handle(ch.entity, {kss::SlotKind::GameSlot, s});
            if (!orig_h) {
                CHECK(comp_h == 0);
                continue;
            }
            const bool hidden = eff_hide == kss::kAllViews || ((eff_hide >> s) & 1u) != 0;
            const uint32_t want_views = hidden ? 0u : (ch.wanted_views[s] ? ch.wanted_views[s] : kss::kAllViews);
            const FakeInstance* orig = scene.live_inst(orig_h);
            const FakeInstance* comp = comp_h ? scene.live_inst(comp_h) : nullptr;
            CHECK(orig != nullptr);
            if (comp_h) CHECK(comp != nullptr);
            const uint32_t ov = orig ? orig->views : 0u;
            const uint32_t cv = comp ? comp->views : 0u;
            if (want_views == 0) {
                CHECK(ov == 0 && cv == 0);
            } else {
                // Exactly one of the two versions visible with exact want_views, never both, never none!
                CHECK((ov == want_views && cv == 0) || (ov == 0 && cv == want_views));
            }
            if (comp && !is_origin_transform(ch.transform)) CHECK(!is_origin_transform(comp->transform));
        }

        for (const auto& pl : ch.placed) {
            if (!pl.handle) continue;
            const uint32_t comp_h = rt.companion_handle(ch.entity, {kss::SlotKind::PlacedPart, pl.place});
            const bool show = pl.shown && !ch.first_person && eff_hide != kss::kAllViews;
            const uint32_t want_views = show ? kss::kAllViews : 0u;
            const FakeInstance* orig = scene.live_inst(pl.handle);
            const FakeInstance* comp = comp_h ? scene.live_inst(comp_h) : nullptr;
            CHECK(orig != nullptr);
            const uint32_t ov = orig ? orig->views : 0u;
            const uint32_t cv = comp ? comp->views : 0u;
            if (want_views == 0) {
                CHECK(ov == 0 && cv == 0);
            } else {
                CHECK((ov == want_views && cv == 0) || (ov == 0 && cv == want_views));
            }
            if (comp && !is_origin_transform(ch.transform)) CHECK(!is_origin_transform(comp->transform));
        }
    }
}

// Helper to run one full frame (Stage 1 + EquipmentWorker + Stage 2 + invariant checks).
void tick_frame(FakeScene& scene, FakeModelManager& mgr, FakeGame& game, kss::Runtime& rt,
                const std::shared_ptr<const kss::RouteSnapshot>& snap, std::vector<FakeCharacter*>& chars, uint64_t step,
                int64_t dt_ns = 16'666'667, bool use_step_delta = true, uint32_t local_player = 0,
                const double* local_pos = nullptr, bool run_stage1 = true, std::vector<kss::LogMessage>* logs = nullptr) {
    game.now_ns += dt_ns;
    game.makes_this_step = 0;
    mgr.tick_loads();
    scene.tick_deferred_poses();

    // Update base poses & run Stage 1 (after update_animation_graph_pose_2).
    for (FakeCharacter* ch : chars) {
        if (!ch->eq.base_pose || !scene.live_pose(ch->eq.base_pose)) {
            ch->eq.base_pose = scene.create_pose(kop::kGameJoints);
            if (FakePose* bp = scene.live_pose(ch->eq.base_pose)) {
                bp->init_delay = 0;
                bp->locals = ch->graph_102;
            }
        }
        if (ch->graph_ready) scene.submit_pose(ch->eq.base_pose, ch->graph_102.data(), kop::kGameJoints);
        if (run_stage1 && rt.needs_pose_prepare(ch->entity)) {
            rt.prepare_pose_entity(game, scene.session, reinterpret_cast<uintptr_t>(&scene), ch->entity, ch->eq.base_pose,
                                   ch->graph_102.data(), ch->graph_ready, game.clock_ms(), logs);
        }
    }

    // Run EquipmentWorker + body_places REST instances.
    std::vector<FakeRenderEquipment> eq_before;
    std::vector<kss::EntityInput> inputs;
    for (FakeCharacter* ch : chars) {
        run_game_pose_and_worker(scene, mgr, *ch);
        eq_before.push_back(ch->eq);
        inputs.push_back(build_entity_input(scene, *ch));
    }

    // Run Stage 2 (after render_equipment_models_ag2).
    rt.finish_slice(game, snap.get(), scene.session, reinterpret_cast<uintptr_t>(&scene), &mgr, step, dt_ns, use_step_delta,
                    local_player, local_pos, inputs, logs);

    if (!game.faulted()) verify_invariants(scene, rt, chars, eq_before);
}

// =========================================================================
// Test 1: Route resolution & two-set conflict handling
// =========================================================================
void test_routes_and_conflicts() {
    const kpl::Guid srcA = make_guid(101), compA = make_guid(201);
    const kpl::Guid srcB = make_guid(102), compB1 = make_guid(202), compB2 = make_guid(203);
    const kpl::Guid srcC = make_guid(103), compC1 = make_guid(204), compC2 = make_guid(205);
    const kpl::Guid srcD = make_guid(104), compD = make_guid(206);

    auto fA = make_strand_file(1, "modA:hairA", 1, {{srcA, compA}, {srcB, compB1}, {srcC, compC1}, {srcD, compD}});
    auto fB = make_strand_file(2, "modB:hairB", 2, {{srcB, compB2}, {srcC, compC2}});

    kss::RouteTable table;
    CHECK(!table.has_any_sets() && !table.has_routes());
    table.set_sets(1, {{1, 0, "modA:hairA", "modA", fA}, {2, 0, "modB:hairB", "modB", fB}});
    CHECK(table.has_any_sets() && table.is_strand_set(1) && table.is_strand_set(2) && !table.is_strand_set(99));

    // NotReady companion requests recheck and publishes no route yet.
    std::vector<kss::RouteConflict> conflicts;
    bool recheck = table.rebuild(
        [](const kpl::Guid&) { return kss::SourceOwner{kss::SourceOwnerKind::Game, ""}; },
        [](const kpl::Guid&, const kop::Uuid&, uint32_t) { return kss::CompanionCheck::NotReady; }, &conflicts);
    CHECK(recheck && !table.has_routes() && conflicts.empty());

    // Now companions ready (except compD has wrong skeleton -> Invalid).
    // srcA: vanilla Game model, 1 claimant -> modA wins.
    // srcB: modB owns source in kiln.assets -> modB wins!
    // srcC: vanilla Game model, 2 claimants -> ambiguous -> NONE wins, 1 conflict naming modA and modB!
    // srcD: modC (non-strand mod) replaced source -> NONE wins!
    recheck = table.rebuild(
        [&](const kpl::Guid& src) -> kss::SourceOwner {
            if (src == srcA || src == srcC) return {kss::SourceOwnerKind::Game, ""};
            if (src == srcB) return {kss::SourceOwnerKind::Mod, "modB"};
            if (src == srcD) return {kss::SourceOwnerKind::Mod, "modC"};
            return {kss::SourceOwnerKind::Unknown, ""};
        },
        [&](const kpl::Guid& comp, const kop::Uuid&, uint32_t) {
            return comp == compD ? kss::CompanionCheck::Invalid : kss::CompanionCheck::Ready;
        },
        &conflicts);
    CHECK(!recheck && table.has_routes());
    auto snap = table.snapshot();
    CHECK(snap->find(srcA) && snap->find(srcA)->companion == compA && snap->find(srcA)->mod == "modA");
    CHECK(snap->find(srcB) && snap->find(srcB)->companion == compB2 && snap->find(srcB)->mod == "modB");
    CHECK(snap->find(srcC) == nullptr);
    CHECK(snap->find(srcD) == nullptr);
    CHECK(conflicts.size() == 1);
    CHECK((conflicts[0].first_mod == "modA" && conflicts[0].second_mod == "modB") ||
          (conflicts[0].first_mod == "modB" && conflicts[0].second_mod == "modA"));

    // Rebuilding again does NOT emit a duplicate conflict log line!
    conflicts.clear();
    table.rebuild(
        [&](const kpl::Guid& src) -> kss::SourceOwner {
            return src == srcB ? kss::SourceOwner{kss::SourceOwnerKind::Mod, "modB"}
                               : kss::SourceOwner{kss::SourceOwnerKind::Game, ""};
        },
        [](const kpl::Guid&, const kop::Uuid&, uint32_t) { return kss::CompanionCheck::Ready; }, &conflicts);
    CHECK(conflicts.empty());

    // Non-strand mod replacing srcA disables modA's route on srcA cleanly.
    table.rebuild([&](const kpl::Guid& src) -> kss::SourceOwner {
        return src == srcA ? kss::SourceOwner{kss::SourceOwnerKind::Mod, "otherMod"}
                           : kss::SourceOwner{kss::SourceOwnerKind::Unknown, ""};
    },
                  [](const kpl::Guid&, const kop::Uuid&, uint32_t) { return kss::CompanionCheck::Ready; }, &conflicts);
    CHECK(table.snapshot()->find(srcA) == nullptr);
    CHECK(table.snapshot()->find(srcB) == nullptr);  // Unknown + 2 claimants -> none!

    // The second claimant is still a claimant when its companion is late.
    table.rebuild([](const kpl::Guid&) { return kss::SourceOwner{}; },
                  [&](const kpl::Guid& g, const kop::Uuid&, uint32_t) {
                      return g == compB2 ? kss::CompanionCheck::NotReady : kss::CompanionCheck::Ready;
                  });
    CHECK(!table.snapshot()->find(srcA));
    CHECK(!table.snapshot()->find(srcB));

    // A reload can retire the owner during the unlocked registry lookup.
    table.rebuild([&](const kpl::Guid&) {
        table.retire(1);
        return kss::SourceOwner{kss::SourceOwnerKind::Game, ""};
    }, [](const kpl::Guid&, const kop::Uuid&, uint32_t) { return kss::CompanionCheck::Ready; });
    CHECK(!table.has_any_sets() && !table.has_routes());

    // Retiring owner clears all sets and routes.
    table.retire(1);
    table.rebuild([](const kpl::Guid&) { return kss::SourceOwner{}; },
                  [](const kpl::Guid&, const kop::Uuid&, uint32_t) { return kss::CompanionCheck::Ready; });
    CHECK(!table.has_any_sets() && !table.has_routes());
}

// =========================================================================
// Test 2: Slow load, failed load, refused pose/scene, late pose joints, wrong Submit count, failed bind verify
// =========================================================================
void test_slow_failed_refused_and_late_pose() {
    const kpl::Guid src = make_guid(301), comp = make_guid(401);
    auto file = make_strand_file(10, "m:long", 10, {{src, comp}});
    kss::RouteTable routes;
    routes.set_sets(1, {{10, 0, "m:long", "m", file}});
    routes.rebuild([](const kpl::Guid&) { return kss::SourceOwner{kss::SourceOwnerKind::Game, ""}; },
                   [](const kpl::Guid&, const kop::Uuid&, uint32_t) { return kss::CompanionCheck::Ready; });
    auto snap = routes.snapshot();

    FakeModelManager mgr;
    FakeScene scene(1);
    FakeGame game;
    game.scene = &scene;
    game.models = &mgr;
    game.skeleton_own_counts[10] = 4;

    FakeCharacter ch(1, game.rest);
    ch.wanted_models[1] = src;
    std::vector<FakeCharacter*> chars{&ch};

    // 2a. Slow companion model load (delay 4) + deferred pose joints (delay 3)
    mgr.get(comp).load_delay = 5;
    scene.default_pose_init_delay = 3;
    kss::Runtime rt;
    std::vector<kss::LogMessage> logs;
    for (uint64_t s = 1; s <= 4; ++s) {
        tick_frame(scene, mgr, game, rt, snap, chars, s, 16'666'667, true, 1, nullptr, true, &logs);
        CHECK(rt.slot_state(1, {kss::SlotKind::GameSlot, 1}) == kss::SlotState::Loading);
        CHECK(rt.companion_handle(1, {kss::SlotKind::GameSlot, 1}) == 0);
    }
    // Step 5: both pose joints and model finish initializing -> switches atomically!
    tick_frame(scene, mgr, game, rt, snap, chars, 5, 16'666'667, true, 1, nullptr, true, &logs);
    CHECK(rt.slot_state(1, {kss::SlotKind::GameSlot, 1}) == kss::SlotState::Switched);
    CHECK(rt.companion_handle(1, {kss::SlotKind::GameSlot, 1}) != 0);
    CHECK(scene.live_inst(ch.eq.handles[1])->views == 0);
    CHECK(scene.live_inst(rt.companion_handle(1, {kss::SlotKind::GameSlot, 1}))->views == kss::kAllViews);

    // 2b. Failed model load & backoff
    FakeScene scene2(2);
    FakeModelManager mgr2;
    mgr2.get(comp).fail_load = true;
    game.scene = &scene2;
    game.models = &mgr2;
    FakeCharacter ch2(2, game.rest);
    ch2.wanted_models[1] = src;
    std::vector<FakeCharacter*> chars2{&ch2};
    kss::Runtime rt2;
    logs.clear();
    tick_frame(scene2, mgr2, game, rt2, snap, chars2, 1, 16'666'667, true, 2, nullptr, true, &logs);
    CHECK(rt2.slot_state(2, {kss::SlotKind::GameSlot, 1}) == kss::SlotState::Fallback);
    CHECK(logs.size() == 1);  // logged once
    for (uint64_t s = 2; s <= 5; ++s)
        tick_frame(scene2, mgr2, game, rt2, snap, chars2, s, 16'666'667, true, 2, nullptr, true, &logs);
    CHECK(logs.size() == 1);  // still logged once
    CHECK(rt2.companion_handle(2, {kss::SlotKind::GameSlot, 1}) == 0);
    // Recover on try_again() when load succeeds
    mgr2.get(comp).fail_load = false;
    rt2.try_again();
    tick_frame(scene2, mgr2, game, rt2, snap, chars2, 6, 16'666'667, true, 2, nullptr, true, &logs);
    tick_frame(scene2, mgr2, game, rt2, snap, chars2, 7, 16'666'667, true, 2, nullptr, true, &logs);
    CHECK(rt2.slot_state(2, {kss::SlotKind::GameSlot, 1}) == kss::SlotState::Switched);

    // 2c. Refused pose creation (exponential backoff) + refused scene_full + wrong-count Submit + failed bind verify
    FakeScene scene3(3);
    FakeModelManager mgr3;
    scene3.refuse_pose_create = true;
    game.scene = &scene3;
    game.models = &mgr3;
    FakeCharacter ch3(3, game.rest);
    ch3.wanted_models[1] = src;
    std::vector<FakeCharacter*> chars3{&ch3};
    kss::Runtime rt3;
    logs.clear();
    tick_frame(scene3, mgr3, game, rt3, snap, chars3, 1, 16'666'667, true, 3, nullptr, true, &logs);
    tick_frame(scene3, mgr3, game, rt3, snap, chars3, 2, 16'666'667, true, 3, nullptr, true, &logs);
    CHECK(rt3.pose_handle(3, 10) == 0 && logs.size() == 1);
    const int creates_at_refuse = scene3.pose_creates;
    for (uint64_t s = 3; s <= 10; ++s)
        tick_frame(scene3, mgr3, game, rt3, snap, chars3, s, 16'666'667, true, 3, nullptr, true, &logs);
    CHECK(scene3.pose_creates == creates_at_refuse);  // backed off

    // Wrong skeleton joint count -> Submit silently ignores -> verify catches it -> REST stays visible!
    FakeScene scene4(4);
    FakeModelManager mgr4;
    scene4.force_wrong_pose_count = true;
    game.scene = &scene4;
    game.models = &mgr4;
    FakeCharacter ch4(4, game.rest);
    ch4.wanted_models[1] = src;
    std::vector<FakeCharacter*> chars4{&ch4};
    kss::Runtime rt4;
    for (uint64_t s = 1; s <= 4; ++s) tick_frame(scene4, mgr4, game, rt4, snap, chars4, s);
    CHECK(rt4.companion_handle(4, {kss::SlotKind::GameSlot, 1}) == 0);
    CHECK(scene4.live_inst(ch4.eq.handles[1])->views == kss::kAllViews);

    // Failed bind verification -> companion unbound/removed immediately, REST stays visible!
    FakeScene scene5(5);
    FakeModelManager mgr5;
    scene5.fail_bind_verify = true;
    game.scene = &scene5;
    game.models = &mgr5;
    FakeCharacter ch5(5, game.rest);
    ch5.wanted_models[1] = src;
    std::vector<FakeCharacter*> chars5{&ch5};
    kss::Runtime rt5;
    for (uint64_t s = 1; s <= 3; ++s) tick_frame(scene5, mgr5, game, rt5, snap, chars5, s);
    CHECK(rt5.slot_state(5, {kss::SlotKind::GameSlot, 1}) == kss::SlotState::Fallback);
    CHECK(rt5.companion_handle(5, {kss::SlotKind::GameSlot, 1}) == 0);
    CHECK(scene5.live_inst(ch5.eq.handles[1])->views == kss::kAllViews);
    CHECK(rt5.stats().companions_created == 1);  // refuse once, then back off

    // Solver Style refusal (rest-scaled collider >= 10 m) -> logs once and keeps REST!
    auto bad_file = make_strand_file(11, "m:giant_col", 11, {{src, comp}}, false, 4, true);
    kss::RouteTable bad_routes;
    bad_routes.set_sets(1, {{11, 0, "m:giant_col", "m", bad_file}});
    bad_routes.rebuild([](const kpl::Guid&) { return kss::SourceOwner{kss::SourceOwnerKind::Game, ""}; },
                       [](const kpl::Guid&, const kop::Uuid&, uint32_t) { return kss::CompanionCheck::Ready; });
    FakeScene scene6(6);
    FakeModelManager mgr6;
    game.scene = &scene6;
    game.models = &mgr6;
    game.skeleton_own_counts[11] = 4;
    FakeCharacter ch6(6, game.rest);
    ch6.wanted_models[1] = src;
    std::vector<FakeCharacter*> chars6{&ch6};
    kss::Runtime rt6;
    logs.clear();
    for (uint64_t s = 1; s <= 4; ++s)
        tick_frame(scene6, mgr6, game, rt6, bad_routes.snapshot(), chars6, s, 16'666'667, true, 6, nullptr, true, &logs);
    if (g_rig) {  // no solver to refuse it
        CHECK(rt6.slot_state(6, {kss::SlotKind::GameSlot, 1}) == kss::SlotState::Switched && logs.empty());
    } else {
        CHECK(rt6.companion_handle(6, {kss::SlotKind::GameSlot, 1}) == 0);
        CHECK(logs.size() == 1 && logs[0].text.find("10 m") != std::string::npos);
    }

    // Clean teardown check on scene 1 (unequip -> release all refs & poses).
    ch.wanted_models[1] = {};
    game.scene = &scene;
    game.models = &mgr;
    tick_frame(scene, mgr, game, rt, snap, chars, 6);
    CHECK(rt.stats().live_companions == 0 && rt.stats().live_poses == 0 && rt.stats().retiring_poses == 0);
    CHECK(mgr.total_refs() == 0);
}

// =========================================================================
// Test 3: Appearance (dye, gradient, blends, regions), hat/hood/haircut, hidden, first person, partial views, variants
// =========================================================================
void test_appearance_hat_hood_hidden_first_person_and_variants() {
    const kpl::Guid hair_open = make_guid(501), comp_open = make_guid(601);
    const kpl::Guid hair_hood = make_guid(502), comp_hood = make_guid(602);
    const kpl::Guid hair_short_unrouted = make_guid(503);

    auto file = make_strand_file(20, "m:styles", 20, {{hair_open, comp_open}, {hair_hood, comp_hood}});
    kss::RouteTable routes;
    routes.set_sets(1, {{20, 0, "m:styles", "m", file}});
    routes.rebuild([](const kpl::Guid&) { return kss::SourceOwner{kss::SourceOwnerKind::Game, ""}; },
                   [](const kpl::Guid&, const kop::Uuid&, uint32_t) { return kss::CompanionCheck::Ready; });
    auto snap = routes.snapshot();

    FakeModelManager mgr;
    FakeScene scene(1);
    FakeGame game;
    game.scene = &scene;
    game.models = &mgr;
    game.skeleton_own_counts[20] = 4;

    FakeCharacter ch(10, game.rest);
    ch.wanted_models[1] = hair_open;
    ch.wanted_colors[1][0] = 0x11223344u;
    ch.wanted_colors[1][1] = 0x55667788u;
    ch.wanted_colors[1][2] = 0x99aabbccu;
    ch.wanted_gradients[1] = 42u;
    kss::BlendEntry region_blend{{0xaa, 0xbb}, 1.0f};
    kss::BlendEntry jaw_blend{{0xcc, 0xdd}, 0.5f};
    ch.wanted_blends[1] = {jaw_blend, region_blend};
    std::vector<FakeCharacter*> chars{&ch};

    kss::Runtime rt;
    tick_frame(scene, mgr, game, rt, snap, chars, 1);
    tick_frame(scene, mgr, game, rt, snap, chars, 2);
    uint32_t comp_h = rt.companion_handle(10, {kss::SlotKind::GameSlot, 1});
    CHECK(comp_h != 0);
    {
        const FakeInstance* ci = scene.live_inst(comp_h);
        CHECK(ci && ci->color[0] == 0x11223344u && ci->color[1] == 0x55667788u && ci->color[2] == 0x99aabbccu);
        CHECK(ci->gradient == 42u);
        CHECK(ci->blends.size() == 2 && ci->blends[0].weight == 0.5f && ci->blends[1].weight == 1.0f);
    }

    // Dye, gradient, blends change & clear -> copied every visit!
    ch.wanted_colors[1][0] = 0xdeadbeefu;
    ch.wanted_gradients[1] = 77u;
    ch.wanted_blends[1].clear();
    tick_frame(scene, mgr, game, rt, snap, chars, 3);
    {
        const FakeInstance* ci = scene.live_inst(comp_h);
        CHECK(ci->color[0] == 0xdeadbeefu && ci->gradient == 77u && ci->blends.empty());
    }

    // Partial view mask (e.g. 0x5): companion gets ONLY 0x5, original loses ONLY 0x5 (becomes 0).
    ch.wanted_views[1] = 0x5u;
    tick_frame(scene, mgr, game, rt, snap, chars, 4);
    CHECK(scene.live_inst(comp_h)->views == 0x5u && scene.live_inst(ch.eq.handles[1])->views == 0u);
    ch.wanted_views[1] = 0u;  // back to full views

    // First person ON -> both hidden, solver skipped!
    ch.first_person = true;
    const uint64_t steps_before_fp = solves(rt);
    tick_frame(scene, mgr, game, rt, snap, chars, 5);
    tick_frame(scene, mgr, game, rt, snap, chars, 6);
    CHECK(solves(rt) == steps_before_fp);
    CHECK(scene.live_inst(comp_h)->views == 0u && scene.live_inst(ch.eq.handles[1])->views == 0u);

    // First person OFF -> resumes smoothly!
    ch.first_person = false;
    tick_frame(scene, mgr, game, rt, snap, chars, 7);
    CHECK(solves(rt) == steps_before_fp + 1);
    CHECK(scene.live_inst(comp_h)->views == kss::kAllViews && scene.live_inst(ch.eq.handles[1])->views == 0u);

    // Slot hidden by hideMask (helmet hides hair slot) -> both hidden!
    ch.wanted_hide = (1u << 1);
    tick_frame(scene, mgr, game, rt, snap, chars, 8);
    CHECK(scene.live_inst(comp_h)->views == 0u && scene.live_inst(ch.eq.handles[1])->views == 0u);
    ch.wanted_hide = 0;
    tick_frame(scene, mgr, game, rt, snap, chars, 9);
    CHECK(scene.live_inst(comp_h)->views == kss::kAllViews);

    // Hood variant (routed -> DIFFERENT routed companion): old companion removed IMMEDIATELY while new loads!
    mgr.get(comp_hood).load_delay = 2;
    ch.wanted_models[1] = hair_hood;
    tick_frame(scene, mgr, game, rt, snap, chars, 10);
    CHECK(rt.companion_handle(10, {kss::SlotKind::GameSlot, 1}) == 0);  // never shows old style!
    CHECK(scene.live_inst(ch.eq.handles[1])->views == kss::kAllViews);  // new REST shows while loading
    tick_frame(scene, mgr, game, rt, snap, chars, 11);
    tick_frame(scene, mgr, game, rt, snap, chars, 12);
    const uint32_t hood_h = rt.companion_handle(10, {kss::SlotKind::GameSlot, 1});
    CHECK(hood_h != 0 && scene.live_inst(hood_h)->model == comp_hood);

    // Hat switches hair to unrouted short model -> companion removed IMMEDIATELY, short REST shows!
    ch.wanted_models[1] = hair_short_unrouted;
    tick_frame(scene, mgr, game, rt, snap, chars, 13);
    CHECK(rt.companion_handle(10, {kss::SlotKind::GameSlot, 1}) == 0);
    CHECK(rt.stats().live_poses == 0 && rt.stats().retiring_poses == 0);
    CHECK(scene.live_inst(ch.eq.handles[1])->views == kss::kAllViews);

    // Take hat off (haircut back on) -> companion returns cleanly!
    ch.wanted_models[1] = hair_open;
    tick_frame(scene, mgr, game, rt, snap, chars, 14);
    tick_frame(scene, mgr, game, rt, snap, chars, 15);
    CHECK(rt.companion_handle(10, {kss::SlotKind::GameSlot, 1}) != 0);
}

// =========================================================================
// Test 4: Same GUID + new base pose, barber male<->female body switch, body size, teleport, Drawn placement
// =========================================================================
void test_same_guid_new_pose_barber_female_size_teleport_and_drawn() {
    const kpl::Guid src = make_guid(701), comp = make_guid(801);
    auto file = make_strand_file(30, "m:dualbody", 30, {{src, comp}}, true);
    kss::RouteTable routes;
    routes.set_sets(1, {{30, 0, "m:dualbody", "m", file}});
    routes.rebuild([](const kpl::Guid&) { return kss::SourceOwner{kss::SourceOwnerKind::Game, ""}; },
                   [](const kpl::Guid&, const kop::Uuid&, uint32_t) { return kss::CompanionCheck::Ready; });
    auto snap = routes.snapshot();

    FakeModelManager mgr;
    FakeScene scene(1);
    FakeGame game;
    game.scene = &scene;
    game.models = &mgr;
    game.skeleton_own_counts[30] = 4;

    FakeCharacter ch(15, game.rest);
    ch.wanted_models[1] = src;
    ch.transform = make_transform(42.0, 3.0, -17.0, 0.0f, 1.0f, 1.0f, 1.0f);
    std::vector<FakeCharacter*> chars{&ch};

    kss::Runtime rt;
    tick_frame(scene, mgr, game, rt, snap, chars, 1);
    tick_frame(scene, mgr, game, rt, snap, chars, 2);
    CHECK(rt.slot_state(15, {kss::SlotKind::GameSlot, 1}) == kss::SlotState::Switched);

    // Verify Drawn uses exact Stage 2 captured placement (42, 3, -17) and submitted locals!
    KilnOwnBonesDrawn d{};
    d.size = sizeof d;
    CHECK(rt.drawn(15, 30, 102, game.rest.parents, &d));
    CHECK(std::fabs(d.position[0] - 42.0) < 0.25 && std::fabs(d.position[1] - 4.71) < 0.25 &&
          std::fabs(d.position[2] - (-17.11)) < 0.25);

    // Verify own_poses lists the filled strand pose!
    kop::OwnPoseRef refs[2]{};
    uint32_t rcount = 0;
    CHECK(rt.own_poses(15, refs, 2, &rcount) && rcount == 1 && refs[0].set == 30 && refs[0].pose == rt.pose_handle(15, 30));

    // Same GUID + new base pose (respawn recreated base pose, game recreated orig_handle).
    const uint32_t old_base = ch.eq.base_pose;
    const uint32_t old_orig = ch.eq.handles[1];
    ch.eq.base_pose = scene.create_pose(kop::kGameJoints);
    if (FakePose* bp = scene.live_pose(ch.eq.base_pose)) bp->locals = ch.graph_102;
    tick_frame(scene, mgr, game, rt, snap, chars, 3);
    CHECK(ch.eq.handles[1] != old_orig && ch.eq.base_pose != old_base);
    CHECK(rt.slot_state(15, {kss::SlotKind::GameSlot, 1}) == kss::SlotState::Switched);
    scene.release_pose(old_base);

    // Barber switches male (blend bit 0 = 0) -> female (blend bit 0 = 1) on the SAME GUID!
    // Must pick body(true).rest (20 deg pitch) and create a new Motion state!
    ch.wanted_blend = kpl::kFemale;
    tick_frame(scene, mgr, game, rt, snap, chars, 4);
    tick_frame(scene, mgr, game, rt, snap, chars, 5);
    CHECK(rt.slot_state(15, {kss::SlotKind::GameSlot, 1}) == kss::SlotState::Switched);
    KilnOwnBonesDrawn df{};
    df.size = sizeof df;
    CHECK(rt.drawn(15, 30, 102, game.rest.parents, &df));
    // Female rest has 20 deg X rotation -> local_rotation.x differs visibly from male's ~0!
    CHECK(std::fabs(df.local_rotation[0] - d.local_rotation[0]) > 0.05f);

    // Body size change (1.0 -> 1.25) triggers jumped & clean step; teleport triggers InstanceTeleport + jumped.
    ch.transform = make_transform(42.0, 3.0, -17.0, 0.0f, 1.25f, 1.25f, 1.25f);
    tick_frame(scene, mgr, game, rt, snap, chars, 6);
    CHECK(rt.slot_state(15, {kss::SlotKind::GameSlot, 1}) == kss::SlotState::Switched);

    ch.transform = make_transform(500.0, 20.0, 500.0, 90.0f, 1.25f, 1.25f, 1.25f);
    ch.teleport = true;
    tick_frame(scene, mgr, game, rt, snap, chars, 7);
    const uint32_t comp_h = rt.companion_handle(15, {kss::SlotKind::GameSlot, 1});
    CHECK(comp_h != 0 && scene.live_inst(comp_h)->teleported);
    CHECK(rt.drawn(15, 30, 102, game.rest.parents, &df));
    CHECK(std::fabs(df.position[0] - 500.0) < 0.5 && std::fabs(df.position[2] - 500.0) < 0.5);
    ch.teleport = false;
}

// =========================================================================
// Test 5: Time (30/60/144 Hz, repeated Pre step, slices, gaps, backward clock), Budget (last() on new 102 joints),
//         two characters, two sets, two slots on one set
// =========================================================================
void test_time_slices_budget_and_multi() {
    const kpl::Guid src1 = make_guid(901), comp1 = make_guid(1001);
    const kpl::Guid src2 = make_guid(902), comp2 = make_guid(1002);
    const kpl::Guid src3 = make_guid(903), comp3 = make_guid(1003);

    auto f1 = make_strand_file(40, "m:set1", 40, {{src1, comp1}, {src2, comp2}});  // 2 slots on 1 set!
    auto f2 = make_strand_file(41, "m:set2", 41, {{src3, comp3}});                  // 2nd set!
    kss::RouteTable routes;
    routes.set_sets(1, {{40, 0, "m:set1", "m", f1}, {41, 0, "m:set2", "m", f2}});
    routes.rebuild([](const kpl::Guid&) { return kss::SourceOwner{kss::SourceOwnerKind::Game, ""}; },
                   [](const kpl::Guid&, const kop::Uuid&, uint32_t) { return kss::CompanionCheck::Ready; });
    auto snap = routes.snapshot();

    FakeModelManager mgr;
    FakeScene scene(1);
    FakeGame game;
    game.scene = &scene;
    game.models = &mgr;
    game.skeleton_own_counts[40] = 4;
    game.skeleton_own_counts[41] = 4;

    // Character A (own player): wears Hair (slot 1, set 40), Beard (slot 3, set 40), Cloak (slot 16, set 41).
    // Character B (close NPC): wears Hair (slot 1, set 40).
    // Character C (distant NPC at 40m): wears Hair (slot 1, set 40).
    FakeCharacter chA(1, game.rest), chB(2, game.rest), chC(3, game.rest);
    chA.transform = make_transform(10.0, 0.0, 10.0);
    chB.transform = make_transform(12.0, 0.0, 10.0);
    chC.transform = make_transform(50.0, 0.0, 10.0);  // 40 m > kDistantMeters
    chA.wanted_models[1] = src1;
    chA.wanted_models[3] = src2;
    chA.wanted_models[16] = src3;
    chB.wanted_models[1] = src1;
    chC.wanted_models[1] = src1;
    const double local_pos[3] = {10.0, 0.0, 10.0};
    std::vector<FakeCharacter*> all{&chA, &chB, &chC};

    kss::Runtime rt(400);  // 400 us budget
    tick_frame(scene, mgr, game, rt, snap, all, 1, 16'666'667, true, 1, local_pos);
    tick_frame(scene, mgr, game, rt, snap, all, 2, 16'666'667, true, 1, local_pos);
    tick_frame(scene, mgr, game, rt, snap, all, 3, 16'666'667, true, 1, local_pos);  // ensure C gets 1st step & creation

    // Verify 2 slots on 1 set share ONE pose with explicit dep_count == 2!
    const uint32_t poseA40 = rt.pose_handle(1, 40);
    CHECK(poseA40 != 0 && rt.pose_dep_count(poseA40) == 2);
    CHECK(rt.pose_dep_count(rt.pose_handle(1, 41)) == 1);
    CHECK(rt.pose_dep_count(rt.pose_handle(2, 40)) == 1);
    CHECK(rt.pose_dep_count(rt.pose_handle(3, 40)) == 1);

    // Count exact solver steps in ONE visit: A has 2 sets (40, 41 -> 2 steps, NOT 3!), B has 1 set (40), C is distant (half rate).
    const uint64_t steps_before = rt.stats().solver_steps;
    const uint64_t distant_before = rt.stats().solver_skips_distant;
    tick_frame(scene, mgr, game, rt, snap, all, 4, 16'666'667, true, 1, local_pos);
    tick_frame(scene, mgr, game, rt, snap, all, 5, 16'666'667, true, 1, local_pos);
    CHECK(rt.stats().solver_skips_distant == distant_before + 1);  // distant skipped 1 of 2 visits
    CHECK(rt.stats().solver_steps - steps_before == 7);            // 2*(A:2 + B:1) + 1*(C:1) = 7!

    // Multi-slice frame (Slice 1 = {A}, Slice 2 = {B, C}) with SAME step = 6:
    // Must NEVER sweep B/C on Slice 1, and must step each (char, set) ONCE!
    game.now_ns += 16'666'667;
    game.makes_this_step = 0;
    for (FakeCharacter* ch : all) {
        run_game_pose_and_worker(scene, mgr, *ch);
        rt.prepare_pose_entity(game, scene.session, reinterpret_cast<uintptr_t>(&scene), ch->entity, ch->eq.base_pose,
                               ch->graph_102.data(), true, game.clock_ms());
    }
    const uint64_t s_slice = rt.stats().solver_steps;
    rt.finish_slice(game, snap.get(), scene.session, reinterpret_cast<uintptr_t>(&scene), &mgr, 6, 16'666'667, true, 1,
                    local_pos, {build_entity_input(scene, chA)});
    CHECK(rt.companion_handle(2, {kss::SlotKind::GameSlot, 1}) != 0);  // B NOT swept on partial slice!
    // Duplicate A in Slice 2 at the EXACT same timestamp & step=6 -> A MUST NOT step twice!
    rt.finish_slice(game, snap.get(), scene.session, reinterpret_cast<uintptr_t>(&scene), &mgr, 6, 16'666'667, true, 1,
                    local_pos, {build_entity_input(scene, chA), build_entity_input(scene, chB)});
    CHECK(rt.stats().solver_steps - s_slice == 3);  // A:2 + B:1, NOT A twice!

    // Repeated Pre step number at 144 Hz (step stays 6, steady clock advances 6.94 ms) -> advances ONCE per frame!
    const uint64_t s_144 = rt.stats().solver_steps;
    tick_frame(scene, mgr, game, rt, snap, all, 6, 6'944'444, true, 1, local_pos);
    tick_frame(scene, mgr, game, rt, snap, all, 6, 6'944'444, true, 1, local_pos);
    CHECK(rt.stats().solver_steps - s_144 >= 6);  // advanced on both 144 Hz frames despite repeated Pre step!

    // Out-of-time Budget test: move chB briskly so hair deflects from rest, then tighten clock cost so chB is skipped
    // while chB's head turns! chB must show last() on the NEW 102 joints (NOT rest!), while chA (own_player) still steps!
    for (int f = 0; f < 10; ++f) {
        chB.transform = make_transform(12.0 + 0.12 * f, 0.0, 10.0);
        tick_frame(scene, mgr, game, rt, snap, all, static_cast<uint64_t>(7 + f), 16'666'667, true, 1, local_pos);
    }
    kop::Joint before_skip[106]{};
    CHECK(scene.read_pose_locals(rt.pose_handle(2, 40), before_skip, 106));
    // Verify chB moved off rest.
    bool moved_off_rest = false;
    for (uint32_t j = 102; j < 106; ++j)
        if (std::fabs(before_skip[j].turn[0] - f1->body(false).rest[j - 102].turn[0]) > 1e-3f ||
            std::fabs(before_skip[j].turn[2] - f1->body(false).rest[j - 102].turn[2]) > 1e-3f)
            moved_off_rest = true;
    CHECK(moved_off_rest);

    // Now simulate budget overrun (each clock_ns read advances 500 us > 400 us limit) and move chB's joint 17!
    game.step_cost_ns = 500'000;
    chB.graph_102[17].place[1] = 0.25f;  // new 102 joint value
    const uint64_t skip_before = rt.stats().solver_skips_budget;
    tick_frame(scene, mgr, game, rt, snap, all, 17, 16'666'667, true, 1, local_pos);
    game.step_cost_ns = 0;
    CHECK(rt.stats().solver_skips_budget > skip_before);
    CHECK(rt.slot_state(2, {kss::SlotKind::GameSlot, 1}) == kss::SlotState::Switched);
    kop::Joint after_skip[106]{};
    CHECK(scene.read_pose_locals(rt.pose_handle(2, 40), after_skip, 106));
    CHECK(std::fabs(after_skip[17].place[1] - 0.25f) < 1e-5f);  // NEW 102 joint!
    // Own joints MUST match last solved shape (before_skip[102..106]), NOT rest!
    CHECK(std::memcmp(after_skip + 102, before_skip + 102, 4 * sizeof(kop::Joint)) == 0);

    // Gaps (0.5 s carried, 2.0 s reset by core) and backward clock (clamped to 0, finite).
    tick_frame(scene, mgr, game, rt, snap, all, 18, 500'000'000, false, 1, local_pos);
    tick_frame(scene, mgr, game, rt, snap, all, 19, 2'000'000'000, false, 1, local_pos);
    tick_frame(scene, mgr, game, rt, snap, all, 20, -10'000'000, true, 1, local_pos);
    CHECK(rt.slot_state(1, {kss::SlotKind::GameSlot, 1}) == kss::SlotState::Switched);

    // Take off Hair (slot 1) on chA while Beard (slot 3) stays on -> poseA40 dep_count 2 -> 1, NOT released yet!
    chA.wanted_models[1] = {};
    tick_frame(scene, mgr, game, rt, snap, all, 21, 16'666'667, true, 1, local_pos);
    CHECK(rt.pose_handle(1, 40) == poseA40 && rt.pose_dep_count(poseA40) == 1);
    CHECK(scene.live_pose(poseA40) != nullptr);
    // Now take off Beard (slot 3) too -> dep_count 1 -> 0 -> poseA40 released cleanly with empty list!
    chA.wanted_models[3] = {};
    tick_frame(scene, mgr, game, rt, snap, all, 22, 16'666'667, true, 1, local_pos);
    CHECK(rt.pose_handle(1, 40) == 0 && scene.live_pose(poseA40) == nullptr);
    CHECK(scene.release_with_links_errors == 0);
}

// The client samples time before running prediction (ticked pictures only) and the
// equipment program. Keep that timestamp independent of the time of our callback.
void test_equipment_clock() {
    const auto src = make_guid(910);
    kss::RouteTable routes;
    routes.set_sets(1, {{40, 0, "m:hair", "m", make_strand_file(40, "m:hair", 40, {{src, make_guid(911)}})}});
    routes.rebuild([](const kpl::Guid&) { return kss::SourceOwner{kss::SourceOwnerKind::Game, ""}; },
                   [](const kpl::Guid&, const kop::Uuid&, uint32_t) { return kss::CompanionCheck::Ready; });
    const auto snap = routes.snapshot();
    constexpr int64_t second = 1'000'000'000;
    constexpr int64_t uneven_ms[] = {5, 22, 7, 29, 9, 5, 23};  // 100 ms
    // Nearest-nanosecond frame stamps can be half a nanosecond short at a tick boundary.
    const auto ticks = [](int64_t ns) { return (ns * 60 + 30) / second; };
    const auto distance = [](kbc::Vec3 a, kbc::Vec3 b) {
        return 1000.0 * std::hypot(a.x - b.x, a.y - b.y, a.z - b.z);
    };
    enum Activity { Stand, Walk, Turn };
    for (Activity activity : {Stand, Walk, Turn}) {
        std::array<kbc::Vec3, 601> reference{};
        double travel60 = 0, peak60 = 0;
        for (int hz : {60, 30, 40, 62, 68, 90, 120, 144, 240, 0}) {
            FakeModelManager mgr;
            FakeScene scene;
            FakeGame game;
            game.scene = &scene;
            game.models = &mgr;
            game.wind[0] = ksm::kWindSpeedMps;
            FakeCharacter ch(1, game.rest);
            ch.wanted_models[1] = src;
            std::vector<FakeCharacter*> chars{&ch};
            kss::Runtime rt;
            uint64_t step = 0;
            const auto frame = [&](int64_t dt) {
                tick_frame(scene, mgr, game, rt, snap, chars, step, dt, true, ch.entity);
                KilnOwnBonesDrawn tip{};
                CHECK(rt.drawn(ch.entity, 40, 105, game.rest.parents, &tip));
                // Remove rigid movement so a walking character cannot hide a trembling tip.
                const auto world = kss::place_of_transform(ch.transform);
                const auto q = ch.transform.turn;
                return kop::Table::rotate({-q.x, -q.y, -q.z, q.w},
                                          {float(tip.position[0] - world.at[0]), float(tip.position[1] - world.at[1]),
                                           float(tip.position[2] - world.at[2])});
            };
            ch.transform = make_transform(10, 0, 0);
            for (step = 1; step < 60; ++step) tick_frame(scene, mgr, game, rt, snap, chars, step);
            auto prev = frame(16'666'667);
            if (hz == 60) reference[0] = prev;
            const auto start = rt.stats();
            const auto epoch = game.now_ns;
            int64_t elapsed = 0;
            int pictures = 0;
            double travel = 0, error2 = 0, jump = 0, peak = 0;
            while (elapsed < 10 * second) {
                const int64_t next = hz ? ((pictures + 1) * second + hz / 2) / hz
                                        : elapsed + uneven_ms[pictures % std::size(uneven_ms)] * 1'000'000;
                // Even when the game clock advances twice there is just one Pre.
                const bool ticked = ticks(next) != ticks(elapsed);
                if (ticked) ++step;
                // tick_frame adds the picture's dt. Prediction costs 1 ms when it runs.
                game.now_ns = epoch + elapsed + (ticked ? 1'000'000 : 0);
                const double t = double(next) / second;
                if (activity == Walk)
                    ch.transform = make_transform(10 + 0.04 * std::sin(2 * kPi * t), 0.025 * (1 - std::cos(4 * kPi * t)),
                                                  1.5 * (t - (1 - std::exp(-3 * t)) / 3));
                if (activity == Turn) ch.transform = make_transform(10, 0, 0, 75 * std::sin(kPi * t));
                const auto tip = frame(next - elapsed);
                ++pictures;
                if (hz == 60) reference.at(pictures) = tip;
                const double d = distance(tip, prev);
                travel += d;
                jump = std::max(jump, d);
                peak = std::max(peak, d * second / (next - elapsed));
                const int i = std::min(599, int(t * 60));
                const double err = distance(tip, kbc::lerp(reference[i], reference[i + 1], float(t * 60 - i)));
                error2 += err * err;
                prev = tip;
                elapsed = next;
            }
            const auto end = rt.stats();
            const double seconds = end.solver_seconds - start.solver_seconds;
            const double rms = std::sqrt(error2 / pictures);
            if (hz == 60) {
                travel60 = travel;
                peak60 = peak;
            }
            const std::string rate = hz ? std::to_string(hz) + " Hz" : "uneven";
            std::printf("clock %s %6s: %.6f s, %.3f mm/s, %.4f mm max jump, %.3f mm/s peak, %.4f mm RMS vs 60\n",
                        activity == Stand ? "stand" : activity == Walk ? "walk" : "turn", rate.c_str(), seconds,
                        travel / 10, jump, peak, rms);
            CHECK(end.solver_steps - start.solver_steps == uint64_t(pictures));
            CHECK(std::abs(seconds - 10) <= 0.1);
            // Compare distance travelled and worst jump per unit time (a 30 Hz
            // picture lasts twice as long), and check phase against the 60 Hz path.
            CHECK(std::abs(travel - travel60) < 0.05 * travel60);
            CHECK(peak < 1.05 * peak60);
            CHECK(rms < 0.25);

            if (hz != 144) continue;
            // Paused: no equipment calls. Resume before the next Pre. A reported
            // zero with a live callback must also hold the last pose.
            game.now_ns += 2 * second;
            const auto resumed = frame(6'944'444);
            const double after_pause = rt.stats().solver_seconds;
            CHECK(std::abs(after_pause - end.solver_seconds - 0.006944444) < 1e-9);
            game.now_ns += 6'944'444;
            CHECK(distance(resumed, frame(0)) == 0);
            CHECK(rt.stats().solver_seconds == after_pause);
            // A real half-second hitch reaches Motion uncapped. Missing an
            // equipment pass (two Pre callbacks) must carry both intervals.
            ++step;
            const double before_gap = rt.stats().solver_seconds;
            frame(500'000'000);
            CHECK(std::abs(rt.stats().solver_seconds - before_gap - 0.5) < 1e-9);
            step += 2;
            game.now_ns += 16'666'667;
            frame(16'666'667);
            CHECK(std::abs(rt.stats().solver_seconds - before_gap - 0.533333334) < 1e-9);
        }
    }
}

// =========================================================================
// Test 6: Placed parts with strands (REST instance as original, views never read back, restore on unload)
// =========================================================================
void test_placed_parts_with_strands() {
    const kpl::Guid src = make_guid(1101), comp = make_guid(1201);
    auto file = make_strand_file(50, "m:tail", 50, {{src, comp}});
    kss::RouteTable routes;
    routes.set_sets(1, {{50, 0, "m:tail", "m", file}});
    routes.rebuild([](const kpl::Guid&) { return kss::SourceOwner{kss::SourceOwnerKind::Game, ""}; },
                   [](const kpl::Guid&, const kop::Uuid&, uint32_t) { return kss::CompanionCheck::Ready; });
    auto snap = routes.snapshot();

    FakeModelManager mgr;
    FakeScene scene(1);
    FakeGame game;
    game.scene = &scene;
    game.models = &mgr;
    game.skeleton_own_counts[50] = 4;

    FakeCharacter ch(25, game.rest);
    ch.placed.push_back({900, src, 0, {0x111111u, 0x222222u, 0x333333u}, 88u, true, -1});
    std::vector<FakeCharacter*> chars{&ch};

    kss::Runtime rt;
    tick_frame(scene, mgr, game, rt, snap, chars, 1);
    tick_frame(scene, mgr, game, rt, snap, chars, 2);
    const uint32_t comp_h = rt.companion_handle(25, {kss::SlotKind::PlacedPart, 900});
    CHECK(comp_h != 0 && rt.slot_state(25, {kss::SlotKind::PlacedPart, 900}) == kss::SlotState::Switched);
    CHECK(scene.live_inst(ch.placed[0].handle)->views == 0);
    CHECK(scene.live_inst(comp_h)->views == kss::kAllViews);
    CHECK(scene.live_inst(comp_h)->color[0] == 0x111111u && scene.live_inst(comp_h)->gradient == 88u);

    // Next visits: body_places does NOT rewrite pl.handle's views because cached_visible == 1!
    // Must NEVER read back our own hiding as the game's wish!
    for (uint64_t s = 3; s <= 6; ++s) {
        tick_frame(scene, mgr, game, rt, snap, chars, s);
        CHECK(scene.live_inst(comp_h)->views == kss::kAllViews);
        CHECK(scene.live_inst(ch.placed[0].handle)->views == 0);
    }

    // Hide placed part -> both hidden; unhide -> companion shown again!
    ch.placed[0].shown = false;
    tick_frame(scene, mgr, game, rt, snap, chars, 7);
    CHECK(scene.live_inst(comp_h)->views == 0 && scene.live_inst(ch.placed[0].handle)->views == 0);
    ch.placed[0].shown = true;
    tick_frame(scene, mgr, game, rt, snap, chars, 8);
    CHECK(scene.live_inst(comp_h)->views == kss::kAllViews && scene.live_inst(ch.placed[0].handle)->views == 0);

    // Mod unloads strand set -> placed part's REST instance IMMEDIATELY restored to visible, companion removed!
    routes.set_sets(1, {});
    routes.rebuild([](const kpl::Guid&) { return kss::SourceOwner{}; },
                   [](const kpl::Guid&, const kop::Uuid&, uint32_t) { return kss::CompanionCheck::Ready; });
    tick_frame(scene, mgr, game, rt, routes.snapshot(), chars, 9);
    CHECK(rt.companion_handle(25, {kss::SlotKind::PlacedPart, 900}) == 0);
    CHECK(scene.live_inst(ch.placed[0].handle)->views == kss::kAllViews);
    CHECK(rt.stats().live_poses == 0 && rt.stats().retiring_poses == 0);
    CHECK(rt.stats().cached_styles == 0);

    // If a transform read failed, the adapter supplied only an entity id. The normal
    // worker never restores this still-live placed part with cached visibility.
    tick_frame(scene, mgr, game, rt, snap, chars, 10);
    tick_frame(scene, mgr, game, rt, snap, chars, 11);
    CHECK(scene.live_inst(ch.placed[0].handle)->views == 0);
    kss::EntityInput failed_row{};
    failed_row.entity = ch.entity;
    rt.finish_slice(game, snap.get(), scene.session, reinterpret_cast<uintptr_t>(&scene), &mgr, 12, 16'666'667,
                    true, 0, nullptr, {failed_row});
    CHECK(scene.live_inst(ch.placed[0].handle)->views == kss::kAllViews);
    CHECK(rt.stats().live_companions == 0);
}

// =========================================================================
// Test 7: Reload, despawn, world change, shutdown, independent Pre watchdog recovery
// =========================================================================
void test_reload_despawn_world_change_and_pre_recovery() {
    const kpl::Guid src = make_guid(1301), comp = make_guid(1401), comp_v2 = make_guid(1402);
    auto f1 = make_strand_file(60, "m:reload", 60, {{src, comp}});
    kss::RouteTable routes;
    routes.set_sets(1, {{60, 0, "m:reload", "m", f1}});
    routes.rebuild([](const kpl::Guid&) { return kss::SourceOwner{kss::SourceOwnerKind::Game, ""}; },
                   [](const kpl::Guid&, const kop::Uuid&, uint32_t) { return kss::CompanionCheck::Ready; });

    FakeModelManager mgr;
    FakeScene scene(1);
    FakeGame game;
    game.scene = &scene;
    game.models = &mgr;
    game.skeleton_own_counts[60] = 4;
    game.skeleton_own_counts[61] = 4;

    FakeCharacter ch(30, game.rest);
    ch.wanted_models[1] = src;
    ch.placed.push_back({901, src, 0, {}, 0, true, -1});
    std::vector<FakeCharacter*> chars{&ch};

    kss::Runtime rt;
    tick_frame(scene, mgr, game, rt, routes.snapshot(), chars, 1);
    tick_frame(scene, mgr, game, rt, routes.snapshot(), chars, 2);
    const uint32_t old_pose = rt.pose_handle(30, 60);
    CHECK(old_pose != 0 && rt.pose_dep_count(old_pose) == 2);

    // 7a. Mod reloads set (new skeleton + new companion): old companions off old pose -> removed -> old pose released!
    auto f2 = make_strand_file(60, "m:reload", 61, {{src, comp_v2}});
    routes.set_sets(1, {{60, 0, "m:reload", "m", f2}});
    routes.rebuild([](const kpl::Guid&) { return kss::SourceOwner{kss::SourceOwnerKind::Game, ""}; },
                   [](const kpl::Guid&, const kop::Uuid&, uint32_t) { return kss::CompanionCheck::Ready; });
    tick_frame(scene, mgr, game, rt, routes.snapshot(), chars, 3);
    CHECK(scene.live_pose(old_pose) == nullptr);  // released AFTER companions detached!
    CHECK(rt.stats().cached_styles == (g_rig ? 0u : 1u));
    CHECK(scene.release_with_links_errors == 0);
    tick_frame(scene, mgr, game, rt, routes.snapshot(), chars, 4);
    CHECK(rt.slot_state(30, {kss::SlotKind::GameSlot, 1}) == kss::SlotState::Switched);
    CHECK(rt.slot_state(30, {kss::SlotKind::PlacedPart, 901}) == kss::SlotState::Switched);

    // 7b. Independent Pre recovery when Stage 2 stops arriving for kStalePreSteps ticks!
    for (uint64_t p = 1; p <= kss::kStalePreSteps - 1; ++p)
        CHECK(!rt.pre_check(scene.session, p, true, true));
    // Re-sync last_stage2_pre_step at step 4, then advance 4 Pre ticks without Stage 2!
    tick_frame(scene, mgr, game, rt, routes.snapshot(), chars, 5);
    CHECK(!rt.pre_check(scene.session, 5, true, true));
    CHECK(!rt.pre_check(scene.session, 6, true, true));
    CHECK(!rt.pre_check(scene.session, 7, true, true));
    CHECK(rt.pre_check(scene.session, 8, true, true));  // Pre detects stale Stage 2!
    rt.emergency_recover(game, scene.session, reinterpret_cast<uintptr_t>(&scene));
    CHECK(rt.stats().live_companions == 0 && rt.stats().live_poses == 0 && rt.stats().retiring_poses == 0);
    CHECK(scene.live_inst(ch.eq.handles[1])->views == kss::kAllViews);
    CHECK(scene.live_inst(ch.placed[0].handle)->views == kss::kAllViews);
    CHECK(scene.release_with_links_errors == 0);

    // Re-establish switched state, then test Stage 1 unhealthy -> Pre triggers immediately!
    tick_frame(scene, mgr, game, rt, routes.snapshot(), chars, 9);
    tick_frame(scene, mgr, game, rt, routes.snapshot(), chars, 10);
    CHECK(rt.slot_state(30, {kss::SlotKind::GameSlot, 1}) == kss::SlotState::Switched);
    CHECK(rt.pre_check(scene.session, 10, false, true));
    rt.emergency_recover(game, scene.session, reinterpret_cast<uintptr_t>(&scene));
    CHECK(rt.stats().live_companions == 0 && rt.stats().live_poses == 0);
    CHECK(scene.live_inst(ch.eq.handles[1])->views == kss::kAllViews);

    // 7c. Missed Stage 1, missed row while sibling runs, and despawn sweep after 2 complete missed passes!
    tick_frame(scene, mgr, game, rt, routes.snapshot(), chars, 11);
    tick_frame(scene, mgr, game, rt, routes.snapshot(), chars, 12);
    CHECK(rt.stats().live_companions == 2);
    // Stage 1 skipped on step 12b (run_stage1 = false): Stage 2 rebuilds directly from base_102 and keeps stepping!
    const uint64_t steps_before_skip1 = solves(rt);
    ch.transform = make_transform(11.0, 2.0, 5.0);
    tick_frame(scene, mgr, game, rt, routes.snapshot(), chars, 120, 16'666'667, true, 0, nullptr, false);
    CHECK(solves(rt) == steps_before_skip1 + 1);
    CHECK(rt.slot_state(30, {kss::SlotKind::GameSlot, 1}) == kss::SlotState::Switched);

    // Sibling character stays in slices while ch (30) is missed for 1 pass -> ch kept and resumes cleanly!
    FakeCharacter sibling(39, game.rest);
    sibling.wanted_models[1] = src;
    std::vector<FakeCharacter*> both{&ch, &sibling};
    std::vector<FakeCharacter*> only_sibling{&sibling};
    tick_frame(scene, mgr, game, rt, routes.snapshot(), both, 121);
    tick_frame(scene, mgr, game, rt, routes.snapshot(), both, 122);
    CHECK(rt.stats().live_companions == 3);
    tick_frame(scene, mgr, game, rt, routes.snapshot(), only_sibling, 123);  // ch missed 1st pass
    CHECK(rt.companion_handle(30, {kss::SlotKind::GameSlot, 1}) != 0);       // kept!
    tick_frame(scene, mgr, game, rt, routes.snapshot(), both, 124);          // ch returns seamlessly!
    CHECK(rt.slot_state(30, {kss::SlotKind::GameSlot, 1}) == kss::SlotState::Switched);
    CHECK(rt.slot_state(39, {kss::SlotKind::GameSlot, 1}) == kss::SlotState::Switched);

    // Now ch despawns (absent for 2 complete passes while sibling continues running) -> ONLY ch swept!
    tick_frame(scene, mgr, game, rt, routes.snapshot(), only_sibling, 125);  // pass 125 open
    CHECK(rt.companion_handle(30, {kss::SlotKind::GameSlot, 1}) != 0);
    tick_frame(scene, mgr, game, rt, routes.snapshot(), only_sibling, 126);  // 1 complete missed pass -> kept!
    CHECK(rt.companion_handle(30, {kss::SlotKind::GameSlot, 1}) != 0);
    tick_frame(scene, mgr, game, rt, routes.snapshot(), only_sibling, 127);  // 2 complete missed passes -> ch swept!
    CHECK(rt.companion_handle(30, {kss::SlotKind::GameSlot, 1}) == 0);
    CHECK(rt.companion_handle(39, {kss::SlotKind::GameSlot, 1}) != 0);       // sibling unaffected!
    CHECK(scene.live_inst(ch.placed[0].handle)->views == kss::kAllViews);    // restored if still alive!
    CHECK(scene.release_with_links_errors == 0);
    // Clean up sibling too via empty passes.
    std::vector<FakeCharacter*> empty_chars;
    tick_frame(scene, mgr, game, rt, routes.snapshot(), empty_chars, 128);
    tick_frame(scene, mgr, game, rt, routes.snapshot(), empty_chars, 129);
    tick_frame(scene, mgr, game, rt, routes.snapshot(), empty_chars, 130);
    CHECK(rt.stats().live_companions == 0 && rt.stats().live_poses == 0);

    // 7d. World change: old scene dies -> ZERO calls into gone scene; leftover held model refs released on new world!
    mgr.get(comp_v2).load_delay = 10;  // keep a held ref across world boundary
    tick_frame(scene, mgr, game, rt, routes.snapshot(), chars, 16);
    CHECK(mgr.get(comp_v2).refs > 0);
    scene.alive = false;  // old world's scene is GONE!
    CHECK(!rt.pre_check(2, 17, true, true));  // session changed 1 -> 2: forgets without touching dead scene!
    CHECK(scene.gone_scene_calls == 0);

    FakeScene scene_next(2);
    game.scene = &scene_next;
    mgr.get(comp_v2).load_delay = 0;
    FakeCharacter ch_next(31, game.rest);
    ch_next.wanted_models[1] = src;
    std::vector<FakeCharacter*> next_chars{&ch_next};
    tick_frame(scene_next, mgr, game, rt, routes.snapshot(), next_chars, 1);
    CHECK(scene.gone_scene_calls == 0);
    // Shutdown while world alive -> emergency_recover cleans everything up cleanly.
    tick_frame(scene_next, mgr, game, rt, routes.snapshot(), next_chars, 2);
    rt.emergency_recover(game, scene_next.session, reinterpret_cast<uintptr_t>(&scene_next));
    CHECK(rt.stats().live_companions == 0 && rt.stats().live_poses == 0);
    CHECK(scene_next.release_with_links_errors == 0 && scene.gone_scene_calls == 0);
}

// =========================================================================
// Test 8: Fault in every single game call
// =========================================================================
void test_fault_in_every_call() {
    const kpl::Guid src = make_guid(1501), comp = make_guid(1601);
    auto file = make_strand_file(70, "m:faults", 70, {{src, comp}});
    kss::RouteTable routes;
    routes.set_sets(1, {{70, 0, "m:faults", "m", file}});
    routes.rebuild([](const kpl::Guid&) { return kss::SourceOwner{kss::SourceOwnerKind::Game, ""}; },
                   [](const kpl::Guid&, const kop::Uuid&, uint32_t) { return kss::CompanionCheck::Ready; });
    auto snap = routes.snapshot();

    const char* calls[] = {
        "AcquireModel",         "ReleaseModel",          "ModelReady",         "CreateInstance",
        "RemoveInstances",      "InstanceBindPose",      "InstanceLookup",     "InstanceSetTransforms",
        "InstanceTeleport",     "InstanceSetColor",      "InstanceSetGradient","InstanceSetBlendShapes",
        "InstanceSetVisibility","ownpose/Create",        "ownpose/Submit",     "ownpose/Release",
        "read_pose_locals", "after_bind", "after_hide",
    };

    for (const char* target : calls) {
        FakeModelManager mgr;
        FakeScene scene(1);
        FakeGame game;
        game.scene = &scene;
        game.models = &mgr;
        game.skeleton_own_counts[70] = 4;

        FakeCharacter ch(40, game.rest);
        ch.wanted_models[1] = src;
        ch.wanted_gradients[1] = 12;
        ch.wanted_blends[1] = {{{1, 2}, 1.0f}};
        std::vector<FakeCharacter*> chars{&ch};

        kss::Runtime rt;
        // For teardown-only calls, reach Switched first before injecting the fault!
        const bool teardown_call = std::strcmp(target, "RemoveInstances") == 0 ||
                                   std::strcmp(target, "ownpose/Release") == 0 ||
                                   std::strcmp(target, "InstanceTeleport") == 0;
        if (teardown_call) {
            tick_frame(scene, mgr, game, rt, snap, chars, 1);
            tick_frame(scene, mgr, game, rt, snap, chars, 2);
            CHECK(rt.slot_state(40, {kss::SlotKind::GameSlot, 1}) == kss::SlotState::Switched);
        }

        game.fault_on = target;
        game.fault_after_hide = game.fault_on == "after_hide";
        if (std::strcmp(target, "InstanceTeleport") == 0) {
            ch.teleport = true;
            tick_frame(scene, mgr, game, rt, snap, chars, 3);
        } else if (teardown_call) {
            ch.wanted_models[1] = {};
            tick_frame(scene, mgr, game, rt, snap, chars, 3);
        } else {
            tick_frame(scene, mgr, game, rt, snap, chars, 1);
            if (!game.faulted()) tick_frame(scene, mgr, game, rt, snap, chars, 2);
        }
        CHECK(game.faulted());
        CHECK(game.calls_after_fault == 0);
        CHECK(scene.release_with_links_errors == 0);
        CHECK(scene.gone_scene_calls == 0);
        // Pre gets a fresh adapter. Check the real linked list and live instances after recovery.
        game.fault_on.clear();
        game.is_faulted = game.fault_after_hide = false;
        rt.emergency_recover(game, scene.session, reinterpret_cast<uintptr_t>(&scene));
        CHECK(scene.release_with_links_errors == 0);
        if (ch.eq.handles[1]) CHECK(scene.live_inst(ch.eq.handles[1])->views == kss::kAllViews);
        for (const auto& instance : scene.instances) CHECK(!instance.alive || instance.model != comp);
    }
}

void test_many_slices_and_skipped_teleport() {
    const auto src = make_guid(1501), comp = make_guid(1601);
    auto file = make_strand_file(70, "m:test", 70, {{src, comp}});
    kss::RouteTable routes;
    routes.set_sets(1, {{70, 0, "m:test", "m", file}});
    routes.rebuild([](const kpl::Guid&) { return kss::SourceOwner{kss::SourceOwnerKind::Game, ""}; },
                   [](const kpl::Guid&, const kop::Uuid&, uint32_t) { return kss::CompanionCheck::Ready; });
    const auto snap = routes.snapshot();
    const double local[3] = {};
    FakeModelManager mgr;
    FakeScene scene;
    FakeGame game;
    game.scene = &scene;
    game.models = &mgr;
    kss::Runtime rt;
    std::vector<FakeCharacter> people;
    for (uint32_t i = 1; i <= 8; ++i) {
        auto& ch = people.emplace_back(i, game.rest);
        ch.wanted_models[1] = src;
        ch.transform = make_transform(40, 0, 0);
    }
    // A pass spans eight Budget::run calls. Later slices must not age out the first ones.
    for (uint64_t step = 1; step <= 3; ++step) {
        for (auto& ch : people) {
            std::vector<FakeCharacter*> slice{&ch};
            tick_frame(scene, mgr, game, rt, snap, slice, step, 16'666'667, true, 0, local);
        }
    }
    CHECK(rt.stats().solver_skips_distant == (g_rig ? 0 : people.size()));  // nobody waits where nothing is solved

    // The entire equipment program missed two frames. Compare stepDelta on the resumed
    // frame with the steady time between the two submissions.
    const auto after_gap = [&](bool delta_available) {
        FakeModelManager models;
        FakeScene world;
        FakeGame clock;
        clock.scene = &world;
        clock.models = &models;
        kss::Runtime runtime;
        FakeCharacter actor(42, clock.rest);
        actor.wanted_models[1] = src;
        std::vector<FakeCharacter*> one{&actor};
        for (uint64_t step : {1, 2, 3, 6}) {
            if (step == 6) clock.now_ns += 2 * 16'666'667;
            actor.transform = make_transform(10 + step * 0.025, 2, 1);
            tick_frame(world, models, clock, runtime, snap, one, step, 16'666'667, delta_available);
        }
        std::array<kop::Joint, 106> out{};
        CHECK(world.read_pose_locals(runtime.pose_handle(42, 70), out.data(), out.size()));
        return out;
    };
    const auto delta = after_gap(true), elapsed = after_gap(false);
    CHECK(std::memcmp(delta.data(), elapsed.data(), sizeof delta) == 0);

    // Two identical histories. Only the first character teleports while hidden or skipped.
    // On the next solve, compare with an explicit teleport in that frame on the second.
    for (bool hidden : {false, true}) {
        std::vector<FakeCharacter*> pair{&people[6], &people[7]};
        for (uint64_t step = 4; step <= 8; ++step) {
            for (auto* ch : pair) {
                ch->transform = make_transform(40 + step * 0.10, 0, 0);
                ch->teleport = step == 4;
            }
            tick_frame(scene, mgr, game, rt, snap, pair, step, 16'666'667, true, 0, local);
        }
        pair[0]->teleport = true;
        pair[0]->first_person = pair[1]->first_person = hidden;
        tick_frame(scene, mgr, game, rt, snap, pair, 9, 16'666'667, true, 0, local);
        pair[0]->teleport = false;
        pair[1]->teleport = true;
        pair[0]->first_person = pair[1]->first_person = false;
        tick_frame(scene, mgr, game, rt, snap, pair, 10);
        kop::Joint left[106]{}, right[106]{};
        CHECK(scene.read_pose_locals(rt.pose_handle(pair[0]->entity, 70), left, 106));
        CHECK(scene.read_pose_locals(rt.pose_handle(pair[1]->entity, 70), right, 106));
        CHECK(std::memcmp(left + 102, right + 102, 4 * sizeof(kop::Joint)) == 0);
    }
}

void test_stale_stage_and_handles() {
    const auto src = make_guid(1501), comp = make_guid(1601);
    auto file = make_strand_file(70, "m:test", 70, {{src, comp}});
    kss::RouteTable routes;
    routes.set_sets(1, {{70, 0, "m:test", "m", file}});
    routes.rebuild([](const kpl::Guid&) { return kss::SourceOwner{kss::SourceOwnerKind::Game, ""}; },
                   [](const kpl::Guid&, const kop::Uuid&, uint32_t) { return kss::CompanionCheck::Ready; });
    const auto snap = routes.snapshot();
    const kss::SlotKey key{kss::SlotKind::GameSlot, 1};
    for (int mode = 0; mode < 5; ++mode) {
        FakeModelManager mgr;
        FakeScene scene;
        FakeGame game;
        game.scene = &scene;
        game.models = &mgr;
        FakeCharacter ch(40, game.rest);
        ch.wanted_models[1] = src;
        std::vector<FakeCharacter*> chars{&ch};
        kss::Runtime rt;
        tick_frame(scene, mgr, game, rt, snap, chars, 1);
        tick_frame(scene, mgr, game, rt, snap, chars, 2);
        const uint32_t h = rt.companion_handle(40, key);
        CHECK(h && rt.pose_dep_count(rt.pose_handle(40, 70)) == 1);
        if (mode == 0) {
            // A recycled index with another generation must never swallow the original's views.
            scene.remove_instance(mgr, h);
            const auto other = scene.create_instance(mgr, make_guid(1701), ch.transform);
            CHECK(other != h && FakeScene::idx_of(other) == FakeScene::idx_of(h));
            tick_frame(scene, mgr, game, rt, snap, chars, 3);
            CHECK(scene.live_inst(other) && scene.live_inst(other)->views == kss::kAllViews);
        } else if (mode == 1) {
            // Both void calls can be ignored. Never release the pose on that evidence.
            game.refuse_detach = true;
            rt.emergency_recover(game, scene.session, reinterpret_cast<uintptr_t>(&scene));
            CHECK(scene.release_with_links_errors == 0);
            CHECK(scene.live_inst(h)->views == 0);
            game.refuse_detach = false;
        } else if (mode == 2) {
            // Equipment still runs. No pose visits, even though the wrap claims to be healthy.
            const int before = game.builds;
            bool recovered = false;
            for (uint64_t step = 3; step <= 3 + kss::kStalePreSteps; ++step) {
                if (rt.pre_check(scene.session, step, true, true)) {
                    recovered = true;
                    break;
                }
                tick_frame(scene, mgr, game, rt, snap, chars, step, 16'666'667, true, 0, nullptr, false);
                CHECK(game.builds > before);  // unchanged 102, but a new clip time
            }
            CHECK(recovered);
        } else if (mode == 3) {
            // The worker hid the slot this time. An unrelated failure must not restore yesterday's mask.
            ch.first_person = true;
            ch.wanted_models[3] = src;
            game.fault_on = "AcquireModel";
            tick_frame(scene, mgr, game, rt, snap, chars, 3);
            CHECK(game.faulted());
            game.is_faulted = false;
            game.fault_on.clear();
            rt.emergency_recover(game, scene.session, reinterpret_cast<uintptr_t>(&scene));
            CHECK(scene.live_inst(ch.eq.handles[1])->views == 0);
        } else {
            // The set disappears while its next pose is waiting for joints.
            const uint32_t old = rt.pose_handle(40, 70);
            scene.live_pose(old)->init_delay = 2;
            tick_frame(scene, mgr, game, rt, snap, chars, 3);
            kop::OwnPoseRef ref{};
            uint32_t count = 0;
            rt.own_poses(40, &ref, 1, &count);
            CHECK(count == 0);
        }
        rt.emergency_recover(game, scene.session, reinterpret_cast<uintptr_t>(&scene));
        CHECK(scene.release_with_links_errors == 0);
        CHECK(!scene.live_inst(h));
    }
}

// =========================================================================
// Test 9: Zero cost when no strand set loaded & legacy regression (exact call order vs abbfd00eac)
// =========================================================================
void test_zero_cost_and_legacy_regression() {
    kss::RouteTable routes;
    kss::Runtime rt;
    CHECK(!routes.has_any_sets() && !routes.has_routes() && !rt.active() && !rt.pose_stage_wanted());

    // Record exact call sequence on legacy own_pose (non-strand + all-swing) and body_places (placed part)
    // WITHOUT strands, and verify identical call sequence WITH strand_slots present (no strand set loaded).
    std::vector<std::string> log_baseline, log_with_strands;
    auto run_legacy = [&](std::vector<std::string>& trace, bool with_strand_table) {
        kop::Table table;
        auto make_plain = [&](uint32_t num, bool swings) {
            auto s = std::make_shared<kop::Set>();
            s->number = num;
            s->swings_only = swings;
            s->skeleton = make_uuid(num, 0x99);
            s->parents = {17};
            s->swings = {static_cast<uint8_t>(swings ? 1 : 0)};
            s->rest = {{{0, 0, 0, 1}, {0, 0.1f, 0, 0}, {1, 1, 1, 0}}};
            return s;
        };
        table.set_sets(1, {make_plain(1, false), make_plain(2, true)});

        struct LegacyGame {
            std::vector<std::string>& trace;
            uint32_t next = 10;
            uint32_t normal_pose() {
                trace.push_back("normal_pose");
                return 7;
            }
            uint32_t joints(kop::Joint* out, uint32_t cap) {
                trace.push_back("joints");
                if (cap >= 102)
                    for (uint32_t i = 0; i < 102; ++i) out[i] = {{0, 0, 0, 1}, {0, 0, 0, 0}, {1, 1, 1, 0}};
                return 102;
            }
            uint32_t create(const kop::Uuid&, const kop::Uuid&) {
                trace.push_back("create_pose");
                return ++next;
            }
            void submit(uint32_t, const kop::Joint*, uint32_t count) {
                trace.push_back("submit_pose:" + std::to_string(count));
            }
            void release(uint32_t) { trace.push_back("release_pose"); }
        } lg{trace};

        kpl::Table pt;
        kpl::Def def{};
        def.item = 500;
        def.place = 700;
        def.models.push_back({0, make_guid(5001), 1});
        pt.set_defs(1, {def});
        pt.set_entity(1, 5, {{700, 500, 0, 0, 0, 0}}, {});
        auto plan = pt.plan();

        struct LegacyPlaces {
            std::vector<std::string>& trace;
            kop::Table& kop_t;
            uint32_t next = 100;
            int m = 1;
            const void* acquire(const kpl::Guid&) {
                trace.push_back("acquire");
                return &m;
            }
            void release(const void*) { trace.push_back("release_model"); }
            bool ready(const void*, bool* f) {
                *f = false;
                trace.push_back("ready");
                return true;
            }
            bool may_make() { return true; }
            uint32_t create(const kpl::Guid&, const void*) {
                trace.push_back("create_inst");
                return ++next;
            }
            void remove(uint32_t) { trace.push_back("remove_inst"); }
            void bind(uint32_t, uint32_t) { trace.push_back("bind_inst"); }
            void place(uint32_t, const void*, bool) { trace.push_back("place_inst"); }
            void color(uint32_t, uint32_t, uint32_t) { trace.push_back("color_inst"); }
            void gradient(uint32_t, uint32_t) { trace.push_back("gradient_inst"); }
            void visible(uint32_t, bool) { trace.push_back("visible_inst"); }
            uint32_t pose_for(uint32_t e, uint32_t s) { return kop_t.pose_for(e, s); }
            bool joint(uint32_t, uint32_t, float*) { return false; }
            bool item_model(uint32_t, uint32_t, kpl::Guid*) { return false; }
        } lp{trace, table};

        kpl::Runner runner;
        kpl::Transform tf = make_transform(1, 2, 3);
        kpl::Character ch{};
        ch.entity = 5;
        ch.transform = &tf;
        ch.pose = 7;

        std::vector<kop::Joint> scratch;
        for (uint64_t step = 1; step <= 4; ++step) {
            (void)table.pose_for(5, 2);  // swing set
            table.begin_step(lg, step, 1, 1);
            if (table.has(5)) table.seen(5, step);
            if (table.has(5)) table.update(lg, 5, static_cast<int64_t>(step * 16), scratch);
            if (with_strand_table) {
                CHECK(!routes.has_routes() && !rt.pose_stage_wanted() && !rt.active());
            }
            runner.begin(step, plan.get(), lp);
            runner.step(*plan->find(5), ch, lp);
        }
        runner.drop_all(lp);
    };

    run_legacy(log_baseline, false);
    run_legacy(log_with_strands, true);
    CHECK(log_baseline == log_with_strands && !log_baseline.empty());
}

// =========================================================================
// Test 9b: a set with a KRG1 and no strands: no solver, no budget, no resting player skeleton; the character's bone shapes and
//          proportions; two slots on one pose; another body
// =========================================================================
void test_sets_without_strands() {
    const kpl::Guid ears = make_guid(2101), ears_worn = make_guid(2201), horns = make_guid(2102), horns_worn = make_guid(2202);
    auto file = std::const_pointer_cast<kst::File>(make_strand_file(90, "m:ears", 90, {{ears, ears_worn}, {horns, horns_worn}}));
    make_rig(*file, kop::kFollows | kop::kAdjustable);
    file->set.bone_flags[3] = 0;
    kss::RouteTable routes;
    routes.set_sets(1, {{90, 0, "m:ears", "m", file}});
    routes.rebuild([](const kpl::Guid&) { return kss::SourceOwner{kss::SourceOwnerKind::Game, ""}; },
                   [](const kpl::Guid&, const kop::Uuid&, uint32_t) { return kss::CompanionCheck::Ready; });
    const auto snap = routes.snapshot();
    CHECK(routes.is_strand_set(90) && snap && snap->routes.size() == 2);

    kop::Table table;
    FakeModelManager mgr;
    FakeScene scene(1);
    FakeGame game;
    game.scene = &scene;
    game.models = &mgr;
    game.skeleton_own_counts[90] = 4;
    game.kop_table = &table;
    game.have_player_rest = false;  // strands wait for it, these don't
    FakeCharacter ch(60, game.rest);
    ch.wanted_models[1] = ears;
    ch.wanted_models[3] = horns;
    ch.transform = make_transform(80, 1, 2);
    std::vector<FakeCharacter*> chars{&ch};
    const double far_away[3] = {};
    kss::Runtime rt(0);  // no time for any solver
    uint64_t step = 0;
    const auto frame = [&](bool stage1 = true) {
        tick_frame(scene, mgr, game, rt, snap, chars, ++step, 16'666'667, true, 1, far_away, stage1);
        std::array<kop::Joint, 106> out{};
        if (const uint32_t pose = rt.pose_handle(60, 90)) CHECK(scene.read_pose_locals(pose, out.data(), 106));
        return out;
    };
    const auto same = [](const kop::Joint& a, const kop::Joint& b) { return std::memcmp(&a, &b, sizeof a) == 0; };
    const kss::SlotKey ear_slot{kss::SlotKind::GameSlot, 1}, horn_slot{kss::SlotKind::GameSlot, 3};
    for (int i = 0; i < 3; ++i) (void)frame();
    CHECK(rt.slot_state(60, ear_slot) == kss::SlotState::Switched && rt.slot_state(60, horn_slot) == kss::SlotState::Switched);
    const uint32_t pose = rt.pose_handle(60, 90);
    CHECK(pose != 0 && rt.pose_dep_count(pose) == 2);  // two slots, one pose
    auto now = frame();
    for (uint32_t i = 0; i < 4; ++i) CHECK(same(now[102 + i], file->bodies[0].rest[i]));  // nothing set: the rest, bit for bit
    uint64_t submits = rt.stats().pose_submits;
    for (int i = 0; i < 5; ++i) (void)frame();
    CHECK(rt.stats().pose_submits == submits + 5 && rt.stats().solver_steps == 0 && rt.stats().solver_skips_budget == 0 &&
          rt.stats().solver_skips_distant == 0 && rt.stats().cached_styles == 0);  // once a visit, near or far
    CHECK(game.published_flags == file->set.bone_flags.data());                    // for the matrices
    kop::OwnPoseRef ref{};
    uint32_t count = 0;
    CHECK(rt.own_poses(60, &ref, 1, &count) && count == 1 && ref.flags == file->set.bone_flags.data());

    // The character's own shape: on bones that may be adjusted, of two rows for one bone the later. Whether stage 1 ran or not.
    kop::ShapeRow row{90, 102, 0, {0, 0, 0, 1}, {0, 0.02f, 0}, {1.5f, 1.5f, 1.5f}}, first = row, fixed = row, other = row;
    first.offset[1] = 9;
    fixed.joint = 105;
    other.set = 91;
    CHECK(table.shapes(7, 60, {first, row, fixed, other}));
    const auto shaped = frame(), again = frame(false);
    CHECK(std::fabs(shaped[102].place[1] - (file->set.rest[0].place[1] + 0.02f)) < 1e-6f && shaped[102].size[0] == 1.5f);
    CHECK(same(shaped[103], file->set.rest[1]) && same(shaped[105], file->set.rest[3]));
    CHECK(std::memcmp(&shaped[102], &again[102], 4 * sizeof(kop::Joint)) == 0);
    KilnOwnBonesDrawn drawn{};
    drawn.size = sizeof drawn;
    CHECK(rt.drawn(60, 90, 103, game.rest.parents, &drawn));  // under the head, 1.5 times as far from its parent as at rest
    KilnOwnBonesDrawn base = drawn;
    CHECK(rt.drawn(60, 90, 102, game.rest.parents, &base));
    CHECK(std::fabs(drawn.position[1] - base.position[1] + 0.09 * 1.5) < 1e-4 && drawn.local_scale[0] == 1.f && base.local_scale[0] == 1.5f);

    // A slot hidden by armour while the other shows, and back: the same pose all the time, and no jump in it.
    ch.wanted_hide = 1u << 1;
    for (int i = 0; i < 3; ++i) CHECK(same(frame()[102], shaped[102]));
    CHECK(rt.pose_handle(60, 90) == pose && rt.pose_dep_count(pose) == 2);
    CHECK(scene.live_inst(rt.companion_handle(60, ear_slot))->views == 0 && scene.live_inst(rt.companion_handle(60, horn_slot))->views != 0);
    ch.wanted_hide = 0;
    CHECK(same(frame()[102], shaped[102]) && rt.pose_handle(60, 90) == pose);
    CHECK(rt.slot_state(60, ear_slot) == kss::SlotState::Switched);
    submits = rt.stats().pose_submits;
    ch.wanted_hide = (1u << 1) | (1u << 3);
    (void)frame();
    const int builds = game.builds;
    for (int i = 0; i < 5; ++i) (void)frame();
    CHECK(rt.stats().pose_submits == submits && game.builds == builds);  // both hidden: nothing is made, in neither stage
    ch.wanted_hide = 0;
    CHECK(same(frame()[102], shaped[102]) && rt.slot_state(60, ear_slot) == kss::SlotState::Switched && game.builds == builds + 1);

    // Another body: the female rest under the same shape, in the same pose.
    ch.wanted_blend = kpl::kFemale;
    (void)frame();
    now = frame();
    CHECK(rt.slot_state(60, ear_slot) == kss::SlotState::Switched);
    CHECK(std::fabs(now[102].turn[0] - file->bodies[1].rest[0].turn[0]) < 1e-6f && now[102].turn[0] != shaped[102].turn[0] &&
          now[102].size[0] == 1.5f);
    ch.wanted_blend = 0;
    CHECK(table.shapes(7, 60, {}));

    // Proportions: the places of the bones that follow, under the head all three ways alike. Whether stage 1 ran or not.
    game.sizes[60].set(17, 1.25f, 1.25f);
    (void)frame();
    const auto wide = frame(), wide_again = frame(false);
    for (uint32_t i = 0; i < 4; ++i)
        for (int k = 0; k < 3; ++k)
            CHECK(std::fabs(wide[102 + i].place[k] - file->set.rest[i].place[k] * (i == 3 ? 1.f : 1.25f)) < 1e-6f);
    CHECK(std::memcmp(&wide[102], &wide_again[102], 4 * sizeof(kop::Joint)) == 0);
    game.sizes.clear();
    CHECK(same(frame()[102], file->set.rest[0]));

    // What no solver reads may be as large or as small as the game draws; what isn't a number shows the resting model.
    kop::ShapeRow large = row;
    large.scale[0] = 300.f;
    CHECK(table.shapes(7, 60, {large}) && frame()[102].size[0] == 300.f && rt.slot_state(60, ear_slot) == kss::SlotState::Switched);
    CHECK(table.shapes(7, 60, {}));
    file->bodies[0].rest[1].place[0] = std::nanf("");
    (void)frame();
    CHECK(rt.companion_handle(60, ear_slot) == 0 && scene.live_inst(ch.eq.handles[1])->views == kss::kAllViews);
    file->bodies[0].rest[1] = file->set.rest[1];
    (void)frame();
    (void)frame();
    CHECK(rt.slot_state(60, ear_slot) == kss::SlotState::Switched);

    // The set goes: resting models, no pose left.
    routes.retire(1);
    routes.rebuild([](const kpl::Guid&) { return kss::SourceOwner{}; },
                   [](const kpl::Guid&, const kop::Uuid&, uint32_t) { return kss::CompanionCheck::Ready; });
    tick_frame(scene, mgr, game, rt, routes.snapshot(), chars, ++step);
    CHECK(rt.stats().live_poses == 0 && rt.stats().live_companions == 0 && scene.release_with_links_errors == 0);
    CHECK(scene.live_inst(ch.eq.handles[1])->views == kss::kAllViews);
}

// =========================================================================
// Test 9c: Springs (KRG1), the last layer before the strands, in the world
// =========================================================================

// One character with one set on two slots, walking along x.
struct Walker {
    std::shared_ptr<kst::File> file;
    uint32_t own, set;
    kpl::Guid ears = make_guid(3101), ears_worn = make_guid(3201), horns = make_guid(3102), horns_worn = make_guid(3202);
    kss::RouteTable routes;
    std::shared_ptr<const kss::RouteSnapshot> snap;
    kop::Table table;
    FakeModelManager mgr;
    std::unique_ptr<FakeScene> scene = std::make_unique<FakeScene>(1);
    FakeGame game;
    FakeCharacter ch{60, game.rest};
    std::vector<FakeCharacter*> chars{&ch};
    kss::Runtime rt;
    uint64_t step = 0;
    double x = 40;
    float yaw = 0;
    double player_at[3] = {40, 1, 2};
    std::vector<kss::LogMessage> logs;
    std::vector<kop::Joint> pose;  // the last frame's

    // a step of a ksp::Motion of the test's own, on the same pose, for comparison
    std::unique_ptr<ksp::Motion> beside;
    std::vector<kop::SpringTuning> tunings;  // its springs', none: as cooked
    ksm::Scratch scratch;

    explicit Walker(std::shared_ptr<kst::File> f, int64_t budget_us = ksm::kBudgetLimitUs)
        : file(std::move(f)), own(file->own()), set(file->set.number), rt(budget_us) {
        for (const auto& [a, b] : {std::pair{ears, ears_worn}, std::pair{horns, horns_worn}}) {
            kst::Route r{};
            a.put(r.source.data()), b.put(r.companion.data());
            file->routes.push_back(r);
        }
        load();
        game.scene = scene.get();
        game.models = &mgr;
        game.kop_table = &table;
        game.parents.assign(game.rest.parents, game.rest.parents + kop::kGameJoints);
        uint64_t skeleton = 0;
        std::memcpy(&skeleton, file->set.skeleton.data(), 8);
        game.skeleton_own_counts[static_cast<uint32_t>(skeleton)] = own;
        ch.wanted_models[1] = ears;
        ch.wanted_models[3] = horns;
    }
    void load() {
        routes.set_sets(1, {{set, 0, "m:ears", "m", file}});
        routes.rebuild([](const kpl::Guid&) { return kss::SourceOwner{kss::SourceOwnerKind::Game, ""}; },
                       [](const kpl::Guid&, const kop::Uuid&, uint32_t) { return kss::CompanionCheck::Ready; });
        snap = routes.snapshot();
    }
    bool shown() const {
        return rt.slot_state(60, {kss::SlotKind::GameSlot, 1}) == kss::SlotState::Switched &&
               rt.slot_state(60, {kss::SlotKind::GameSlot, 3}) == kss::SlotState::Switched;
    }
    // One picture at `speed` metres a second.
    const std::vector<kop::Joint>& walk(double speed, int64_t dt_ns = 16'666'667) {
        x += speed * static_cast<double>(dt_ns) * 1e-9;
        ch.transform = make_transform(x, 1, 2, yaw);
        tick_frame(*scene, mgr, game, rt, snap, chars, ++step, dt_ns, true, 1, player_at, true, &logs);
        pose.assign(102 + own, {});
        if (const uint32_t h = rt.pose_handle(60, set)) CHECK(scene->read_pose_locals(h, pose.data(), 102 + own));
        return pose;
    }
    // The springs' bones as a motion of its own makes them out of `layers` (own joints of layers 1 to 5) at the same place.
    std::vector<kop::Joint> reckon(const std::vector<kop::Joint>& layers, const float* shape_sizes = nullptr, const float* thickness = nullptr,
                                   float strength = 1, int64_t dt_ns = 16'666'667) {
        if (!beside) {
            const char* why = nullptr;
            beside = std::make_unique<ksp::Motion>(ksp::Style::make(*file, game.rest.parents, false, &why));
            CHECK(beside->valid() && scratch.reserve(beside->style()->workspace_bytes()));
        }
        std::vector<kop::Joint> full = ch.graph_102;
        full.insert(full.end(), layers.begin(), layers.end());
        ksp::Frame f{};
        f.seconds = static_cast<double>(dt_ns) * 1e-9;
        f.pose = full.data(), f.count = static_cast<uint32_t>(full.size());
        for (int i = 0; i < 3; ++i) f.world.at[i] = static_cast<double>(ch.transform.xyz[i]) / 4294967296.0;
        const auto& t = ch.transform;
        f.world.turn[0] = t.turn.x, f.world.turn[1] = t.turn.y, f.world.turn[2] = t.turn.z, f.world.turn[3] = t.turn.w;
        f.world.size[0] = t.scale.x, f.world.size[1] = t.scale.y, f.world.size[2] = t.scale.z;
        f.strength = strength, f.shape_sizes = shape_sizes, f.thickness = thickness;
        f.tunings = tunings.empty() ? nullptr : tunings.data();
        CHECK(beside->step(f, full.data() + 102, scratch));
        return {full.begin() + 102, full.end()};
    }
    float off(uint32_t joint, int axis = 0) const { return pose[joint].place[axis] - file->bodies[0].rest[joint - 102].place[axis]; }
};

void test_springs() {
    const auto same = [](const kop::Joint& a, const kop::Joint& b) { return std::memcmp(&a, &b, sizeof a) == 0; };
    // An ear on the head, a bone after it at rest, one on a spring again, and a last one at rest.
    const auto ears = [] {
        auto f = std::const_pointer_cast<kst::File>(make_strand_file(95, "m:ears", 95, {}));
        make_rig(*f, kop::kFollows | kop::kAdjustable);
        f->bodies[0].springs = {spring_on(102), spring_on(104)};
        f->bodies[0].springs[0].settings.tilt = 2, f->bodies[0].springs[0].settings.squash = 0.1f;
        f->bodies[0].springs[1].scale_with_bone_size = true;
        f->bodies[1].springs = {spring_on(102)};
        f->bodies[1].springs[0].settings.omega = 30;
        return f;
    };
    {
        Walker w(ears());
        const std::vector<kop::Joint> rest = w.file->bodies[0].rest;
        w.game.have_player_rest = false;  // only strands wait for it
        for (int i = 0; i < 5; ++i) (void)w.walk(0), (void)w.reckon(rest);
        CHECK(w.shown());
        for (uint32_t i = 0; i < 4; ++i) CHECK(same(w.pose[102 + i], rest[i]));  // standing: the rest, bit for bit

        // Off, on at a steady pace, and to a stop: exactly as the motion beside it, once a visit for two slots.
        uint64_t steps = w.rt.stats().spring_steps;
        float behind = 0, ahead = 0;
        const auto as_reckoned = [&](double speed) {
            (void)w.walk(speed);
            const auto want = w.reckon(rest);
            for (uint32_t i = 0; i < 4; ++i) CHECK(same(w.pose[102 + i], want[i]));
            CHECK(same(w.pose[103], rest[1]) && same(w.pose[105], rest[3]));  // bones without a spring
        };
        for (int i = 0; i < 150; ++i) as_reckoned(3), behind = std::min(behind, w.off(102));
        CHECK(behind < -0.03f && std::fabs(w.off(102)) < 1e-5f && std::fabs(w.off(104)) < 1e-5f);
        for (int i = 0; i < 12; ++i) as_reckoned(0), ahead = std::max(ahead, w.off(102));
        CHECK(ahead > 0.03f && w.pose[102].turn[2] != 0);
        CHECK(w.rt.stats().spring_steps == steps + 162 && w.rt.stats().solver_steps == 0);
        KilnOwnBonesDrawn drawn{};
        CHECK(w.rt.drawn(60, 95, 102, w.game.rest.parents, &drawn));  // what is drawn is what mods are told
        CHECK(std::fabs(drawn.position[0] - (w.x + w.off(102))) < 1e-4 && drawn.local_position[0] == w.pose[102].place[0]);

        // One slot under armour: the other goes on as if nothing were. Both: no step, and back without a kick.
        w.ch.wanted_hide = 1u << 1;
        for (int i = 0; i < 40; ++i) as_reckoned(i < 20 ? 2 : 0);
        w.ch.wanted_hide = (1u << 1) | (1u << 3);
        steps = w.rt.stats().spring_steps;
        for (int i = 0; i < 30; ++i) (void)w.walk(4);
        CHECK(w.rt.stats().spring_steps == steps);
        w.ch.wanted_hide = 0;
        float most = 0;
        const auto steady = [&](double speed, int frames) {
            most = 0;
            for (int i = 0; i < frames; ++i) {
                (void)w.walk(speed);
                for (int a = 0; a < 3; ++a) most = std::max({most, std::fabs(w.off(102, a)), std::fabs(w.off(104, a))});
            }
            return most;
        };
        CHECK(steady(4, 30) < 1e-5f && w.shown() && w.rt.stats().spring_steps == steps + 30);

        // Strength 0: bones at rest soon, and then no step. More than 0 again in the middle of a run: from rest. Twice as far at 2.
        CHECK(w.table.set_spring_strength(7, 95, 0));
        (void)steady(4, 12);
        steps = w.rt.stats().spring_steps;
        CHECK(steady(4, 10) == 0 && steady(0, 10) == 0 && steady(4, 10) == 0 && w.rt.stats().spring_steps == steps);
        CHECK(w.table.set_spring_strength(7, 95, 1) && steady(4, 30) < 1e-5f && w.rt.stats().spring_steps == steps + 30);
        CHECK(steady(0, 60) > 0.03f);
        const auto swing = [&](double speed) {  // of the first spring alone: what hangs on it is moved by its tilt too
            float m = 0;
            for (int i = 0; i < 60; ++i) (void)w.walk(speed), m = std::max(m, std::fabs(w.off(102)));
            return m;
        };
        CHECK(w.table.set_spring_strength(7, 0, 0.5f));  // everybody's sets
        (void)swing(0);
        const float half = swing(1);
        CHECK(w.table.set_spring_strength(7, 0, 1));
        (void)swing(1);
        const float whole = swing(0);
        CHECK(half > 0.01f && std::fabs(whole - 2 * half) < 1e-4f);

        // How mods tune them, for the set and for one bone: as the motion beside it with the same factors, while the character runs.
        const auto tuned = [&](std::vector<kop::TuningRow> rows, float first, float second) {
            CHECK(w.table.tune_springs(8, 95, std::move(rows)));
            for (int i = 0; i < 300; ++i) (void)w.walk(0);  // until the last swing has ended, bit for bit
            w.beside.reset();
            w.tunings = {{.stiffness = first}, {.stiffness = second}};
            for (int i = 0; i < 3; ++i) (void)w.walk(0), (void)w.reckon(rest);
            for (int i = 0; i < 30; ++i) {
                (void)w.walk(i < 15 ? 2 : 0);
                const auto want = w.reckon(rest);
                CHECK(same(w.pose[102], want[0]) && same(w.pose[104], want[2]));
            }
            w.tunings.clear();
        };
        tuned({{0, 0, {.stiffness = 2.f}}}, 2, 2);
        tuned({{0, 0, {.stiffness = 2.f}}, {104, 0, {.stiffness = 0.25f}}}, 2, 0.5f);
        tuned({}, 1, 1);
        CHECK(w.table.tune_springs(8, 96, {{0, 0, {.stiffness = 2.f}}}));  // another set's
        tuned({}, 1, 1);
        CHECK(w.table.tune_springs(8, 95, {{0, 0, {.stiffness = 2.f}}}));
        w.table.retire(8);  // with its owner
        for (int i = 0; i < 300; ++i) (void)w.walk(0);
        w.beside.reset();
        for (int i = 0; i < 3; ++i) (void)w.walk(0), (void)w.reckon(rest);

        // Put elsewhere, 2 m off, with the game's word for it; the same without it is a run at 120 m/s.
        w.ch.teleport = true;
        w.x += 2;
        CHECK(steady(0, 1) < 1e-6f);
        w.ch.teleport = false;
        CHECK(steady(0, 20) < 1e-6f);
        w.x += 2;
        CHECK(steady(0, 20) < 1e-6f);

        // Slower pictures keep their time, a long pause starts from rest.
        for (int i = 0; i < 30; ++i) (void)w.walk(0);
        w.beside.reset();
        for (int i = 0; i < 3; ++i) (void)w.walk(0), (void)w.reckon(rest);
        for (int64_t ms : {30, 7, 50, 16, 90, 33, 12}) {
            (void)w.walk(2.5, ms * 1'000'000);
            const auto want = w.reckon(rest, nullptr, nullptr, 1, ms * 1'000'000);
            CHECK(same(w.pose[102], want[0]) && same(w.pose[104], want[2]));
        }
        (void)w.walk(6, 400'000'000);
        CHECK(std::fabs(w.off(102)) < 1e-6f);
    }
    {
        // The shape and the proportions move a bone and are no movement, also when a mod sets them between the two stages.
        Walker w(ears());
        std::vector<kop::Joint> rest = w.file->bodies[0].rest;
        for (int i = 0; i < 5; ++i) (void)w.walk(0);
        const kop::ShapeRow slider{95, 102, 0, {0, 0, 0, 1}, {0.04f, 0.03f, 0}, {1, 1, 1}};
        const auto stays = [&](float dx, float dy, double wide = 1) {
            for (int i = 0; i < 20; ++i) {
                (void)w.walk(0);
                if (i < 1) continue;  // the change itself may show a picture later
                CHECK(std::fabs(w.pose[102].place[0] - (rest[0].place[0] + dx)) < 1e-6f &&
                      std::fabs(w.pose[102].place[1] - float((rest[0].place[1] + dy) * wide)) < 1e-6f);
                CHECK(std::fabs(w.pose[104].place[1] - float(rest[2].place[1] * wide)) < 1e-6f);
            }
        };
        CHECK(w.table.shapes(7, 60, {slider}));
        stays(0.04f, 0.03f);
        w.game.between_stages = [&] { CHECK(w.table.shapes(7, 60, {})); };
        stays(0, 0);
        w.game.between_stages = [&] { CHECK(w.table.shapes(7, 60, {slider})); };
        stays(0.04f, 0.03f);
        CHECK(w.table.shapes(7, 60, {}));
        stays(0, 0);
        w.game.sizes[60].set(17, 1.25f, 1.25f);
        stays(0, 0, 1.25);
        w.game.between_stages = [&] { w.game.sizes.clear(); };
        stays(0, 0);

        // scaleWithBoneSize takes the shape's scale and the thickness, as the motion beside it is given them.
        const kop::ShapeRow large{95, 104, 0, {0, 0, 0, 1}, {0, 0, 0}, {2, 1, 1}};
        CHECK(w.table.shapes(7, 60, {large}));
        auto& thick = w.game.entity_thick[60];
        thick.fill(1);
        thick[17] = 1.5f;
        const float shape[12] = {1, 1, 1, 1, 1, 1, 2, 1, 1, 1, 1, 1};
        rest[2].size[0] = 2;
        for (int i = 0; i < 6; ++i) (void)w.walk(0), (void)w.reckon(rest, shape, thick.data());
        float most = 0;
        for (int i = 0; i < 30; ++i) {
            (void)w.walk(3);
            const auto want = w.reckon(rest, shape, thick.data());
            CHECK(same(w.pose[102], want[0]) && same(w.pose[104], want[2]));
            most = std::max(most, std::fabs(w.off(104)));
        }
        CHECK(most > 0.055f);  // past what an unsized one may do
    }
    {
        // Another body, another set file and another world: from rest at any speed, with what the new one has.
        Walker w(ears());
        for (int i = 0; i < 60; ++i) (void)w.walk(5);
        const auto rests = [&](const kst::Body& body, int frames) {
            for (int i = 0; i < frames; ++i) {
                (void)w.walk(5);
                if (!w.shown()) continue;
                for (int a = 0; a < 3; ++a) CHECK(std::fabs(w.pose[102].place[a] - body.rest[0].place[a]) < 1e-5f);
            }
            CHECK(w.shown());
        };
        const auto stop = [&] {  // how far it swings
            float most = 0;
            for (int i = 0; i < 40; ++i) (void)w.walk(0), most = std::max(most, std::fabs(w.off(102)));
            for (int i = 0; i < 40; ++i) (void)w.walk(0);
            return most;
        };
        rests(w.file->bodies[0], 5);
        w.ch.wanted_blend = kpl::kFemale;
        rests(w.file->bodies[1], 30);
        w.x += 0.5;
        CHECK(stop() > 0.02f);
        for (int i = 0; i < 90; ++i) (void)w.walk(5);
        w.ch.wanted_blend = 0;
        rests(w.file->bodies[0], 30);
        auto stiff = std::make_shared<kst::File>(*w.file);
        stiff->bodies[0].springs = {spring_on(102)};
        stiff->bodies[0].springs[0].settings.max_offset = {0.01f, 0.01f, 0.01f};
        w.file = stiff;
        w.load();
        rests(w.file->bodies[0], 30);
        CHECK(std::fabs(stop() - 0.01f) < 1e-5f);
        for (int i = 0; i < 90; ++i) (void)w.walk(5);
        w.scene->alive = false;
        auto next = std::make_unique<FakeScene>(2);
        w.game.scene = next.get();
        std::swap(w.scene, next);
        w.ch.eq = {};
        rests(w.file->bodies[0], 30);
    }
    {
        // Until somebody has said how the player's joints hang together the bones rest; then they swing.
        Walker w(ears());
        w.game.parents.clear();
        for (int i = 0; i < 20; ++i) (void)w.walk(i < 10 ? 0 : 3);
        CHECK(w.shown() && w.rt.stats().spring_steps == 0 && same(w.pose[102], w.file->bodies[0].rest[0]));
        w.game.parents.assign(w.game.rest.parents, w.game.rest.parents + kop::kGameJoints);
        for (int i = 0; i < 5; ++i) (void)w.walk(3);
        (void)w.walk(0), (void)w.walk(0);
        CHECK(w.rt.stats().spring_steps == 7 && w.off(102) > 0.01f && w.logs.empty());

        // Wind takes a bone along that has drag.
        auto light = ears();
        light->bodies[0].springs[0].settings.drag = 5, light->bodies[0].springs[0].settings.wind = 1;
        Walker blown(light);
        blown.game.wind[2] = 4;
        float most = 0;
        for (int i = 0; i < 120; ++i) (void)blown.walk(0), most = std::max(most, blown.off(102, 2));
        CHECK(most > 0.01f && std::fabs(blown.off(102, 0)) < 1e-3f && same(blown.pose[104], light->bodies[0].rest[2]));

        // Springs nobody can use: said once, and the bones rest.
        auto wrong = ears();
        wrong->bodies[0].springs[0].settings.omega = 0;
        Walker r(wrong);
        for (int i = 0; i < 20; ++i) (void)r.walk(i < 10 ? 0 : 3);
        CHECK(r.shown() && r.rt.stats().spring_steps == 0 && same(r.pose[102], wrong->bodies[0].rest[0]));
        CHECK(r.logs.size() == 1 && r.logs[0].text.find("springs: bone set m:ears") == 0 && r.logs[0].text.find("stiffness") != std::string::npos);
    }
    for (bool far : {false, true}) {
        // A set with both: a strand (103 to 106) hangs on a spring's bone. The spring steps on every visit, also on those the
        // strand sits out, and the strand steps on where the spring has put the bone.
        auto f = std::const_pointer_cast<kst::File>(make_strand_file(96, "m:tail", 96, {}, false, 5));
        f->has_rig = true;
        f->rig_version = kst::kRigVersion;
        f->spring_solver_version = kst::kSpringSolverVersion;
        f->set.bone_flags.assign(5, 0);
        f->bodies[0].strands[0].root_joint = 103;
        f->bodies[0].springs = {spring_on(102)};
        Walker w(f);
        if (far) w.player_at[0] = 5000;
        const std::vector<kop::Joint> rest = f->bodies[0].rest;
        for (int i = 0; i < 8; ++i) (void)w.walk(0), (void)w.reckon(rest);
        CHECK(w.shown());
        float most = 0, swung = 0;
        for (int i = 0; i < 90; ++i) {
            (void)w.walk(i < 30 || i >= 60 ? 0 : 4);
            CHECK(same(w.pose[102], w.reckon(rest)[0]));
            most = std::max(most, std::fabs(w.off(102)));
            swung = std::max(swung, 1 - std::fabs(w.pose[103].turn[3]));
        }
        CHECK(most > 0.03f && swung > 1e-4f && w.rt.stats().spring_steps >= 90);
        CHECK((w.rt.stats().solver_skips_distant > 20) == far && w.rt.stats().solver_steps > 40);
        // The strands hold a jump until they have time; the springs' is over with their next step.
        w.ch.teleport = true;
        w.x += 1;
        (void)w.walk(0);
        w.ch.teleport = false;
        for (int i = 0; i < 20; ++i) CHECK(std::fabs((w.walk(0), w.off(102))) < 1e-6f);
    }
    // Armour over a set with strands: its joints are made in neither stage, and it is back on the first visit that shows it.
    {
        Walker hair(std::const_pointer_cast<kst::File>(make_strand_file(98, "m:hair", 98, {}, false)));
        for (int i = 0; i < 10; ++i) (void)hair.walk(1);
        CHECK(hair.shown());
        hair.ch.wanted_hide = (1u << 1) | (1u << 3);
        (void)hair.walk(1);
        const int builds = hair.game.builds;
        for (int i = 0; i < 10; ++i) (void)hair.walk(1);
        CHECK(hair.game.builds == builds);
        hair.ch.wanted_hide = 0;
        const uint64_t solved = hair.rt.stats().solver_steps;
        (void)hair.walk(1);
        CHECK(hair.shown() && hair.rt.stats().solver_steps == solved + 1);
    }
    // A set with strands and no springs asks for none.
    Walker plain(std::const_pointer_cast<kst::File>(make_strand_file(97, "m:hair", 97, {}, false)));
    plain.game.between_stages = [] { CHECK(!"asked for the springs' strength"); };
    for (int i = 0; i < 20; ++i) (void)plain.walk(3);
    CHECK(plain.shown() && plain.rt.stats().spring_steps == 0 && plain.rt.stats().solver_steps > 10);
}

// =========================================================================
// Test 10: Concurrency (TSan): RouteTable + Runtime::own_poses / drawn / needs_pose_prepare racing Stage 1 & Stage 2
// =========================================================================
void test_threads() {
    const kpl::Guid src = make_guid(1701), comp = make_guid(1801);
    auto file = make_strand_file(80, "m:race", 80, {{src, comp}});
    kss::RouteTable routes;
    routes.set_sets(1, {{80, 0, "m:race", "m", file}});
    routes.rebuild([](const kpl::Guid&) { return kss::SourceOwner{kss::SourceOwnerKind::Game, ""}; },
                   [](const kpl::Guid&, const kop::Uuid&, uint32_t) { return kss::CompanionCheck::Ready; });

    FakeModelManager mgr;
    FakeScene scene(1);
    FakeGame game;
    game.scene = &scene;
    game.models = &mgr;
    game.skeleton_own_counts[80] = 4;

    FakeCharacter ch(50, game.rest);
    ch.wanted_models[1] = src;
    std::vector<FakeCharacter*> chars{&ch};

    kss::Runtime rt;
    std::atomic<bool> stop{false};

    std::thread reader([&] {
        kop::OwnPoseRef refs[4]{};
        KilnOwnBonesDrawn d{};
        d.size = sizeof d;
        while (!stop.load(std::memory_order_acquire)) {
            uint32_t n = 0;
            (void)rt.own_poses(50, refs, 4, &n);
            (void)rt.drawn(50, 80, 102, game.rest.parents, &d);
            (void)rt.needs_pose_prepare(50);
            (void)rt.active();
            (void)rt.pose_stage_wanted();
            auto s = routes.snapshot();
            if (s) (void)s->find(src);
            std::this_thread::yield();
        }
    });

    std::thread writer([&] {
        for (int i = 0; i < 60 && !stop.load(std::memory_order_acquire); ++i) {
            if (i % 15 == 0) {
                routes.set_sets(1, {{80, 0, "m:race", "m", file}});
                routes.rebuild([](const kpl::Guid&) { return kss::SourceOwner{kss::SourceOwnerKind::Game, ""}; },
                               [](const kpl::Guid&, const kop::Uuid&, uint32_t) { return kss::CompanionCheck::Ready; });
            }
            std::this_thread::yield();
        }
    });

    for (uint64_t step = 1; step <= 120; ++step) {
        ch.transform = make_transform(10.0 + 0.05 * step, 2.0, 5.0);
        tick_frame(scene, mgr, game, rt, routes.snapshot(), chars, step);
    }

    stop.store(true, std::memory_order_release);
    reader.join();
    writer.join();

    rt.emergency_recover(game, scene.session, reinterpret_cast<uintptr_t>(&scene));
    CHECK(scene.release_with_links_errors == 0 && scene.cycle_errors == 0 && scene.gone_scene_calls == 0);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--threads-only") == 0) {
        test_threads();
    } else {
        test_routes_and_conflicts();
        test_slow_failed_refused_and_late_pose();
        test_appearance_hat_hood_hidden_first_person_and_variants();
        test_same_guid_new_pose_barber_female_size_teleport_and_drawn();
        test_time_slices_budget_and_multi();
        test_equipment_clock();
        test_placed_parts_with_strands();
        test_reload_despawn_world_change_and_pre_recovery();
        test_fault_in_every_call();
        test_stale_stage_and_handles();
        test_many_slices_and_skipped_teleport();
        test_zero_cost_and_legacy_regression();
        test_threads();
        test_sets_without_strands();
        test_springs();
        g_rig = true;
        for (bool springs : {false, true}) {
            g_springs = springs;
            test_slow_failed_refused_and_late_pose();
            test_appearance_hat_hood_hidden_first_person_and_variants();
            test_same_guid_new_pose_barber_female_size_teleport_and_drawn();
            test_placed_parts_with_strands();
            test_reload_despawn_world_change_and_pre_recovery();
            test_fault_in_every_call();
            test_stale_stage_and_handles();
            test_many_slices_and_skipped_teleport();
            test_threads();
        }
    }
    if (g_fail) {
        std::fprintf(stderr, "strand_slots_test: %d failure(s) out of %d checks\n", g_fail, g_checks);
        return 1;
    }
    std::printf("strand_slots_test: PASS (%d checks)\n", g_checks);
    return 0;
}
