// SPDX-License-Identifier: MIT
// Both real observers over private memory. The first stack disappears before the ray job.
#include <cassert>
#include <thread>
#include "../leg_solver.cpp"

namespace kcr {
const KilnApi* g_api = nullptr;
KilnOwner g_owner = 1;
void logf(int, const char*, ...) {}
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
    api.feature = [](KilnStr) { return true; };
    api.unsubscribe = [](KilnHandle) -> KilnResult { return KILN_OK; };
    api.constant = [](KilnStr name, int64_t* v) -> KilnResult {
        static const std::map<std::string_view, int64_t> fields{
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
    int calls = 0;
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
    void begin() {
        pose = untouched;
        put(inst + 0x1b8, int64_t{1000000000} + counter*int64_t{16666667});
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
            const float expected_y = defaults.ray_start_above_m + (1 + c.locals[3].pos.y) * 1.25f * std::cos(10 * kDegToRad);
            assert(ray.above == 0 && ray.below == defaults.ray_max_down_m && std::abs(ray.foot.y - expected_y) < 0.001f);
            if (c.retiring) kcr::leg_solver_release_owner(owner);
            if (c.replacing) assert(install() == KILN_OK);
            if (c.unknown) return false;
            hit = {ray.foot, {ray.foot.x, 0.25f, ray.foot.z}, {0, 1, 0}, 1, 1, 0};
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
    tuning_rows();
    assert(install() == KILN_OK && install(52) == KILN_ERR_INVALID_ARGUMENT);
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
    a.observe(); a.observe(); assert(a.calls == 1);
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
    a.pose = a.untouched;
    assert(!a.finish_pose()); // already consumed
    post(nullptr, nullptr);
    assert(read_foot(42) == KILN_OK && target.state == 1 && target.point.y == 0.25 && target.point.z == 42);
    assert(target.blend > 0 && target.blend < 1 && target.swing_phase == 0);
    assert(read_foot(43) == KILN_OK && target.point.z == 43);
    assert(get(43, &target, 0, &count) == KILN_ERR_INVALID_ARGUMENT && count == 0);
    a.unknown = true;
    a.run(); post(nullptr, nullptr);
    assert(read_foot(42) == KILN_OK && target.state == 1);
    const float before_release = target.blend;
    assert(read_foot(43) == KILN_ERR_NOT_FOUND);  // absent at this Post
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
    a.begin(); assert(a.finish_pose()); post(nullptr, nullptr); // missing ray frame fades
    assert(read_foot(42) == KILN_OK && !target.state);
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
    assert(read_foot(42) == KILN_OK && target.state == 2 && target.swing_phase > 0 && target.swing_phase <= 1);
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
    a.replacing = false;
    a.retiring = true;
    a.begin(); a.observe();
    assert(!a.finish_pose() && !solvers.load());
    kiln::retire::mark(owner);
    assert(install() == KILN_ERR_REVOKED);
    post(nullptr, nullptr);
    assert(!sample_hook && !commit_hook);
}
}  // namespace
int main() { adapter(); }
