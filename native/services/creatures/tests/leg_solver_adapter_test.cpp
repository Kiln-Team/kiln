// SPDX-License-Identifier: MIT
// Both real observers over private memory. The first stack disappears before the ray job.
#include <cassert>
#include <cstdio>
#include <thread>
#include "../leg_solver.cpp"
#include "game_functions/queries.g.h"
#include "game_functions/world.g.h"

namespace kcr {
const KilnApi* g_api = nullptr;
KilnOwner g_owner = 1;
std::atomic<int> said_runs{}, said_why{};
void logf(int, const char* format, ...) {
    const std::string_view text = format;
    if (text.starts_with("planned legs run on")) ++said_runs;
    if (text.starts_with("planned legs on")) ++said_why;
}
std::string guid_text(const uint8_t*) { return "guid"; }
bool seh_type_by_hash(uint32_t hash, uintptr_t* out) {
    *out = 1;
    return hash == fnv1a("keen::anim_graph::runtime_graph::AnimationNodeType");
}
bool enum_value(uintptr_t type, std::string_view name, int64_t* out) {
    *out = 62;
    return type == 1 && name == "GenericFeetIKSolver";
}
bool seh_read(const void* p, void* out, size_t n) { std::memcpy(out, p, n); return true; }
bool seh_write(void* p, const void* in, size_t n) { std::memcpy(p, in, n); return true; }
}  // namespace kcr

namespace {
using namespace kcr::legs;
template<class T> uintptr_t address(T* p) { return reinterpret_cast<uintptr_t>(p); }
template<class T> void put(uint8_t* p, T value) { std::memcpy(p, &value, sizeof value); }
struct Map {
    uint64_t* bits;
    uint64_t cap;
    KilnEntity* keys;
    uintptr_t* values;
};
struct Record { uint8_t pad[16]; KilnEntity entity; Guid* guid; };
Map world_map{};
Guid guid{1, 2, 7}, other{1, 2, 8};
constexpr uint32_t solver = 23, off = 91;
constexpr uint64_t owner = 51;

void initialize() {
    static KilnApi api{};
    kcr::g_api = &api;
    api.size = sizeof api;
    api.world = [](uint32_t) { return address(&world_map); };
    api.service = [](KilnStr, uint32_t) -> const void* { return nullptr; };
    api.build_info = [](KilnBuildInfo* b) -> KilnResult { b->verified = true; return KILN_OK; };
    api.feature = [](KilnStr) { return true; };
    api.unsubscribe = [](KilnHandle) -> KilnResult { return KILN_OK; };
    api.constant = [](KilnStr name, int64_t* v) -> KilnResult {
        static const std::map<std::string_view, int64_t> fields{
            {"queries/ray.physics", 8}, {"queries/ray.lock", 16}, {"queries/ray.scene", 8},
            {"world.storage", 0}, {"creatures/storage.entity_map", 0}, {"creatures/map.cap", 8},
            {"creatures/map.values", 24}, {"spawn/record.template", offsetof(Record, guid)}, {"anim/map.bits", 0},
            {"anim/map.cap", 8}, {"anim/map.keys", 16}, {"anim/map.values", 24}, {"anim/map.count", 32},
            {"anim/instance.kind", 0xfc4}, {"anim/instance.client_kind", 1}, {"anim/instance.entity", 0xfb0},
            {"anim/foot.enabled", 0x54}, {"anim/foot.time", 0x1b8}, {"anim/foot.ids", 0x318}, {"anim/foot.state", 17},
            {"anim/instance.two_pass", 0x508}, {"anim/instance.pose", 0x5e0}, {"anim/stack.buffer", 0x18},
            {"anim/stack.depth", 0x30}, {"anim/stack.joints", 0x38}, {"anim/stack.frame", 0x28},
            {"anim/hierarchy.count", 0x30}, {"anim/hierarchy.parents", 0x18}, {"anim/legs.body", 0x3d8},
            {"anim/legs.chains", 0x440}, {"anim/legs.hash", 0xcc}, {"anim/legs.stride", 0xd0},
            {"anim/legs.weight", 0x50}, {"anim/legs.numbers", 0x1c0}, {"anim/legs.graph", 0x560},
            {"anim/legs.rig", 0x588}, {"anim/legs.mixed", 0x630}, {"anim/instance.nodes", 0x4b0},
            {"anim/instance.states", 16}, {"anim/instance.updates", 0x420}, {"anim/nodeval.def", 8},
            {"anim/nodeval.state", 12}, {"anim/node.stamp", 4}, {"anim/node.type", 4},
            {"anim/graph.nodes", 0x9c}, {"anim/graph.node_count", 0xa0}
        };
        *v = fields.at(kcr::sv(name));
        return KILN_OK;
    };
    assert(resolve_fields(build));
    mapped = true;
    sample_hook = gf::Subscription{nullptr, 1};
    commit_hook = gf::Subscription{nullptr, 2};
}
KilnResult install(uint64_t who = owner) {
    LegRow l{3, 2, 0, 0, 0, 0, 0, 2, 40, 0.06f, 0.45f, 260, 0.12f, 0.10f, 24, 14, 0.85f};
    Link links[3]{{1, {}}, {2, {{-1,0,0}, -125, 0, -1}}, {3, {}}};
    Quat rest[4]{};
    return set(who, &guid, solver, 123, &l, 1, links, 3, rest, 4, &off, 1);
}
// Register through the actual private table. One leg inherits every walker default,
// the other overrides them independently, including a legal explicit zero.
void tuning_rows() {
    constexpr LiveTuning defaults{};
    const auto* table = static_cast<const Table*>(kcr::leg_solver_table());
    assert(table->header.version == 2 && table->header.size == sizeof(Table) && table->row_size == sizeof(LegRow));
    assert(table->default_lift == defaults.lift_threshold_m && table->default_land == defaults.land_threshold_m);
    const LegRow base{2, 1, 0, 0, 0, 0, 0, 2, 40, 0.06f, 0.45f, 260, 0.12f, 0.10f, 24, 14, 0.85f};
    LegRow rows[2]{base, base};
    Link links[4]{{1, {}}, {2, {}}, {3, {}}, {4, {}}};
    Quat rest[5]{};
    const auto submit = [&] { return table->set(owner, &guid, solver, 0, rows, 2, links, 4, rest, 5, nullptr, 0); };
    struct Override {
        float LegRow::*input;
        float LiveTuning::*field;
        float value, too_low, too_high;
    };
    constexpr Override fields[]{
        {&LegRow::max_extra_lift_m, &LiveTuning::max_extra_lift_m, 0.31f, -1.f, 16.f},
        {&LegRow::lift_threshold_m, &LiveTuning::lift_threshold_m, 0.065f, -1.f, 16.f},
        {&LegRow::land_threshold_m, &LiveTuning::land_threshold_m, 0.027f, -1.f, 16.f},
        {&LegRow::target_smooth_rate, &LiveTuning::target_smooth_rate, 14.f, 0.f, 1001.f},
        {&LegRow::lock_phase, &LiveTuning::lock_phase, 0.8f, -1.f, 2.f},
        {&LegRow::max_fold_deg_per_s, &LiveTuning::max_fold_deg_per_s, 425.f, 0.f, 3601.f},
        {&LegRow::max_foot_deg_per_s, &LiveTuning::max_foot_deg_per_s, 390.f, 0.f, 3601.f},
        {&LegRow::level_deadzone_m, &LiveTuning::level_deadzone_m, 0.012f, -1.f, 3.f},
        {&LegRow::max_target_up_m, &LiveTuning::max_target_up_m, 0.72f, -1.f, 16.f},
        {&LegRow::max_target_down_m, &LiveTuning::max_target_down_m, 0.56f, -1.f, 16.f},
        {&LegRow::ray_start_above_m, &LiveTuning::ray_start_above_m, 1.8f, -1.f, 31.f},
        {&LegRow::ray_max_down_m, &LiveTuning::ray_max_down_m, 4.2f, 0.f, 61.f},
        {&LegRow::stance_xz_lock, &LiveTuning::stance_xz_lock, 0.4f, -1.f, 2.f},
        {&LegRow::max_stance_pull_m, &LiveTuning::max_stance_pull_m, 0.f, -1.f, 16.f},
        {&LegRow::foot_smooth_rate, &LiveTuning::foot_smooth_rate, 18.f, 0.f, 1001.f},
        {&LegRow::stance_ground_rate, &LiveTuning::stance_ground_rate, 7.f, 0.f, 1001.f},
        {&LegRow::max_ground_delta_m, &LiveTuning::max_ground_delta_m, 2.4f, -1.f, 31.f},
        {&LegRow::swing_arc_smooth, &LiveTuning::swing_arc_smooth, 0.34f, -1.f, 2.f},
        {&LegRow::crest_lift_taper, &LiveTuning::crest_lift_taper, 0.64f, -1.f, 1.8f},
        {&LegRow::stance_release_phase, &LiveTuning::stance_release_phase, 0.12f, 0.f, 1.5f},
        {&LegRow::foot_align_phase, &LiveTuning::foot_align_phase, 0.26f, 0.f, 1.5f},
        {&LegRow::foot_slope_weight, &LiveTuning::foot_slope_weight, 0.9f, -1.f, 2.f},
        {&LegRow::clip_fold_speed_share, &LiveTuning::clip_fold_speed_share, 0.42f, -1.f, 2.f},
        {&LegRow::min_fold_deg_per_s, &LiveTuning::min_fold_deg_per_s, 54.f, -1.f, 3601.f},
        {&LegRow::max_fold_delta_deg, &LiveTuning::max_fold_delta_deg, 110.f, -1.f, 181.f},
    };
    for (const auto& x : fields) rows[1].*x.input = x.value;
    assert(submit() == KILN_OK);
    const auto setup = requests.at(guid);
    const auto& config = setup->rig.config;
    for (const auto& x : fields) {
        assert(config.for_leg(0).*x.field == defaults.*x.field);
        assert(config.for_leg(1).*x.field == x.value);
        for (const float bad : {x.too_low, x.too_high, std::numeric_limits<float>::infinity()}) {
            rows[1].*x.input = bad;
            assert(submit() == KILN_ERR_INVALID_ARGUMENT);
        }
        rows[1].*x.input = x.value;
    }
    rows[1].land_threshold_m = rows[1].lift_threshold_m + 0.01f;
    assert(submit() == KILN_ERR_INVALID_ARGUMENT);
    rows[1] = base;
    rows[1].land_threshold_m = defaults.lift_threshold_m + 0.01f;
    assert(submit() == KILN_ERR_INVALID_ARGUMENT);
    assert(requests.at(guid) == setup);
    rows[1] = base;
    assert(submit() == KILN_OK);
    const auto& reset = requests.at(guid)->rig.config.for_leg(1);
    for (const auto& x : fields) assert(reset.*x.field == defaults.*x.field);
}

struct Creature {
    uint8_t inst[0x1000]{}, graph[512]{}, node[128]{}, hierarchy[96]{}, chain[0xd0]{}, job[512]{};
    uint8_t* stack = inst + 0x5e0;
    uint8_t* def = graph + 0xc0;
    uint8_t* frame = job + 256;
    uint16_t joints[3]{1, 2, 3};
    uint64_t bits = 1;
    uint32_t key = solver, counter = 1;
    uint8_t value[16]{};
    Row locals[4]{}, before[4]{};
    std::array<float, 52> pose{}, untouched{};
    uint32_t entity;
    int calls = 0, before_sample = 0;
    Vec3 normal{0, 1, 0};
    bool retiring = false, unknown = false, replacing = false;
    explicit Creature(uint32_t e) : entity(e) {
        put(inst + 0xfb0, e);
        inst[0xfc4] = inst[0x508] = 1;
        put(inst + 0x560, 1u);
        put(inst + 0x588, 3u);
        put(inst + 0x318, 17u);
        put(inst + 0x31c, 2u);
        put(inst + 0x1c0, 123u);
        put(inst + 0x1c4, 1.f);
        put(inst + 0x3d8, Body{0, 0, int64_t{e} << 32, turn({1, 0, 0}, 10), {1.25f, 1.25f, 1.25f}});
        put(inst + 16, address(node));
        put(inst + 0x4b0, Map{&bits, 1, &key, reinterpret_cast<uintptr_t*>(value)});
        put(inst + 0x4b0 + 32, 1u);
        put(graph + 0x9c, 4 + 0x10);
        put(graph + 0xa0, 1u);
        put(graph + 0xb4, 12);
        put(def, solver);
        def[4] = 62;
        put(def + 8, 12);
        put(def + 12, 1u);
        put(def + 20, 44u);
        put(chain, Span{address(joints), 3});
        put(chain + 0xcc, 44u);
        put(inst + 0x440, Span{address(chain), 1});
        put(node + 0x50, 1.f);
        node[0x54] = node[0x55] = 1;
        put(hierarchy + 0x30, 4u);
        put(hierarchy + 0x18, 8);
        put(hierarchy + 0x20, std::array<uint16_t, 4>{65535, 0, 1, 2});
        for (int j = 0; j < 4; ++j) {
            locals[j].rot = {};
            locals[j].scale = {1, 1, 1};
            locals[j].pos.y = !j ? 0.f : j == 1 ? 2.f : -1.f;
            pose[4*j + 3] = 1;
            pose[16 + 4*j + 1] = locals[j].pos.y;
            pose[16 + 4*j + 3] = 71;
            pose[32 + 4*j] = pose[33 + 4*j] = pose[34 + 4*j] = 1;
            pose[35 + 4*j] = 72;
        }
        const auto game = turn({-1, 0, 0}, 35);
        std::memcpy(&pose[8], &game, sizeof game);
        untouched = pose;
        std::memcpy(before, locals, sizeof locals);
        put(inst + 0x630, Span{address(locals), 4});
        put(frame - 0x58, address(node));
        Ray ray{};
        ray.entity = e;
        ray.physics = 0x1234;
        ray.mask = 9;
        ray.down = {0, -0.98f, -0.17f};
        ray.above = 0.7f;
        ray.below = 1;
        put(frame - 0x20, ray);
    }
    void attach() {
        put(stack, address(hierarchy));
        put(stack + 0x18, Span{address(pose.data()), sizeof pose});
        put(stack + 0x28, uint64_t{sizeof pose});
        put(stack + 0x30, uint64_t{1});
        put(stack + 0x38, uint64_t{4});
    }
    void begin(int64_t ns = -1) {
        before_sample = calls;
        pose = untouched;
        put(inst + 0x1b8, ns < 0 ? int64_t{1000000000} + counter*int64_t{16666667} : ns);
        put(inst + 0x420, counter);
        put(node + 4, counter++);
        attach();
        on_pose({inst, stack, graph, 0, 0});
        assert(pose == untouched);
        std::memset(stack, 0, 0x40);
    }
    void observe(uint64_t index = 0, uint64_t n = 1) {
        sample({frame, inst, def, index, n, 0}, [](void* ctx, const Ray& ray, Hit& hit) {
            auto& c = *static_cast<Creature*>(ctx);
            ++c.calls;
            assert(ray.entity == c.entity && ray.mask == 9 && ray.physics == 0x1234);
            assert(ray.down.x == 0 && ray.down.y == -1 && ray.down.z == 0);
            constexpr LiveTuning defaults{};
            // Body Y is zero and every hit is on a horizontal plane at +0.25 m.
            // The walker raises the start over that plane or the swing chord
            // while keeping the bottom of the body-level search in reach.
            constexpr float bottom = defaults.ray_start_above_m - defaults.ray_max_down_m;
            assert(ray.above == 0 && std::abs(ray.foot.y - ray.below - bottom) < 0.001f);
            assert(ray.foot.y >= defaults.ray_start_above_m - 0.001f &&
                   ray.foot.y <= defaults.ray_start_above_m + 0.251f);
            assert(c.calls - c.before_sample <= kMaxRaysPerFrame);
            if (c.retiring) { c.retiring = false; kcr::leg_solver_release_owner(owner); }
            if (c.replacing) { c.replacing = false; assert(install() == KILN_OK); }
            if (c.unknown) return false;
            hit = {ray.foot, {ray.foot.x, 0.25f, ray.foot.z}, {c.normal.x, c.normal.y, c.normal.z}, 1, 1, 0};
            return true;
        }, this);
    }
    bool finish_pose() {
        attach();
        on_pose({inst, stack, graph, 1, 0});
        assert(!std::memcmp(locals, before, sizeof locals));
        assert(!std::memcmp(untouched.data(), pose.data(), 4*sizeof(float)));
        assert(!std::memcmp(&untouched[16], &pose[16], 36*sizeof(float)));
        return pose != untouched;
    }
    void run() {
        begin();
        observe();
        assert(finish_pose());
    }
};

#include "leg_ground_test.h"

void adapter() {
    initialize();
    uint64_t bits = 3;
    KilnEntity keys[2]{42, 43};
    Record records[2]{{{}, 42, &guid}, {{}, 43, &guid}};
    uintptr_t values[2]{address(records), address(records+1)};
    world_map = {&bits, 2, keys, values};
    Creature a(42), b(43);
    Target target{};
    uint32_t count = 0;
    auto read_foot = [&](KilnEntity entity) {
        const auto result = get(entity, &target, 1, &count);
        assert(count == (result == KILN_OK ? 1u : 0u));
        return result;
    };
    // Game mode, no registration. Neither tap changes any byte or asks for a cast.
    a.begin(); a.observe();
    assert(!a.finish_pose() && !a.calls && !pool);
    // Reflection missing on a client build must refuse field resolution instead of reading unverified defaults.
    {
        auto old_feature = kcr::g_api->feature;
        const_cast<KilnApi*>(kcr::g_api)->feature = [](KilnStr name) {
            return kcr::sv(name) != "creatures.reflection";
        };
        Build missing{};
        assert(!resolve_fields(missing));
        const_cast<KilnApi*>(kcr::g_api)->feature = old_feature;
    }
    // Rejected registrations (mode conflict or revoked owner) must never arm taps or fault the feature.
    {
        sample_hook = {};
        commit_hook = {};
        assert(kcr::foot_job::claim(other, kcr::foot_job::Mode::Lead));
        LegRow l{3, 2, 0, 0, 0, 0, 0, 2, 40, 0.06f, 0.45f, 260, 0.12f, 0.10f, 24, 14, 0.85f};
        Link links[3]{{1, {}}, {2, {{-1,0,0}, -125, 0, -1}}, {3, {}}};
        Quat rest[4]{};
        assert(set(owner, &other, solver, 123, &l, 1, links, 3, rest, 4, &off, 1) == KILN_ERR_INVALID_ARGUMENT);
        assert(!sample_hook && !commit_hook && !failed.load() && !templates.load());
        kcr::foot_job::drop(other);
        constexpr uint64_t revoked = 99;
        kiln::retire::mark(revoked);
        assert(set(revoked, &guid, solver, 123, &l, 1, links, 3, rest, 4, &off, 1) == KILN_ERR_REVOKED);
        assert(!sample_hook && !commit_hook && !failed.load() && !templates.load());
        sample_hook = gf::Subscription{nullptr, 1};
        commit_hook = gf::Subscription{nullptr, 2};
    }
    // Direct check of Query::down forwarding, Miss/Unknown handling and small normal-drift renormalization.
    {
        Ray src{};
        src.entity = 77;
        src.physics = 0x5678;
        src.mask = 9;
        src.down = {0, -0.5f, -0.86f};
        src.above = 0.7f;
        src.below = 1.0f;
        src.transform[12] = 13.5f;
        struct Probe {
            Hit reply{};
            bool ok = true;
            Ray seen{};
        } probe;
        Query q{src, [](void* ctx, const Ray& r, Hit& h) {
            auto& p = *static_cast<Probe*>(ctx);
            p.seen = r;
            h = p.reply;
            return p.ok;
        }, &probe};
        probe.reply = {{10.5f, 4.25f, -6.5f}, {10.5f, 2.5f, -6.5f}, {0.f, 0.995f, 0.f}, 1, 1, 0};
        const auto s = Query::down(&q, 10.5, 4.25, -6.5, 3.5f);
        assert(s.status == GroundStatus::Hit && s.y == 2.5f && unit(s.normal));
        assert(probe.seen.entity == 77 && probe.seen.physics == 0x5678 && probe.seen.mask == 9 &&
               probe.seen.transform[12] == 13.5f && probe.seen.down.x == 0 && probe.seen.down.y == -1 &&
               probe.seen.down.z == 0 && probe.seen.above == 0 && probe.seen.below == 3.5f);
        assert(q.ray.above == 0.7f && q.ray.below == 1.0f);
        probe.reply = {{10.5f, 4.25f, -6.5f}, {10.5f, 2.5f, -6.5f}, {0.f, 2.f, 0.f}, 1, 1, 0};
        const auto bad_n = Query::down(&q, 10.5, 4.25, -6.5, 3.5f);
        assert(bad_n.status == GroundStatus::Hit && !unit(bad_n.normal));
        probe.reply = {{10.5f, 4.25f, -6.5f}, {10.6f, 2.5f, -6.5f}, {0, 1, 0}, 1, 1, 0};
        assert(Query::down(&q, 10.5, 4.25, -6.5, 3.5f).status == GroundStatus::Unknown);
        probe.reply = {{}, {}, {}, 0, 1, 0};
        assert(Query::down(&q, 10.5, 4.25, -6.5, 3.5f).status == GroundStatus::Miss);
        probe.reply = {{}, {}, {}, 0, 0, 0};
        assert(Query::down(&q, 10.5, 4.25, -6.5, 3.5f).status == GroundStatus::Unknown);

        // A short miss doesn't prove a longer ray empty. A moving platform is measured again at 12 ms.
        Looks cache{};
        q.looks = &cache;
        cache.begin(0, 1);
        probe.reply.updated = 1;
        assert(Query::ground(&q, 0, 2, 0, 1).status == GroundStatus::Miss);
        cache.end();
        cache.begin(4000000, 1);
        probe.reply = {{}, {0, 0.25f, 0}, {0, 1, 0}, 1, 1, 0};
        assert(Query::ground(&q, 0, 2, 0, 3).y == 0.25f);
        cache.end();
        cache.begin(8000000, 1);
        probe.reply.point.y = 0.5f;
        assert(Query::ground(&q, 0, 2, 0, 3).y == 0.25f);
        probe.reply.point.x = 0.3f;  // a turn moves the foot outside the known patch
        assert(Query::ground(&q, 0.3, 2, 0, 3).y == 0.5f);
        cache.end();
        cache.begin(12000000, 1);
        probe.reply.point.x = 0;
        assert(Query::ground(&q, 0, 2, 0, 3).y == 0.5f);
        cache.end();
        // An invalid result rejected by the planner must not reappear in the next, longer search.
        cache.begin(24000000, 2);
        Query::ground(&q, 0, 2, 0, 1);
        cache.end();
        GroundSample hit;
        assert(!cache.find(0, 2, 0, 3, hit));
    }
    tuning_rows();
    assert(install() == KILN_OK && install(52) == KILN_ERR_INVALID_ARGUMENT);
    assert(templates.load() & guid_bit(guid));
    assert(!kcr::foot_job::claim(guid, kcr::foot_job::Mode::Lead));
    auto unchanged = [&] {
        const int old = a.calls;
        a.begin(); a.observe();
        assert(!a.finish_pose() && a.calls == old);
        post(nullptr, nullptr);
    };
    a.inst[0xfc4] = 3; unchanged(); a.inst[0xfc4] = 1;
    records[0].guid = &other; unchanged(); records[0].guid = &guid;
    put(a.def, solver+64); unchanged(); put(a.def, solver);
    a.def[4] = 61; unchanged(); a.def[4] = 62;
    a.joints[1] = 3; unchanged(); a.joints[1] = 2;
    put(a.def+12, 2u); unchanged(); put(a.def+12, 1u);
    put(a.inst+0x31c, off); unchanged(); put(a.inst+0x31c, 2u);
    put(a.inst+0x1c4, 0.f); unchanged(); put(a.inst+0x1c4, 1.f);
    a.begin(); a.observe(0, 2); assert(!a.calls);
    a.observe();
    const int sampled = a.calls;
    assert(sampled > 0);
    a.observe(); assert(a.calls == sampled);
    put(a.inst+0x1b8, int64_t{42});
    assert(!a.finish_pose()); post(nullptr, nullptr);
    a.begin(); a.observe();
    put(a.node+0x50, 0.f);
    assert(!a.finish_pose()); post(nullptr, nullptr);
    put(a.node+0x50, 1.f);
    a.begin(); a.observe(); a.attach();
    put(a.stack+0x20, uint64_t{48});
    on_pose({a.inst, a.stack, a.graph, 1, 0});
    assert(a.pose == a.untouched);
    post(nullptr, nullptr);

    std::thread first([&] { a.run(); }), second([&] { b.run(); });
    first.join(); second.join();
    assert(read_foot(42) == KILN_OK && !target.state);
    const auto shown = a.pose;
    const int asked = a.calls;
    a.pose = a.untouched;
    a.observe();
    assert(a.finish_pose() && a.pose == shown && a.calls == asked);  // drawn twice: the same turns, no second step
    post(nullptr, nullptr);
    assert(read_foot(42) == KILN_OK && target.state == 1 && target.point.y == 0.25 && target.point.z == 42);
    assert(target.blend > 0 && target.blend < 1 && target.swing_phase == 0);
    assert(read_foot(43) == KILN_OK && target.point.z == 43);
    assert(get(43, &target, 0, &count) == KILN_ERR_INVALID_ARGUMENT && count == 0);
    a.unknown = true;
    a.run(); post(nullptr, nullptr);
    assert(read_foot(42) == KILN_OK && target.state == 1);
    const float before_release = target.blend;
    // Steps without a picture of this creature keep its landing for a quarter of a second, then it is gone.
    assert(read_foot(43) == KILN_OK && target.point.z == 43);
    {
        const uint64_t now = epoch;
        epoch += landing_steps - 2;  // two steps ago already
        assert(read_foot(43) == KILN_OK);
        ++epoch;
        assert(read_foot(43) == KILN_ERR_NOT_FOUND);
        epoch = now;
    }
    a.unknown = false;
    a.begin();
    // Only the ray sample has the stale clock. The final pose is continuous.
    const auto now = int64_t{1000000000} + (a.counter-1)*int64_t{16666667};
    put(a.inst+0x1b8, now-1);
    a.observe();
    put(a.inst+0x1b8, now);
    assert(a.finish_pose()); post(nullptr, nullptr);
    assert(read_foot(42) == KILN_OK && !target.state);
    assert(target.blend > 0 && target.blend < before_release && target.swing_phase == 0);
    a.run(); post(nullptr, nullptr);
    {
        // The game asks for no ground in one picture: the plan goes on over what it knows. Without any for 50 ms it fades.
        const int known = a.calls;
        const float before = target.blend;
        a.begin(); assert(a.finish_pose()); post(nullptr, nullptr);
        assert(read_foot(42) == KILN_OK && target.state == 1 && target.blend > before && a.calls == known);
        for (int i = 0; i < 3; ++i) { a.begin(); assert(a.finish_pose()); post(nullptr, nullptr); }
        assert(read_foot(42) == KILN_OK && !target.state && a.calls == known);
    }
    a.run(); post(nullptr, nullptr);
    a.begin(); a.observe();
    put(a.inst+0x1b8, int64_t{1000000000} + (a.counter-1)*int64_t{16666667} + 1);
    assert(a.finish_pose()); post(nullptr, nullptr);
    assert(read_foot(42) == KILN_OK && !target.state);
    // A bad event count or a different ray owner must stop an in-progress fade immediately.
    const int calls = a.calls;
    a.begin(); a.observe(1, 2);
    assert(!a.finish_pose() && a.calls == calls); post(nullptr, nullptr);
    a.run(); post(nullptr, nullptr);
    a.begin(); put(a.frame-0x20, b.entity); a.observe();
    assert(!a.finish_pose()); post(nullptr, nullptr);
    put(a.frame-0x20, a.entity);
    a.run(); post(nullptr, nullptr);
    // The stack may never alias the mixed input, even during a release.
    a.begin(); a.observe(); a.attach();
    put(a.stack+0x18, Span{address(a.locals), sizeof a.pose});
    on_pose({a.inst, a.stack, a.graph, 1, 0});
    assert(a.pose == a.untouched && !std::memcmp(a.locals, a.before, sizeof a.locals));
    post(nullptr, nullptr);
    a.run(); post(nullptr, nullptr);
    // Lift the mixed end joint. The public phase must be that of the committed walker step.
    a.locals[3].pos.y = a.before[3].pos.y = -0.9f;
    a.untouched[29] = -0.9f;
    a.begin(); a.observe();
    assert(a.finish_pose()); post(nullptr, nullptr);
    assert(read_foot(42) == KILN_OK && target.state == 2 && target.swing_phase >= 0 && target.swing_phase < 1);
    const float lift_phase = target.swing_phase;
    a.run(); post(nullptr, nullptr);
    assert(read_foot(42) == KILN_OK && target.state == 2 && target.swing_phase > lift_phase && target.swing_phase <= 1);
    a.locals[3].pos.y = a.before[3].pos.y = a.untouched[29] = -1.f;

    // Pass 1 ramps GenericFeetIKSolver's internal enable/weight after the ray worker (default blendInTime = 0.3 s).
    // Leaving an off state while node.enabled/weight are still 0 during sampling must still accept every ramp frame.
    put(a.inst + 0x31c, off);
    a.node[0x54] = 0;
    put(a.node + 0x50, 0.f);
    for (int i = 0; i < 12; ++i) { a.begin(); a.observe(); a.finish_pose(); post(nullptr, nullptr); }
    assert(read_foot(42) == KILN_OK && !target.state && target.blend == 0.f);
    put(a.inst + 0x31c, 2u);
    float ramped_blend = 0.f;
    for (const float w : {0.06f, 0.12f, 0.18f, 0.24f}) {
        a.begin();
        a.observe();
        a.node[0x54] = 1;
        put(a.node + 0x50, w);
        assert(a.finish_pose());
        post(nullptr, nullptr);
        assert(read_foot(42) == KILN_OK && target.state == 1 && target.blend > ramped_blend);
        ramped_blend = target.blend;
    }
    // Pass 1 still rejects a solver that turned off or missed evaluation on pass 1.
    a.begin(); a.observe();
    a.node[0x54] = 0;
    assert(a.finish_pose()); post(nullptr, nullptr);
    assert(read_foot(42) == KILN_OK && !target.state && target.blend < ramped_blend);
    a.node[0x54] = 1;
    put(a.node + 0x50, 1.f);
    a.run(); post(nullptr, nullptr);
    a.begin(); a.observe();
    put(a.node + 4, a.counter - 2);
    assert(a.finish_pose()); post(nullptr, nullptr);
    assert(read_foot(42) == KILN_OK && !target.state);

    // Extra unrelated IK chains (> kMaxLegs) and a non-zero chain index must resolve by hash just like the game.
    {
        uint8_t many[10 * 0xd0]{};
        for (uint32_t i = 0; i < 9; ++i) put(many + i * 0xd0 + 0xcc, 100u + i);
        put(many + 9 * 0xd0, Span{address(a.joints), 3});
        put(many + 9 * 0xd0 + 0xcc, 44u);
        put(a.inst + 0x440, Span{address(many), 10});
        a.run(); post(nullptr, nullptr);
        assert(read_foot(42) == KILN_OK && target.state == 1);
        a.joints[1] = 3;
        a.begin(); a.observe();
        assert(!a.finish_pose()); post(nullptr, nullptr);
        a.joints[1] = 2;
        put(a.inst + 0x440, Span{address(a.chain), 1});
    }

    // Small voxel/float normal drift is renormalized; a genuinely malformed normal still rejects the candidate.
    a.normal = {0.f, 0.995f, 0.f};
    a.run(); post(nullptr, nullptr);
    assert(read_foot(42) == KILN_OK && target.state == 1 && unit(target.normal));
    a.normal = {0.f, 2.f, 0.f};
    a.begin(); a.observe();
    assert(a.finish_pose()); post(nullptr, nullptr);
    assert(read_foot(42) == KILN_OK && !target.state);
    a.normal = {0.f, 1.f, 0.f};

    // Real compressed clips carry per-axis scale jitter up to ~0.001; mid-frame body_scale.y changes still reject.
    {
        const Vec3 jitter[4]{{1.0003f, 0.9997f, 1.0001f}, {0.9994f, 1.0005f, 0.9999f},
                             {1.0002f, 0.9996f, 1.0004f}, {0.9998f, 1.0002f, 0.9995f}};
        for (int j = 0; j < 4; ++j) {
            a.locals[j].scale = a.before[j].scale = jitter[j];
            a.untouched[32 + 4*j] = jitter[j].x;
            a.untouched[33 + 4*j] = jitter[j].y;
            a.untouched[34 + 4*j] = jitter[j].z;
        }
        put(a.inst + 0x3d8, Body{0, 0, int64_t{a.entity} << 32, turn({1, 0, 0}, 10), {1.25f, 1.251f, 1.249f}});
        a.run(); post(nullptr, nullptr);
        assert(read_foot(42) == KILN_OK && target.state == 1);
        a.begin(); a.observe();
        put(a.inst + 0x3d8, Body{0, 0, int64_t{a.entity} << 32, turn({1, 0, 0}, 10), {1.25f, 1.252f, 1.249f}});
        assert(a.finish_pose()); post(nullptr, nullptr);
        assert(read_foot(42) == KILN_OK && !target.state);
        for (int j = 0; j < 4; ++j) {
            a.locals[j].scale = a.before[j].scale = {1, 1, 1};
            a.untouched[32 + 4*j] = a.untouched[33 + 4*j] = a.untouched[34 + 4*j] = 1;
        }
        put(a.inst + 0x3d8, Body{0, 0, int64_t{a.entity} << 32, turn({1, 0, 0}, 10), {1.25f, 1.25f, 1.25f}});
        a.run(); post(nullptr, nullptr);
    }

    a.begin(); a.observe();
    put(a.inst+0x588, 4u);
    assert(!a.finish_pose()); post(nullptr, nullptr);
    a.begin(); a.observe();
    KilnWorldEvent stop{};
    stop.kind = KILN_WORLD_CLIENT;
    world_event(&stop, nullptr);
    assert(!a.finish_pose() && read_foot(42) != KILN_OK);
    a.replacing = true;
    a.begin(); a.observe();
    assert(!a.finish_pose()); post(nullptr, nullptr);
    assert(!a.replacing);
    a.retiring = true;
    a.begin(); a.observe();
    assert(!a.retiring && !a.finish_pose() && !solvers.load() && !templates.load());
    kiln::retire::mark(owner);
    assert(install() == KILN_ERR_REVOKED);
    post(nullptr, nullptr);
    assert(!sample_hook && !commit_hook);
}

// A client drawing at any speed over its own 60 steps a second. The game poses every picture, but its steps (and with them
// Kiln's Post) come only when one is due. Whether the graph's clock, its update counter and the ground worker run in the
// pictures between is the game's business: every way has to hold.
struct Game { const char* name; bool clock, count, worker; };
constexpr Game games[]{{"everything runs", true, true, true}, {"no ground between steps", true, true, false},
                       {"clock stands between steps", false, true, true}, {"clock and ground stand", false, true, false},
                       {"counter stands between steps", true, false, true}};
struct Walker : Creature {
    int64_t body_ns = 0;
    double speed = 1.5;
    using Creature::Creature;
    static float hill(double z) { return static_cast<float>(0.12 * (z - 42)); }
    // One leg that swings and bends while the body walks up a gentle hill.
    void clip(int64_t ns, int64_t body) {
        body_ns = ns;
        const double z = 42 + speed * 1.e-9 * body, phase = ns * 1.e-9 * 1.1 * 2 * 3.14159265358979;
        put(inst + 0x3d8, Body{0, static_cast<int64_t>(hill(z) * 4294967296.), static_cast<int64_t>(z * 4294967296.), {}, {1, 1, 1}});
        const auto hip = turn({1, 0, 0}, static_cast<float>(14 * std::sin(phase)));
        const auto knee = turn({-1, 0, 0}, 12 + 24 * std::max(0.f, static_cast<float>(-std::cos(phase))));
        const Quat pair[2]{hip, knee};
        locals[1].rot = pair[0];
        locals[2].rot = pair[1];
        std::memcpy(before, locals, sizeof locals);
        std::memcpy(&untouched[4], pair, sizeof pair);
    }
    // One picture. True if our turns are in the pose at its end.
    bool picture(int64_t clip_ns, int64_t body, bool counts, bool worker) {
        clip(clip_ns, body);
        counter += counts;
        before_sample = calls;
        pose = untouched;
        put(inst + 0x1b8, int64_t{1000000000} + clip_ns);
        put(inst + 0x420, counter);
        put(node + 4, counter);
        attach();
        on_pose({inst, stack, graph, 0, 0});
        std::memset(stack, 0, 0x40);
        if (worker) sample({frame, inst, def, 0, 1, 0}, [](void* ctx, const Ray& ray, Hit& hit) {
            ++static_cast<Walker*>(ctx)->calls;
            const float y = hill(ray.foot.z);
            const auto n = normalized(Quat{0, 1, -0.12f, 0});
            hit = {ray.foot, {ray.foot.x, y, ray.foot.z}, {0, n.y, n.z}, uint8_t(y <= ray.foot.y && y >= ray.foot.y - ray.below), 1, 0};
            return true;
        }, this);
        return finish_pose();
    }
    Quat joint(int j) const { return {pose[4 * j], pose[4 * j + 1], pose[4 * j + 2], pose[4 * j + 3]}; }
};
float apart(Quat a, Quat b) { return 2 * kRadToDeg * std::acos(std::min(1.f, std::abs(dot(a, b)))); }

struct Shown { int64_t ns; Quat hip, knee; };
struct Run {
    std::vector<Shown> shown;
    int bare = 0, off = 0, unread = 0, rays = 0;
    float slowest = 1;  // the lowest share of the plan after the fade in
};
// pattern gives the length of each picture in seconds.
template<class Pattern>
Run play(Walker& w, double seconds, const Game& game, Pattern pattern) {
    Run run;
    KilnWorldEvent start{};
    start.kind = KILN_WORLD_CLIENT;
    world_event(&start, nullptr);
    double at = 0;
    int64_t steps = 0;
    const int before = w.calls;
    for (int i = 0; at < seconds; ++i) {
        at += pattern(i);
        const auto due = static_cast<int64_t>(at * 60 + 1.e-6);
        const bool step = due > steps || !i;
        const int64_t now = std::llround(at * 1.e9);
        const bool ours = w.picture(game.clock ? now : due * 16666667, now, game.count || step, game.worker || step);
        if (steps < due) {
            KilnTickInfo ticks{};
            ticks.clock_delta = static_cast<uint32_t>(due - steps);
            post(&ticks, nullptr);
            steps = due;
        }
        if (at < 0.5) continue;  // the fade in
        run.shown.push_back({w.body_ns, w.joint(1), w.joint(2)});
        run.bare += !ours;
        Target foot{};
        uint32_t count = 0;
        if (get(w.entity, &foot, 1, &count) != KILN_OK || !count) { ++run.unread; continue; }
        run.off += !foot.state;
        run.slowest = std::min(run.slowest, foot.blend);
    }
    run.rays = w.calls - before;
    return run;
}
void interruptions() {
    KilnWorldEvent reset{};
    reset.kind = KILN_WORLD_CLIENT;
    world_event(&reset, nullptr);
    Creature a(42);
    Target target{};
    uint32_t count;
    auto read = [&] { return get(a.entity, &target, 1, &count) == KILN_OK; };
    auto picture = [&](int64_t ns) {
        a.begin(ns);
        a.observe();
        const bool changed = a.finish_pose();
        post(nullptr, nullptr);
        return changed;
    };
    constexpr int64_t start = 2000000000;
    assert(picture(start) && read() && target.state == 1);
    const float first = target.blend;
    // A client at 30 pictures a second sends one Post for two ticks.
    KilnTickInfo ticks{};
    ticks.clock_delta = 2;
    for (int i = 0; i < 7; ++i) post(&ticks, nullptr);
    assert(read());
    post(&ticks, nullptr);
    assert(!read());
    // The creature was hidden for one second. Its graph clock and counter slept too.
    for (int i = 8; i < 30; ++i) post(&ticks, nullptr);
    --a.counter;
    const int before = a.calls;
    assert(picture(start) && a.calls > before && read() && target.blend == first);
    // A stopped counter must not lock out fresh samples after a clock rewind.
    --a.counter;
    picture(1000000000);
    --a.counter;
    assert(picture(1016666667) && read() && target.state == 1);
    // The same moment drawn with the node disabled must not reapply an active plan.
    a.node[0x54] = 0;
    assert(!picture(1016666667) && read() && !target.state);
    a.node[0x54] = 1;

    // A wrapping update number goes forward. A clock near its upper bound still has a valid difference.
    a.counter = UINT32_MAX;
    assert(picture(INT64_MAX - 20000000) && read() && target.blend == first);
    assert(picture(INT64_MAX - 1) && read() && target.blend > first);
    assert(!picture(INT64_MAX));
    // With no ray worker, a sleeping clock cannot keep the old platform fresh.
    assert(picture(start));
    for (int i = 0; i < 3; ++i) post(nullptr, nullptr);
    a.begin(start + 4000000);
    assert(a.finish_pose());
    post(nullptr, nullptr);
    assert(read() && !target.state);

    world_event(&reset, nullptr);
    assert(picture(start));
    // Warp away and back inside 12 ms. The old surface must not survive either warp.
    put(a.inst + 0x3d8, int64_t{2} << 32);
    assert(picture(start + 4000000) && read() && target.point.x == 2 && target.blend == first);
    put(a.inst + 0x3d8, int64_t{0});
    const int away = a.calls;
    assert(picture(start + 8000000) && a.calls > away && read() && target.blend == first);

    // Once a second instance takes over, its first Post is still ahead. It must not expose the other pose.
    post(nullptr, nullptr);
    post(nullptr, nullptr);
    Creature successor(42);
    successor.begin(start);
    assert(!read());
    successor.observe();
    assert(successor.finish_pose());
    post(nullptr, nullptr);
    assert(read() && target.blend == first);

    // A new occupant of this number can have the same template and no pose yet.
    Record replacement{{}, 42, &guid};
    const auto old = world_map.values[0];
    world_map.values[0] = address(&replacement);
    post(nullptr, nullptr);
    assert(!read());
    assert(picture(start + 12000000) && read() && target.blend == first);
    replacement.guid = &other;
    post(nullptr, nullptr);
    assert(!read());
    world_map.values[0] = old;

    // Another pose cannot take a busy track. A world change can retire it and accept a new job for that number
    // while the first cast is still running. Its return must not replace the new world's snapshot.
    a.begin(start);
    Creature other_view(42);
    put(other_view.inst + 0x3d8, int64_t{7} << 32);
    sample({a.frame, a.inst, a.def, 0, 1, 0}, [](void* raw, const Ray& ray, Hit& hit) {
        auto& next = *static_cast<Creature*>(raw);
        std::thread change([&] {
            next.begin(); next.observe();
            assert(!next.finish_pose() && !next.calls);
            KilnWorldEvent stop{};
            stop.kind = KILN_WORLD_CLIENT;
            world_event(&stop, nullptr);
            next.run();
            post(nullptr, nullptr);
        });
        change.join();
        hit = {ray.foot, {ray.foot.x, 0.25f, ray.foot.z}, {0, 1, 0}, 1, 1, 0};
        return true;
    }, &other_view);
    assert(!a.finish_pose() && read() && target.point.x == 7);
}

void pictures() {
    constexpr uint64_t rider = 60;
    uint64_t bits = 1;
    KilnEntity keys[1]{42};
    Record records[1]{{{}, 42, &guid}};
    uintptr_t values[1]{address(records)};
    world_map = {&bits, 1, keys, values};
    sample_hook = gf::Subscription{nullptr, 1};
    commit_hook = gf::Subscription{nullptr, 2};
    assert(install(rider) == KILN_OK);
    interruptions();
    // The straight line to hold every other pattern against.
    auto fine = std::make_unique<Walker>(42);
    const auto line = play(*fine, 6, games[0], [](int) { return 1 / 60.; });
    const auto near = [&](int64_t ns) {
        size_t i = 1;
        while (i + 1 < line.shown.size() && line.shown[i].ns < ns) ++i;
        const auto &a = line.shown[i-1], &b = line.shown[i];
        const float t = std::clamp(static_cast<float>(ns - a.ns) / static_cast<float>(b.ns - a.ns), 0.f, 1.f);
        return Shown{ns, slerp(a.hip, b.hip, t), slerp(a.knee, b.knee, t)};
    };
    int failures = 0;
    const auto check = [&](const std::string& name, double seconds, double allowed, auto pattern, double speed = 1.5) {
        for (const auto& game : games) {
            auto w = std::make_unique<Walker>(42);
            w->speed = speed;
            const auto run = play(*w, seconds, game, pattern);
            float far = 0;
            for (const auto& s : run.shown) {
                if (s.ns > line.shown.back().ns) break;
                const auto n = near(s.ns);
                far = std::max({far, apart(s.hip, n.hip), apart(s.knee, n.knee)});
            }
            const double rays = run.rays / seconds;
            const bool good = !run.bare && !run.off && !run.unread && run.slowest == 1 && far <= allowed && rays <= 3 * 84;
            if (!good) std::fprintf(stderr, "%s, %s: %d of %zu bare, %d off, %d unread, share %.2f, %.2f deg from 60, %.0f rays/s\n",
                                   name.c_str(), game.name, run.bare, run.shown.size(), run.off, run.unread, run.slowest, far, rays);
            failures += !good;
        }
    };
    // The knee turns up to 170 degrees a second, and a foot leaves or lands at some picture: a picture's worth may differ.
    const auto one_picture = [](double s) { return 1 + 200 * std::max(s, 1 / 60.); };
    for (const int rate : {30, 45, 58, 60, 62, 66, 72, 90, 120, 144, 165, 240})
        check(std::to_string(rate) + " a second", 6, one_picture(1. / rate), [rate](int) { return 1. / rate; });
    // As measured in the game: 62 to 68, never even, now and then a long one.
    const auto uneven = [](int i) {
        const uint32_t n = static_cast<uint32_t>(i) * 2654435761u;
        return 1 / (62 + 6 * ((n >> 16) & 1023) / 1023.);
    };
    check("62 to 68 a second", 6, one_picture(0), uneven);
    check("62 to 68, some of 30-50 ms", 6, one_picture(0.05), [&](int i) { return i % 40 == 17 ? 0.03 + 0.02 * (i % 3) / 2 : uneven(i); });
    check("62 to 68, one of 200 ms", 6, 12, [&](int i) { return i == 150 ? 0.2 : uneven(i); });
    check("10 to 200 a second", 6, 14, [](int i) {
        const uint32_t n = static_cast<uint32_t>(i) * 2246822519u;
        return 1 / (10 + 190 * ((n >> 16) & 1023) / 1023.);
    });
    // At full speed a body goes 0.3 m on in a step. Only the going on counts here: such a leg is far beyond this walk.
    for (const int rate : {30, 45, 60, 66, 144, 240})
        check(std::to_string(rate) + " a second at 18 m/s", 3, 180, [rate](int) { return 1. / rate; }, 18);
    assert(!failures);

    // A second instance of the same creature in every picture (a portrait): its own pose stays, and the first goes on.
    auto one = std::make_unique<Walker>(42), two = std::make_unique<Walker>(42);
    int bare = 0, ours = 0;
    const auto twice = play(*one, 0.5, games[0], [](int) { return 1 / 66.; });
    assert(!twice.bare);
    for (int i = 1; i <= 120; ++i) {
        const int64_t ns = 500000000 + i * int64_t{15151515};
        bare += !one->picture(ns, ns, true, true);
        ours += two->picture(ns, ns, true, true);
        if (i % 11) post(nullptr, nullptr);
    }
    assert(!bare && !ours && !two->calls);
    // The first is gone: the other one takes over after a moment.
    for (int i = 121; i <= 160; ++i) {
        const int64_t ns = 500000000 + i * int64_t{15151515};
        ours += two->picture(ns, ns, true, true);
        post(nullptr, nullptr);
    }
    assert(ours >= 36);
    kcr::leg_solver_release_owner(rider);
    post(nullptr, nullptr);
    assert(!sample_hook && !commit_hook);
}
}  // namespace
// The log says once why no plan came, and once when the legs run after all. A state with the solver off counts for nothing.
void log_lines() {
    Setup s;
    const int runs = kcr::said_runs, why = kcr::said_why;
    for (int i = 0; i < 5000; ++i) note(s, Why::Off);
    for (int i = 0; i < 600; ++i) note(s, Why::NoPlan);
    assert(kcr::said_why == why);
    for (int i = 0; i < 50; ++i) note(s, Why::NoPlan);
    assert(kcr::said_why == why+1 && kcr::said_runs == runs);
    for (int i = 0; i < 50; ++i) note(s, Why::Runs);
    for (int i = 0; i < 700; ++i) note(s, Why::Layout);
    assert(kcr::said_why == why+1 && kcr::said_runs == runs+1);
}
int main() {
    adapter();
    pictures();
    rider_ground();
    assert(kcr::said_runs > 0);
    log_lines();
}
