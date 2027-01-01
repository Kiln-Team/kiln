// SPDX-License-Identifier: MIT
// Host unit and TSan tests for strand_figure_core.h (namespace ksf) + parameterized strand_slots_core.h against a strict
// fake preview game matching LOOK.md §3 and C-figures.md:
// - Preview records with zeroed GUID for hidden slots (not only visibility), primary + secondary instance handles
//   (secondary instances never touched), visibility and colours written anew on every update (including colored == 0)
// - One-pass and two-pass animation graphs (+e8/+f0 finished 102 joints corroborated against base pose's stored locals)
// - Editor publishing list B before the last update of slot A (list sequence mismatch must never leak onto A)
// - Strict intrusive pose linked list (hard failure if any Release still has linked models; cycle detection on stale rebind)
// - Generational pose/instance handles and strict gone-scene guard (zero calls into a destroyed scene or another preview)
// - Ten styles at every update and back to the first with slow, failed and refused loads/poses/instances
// - Shared inventory/tinting preview + separate creator preview alive at once with identical integer handles and outfits
// - Pure GUID-routed style with no placed list; unmarked figure keeps rest model; placed part sharing scene-local pose
// - Body change (male/female), hat and hood, hidden slot, colour, gradient, regions/blends, turning, zero wind, thickness
// - Equal/zero/backward/long times (0.5 s gap carries shape, 2.0 s gap resets by core's own rule)
// - Budget out-of-time (last() on new 102 joints), cancelled/invalid/unwound updates, device swap, mod reload/unload,
//   shutdown, fault in every game call, world isolation, figures without strands (zero extra calls vs abbfd00eac), TSan.
#include "strand_figure_core.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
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
constexpr uint32_t kHairSlot = 1;
constexpr uint32_t kBeardSlot = 3;
constexpr uint32_t kCapeSlot = 16;

kpl::Guid make_guid(uint64_t lo, uint64_t hi = 0x1000) { return kpl::Guid{lo, hi}; }
kop::Uuid make_uuid(uint64_t lo, uint64_t hi = 0x2000) {
    kop::Uuid u{};
    std::memcpy(u.data(), &lo, 8);
    std::memcpy(u.data() + 8, &hi, 8);
    return u;
}

ksm::PlayerRest make_player_rest() {
    ksm::PlayerRest r{};
    for (uint32_t i = 0; i < kop::kGameJoints; ++i) {
        r.parents[i] = i == 0 ? 0xffffu : static_cast<uint16_t>(i - 1);
        r.bind[i] = {{0, 0, 0, 1}, {0, 0, 0, 0}, {1, 1, 1, 0}};
    }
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

std::shared_ptr<const kst::File> make_strand_file(uint32_t set_number, const std::string& name, uint64_t skel_id,
                                                  const std::vector<std::pair<kpl::Guid, kpl::Guid>>& routes,
                                                  bool two_bodies = true, uint32_t own = 4) {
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
        f->set.parents[i] = i == 0 ? 17u : static_cast<uint16_t>(102u + i - 1u);
        f->names[i] = "lock_" + std::to_string(i);
        const kop::Joint bind_j = (i == 0)
                                      ? kop::Joint{{0, 0, 0, 1}, {0.0f, 0.04f, -0.11f, 0.0f}, {1, 1, 1, 0}}
                                      : kop::Joint{{0, 0, 0, 1}, {0.0f, -0.09f, -0.02f, 0.0f}, {1, 1, 1, 0}};
        f->bind[i] = bind_j;
        f->set.rest[i] = bind_j;
    }

    auto make_body = [&](bool female) {
        kst::Body b{};
        b.rest = f->set.rest;
        if (female) {
            const float h = 22.0f * kPi / 360.0f;
            b.rest[0].turn[0] = std::sin(h);
            b.rest[0].turn[3] = std::cos(h);
        }
        kst::Strand st{};
        st.root_joint = 102;
        st.tip_joint = static_cast<uint16_t>(102 + own - 1);
        st.collider_mask = 0;
        st.body_shapes = kst::kAllBodyShapes;
        st.settings_count = static_cast<uint16_t>(kst::kSettingsFloats);
        st.support_kind = kst::kSupportNone;
        st.support_index = 0;
        st.outward = {0.0f, 0.0f, -1.0f};
        st.settings.bend_stiffness = {8.0f, 6.0f, 5.0f};
        st.settings.damping = {3.5f, 3.5f, 3.5f};
        st.settings.lag = {0.6f, 0.7f, 0.8f};
        st.settings.gravity_scale = {1.0f, 1.0f, 1.0f};
        st.settings.inertia = {1.2f, 1.2f, 1.2f};
        st.settings.wind = {0.5f, 0.7f, 1.0f};
        st.settings.radius = {0.015f, 0.015f, 0.015f};
        st.settings.cohesion = {0.0f, 0.0f, 0.0f};
        st.settings.delay = 0.12f;
        st.settings.drag = 0.8f;
        st.settings.angular = 1.0f;
        st.settings.max_slope = 1.5f;
        st.settings.lift = 0.0f;
        st.settings.axis_response = {1.0f, 1.0f, 1.0f};
        b.strands.push_back(st);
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
    return f;
}

std::shared_ptr<const kss::RouteSnapshot> build_routes(const std::vector<std::shared_ptr<const kst::File>>& files,
                                                       uint64_t owner = 1) {
    kss::RouteTable rt;
    std::vector<kss::StrandSetRecord> recs;
    for (const auto& f : files) {
        recs.push_back({f->set.number, 0, f->set.name, "", f});
    }
    rt.set_sets(owner, std::move(recs));
    rt.rebuild([](const kpl::Guid&) { return kss::SourceOwner{kss::SourceOwnerKind::Game, ""}; },
               [](const kpl::Guid&, const kop::Uuid&, uint32_t) { return kss::CompanionCheck::Ready; });
    return rt.snapshot();
}

// ---- Strict fake preview game (LOOK.md §3) ----

struct FakeModel {
    kpl::Guid guid;
    int refs = 0;
    int load_delay = 0;
    bool fail_load = false;
    bool missing = false;
};

struct FakeModelManager {
    bool alive = true;
    int gone_calls = 0;
    std::map<std::pair<uint64_t, uint64_t>, std::unique_ptr<FakeModel>> models;

    FakeModel& get(const kpl::Guid& g) {
        auto& p = models[{g.lo, g.hi}];
        if (!p) p = std::make_unique<FakeModel>(FakeModel{g, 0, 0, false, false});
        return *p;
    }
    void tick_loads() {
        for (auto& [k, m] : models)
            if (m->refs > 0 && m->load_delay > 0) --m->load_delay;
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
    int init_delay = 0;
    std::vector<kop::Joint> locals;
    // Intrusive doubly-linked list of bound instances (LOOK.md 0x114220 / 0x1096e0).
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
    int color_writes = 0;
    uint32_t gradient = 0;
    std::vector<kss::BlendEntry> blends;
};

struct FakeScene {
    bool alive = true;
    std::vector<FakePose> poses;
    std::vector<FakeInstance> instances;

    int pose_creates = 0;
    int pose_submits = 0;
    int pose_releases = 0;
    int inst_creates = 0;
    int inst_removes = 0;
    int inst_binds = 0;
    int release_with_links_errors = 0;
    int cycle_errors = 0;
    int gone_scene_calls = 0;
    int other_calls = 0;

    bool refuse_pose_create = false;
    int default_pose_init_delay = 0;
    bool scene_full = false;
    bool fail_bind_verify = false;

    FakeScene() {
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
        p.joint_count = joints;
        p.init_delay = joints > kop::kGameJoints ? default_pose_init_delay : 0;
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
        if (!p || p->locals.empty() || p->joint_count != count) return;
        std::memcpy(p->locals.data(), j, static_cast<size_t>(count) * sizeof(kop::Joint));
    }

    void release_pose(uint32_t h) {
        if (!alive) {
            ++gone_scene_calls;
            return;
        }
        ++pose_releases;
        FakePose* p = live_pose(h);
        if (!p) return;
        if (p->count != 0 || p->head != 0 || p->tail != 0) ++release_with_links_errors;
        p->alive = false;
        p->generation = static_cast<uint32_t>((p->generation + 1u) & 0x7fffu);
        if (!p->generation) p->generation = 1;
        p->locals.clear();
    }

    uint32_t create_instance(const kpl::Guid& g, const kpl::Transform& tf, FakeModelManager* mgr) {
        if (!alive) {
            ++gone_scene_calls;
            return 0;
        }
        ++inst_creates;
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
        FakeInstance& inst = instances[idx];
        inst.alive = true;
        inst.model = g;
        inst.transform = tf;
        inst.teleported = false;
        inst.pose = 0;
        inst.prev = inst.next = 0;
        inst.views = kss::kAllViews;
        inst.color[0] = inst.color[1] = inst.color[2] = 0;
        inst.color_writes = 0;
        inst.gradient = 0;
        inst.blends.clear();
        if (mgr) ++mgr->get(g).refs;
        return pack(idx, inst.generation);
    }

    void unlink_from_live_pose(FakeInstance& inst) {
        if (!inst.pose) return;
        FakePose* oldp = live_pose(inst.pose);
        if (!oldp) return;  // stale pose does not clear prev/next (LOOK.md 0x114390)
        if (inst.prev) {
            if (auto* pi = live_inst(inst.prev)) pi->next = inst.next;
        } else {
            oldp->head = inst.next;
        }
        if (inst.next) {
            if (auto* ni = live_inst(inst.next)) ni->prev = inst.prev;
        } else {
            oldp->tail = inst.prev;
        }
        if (oldp->count > 0) --oldp->count;
        inst.prev = inst.next = 0;
    }

    void bind_pose(uint32_t h, uint32_t dst_pose) {
        if (!alive) {
            ++gone_scene_calls;
            return;
        }
        ++inst_binds;
        FakeInstance* inst = live_inst(h);
        if (!inst || inst->pose == dst_pose) return;
        if (inst->pose) unlink_from_live_pose(*inst);
        if (!dst_pose) {
            inst->pose = 0;
            inst->prev = inst->next = 0;
            return;
        }
        FakePose* np = live_pose(dst_pose);
        if (!np) return;
        if (inst->prev || inst->next) ++cycle_errors;  // reappending stale links forms cycle!
        if (np->tail) {
            if (auto* ti = live_inst(np->tail)) ti->next = h;
            inst->prev = np->tail;
        } else {
            np->head = h;
        }
        np->tail = h;
        ++np->count;
        inst->pose = dst_pose;
    }

    void remove_instance(uint32_t h, FakeModelManager* mgr) {
        if (!alive) {
            ++gone_scene_calls;
            return;
        }
        ++inst_removes;
        FakeInstance* inst = live_inst(h);
        if (!inst) return;
        if (inst->pose) unlink_from_live_pose(*inst);
        if (mgr) --mgr->get(inst->model).refs;
        inst->alive = false;
        inst->generation = static_cast<uint32_t>((inst->generation + 1u) & 0x7fffu);
        if (!inst->generation) inst->generation = 1;
        inst->pose = inst->prev = inst->next = 0;
    }

    void verify_pose_lists() {
        for (size_t i = 1; i < poses.size(); ++i) {
            const FakePose& p = poses[i];
            if (!p.alive) continue;
            uint32_t steps = 0;
            std::set<uint32_t> seen;
            for (uint32_t h = p.head; h; ) {
                if (!seen.insert(h).second) {
                    ++cycle_errors;
                    break;
                }
                const FakeInstance* inst = live_inst(h);
                if (!inst) break;
                ++steps;
                if (steps > p.count + 4) {
                    ++cycle_errors;
                    break;
                }
                h = inst->next;
            }
            CHECK(steps == p.count);
        }
    }

    size_t live_instance_count() const {
        size_t n = 0;
        for (size_t i = 1; i < instances.size(); ++i) n += instances[i].alive;
        return n;
    }
    size_t live_pose_count() const {
        size_t n = 0;
        for (size_t i = 1; i < poses.size(); ++i) n += poses[i].alive;
        return n;
    }
};

struct PublishedThickness {
    uint32_t pose = 0;
    uint32_t total_joints = 0;
    std::vector<uint16_t> parents;
    uint64_t step = 0;
    bool has_flags = false;
};

struct FakePreviewGame {
    FakeScene* scene = nullptr;
    FakeModelManager* models = nullptr;
    std::map<kop::Uuid, uint32_t>* skel_joints = nullptr;
    ksm::PlayerRest rest{};
    bool have_rest = true;
    std::shared_ptr<kop::Table> table = std::make_shared<kop::Table>();  // set_preview_shapes' rows, the springs' strength
    int32_t save_slot = kop::kFigure;
    kbl::Sizes sizes;  // the figure's lengths and thicknesses

    bool has_shape_thickness = false;
    float shape_thickness[kop::kGameJoints]{};
    std::map<uint32_t, PublishedThickness> published_thickness;
    int thickness_publishes = 0;
    int thickness_unpublishes = 0;
    int unpublish_all_calls = 0;
    int world_wind_calls = 0;
    int makes = 0;
    int max_makes = 4;
    int64_t fake_clock_ns = 1'000'000;
    int64_t clock_step_per_call_ns = 0;

    std::string fault_on;
    bool refuse_remove = false;
    bool did_fault = false;
    int calls_after_fault = 0;

    bool faulted() const { return did_fault; }

    bool check_call(const char* name) {
        if (did_fault) {
            ++calls_after_fault;
            return false;
        }
        if (fault_on == name) {
            did_fault = true;
            return false;
        }
        return true;
    }

    uint32_t create_pose(const kop::Uuid& skel, const kop::Uuid&) {
        if (!check_call("create_pose") || !scene) return 0;
        const auto it = skel_joints ? skel_joints->find(skel) : skel_joints->end();
        const uint32_t own = (skel_joints && it != skel_joints->end()) ? it->second : 4u;
        return scene->create_pose(kop::kGameJoints + own);
    }

    void submit_pose(uint32_t pose, const kop::Joint* joints, uint32_t count) {
        if (!check_call("submit_pose") || !scene) return;
        scene->submit_pose(pose, joints, count);
    }

    void release_pose(uint32_t pose) {
        if (!check_call("release_pose") || !scene) return;
        scene->release_pose(pose);
    }

    bool read_pose_locals(uint32_t pose, kop::Joint* out, uint32_t expected_count) {
        if (!check_call("read_pose_locals") || !scene) return false;
        if (!scene->alive) {
            ++scene->gone_scene_calls;
            return false;
        }
        FakePose* p = scene->live_pose(pose);
        if (!p || p->locals.size() != expected_count) return false;
        std::memcpy(out, p->locals.data(), static_cast<size_t>(expected_count) * sizeof(kop::Joint));
        return true;
    }

    void publish_pose_thickness(uint32_t, uint32_t pose, uint32_t total_joints, const uint16_t* own_parents,
                                const uint8_t* own_flags, std::shared_ptr<const void>, uint64_t step) {
        ++thickness_publishes;
        PublishedThickness pt{};
        pt.pose = pose;
        pt.total_joints = total_joints;
        if (own_parents && total_joints > kop::kGameJoints)
            pt.parents.assign(own_parents, own_parents + (total_joints - kop::kGameJoints));
        pt.step = step;
        pt.has_flags = own_flags != nullptr;
        published_thickness[pose] = std::move(pt);
    }

    void unpublish_pose_thickness(uint32_t pose) {
        ++thickness_unpublishes;
        published_thickness.erase(pose);
    }

    void unpublish_all_thickness() {
        ++unpublish_all_calls;
        published_thickness.clear();
    }

    // Preview never queries the world's clips/turns entity table: own joints start from body(female).rest.
    void build_own_rest(uint32_t, const kop::Set& set, const kop::Joint* game_102, const kop::Joint* own_rest, int64_t,
                        std::vector<kop::Joint>& out) {
        table->build_for_preview(save_slot, set, game_102, own_rest, out);
    }
    bool entity_sizes(uint32_t, kbl::Sizes* out) {
        if (!sizes.any()) return false;
        *out = sizes;
        return true;
    }
    bool know_parents = false;  // every joint hangs on the first
    bool player_parents(uint16_t* out) {
        std::fill_n(out, kop::kGameJoints, uint16_t{0});
        out[0] = 0xffff;
        return know_parents;
    }
    std::vector<kop::ShapeRow> shapes(uint32_t, uint32_t set) { return table->preview_shapes_of(save_slot, set); }
    float spring_strength(uint32_t set) { return table->spring_strength(set); }
    uint32_t spring_tunings(uint32_t set, uint32_t known, std::vector<kop::TuningRow>& out) { return table->spring_tunings(set, known, out); }

    bool entity_thickness(uint32_t, float out[kop::kGameJoints]) {
        if (!has_shape_thickness) return false;
        std::memcpy(out, shape_thickness, kop::kGameJoints * sizeof(float));
        return true;
    }

    const void* acquire_model(const kpl::Guid& g) {
        if (!check_call("acquire_model") || !models) return nullptr;
        if (!models->alive) {
            ++models->gone_calls;
            return nullptr;
        }
        FakeModel& m = models->get(g);
        if (m.missing) return nullptr;
        ++m.refs;
        return &m;
    }

    void release_model(const void* model) {
        if (!check_call("release_model") || !models || !model) return;
        if (!models->alive) {
            ++models->gone_calls;
            return;
        }
        --const_cast<FakeModel*>(static_cast<const FakeModel*>(model))->refs;
    }

    bool model_ready(const void* model, bool* failed) {
        *failed = false;
        if (!check_call("model_ready") || !models || !model) return false;
        const auto* m = static_cast<const FakeModel*>(model);
        if (m->fail_load) {
            *failed = true;
            return false;
        }
        return m->load_delay <= 0;
    }

    bool may_make() const { return !did_fault && makes < max_makes; }

    uint32_t create_instance(const kpl::Guid& g, const void* tf) {
        if (!check_call("create_instance") || !scene || !tf) return 0;
        ++makes;
        kpl::Transform t{};
        std::memcpy(&t, tf, sizeof t);
        return scene->create_instance(g, t, models);
    }

    void remove_instance(uint32_t h) {
        if (!check_call("remove_instance") || !scene || refuse_remove) return;
        scene->remove_instance(h, models);
    }

    void bind_pose(uint32_t h, uint32_t pose) {
        if (!check_call("bind_pose") || !scene) return;
        scene->bind_pose(h, pose);
        if (pose && fault_on == "after_bind") did_fault = true;
    }

    bool read_instance_pose(uint32_t h, uint32_t* out_pose) {
        if (!check_call("read_instance_pose") || !scene) return false;
        if (!scene->alive) {
            ++scene->gone_scene_calls;
            return false;
        }
        if (scene->fail_bind_verify) return false;
        FakeInstance* inst = scene->live_inst(h);
        if (!inst) return false;
        *out_pose = inst->pose;
        return true;
    }

    bool instance_alive(uint32_t h) {
        if (!check_call("instance_alive") || !scene) return false;
        if (!scene->alive) {
            ++scene->gone_scene_calls;
            return false;
        }
        return scene->live_inst(h) != nullptr;
    }

    bool instance_has_views(uint32_t h, uint32_t expected) {
        if (!check_call("instance_has_views") || !scene) return false;
        if (!scene->alive) {
            ++scene->gone_scene_calls;
            return false;
        }
        FakeInstance* inst = scene->live_inst(h);
        return inst && inst->views == expected;
    }

    void place_instance(uint32_t h, const void* tf, bool teleport) {
        if (!check_call("place_instance") || !scene || !tf) return;
        if (!scene->alive) {
            ++scene->gone_scene_calls;
            return;
        }
        if (FakeInstance* inst = scene->live_inst(h)) {
            std::memcpy(&inst->transform, tf, sizeof inst->transform);
            inst->teleported = teleport;
        }
    }

    void set_color(uint32_t h, uint32_t index, uint32_t value) {
        if (!check_call("set_color") || !scene || index >= 3) return;
        if (!scene->alive) {
            ++scene->gone_scene_calls;
            return;
        }
        if (FakeInstance* inst = scene->live_inst(h)) {
            inst->color[index] = value;
            ++inst->color_writes;
        }
    }

    void set_gradient(uint32_t h, uint32_t texture) {
        if (!check_call("set_gradient") || !scene) return;
        if (!scene->alive) {
            ++scene->gone_scene_calls;
            return;
        }
        if (FakeInstance* inst = scene->live_inst(h)) inst->gradient = texture;
    }

    void set_blends(uint32_t h, const kss::BlendEntry* entries, uint32_t count) {
        if (!check_call("set_blends") || !scene) return;
        if (!scene->alive) {
            ++scene->gone_scene_calls;
            return;
        }
        if (FakeInstance* inst = scene->live_inst(h)) inst->blends.assign(entries, entries + count);
    }

    bool refuse_show = false;
    bool refuse_hide = false;

    void set_visibility(uint32_t h, uint32_t views, bool visible) {
        if (!check_call("set_visibility") || !scene) return;
        if (!scene->alive) {
            ++scene->gone_scene_calls;
            return;
        }
        if (visible && refuse_show) return;
        if (!visible && refuse_hide) return;
        if (FakeInstance* inst = scene->live_inst(h)) {
            if (visible) inst->views |= views;
            else inst->views &= ~views;
        }
    }

    bool player_rest(ksm::PlayerRest* out) {
        if (!have_rest) return false;
        *out = rest;
        return true;
    }

    int64_t clock_ns() {
        const int64_t v = fake_clock_ns;
        fake_clock_ns += clock_step_per_call_ns;
        return v;
    }
    int64_t clock_ms() const { return fake_clock_ns / 1'000'000; }

    void world_wind(float out[3]) {
        ++world_wind_calls;
        out[0] = 4.0f, out[1] = 0.0f, out[2] = 0.0f;
    }
};

// Simulates an engine character preview object (LOOK.md §3):
// - 24 slot records with zeroed GUID for hidden slots, primary + secondary instances
// - One-pass or two-pass animation graph evaluation into +e8/+f0 and Submit to base_pose
// - Rewrites transforms, colours, gradients, morphs/regions and visibility (0xffffffff) every Update
struct FakePreview {
    FakeScene scene;
    FakeModelManager* models = nullptr;
    uint32_t base_pose = 0;
    bool has_graph = true;
    bool two_pass = true;
    bool corrupt_finished_mismatch = false;
    bool wrong_finished_count = false;
    bool skip_slot_loop_when_no_graph = true;

    struct SlotRecord {
        kpl::Guid guid{};
        uint32_t primary_handle = 0;
        kpl::Guid secondary_guid{};
        uint32_t secondary_handle = 0;
        uint32_t color[3]{};
        bool colored = true;
        uint32_t gradient = 0;
        std::vector<kss::BlendEntry> blends;
    };
    std::array<SlotRecord, kss::kGameSlots> records{};

    // Graph buffers (two-pass: pass 0 writes intermediate_102, pass 1 writes finished_102 and submits to base_pose).
    kop::Joint intermediate_102[kop::kGameJoints]{};
    kop::Joint finished_102[kop::kGameJoints]{};

    // Optional placed part drawn on this preview by body_places::preview_step.
    struct PlacedPart {
        uint32_t place = 0;
        kpl::Guid model{};
        uint32_t handle = 0;
        uint32_t pose = 0;
        uint32_t color[3]{};
        uint32_t gradient = 0;
        bool visible = true;
        uint64_t list_sequence = 0;
    };
    std::vector<PlacedPart> placed;

    explicit FakePreview(FakeModelManager* m) : models(m) {
        for (uint32_t i = 0; i < kop::kGameJoints; ++i) {
            intermediate_102[i] = {{0, 0, 0, 1}, {0, 0, 0, 0}, {1, 1, 1, 0}};
            finished_102[i] = {{0, 0, 0, 1}, {0, 0, 0, 0}, {1, 1, 1, 0}};
        }
        base_pose = scene.create_pose(kop::kGameJoints);
    }

    uintptr_t preview_id() const { return reinterpret_cast<uintptr_t>(this); }
    uintptr_t scene_id() const { return reinterpret_cast<uintptr_t>(&scene); }
    uintptr_t renderer_id() const { return reinterpret_cast<uintptr_t>(&scene) + 0xa0; }
    uintptr_t pose_store_id_val = 0;
    uintptr_t pose_store_id() const { return pose_store_id_val ? pose_store_id_val : (reinterpret_cast<uintptr_t>(&scene) + 0xb0); }

    struct Options {
        bool valid = true;
        bool marked = true;
        bool enabled = true;
        ksf::Subject subject{};
        uint32_t hide_mask = 0;
        uint32_t blend_mask = 0;
        float turn_rad = 0.0f;
        uint32_t hair_gradient = 0;
        uint32_t beard_gradient = 0;
        std::array<kpl::Guid, kss::kGameSlots> wanted_models{};
        std::array<kpl::Guid, kss::kGameSlots> wanted_secondary{};
        std::array<std::array<uint32_t, 3>, kss::kGameSlots> colors{};
        std::array<bool, kss::kGameSlots> colored{};
        std::vector<kss::BlendEntry> regions;
        bool cancelled = false;
        bool unwinding = false;
        bool subject_still_current = true;
        float head_yaw_rad = 0.0f;
        uint64_t published_list_seq = 0;  // if != 0 and != subject.list_sequence, editor published list B early
        std::vector<std::pair<uint32_t, kpl::Guid>> editor_placed_list;  // (place, model)
        bool drop_old_base_pose = false;
        bool refuse_companion_create = false;
    };

    // Runs one complete preview/Update cycle: on_before -> game Update -> placed parts & regions -> on_after.
    void update(ksf::FigureManager& mgr, FakePreviewGame& game, const kss::RouteSnapshot* routes, const Options& opt,
                int64_t now_ns, int64_t elapsed_ns, std::vector<kss::LogMessage>* logs = nullptr) {
        game.scene = &scene;
        game.models = models;
        game.makes = 0;

        // 1. preview/Update BEFORE
        ksf::BeforeInput bi{};
        bi.preview = preview_id();
        bi.scene = scene.alive ? scene_id() : 0;
        bi.renderer = scene.alive ? renderer_id() : 0;
        bi.pose_store = scene.alive ? pose_store_id() : 0;
        bi.models_mgr = models;
        bi.valid = opt.valid;
        bi.enabled = opt.enabled;
        bi.marked_subject = opt.marked;
        bi.subject = opt.subject;
        const ksf::BeforeToken tok = mgr.on_before(game, bi);

        if (opt.cancelled) {
            ksf::AfterInput ai{};
            ai.token = tok;
            ai.cancelled = true;
            ai.now_ns = now_ns;
            ai.elapsed_ns = elapsed_ns;
            const bool prev_full = scene.scene_full;
        if (opt.refuse_companion_create) scene.scene_full = true;
        mgr.on_after(game, routes, ai, logs);
        scene.scene_full = prev_full;
            return;
        }

        // 2. Game preview/Update body (0x2464a0)
        if (!opt.valid) {
            // Invalid options: game removes primary/secondary instances and releases base_pose (LOOK.md §3).
            for (auto& r : records) {
                if (r.primary_handle) {
                    scene.remove_instance(r.primary_handle, models);
                    r.primary_handle = 0;
                }
                if (r.secondary_handle) {
                    scene.remove_instance(r.secondary_handle, models);
                    r.secondary_handle = 0;
                }
                r.guid = {};
                r.secondary_guid = {};
            }
            for (auto& pp : placed) {
                if (pp.handle) scene.remove_instance(pp.handle, models);
            }
            placed.clear();
            if (base_pose) {
                scene.release_pose(base_pose);
                base_pose = 0;
            }
            ksf::AfterInput ai{};
            ai.token = tok;
            ai.now_ns = now_ns;
            ai.elapsed_ns = elapsed_ns;
            const bool prev_full = scene.scene_full;
        if (opt.refuse_companion_create) scene.scene_full = true;
        mgr.on_after(game, routes, ai, logs);
        scene.scene_full = prev_full;
            return;
        }

        if (opt.drop_old_base_pose || !base_pose) {
            for (auto& r : records) {
                if (r.primary_handle) {
                    scene.remove_instance(r.primary_handle, models);
                    r.primary_handle = 0;
                }
                if (r.secondary_handle) {
                    scene.remove_instance(r.secondary_handle, models);
                    r.secondary_handle = 0;
                }
            }
            for (auto& pp : placed) {
                if (pp.handle) {
                    scene.remove_instance(pp.handle, models);
                    pp.handle = 0;
                    pp.pose = 0;
                }
            }
            if (base_pose) scene.release_pose(base_pose);
            base_pose = scene.create_pose(kop::kGameJoints);
        }

        // Graph evaluation (one-pass or two-pass).
        if (has_graph && base_pose) {
            if (two_pass) {
                // Pass 0 writes an intentionally distinct intermediate pose to intermediate_102.
                intermediate_102[17].turn[0] = 0.5f;
                intermediate_102[17].turn[3] = std::sqrt(0.75f);
            }
            // Final pass writes finished_102 (head yaw) and submits to base_pose.
            const float h = opt.head_yaw_rad * 0.5f;
            finished_102[17].turn[0] = 0.0f;
            finished_102[17].turn[1] = std::sin(h);
            finished_102[17].turn[2] = 0.0f;
            finished_102[17].turn[3] = std::cos(h);
            scene.submit_pose(base_pose, finished_102, kop::kGameJoints);
        }

        if (opt.unwinding) {
            // Simulated unwind partway through preview/Update.
            ksf::AfterInput ai{};
            ai.token = tok;
            ai.unwinding = true;
            ai.now_ns = now_ns;
            ai.elapsed_ns = elapsed_ns;
            const bool prev_full = scene.scene_full;
        if (opt.refuse_companion_create) scene.scene_full = true;
        mgr.on_after(game, routes, ai, logs);
        scene.scene_full = prev_full;
            return;
        }

        // 24-slot loop (0x2470c0..0x247586): only runs with graph & base_pose.
        const kpl::Transform tf = ksf::figure_transform(opt.turn_rad);
        if (has_graph && base_pose) {
            for (uint32_t s = 0; s < kss::kGameSlots; ++s) {
                SlotRecord& r = records[s];
                // Hidden slot writes ZERO GUID in preview (C-figures.md #12).
                const bool hidden = (opt.hide_mask >> s) & 1u;
                const kpl::Guid want = hidden ? kpl::Guid{} : opt.wanted_models[s];
                const kpl::Guid want2 = hidden ? kpl::Guid{} : opt.wanted_secondary[s];
                if (r.primary_handle && r.guid != want) {
                    scene.remove_instance(r.primary_handle, models);
                    r.primary_handle = 0;
                }
                if (r.secondary_handle && r.secondary_guid != want2) {
                    scene.remove_instance(r.secondary_handle, models);
                    r.secondary_handle = 0;
                }
                r.guid = want;
                r.secondary_guid = want2;
                if (!r.primary_handle && !want.zero()) {
                    r.primary_handle = scene.create_instance(want, tf, models);
                    if (r.primary_handle) scene.bind_pose(r.primary_handle, base_pose);
                }
                if (!r.secondary_handle && !want2.zero()) {
                    r.secondary_handle = scene.create_instance(want2, tf, models);
                    if (r.secondary_handle) scene.bind_pose(r.secondary_handle, base_pose);
                }
                r.colored = opt.colored[s];
                r.color[0] = opt.colors[s][0];
                r.color[1] = opt.colors[s][1];
                r.color[2] = opt.colors[s][2];
                r.gradient = (s == kHairSlot) ? opt.hair_gradient : (s == kBeardSlot ? opt.beard_gradient : 0u);
                if (r.primary_handle) {
                    if (auto* inst = scene.live_inst(r.primary_handle)) {
                        inst->transform = tf;
                        if (r.colored) {
                            inst->color[0] = r.color[0];
                            inst->color[1] = r.color[1];
                            inst->color[2] = r.color[2];
                        }
                        if (r.gradient) inst->gradient = r.gradient;
                        // Regions / morphs applied every Update (body_places / body_regions at priority 0).
                        inst->blends = opt.regions;
                        // Preview rewrites visibility every Update (0x24752a).
                        inst->views = kss::kAllViews;
                    }
                }
                if (r.secondary_handle) {
                    if (auto* inst2 = scene.live_inst(r.secondary_handle)) {
                        inst2->transform = tf;
                        inst2->views = kss::kAllViews;
                    }
                }
            }

            // Editor placed parts (matching body_places.cpp sequence guard: list B must NOT bind onto old slot A).
            const bool list_matches =
                opt.editor_placed_list.empty() || !opt.subject.list_sequence ||
                opt.published_list_seq == 0 || opt.published_list_seq == opt.subject.list_sequence;
            if (!list_matches) {
                for (auto& pp : placed)
                    if (pp.handle) scene.remove_instance(pp.handle, models);
                placed.clear();
            } else {
                // Reconcile placed list.
                for (auto it = placed.begin(); it != placed.end();) {
                    const bool keep = std::any_of(opt.editor_placed_list.begin(), opt.editor_placed_list.end(),
                                                  [&](const auto& kv) { return kv.first == it->place; });
                    if (!keep) {
                        if (it->handle) scene.remove_instance(it->handle, models);
                        it = placed.erase(it);
                    } else {
                        ++it;
                    }
                }
                for (const auto& [place_id, mguid] : opt.editor_placed_list) {
                    auto it = std::find_if(placed.begin(), placed.end(),
                                           [&](const PlacedPart& p) { return p.place == place_id; });
                    if (it == placed.end()) {
                        placed.push_back({place_id, mguid, 0, 0, {11, 22, 33}, opt.hair_gradient, true, opt.published_list_seq});
                        it = std::prev(placed.end());
                    }
                    if (it->handle && it->model != mguid) {
                        scene.remove_instance(it->handle, models);
                        it->handle = 0;
                    }
                    it->model = mguid;
                    if (!it->handle && !mguid.zero()) {
                        it->handle = scene.create_instance(mguid, tf, models);
                        if (it->handle) {
                            scene.bind_pose(it->handle, base_pose);
                            it->pose = base_pose;
                        }
                    }
                    if (auto* inst = scene.live_inst(it->handle)) inst->transform = tf;
                }
            }
        }

        // 3. preview/Update AFTER (priority +100)
        ksf::AfterInput ai{};
        ai.token = tok;
        ai.subject_still_current = opt.subject_still_current;
        ai.now_ns = now_ns;
        ai.elapsed_ns = elapsed_ns;
        ai.has_graph = has_graph;
        ai.base_pose = base_pose;
        ai.has_finished_102 = has_graph && !wrong_finished_count;
        if (ai.has_finished_102) {
            std::memcpy(ai.finished_102, finished_102, sizeof finished_102);
            if (corrupt_finished_mismatch) ai.finished_102[17].place[0] += 0.5f;
        }
        ai.blend_mask = opt.blend_mask;
        ai.turn_rad = opt.turn_rad;
        for (uint32_t s = 0; s < kss::kGameSlots; ++s) {
            const SlotRecord& r = records[s];
            kss::SlotInput si{};
            si.key = {kss::SlotKind::GameSlot, s};
            si.source_model = r.guid;
            si.orig_handle = r.primary_handle;
            si.has_colors = r.colored;
            si.colors[0] = r.color[0];
            si.colors[1] = r.color[1];
            si.colors[2] = r.color[2];
            si.gradient = r.gradient;
            if (r.primary_handle) {
                if (const auto* inst = scene.live_inst(r.primary_handle)) {
                    si.intended_views = inst->views;
                    si.views_valid = true;
                    si.blend_count = static_cast<uint32_t>(std::min(inst->blends.size(), size_t{kss::kMaxBlends}));
                    for (uint32_t b = 0; b < si.blend_count; ++b) si.blends[b] = inst->blends[b];
                }
            }
            ai.slots.push_back(si);
        }
        for (const PlacedPart& pp : placed) {
            kss::SlotInput si{};
            si.key = {kss::SlotKind::PlacedPart, pp.place};
            si.source_model = pp.model;
            si.orig_handle = pp.handle;
            si.has_colors = true;
            si.colors[0] = pp.color[0];
            si.colors[1] = pp.color[1];
            si.colors[2] = pp.color[2];
            si.gradient = pp.gradient;
            si.intended_views = pp.visible ? kss::kAllViews : 0u;
            si.views_valid = true;
            ai.slots.push_back(si);
        }
        const bool prev_full = scene.scene_full;
        if (opt.refuse_companion_create) scene.scene_full = true;
        mgr.on_after(game, routes, ai, logs);
        scene.scene_full = prev_full;
        scene.verify_pose_lists();
        CHECK(scene.release_with_links_errors == 0);
        CHECK(scene.cycle_errors == 0);
        CHECK(scene.gone_scene_calls == 0);
        if (models) CHECK(models->gone_calls == 0);
    }

    // Counts how many live visible instances (original + companion) currently show for a game slot.
    int visible_count_for_slot(uint32_t slot, uint32_t comp_handle) const {
        int n = 0;
        const uint32_t orig = records[slot].primary_handle;
        if (orig) {
            const uint32_t i = FakeScene::idx_of(orig), g = FakeScene::gen_of(orig);
            if (i < scene.instances.size() && scene.instances[i].alive && scene.instances[i].generation == g &&
                scene.instances[i].views != 0)
                ++n;
        }
        if (comp_handle) {
            const uint32_t i = FakeScene::idx_of(comp_handle), g = FakeScene::gen_of(comp_handle);
            if (i < scene.instances.size() && scene.instances[i].alive && scene.instances[i].generation == g &&
                scene.instances[i].views != 0)
                ++n;
        }
        return n;
    }

    void destroy_scene() { scene.alive = false; }
};

// ---- Test 1: Ten styles in a row and back to the first, with slow, failed, and refused loads/poses/instances ----
void test_ten_styles_rapid_browsing() {
    FakeModelManager models;
    std::map<kop::Uuid, uint32_t> skel_joints;
    std::vector<std::shared_ptr<const kst::File>> files;
    std::vector<std::pair<kpl::Guid, kpl::Guid>> styles;
    for (uint32_t i = 0; i < 10; ++i) {
        const kpl::Guid src = make_guid(100 + i, 0x1000);
        const kpl::Guid comp = make_guid(200 + i, 0x2000);
        styles.push_back({src, comp});
        // Styles 0..4 share set 10; styles 5..9 each have their own set 15..19.
        if (i >= 5) {
            auto f = make_strand_file(10 + i, "testmod:hair" + std::to_string(i), 500 + i, {{src, comp}});
            skel_joints[f->set.skeleton] = f->own();
            files.push_back(std::move(f));
        }
    }
    {
        std::vector<std::pair<kpl::Guid, kpl::Guid>> first5(styles.begin(), styles.begin() + 5);
        auto f = make_strand_file(10, "testmod:hair_shared", 500, first5);
        skel_joints[f->set.skeleton] = f->own();
        files.push_back(std::move(f));
    }
    const auto routes = build_routes(files);

    // Inject slow, failed and missing loads on specific styles.
    models.get(styles[1].second).load_delay = 3;      // slow load
    models.get(styles[2].second).fail_load = true;    // failed load
    models.get(styles[3].second).missing = true;      // missing companion
    models.get(styles[7].second).load_delay = 2;      // slow load on separate set

    FakePreview preview(&models);
    FakePreviewGame game{};
    game.skel_joints = &skel_joints;
    game.rest = make_player_rest();
    ksf::FigureManager mgr;

    FakePreview::Options opt{};
    opt.subject = {ksf::SubjectMode::Barber, 0, 1, 1, 0};
    opt.wanted_models[kHairSlot] = styles[0].first;
    opt.colored[kHairSlot] = true;
    opt.colors[kHairSlot] = {0x112233, 0x445566, 0x778899};

    int64_t t = 1'000'000'000LL;
    constexpr int64_t dt = 16'666'667LL;

    // Frame 1: first-update hold on brand-new base_pose -> rest model visible, no companion yet.
    preview.update(mgr, game, routes.get(), opt, t, dt);
    CHECK(preview.visible_count_for_slot(kHairSlot, mgr.companion_handle(preview.preview_id(), {kss::SlotKind::GameSlot, kHairSlot})) == 1);
    CHECK(mgr.companion_handle(preview.preview_id(), {kss::SlotKind::GameSlot, kHairSlot}) == 0);

    // Frame 2: Style 0 switches to companion!
    t += dt;
    preview.update(mgr, game, routes.get(), opt, t, dt);
    {
        const uint32_t c = mgr.companion_handle(preview.preview_id(), {kss::SlotKind::GameSlot, kHairSlot});
        CHECK(c != 0);
        CHECK(preview.scene.live_inst(c)->model == styles[0].second);
        CHECK(preview.visible_count_for_slot(kHairSlot, c) == 1);
        CHECK(preview.scene.live_inst(preview.records[kHairSlot].primary_handle)->views == 0);
        CHECK(game.world_wind_calls == 0);  // indoors: zero wind
    }

    // Browse through styles 1..9 at every single update, then back to style 0.
    for (uint32_t idx = 1; idx <= 10; ++idx) {
        const uint32_t si = idx % 10;
        t += dt;
        models.tick_loads();
        preview.scene.refuse_pose_create = (si == 6);  // style 6: refused pose creation
        opt.refuse_companion_create = (si == 8);       // style 8: refused companion instance creation
        opt.wanted_models[kHairSlot] = styles[si].first;
        preview.update(mgr, game, routes.get(), opt, t, dt);
        preview.scene.refuse_pose_create = false;
        opt.refuse_companion_create = false;

        const uint32_t c = mgr.companion_handle(preview.preview_id(), {kss::SlotKind::GameSlot, kHairSlot});
        // Invariant: at EVERY step, EXACTLY ONE version visible!
        CHECK(preview.visible_count_for_slot(kHairSlot, c) == 1);
        // Never an old style!
        if (c != 0) {
            CHECK(preview.scene.live_inst(c)->model == styles[si].second);
            CHECK(preview.scene.live_inst(preview.records[kHairSlot].primary_handle)->views == 0);
        } else {
            CHECK(preview.scene.live_inst(preview.records[kHairSlot].primary_handle)->model == styles[si].first);
            CHECK(preview.scene.live_inst(preview.records[kHairSlot].primary_handle)->views == kss::kAllViews);
        }
        // Slow / failed / refused styles MUST stay on their rest model without leaving an old companion behind.
        if (si == 1 || si == 2 || si == 3 || si == 6 || si == 7 || si == 8) {
            CHECK(c == 0);
        } else {
            CHECK(c != 0);
        }
    }

    // After returning to style 0, companion 0 is active and only 1 strand pose + 1 base pose are alive.
    CHECK(mgr.companion_handle(preview.preview_id(), {kss::SlotKind::GameSlot, kHairSlot}) != 0);
    CHECK(preview.scene.live_pose_count() == 2);

    // Clean close with invalid update: zero companions, zero strand poses, zero leaked model refs!
    opt.valid = false;
    preview.update(mgr, game, routes.get(), opt, 0, 0);
    CHECK(!mgr.has_live_resources());
    CHECK(preview.scene.live_instance_count() == 0);
    CHECK(preview.scene.live_pose_count() == 0);
    CHECK(models.total_refs() == 0);
}

// ---- Test 2: Shared inventory/tinting preview AND separate creator preview alive at once with same integer handles ----
void test_two_previews_same_handles_and_identical_outfits() {
    FakeModelManager models;
    std::map<kop::Uuid, uint32_t> skel_joints;
    const kpl::Guid src = make_guid(300, 0x1000), comp = make_guid(301, 0x2000);
    auto f = make_strand_file(20, "testmod:longhair", 600, {{src, comp}});
    skel_joints[f->set.skeleton] = f->own();
    const auto routes = build_routes({f});

    FakePreview inv_tint(&models);  // shared by inventory & tinting
    FakePreview creator(&models);   // separate creator preview
    // Both scenes allocate the EXACT same integer handles (base_pose = 0x10001, inst = 0x10001, strand_pose = 0x10002)!
    CHECK(inv_tint.base_pose == creator.base_pose);

    FakePreviewGame game{};
    game.skel_joints = &skel_joints;
    game.rest = make_player_rest();
    ksf::FigureManager mgr;

    FakePreview::Options inv_opt{};
    inv_opt.subject = {ksf::SubjectMode::None, 0, 1, 0, 0};  // inventory/tinting (no placed list!)
    inv_opt.wanted_models[kHairSlot] = src;

    FakePreview::Options cr_opt{};
    cr_opt.subject = {ksf::SubjectMode::Creator, 2, 1, 10, 50};  // creator slot 2 with IDENTICAL outfit!
    cr_opt.wanted_models[kHairSlot] = src;

    int64_t t = 1'000'000'000LL;
    constexpr int64_t dt = 16'666'667LL;

    // Warm up both previews simultaneously.
    for (int step = 0; step < 3; ++step) {
        t += dt;
        inv_opt.turn_rad = step * 0.4f;  // turn inventory figure
        inv_tint.update(mgr, game, routes.get(), inv_opt, t, dt);
        creator.update(mgr, game, routes.get(), cr_opt, t, dt);
    }

    const uint32_t inv_pose = mgr.pose_handle(inv_tint.preview_id(), 20);
    const uint32_t cr_pose = mgr.pose_handle(creator.preview_id(), 20);
    const uint32_t inv_comp = mgr.companion_handle(inv_tint.preview_id(), {kss::SlotKind::GameSlot, kHairSlot});
    const uint32_t cr_comp = mgr.companion_handle(creator.preview_id(), {kss::SlotKind::GameSlot, kHairSlot});
    CHECK(inv_pose != 0 && cr_pose != 0 && inv_pose == cr_pose);  // SAME integer handle in two different scenes!
    CHECK(inv_comp != 0 && cr_comp != 0 && inv_comp == cr_comp);  // SAME integer handle in two different scenes!
    CHECK(inv_tint.visible_count_for_slot(kHairSlot, inv_comp) == 1);
    CHECK(creator.visible_count_for_slot(kHairSlot, cr_comp) == 1);

    // Turning inventory figure moves inventory hair; creator figure stays still (independent solver states!).
    const kop::Joint inv_j = inv_tint.scene.live_pose(inv_pose)->locals[102];
    const kop::Joint cr_j = creator.scene.live_pose(cr_pose)->locals[102];
    CHECK(std::memcmp(&inv_j, &cr_j, sizeof inv_j) != 0);

    // Destroy inventory scene WITHOUT valid=0: updating creator MUST NEVER call into gone inv_tint.scene!
    inv_tint.destroy_scene();
    t += dt;
    creator.update(mgr, game, routes.get(), cr_opt, t, dt);
    CHECK(inv_tint.scene.gone_scene_calls == 0);
    CHECK(mgr.companion_handle(creator.preview_id(), {kss::SlotKind::GameSlot, kHairSlot}) == cr_comp);

    // Identical outfit in creator slot 3 (same preview, same models, different slot): resets solver state cleanly!
    const int cr_releases_before = creator.scene.pose_releases;
    cr_opt.subject = {ksf::SubjectMode::Creator, 3, 1, 11, 51};
    t += dt;
    creator.update(mgr, game, routes.get(), cr_opt, t, dt);
    CHECK(creator.scene.pose_releases > cr_releases_before);  // slot 2's pose cleanly released before slot 3!
    CHECK(creator.visible_count_for_slot(kHairSlot, mgr.companion_handle(creator.preview_id(), {kss::SlotKind::GameSlot, kHairSlot})) == 1);

    // Clean up creator; shutdown forgets inv_tint without touching gone scene.
    cr_opt.valid = false;
    creator.update(mgr, game, routes.get(), cr_opt, 0, 0);
    mgr.forget_all();
    CHECK(inv_tint.scene.gone_scene_calls == 0);
    CHECK(creator.scene.gone_scene_calls == 0);
}

// ---- Test 3: Pure GUID route (no placed list), unmarked figure, secondary handle untouched, shared pose with placed part ----
void test_pure_guid_unmarked_secondary_and_shared_placed_pose() {
    FakeModelManager models;
    std::map<kop::Uuid, uint32_t> skel_joints;
    const kpl::Guid src_hair = make_guid(400, 0x1000), comp_hair = make_guid(401, 0x2000);
    const kpl::Guid src_tail = make_guid(402, 0x1000), comp_tail = make_guid(403, 0x2000);
    const kpl::Guid sec_model = make_guid(499, 0x3000);
    auto f = make_strand_file(30, "testmod:sharedset", 700, {{src_hair, comp_hair}, {src_tail, comp_tail}});
    skel_joints[f->set.skeleton] = f->own();
    const auto routes = build_routes({f});

    FakePreview preview(&models);
    FakePreviewGame game{};
    game.skel_joints = &skel_joints;
    game.rest = make_player_rest();
    ksf::FigureManager mgr;

    // 1. Unmarked figure (journal / other character) wearing the exact same routed style: keeps rest model, zero poses!
    FakePreview::Options opt{};
    opt.marked = false;
    opt.wanted_models[kHairSlot] = src_hair;
    opt.wanted_secondary[kHairSlot] = sec_model;
    int64_t t = 1'000'000'000LL;
    constexpr int64_t dt = 16'666'667LL;
    for (int i = 0; i < 3; ++i) {
        t += dt;
        preview.update(mgr, game, routes.get(), opt, t, dt);
    }
    CHECK(mgr.companion_handle(preview.preview_id(), {kss::SlotKind::GameSlot, kHairSlot}) == 0);
    CHECK(preview.scene.pose_creates == 1);  // only the game's base_pose!
    CHECK(preview.scene.live_inst(preview.records[kHairSlot].primary_handle)->views == kss::kAllViews);
    CHECK(preview.scene.live_inst(preview.records[kHairSlot].secondary_handle)->views == kss::kAllViews);

    // 2. Now marked figure wearing ONLY pure GUID-routed hair (NO placed list!) + secondary model untouched.
    opt.marked = true;
    opt.subject = {ksf::SubjectMode::None, 0, 1, 0, 0};
    for (int i = 0; i < 2; ++i) {
        t += dt;
        preview.update(mgr, game, routes.get(), opt, t, dt);
    }
    const uint32_t hair_comp = mgr.companion_handle(preview.preview_id(), {kss::SlotKind::GameSlot, kHairSlot});
    CHECK(hair_comp != 0);
    CHECK(preview.visible_count_for_slot(kHairSlot, hair_comp) == 1);
    // Secondary instance handle must stay completely untouched!
    CHECK(preview.scene.live_inst(preview.records[kHairSlot].secondary_handle)->views == kss::kAllViews);
    CHECK(preview.scene.live_inst(preview.records[kHairSlot].secondary_handle)->pose == preview.base_pose);

    // 3. Add a placed part using the SAME strand set (30) on the figure: BOTH share ONE scene-local pose and ONE solver step!
    opt.editor_placed_list = {{77, src_tail}};
    opt.subject.list_sequence = 5;
    opt.published_list_seq = 5;
    t += dt;
    preview.update(mgr, game, routes.get(), opt, t, dt);
    const uint32_t shared_pose = mgr.pose_handle(preview.preview_id(), 30);
    const uint32_t c_hair = mgr.companion_handle(preview.preview_id(), {kss::SlotKind::GameSlot, kHairSlot});
    const uint32_t c_tail = mgr.companion_handle(preview.preview_id(), {kss::SlotKind::PlacedPart, 77});
    CHECK(shared_pose != 0 && c_hair != 0 && c_tail != 0);
    CHECK(preview.scene.live_inst(c_hair)->pose == shared_pose);
    CHECK(preview.scene.live_inst(c_tail)->pose == shared_pose);
    CHECK(mgr.pose_dep_count(preview.preview_id(), shared_pose) == 2);
    CHECK(preview.scene.live_pose(shared_pose)->count == 2);

    const uint64_t steps_before = mgr.stats(preview.preview_id()).solver_steps;
    t += dt;
    preview.update(mgr, game, routes.get(), opt, t, dt);
    CHECK(mgr.stats(preview.preview_id()).solver_steps == steps_before + 1);  // ONE step for both slots!

    // 4. Editor publishes list B (seq 6) BEFORE the last update of slot A (seq 5): list B must NOT bind onto A!
    opt.published_list_seq = 6;
    t += dt;
    preview.update(mgr, game, routes.get(), opt, t, dt);
    CHECK(mgr.companion_handle(preview.preview_id(), {kss::SlotKind::PlacedPart, 77}) == 0);
    CHECK(mgr.pose_dep_count(preview.preview_id(), shared_pose) == 1);  // only hair remains!

    // 5. Switch to unmarked figure on same live preview: cleans up in BEFORE while scene is alive!
    opt.marked = false;
    t += dt;
    preview.update(mgr, game, routes.get(), opt, t, dt);
    CHECK(!mgr.has_live_resources(preview.preview_id()));
    CHECK(preview.scene.live_pose_count() == 1);  // only base_pose!
    CHECK(preview.scene.live_inst(preview.records[kHairSlot].primary_handle)->views == kss::kAllViews);
}

// ---- Test 4: Body change, hat/hood/hidden zero GUID, colours (incl. colored=0), gradient, regions, turning, thickness ----
void test_appearance_body_hat_turn_thickness() {
    FakeModelManager models;
    std::map<kop::Uuid, uint32_t> skel_joints;
    const kpl::Guid src = make_guid(500, 0x1000), comp = make_guid(501, 0x2000);
    const kpl::Guid hat_hair_unrouted = make_guid(502, 0x1000);
    auto f = make_strand_file(40, "testmod:barberhair", 800, {{src, comp}}, /*two_bodies=*/true);
    skel_joints[f->set.skeleton] = f->own();
    const auto routes = build_routes({f});

    FakePreview preview(&models);
    FakePreviewGame game{};
    game.skel_joints = &skel_joints;
    game.rest = make_player_rest();
    game.has_shape_thickness = true;
    for (uint32_t i = 0; i < kop::kGameJoints; ++i) game.shape_thickness[i] = 1.15f;
    ksf::FigureManager mgr;

    FakePreview::Options opt{};
    opt.subject = {ksf::SubjectMode::Barber, 0, 1, 1, 0};
    opt.wanted_models[kHairSlot] = src;
    opt.colored[kHairSlot] = true;
    opt.colors[kHairSlot] = {0xaa1122, 0xbb3344, 0xcc5566};
    opt.hair_gradient = 777;
    kss::BlendEntry reg{};
    reg.shape[0] = 0x5a;
    reg.weight = 1.0f;
    opt.regions = {reg};

    int64_t t = 1'000'000'000LL;
    constexpr int64_t dt = 16'666'667LL;
    for (int i = 0; i < 2; ++i) {
        t += dt;
        preview.update(mgr, game, routes.get(), opt, t, dt);
    }
    const uint32_t c1 = mgr.companion_handle(preview.preview_id(), {kss::SlotKind::GameSlot, kHairSlot});
    const uint32_t p1 = mgr.pose_handle(preview.preview_id(), 40);
    CHECK(c1 != 0 && p1 != 0);
    // Thickness published BEFORE first visible use, with the right own parents!
    CHECK(game.published_thickness.count(p1) == 1);
    CHECK(game.published_thickness[p1].total_joints == kop::kGameJoints + 4);
    CHECK(game.published_thickness[p1].parents == f->set.parents);
    // Appearance copied: colours, gradient, regions!
    {
        const auto* ci = preview.scene.live_inst(c1);
        CHECK(ci->color[0] == 0xaa1122 && ci->color[1] == 0xbb3344 && ci->color[2] == 0xcc5566);
        CHECK(ci->gradient == 777);
        CHECK(ci->blends.size() == 1 && ci->blends[0].shape[0] == 0x5a && ci->blends[0].weight == 1.0f);
    }

    // Colour cleared (colored == 0): companion recreated cleanly without stale color writes!
    opt.colored[kHairSlot] = false;
    opt.hair_gradient = 888;
    t += dt;
    preview.update(mgr, game, routes.get(), opt, t, dt);
    const uint32_t c2 = mgr.companion_handle(preview.preview_id(), {kss::SlotKind::GameSlot, kHairSlot});
    CHECK(c2 != 0 && c2 != c1);
    CHECK(preview.scene.live_inst(c2)->color_writes == 0);
    CHECK(preview.scene.live_inst(c2)->gradient == 888);

    // Body change (male -> female, bit 0 of blend_mask): switches right at once to female resting pose!
    const kop::Joint male_root = preview.scene.live_pose(p1)->locals[102];
    opt.blend_mask = kpl::kFemale;
    t += dt;
    preview.update(mgr, game, routes.get(), opt, t, dt);
    const uint32_t c_fem = mgr.companion_handle(preview.preview_id(), {kss::SlotKind::GameSlot, kHairSlot});
    CHECK(c_fem != 0);
    const kop::Joint fem_root = preview.scene.live_pose(p1)->locals[102];
    CHECK(std::fabs(fem_root.turn[0] - male_root.turn[0]) > 0.05f);

    // Turning the figure swings the hair! (Joint 102..104 orient along segments; leaf tip 105 has no child segment.)
    const kop::Joint before_turn = preview.scene.live_pose(p1)->locals[102];
    for (int i = 1; i <= 4; ++i) {
        opt.turn_rad = static_cast<float>(i) * 0.45f;
        t += dt;
        preview.update(mgr, game, routes.get(), opt, t, dt);
    }
    const kop::Joint after_turn = preview.scene.live_pose(p1)->locals[102];
    CHECK(std::memcmp(&before_turn, &after_turn, sizeof before_turn) != 0);
    const kpl::Transform want_tf = ksf::figure_transform(opt.turn_rad);
    const uint32_t c_now = mgr.companion_handle(preview.preview_id(), {kss::SlotKind::GameSlot, kHairSlot});
    CHECK(std::fabs(preview.scene.live_inst(c_now)->transform.turn.y - want_tf.turn.y) < 1e-5f);

    // Hat hides hair -> preview writes ZERO GUID (C-figures.md #12): companion & pose gone in the SAME update!
    opt.hide_mask = 1u << kHairSlot;
    t += dt;
    preview.update(mgr, game, routes.get(), opt, t, dt);
    CHECK(preview.records[kHairSlot].guid.zero());
    CHECK(mgr.companion_handle(preview.preview_id(), {kss::SlotKind::GameSlot, kHairSlot}) == 0);
    CHECK(mgr.pose_handle(preview.preview_id(), 40) == 0);
    CHECK(game.published_thickness.empty());  // unpublished immediately on pose retirement!

    // Hat off -> hair returns and switches cleanly!
    opt.hide_mask = 0;
    t += dt;
    preview.update(mgr, game, routes.get(), opt, t, dt);
    CHECK(mgr.companion_handle(preview.preview_id(), {kss::SlotKind::GameSlot, kHairSlot}) != 0);

    // Hood swaps hair to unrouted short variant -> companion gone in same update, short rest model visible!
    opt.wanted_models[kHairSlot] = hat_hair_unrouted;
    t += dt;
    preview.update(mgr, game, routes.get(), opt, t, dt);
    CHECK(mgr.companion_handle(preview.preview_id(), {kss::SlotKind::GameSlot, kHairSlot}) == 0);
    CHECK(preview.scene.live_inst(preview.records[kHairSlot].primary_handle)->views == kss::kAllViews);
}

// ---- Test 5: Time rules (equal, zero, backward, 0.5 s gap, 2.0 s gap), one-pass/two-pass, cancelled/unwound/mismatch ----
void test_time_graphs_cancel_unwind_and_budget() {
    FakeModelManager models;
    std::map<kop::Uuid, uint32_t> skel_joints;
    const kpl::Guid src1 = make_guid(600, 0x1000), comp1 = make_guid(601, 0x2000);
    const kpl::Guid src2 = make_guid(602, 0x1000), comp2 = make_guid(603, 0x2000);
    auto f1 = make_strand_file(50, "testmod:hair_t", 900, {{src1, comp1}});
    auto f2 = make_strand_file(51, "testmod:cape_t", 901, {{src2, comp2}});
    skel_joints[f1->set.skeleton] = f1->own();
    skel_joints[f2->set.skeleton] = f2->own();
    const auto routes = build_routes({f1, f2});

    FakePreview preview(&models);
    preview.two_pass = false;  // test one-pass graph first
    FakePreviewGame game{};
    game.skel_joints = &skel_joints;
    game.rest = make_player_rest();
    ksf::FigureManager mgr;

    FakePreview::Options opt{};
    opt.subject = {ksf::SubjectMode::None, 0, 1, 0, 0};
    opt.wanted_models[kHairSlot] = src1;

    int64_t t = 1'000'000'000LL;
    constexpr int64_t dt = 16'666'667LL;
    preview.update(mgr, game, routes.get(), opt, t, dt);
    t += dt;
    preview.update(mgr, game, routes.get(), opt, t, dt);
    CHECK(mgr.companion_handle(preview.preview_id(), {kss::SlotKind::GameSlot, kHairSlot}) != 0);

    // Rejecting the middle span, then refreshing at the same timestamp, must
    // leave exactly the same solver interval as skipping the middle visit.
    const auto after_gap = [&](bool rejected) {
        FakeModelManager local_models;
        FakePreview p(&local_models);
        FakePreviewGame g{};
        g.skel_joints = &skel_joints;
        g.rest = make_player_rest();
        ksf::FigureManager m;
        auto o = opt;
        constexpr int64_t interval = 15'625'000;  // exactly 1/64 s for a byte comparison
        for (int i = 0; i < 6; ++i) {
            o.turn_rad = 0.2f * static_cast<float>(i);
            p.update(m, g, routes.get(), o, t + i * interval, interval);
        }
        if (rejected) {
            p.wrong_finished_count = true;
            p.update(m, g, routes.get(), o, t + 8 * interval, interval);
            p.wrong_finished_count = false;
            p.update(m, g, routes.get(), o, t + 8 * interval, interval);
        }
        o.turn_rad = 1.3f;
        p.update(m, g, routes.get(), o, t + 9 * interval, interval);
        const auto* pose = p.scene.live_pose(m.pose_handle(p.preview_id(), f1->set.number));
        CHECK(pose && pose->locals.size() == 106);
        return pose ? pose->locals : std::vector<kop::Joint>{};
    };
    const auto gap = after_gap(false), rejected = after_gap(true);
    CHECK(gap.size() == 106 && rejected.size() == 106 &&
          std::memcmp(gap.data() + 102, rejected.data() + 102, 4 * sizeof(kop::Joint)) == 0);

    // Switch to two-pass graph and excite motion by turning.
    preview.two_pass = true;
    for (int i = 1; i <= 4; ++i) {
        opt.turn_rad = static_cast<float>(i) * 0.35f;
        t += dt;
        preview.update(mgr, game, routes.get(), opt, t, dt);
    }

    // 1. Equal (repeated) timestamp: steps NOTHING, companion stays visible!
    const uint64_t steps_eq = mgr.stats(preview.preview_id()).solver_steps;
    preview.update(mgr, game, routes.get(), opt, t, dt);  // same `t`!
    CHECK(mgr.stats(preview.preview_id()).solver_steps == steps_eq);
    CHECK(mgr.companion_handle(preview.preview_id(), {kss::SlotKind::GameSlot, kHairSlot}) != 0);
    CHECK(preview.visible_count_for_slot(kHairSlot, mgr.companion_handle(preview.preview_id(), {kss::SlotKind::GameSlot, kHairSlot})) == 1);

    // 2. Cancelled and unwinding updates: step NOTHING and do NOT corrupt clock!
    opt.cancelled = true;
    preview.update(mgr, game, routes.get(), opt, t + dt, dt);
    CHECK(mgr.stats(preview.preview_id()).solver_steps == steps_eq);
    opt.cancelled = false;
    opt.unwinding = true;
    preview.update(mgr, game, routes.get(), opt, t + dt, dt);
    CHECK(mgr.stats(preview.preview_id()).solver_steps == steps_eq);
    opt.unwinding = false;

    // 3. +e8/+f0 mismatch against base pose locals OR wrong count != 102: rejected cleanly, rest model visible!
    preview.corrupt_finished_mismatch = true;
    t += dt;
    preview.update(mgr, game, routes.get(), opt, t, dt);
    CHECK(mgr.companion_handle(preview.preview_id(), {kss::SlotKind::GameSlot, kHairSlot}) == 0);
    CHECK(preview.visible_count_for_slot(kHairSlot, 0) == 1);
    preview.corrupt_finished_mismatch = false;

    preview.wrong_finished_count = true;
    t += dt;
    preview.update(mgr, game, routes.get(), opt, t, dt);
    CHECK(mgr.companion_handle(preview.preview_id(), {kss::SlotKind::GameSlot, kHairSlot}) == 0);
    preview.wrong_finished_count = false;

    // Recovers cleanly when finished_102 matches again!
    t += dt;
    preview.update(mgr, game, routes.get(), opt, t, dt);
    CHECK(mgr.companion_handle(preview.preview_id(), {kss::SlotKind::GameSlot, kHairSlot}) != 0);

    // 4. Null graph -> cleanly recovers original visibility without leaving hair invisible!
    preview.has_graph = false;
    t += dt;
    preview.update(mgr, game, routes.get(), opt, t, dt);
    CHECK(mgr.companion_handle(preview.preview_id(), {kss::SlotKind::GameSlot, kHairSlot}) == 0);
    CHECK(preview.scene.live_inst(preview.records[kHairSlot].primary_handle)->views == kss::kAllViews);
    preview.has_graph = true;
    t += dt;
    preview.update(mgr, game, routes.get(), opt, t, dt);  // first-update hold after graph returned
    t += dt;
    preview.update(mgr, game, routes.get(), opt, t, dt);
    CHECK(mgr.companion_handle(preview.preview_id(), {kss::SlotKind::GameSlot, kHairSlot}) != 0);

    // 5. Page closed and reopened after 0.5 s gap (core's gap rule continues!) vs 2.0 s gap (core resets!).
    for (int i = 1; i <= 5; ++i) {
        opt.turn_rad += 0.35f;
        t += dt;
        preview.update(mgr, game, routes.get(), opt, t, dt);
    }
    const uint64_t before_gap_steps = mgr.stats(preview.preview_id()).solver_steps;
    t += 500'000'000LL;  // 0.5 s gap, elapsedNs still single frame dt!
    preview.update(mgr, game, routes.get(), opt, t, dt);
    CHECK(mgr.stats(preview.preview_id()).solver_steps == before_gap_steps + 1);
    CHECK(mgr.companion_handle(preview.preview_id(), {kss::SlotKind::GameSlot, kHairSlot}) != 0);

    t += 2'000'000'000LL;  // 2.0 s gap (exceeds core's 1 s carry rule -> core resets itself, stays finite & switched)
    preview.update(mgr, game, routes.get(), opt, t, dt);
    CHECK(mgr.stats(preview.preview_id()).solver_steps == before_gap_steps + 2);
    CHECK(mgr.companion_handle(preview.preview_id(), {kss::SlotKind::GameSlot, kHairSlot}) != 0);

    // 6. Backward time -> jumped (resets to rest model, resumes cleanly on next forward time!).
    t -= 100'000'000LL;
    preview.update(mgr, game, routes.get(), opt, t, dt);
    CHECK(mgr.companion_handle(preview.preview_id(), {kss::SlotKind::GameSlot, kHairSlot}) == 0);
    CHECK(preview.visible_count_for_slot(kHairSlot, 0) == 1);
    t += dt;
    preview.update(mgr, game, routes.get(), opt, t, dt);
    CHECK(mgr.companion_handle(preview.preview_id(), {kss::SlotKind::GameSlot, kHairSlot}) != 0);

    // 7. Zero time on a fresh preview -> steps nothing until positive dt arrives.
    {
        FakePreview zero_p(&models);
        ksf::FigureManager zero_mgr;
        FakePreview::Options zopt{};
        zopt.subject = {ksf::SubjectMode::None, 0, 1, 0, 0};
        zopt.wanted_models[kHairSlot] = src1;
        zero_p.update(zero_mgr, game, routes.get(), zopt, 0, 0);
        zero_p.update(zero_mgr, game, routes.get(), zopt, 0, 0);
        CHECK(zero_mgr.stats(zero_p.preview_id()).solver_steps == 0);
        CHECK(zero_mgr.companion_handle(zero_p.preview_id(), {kss::SlotKind::GameSlot, kHairSlot}) == 0);
        zero_p.update(zero_mgr, game, routes.get(), zopt, 0, dt);  // pure elapsedNs > 0
        CHECK(zero_mgr.stats(zero_p.preview_id()).solver_steps == 1);
        CHECK(zero_mgr.companion_handle(zero_p.preview_id(), {kss::SlotKind::GameSlot, kHairSlot}) != 0);
    }

    // 8. Budget out-of-time with two sets on one figure: skipped set submits last() on NEW 102 joints (not rest!).
    {
        FakePreview bp(&models);
        FakePreviewGame bgame{};
        bgame.skel_joints = &skel_joints;
        bgame.rest = make_player_rest();
        ksf::FigureManager bmgr(/*budget_limit_us=*/100);
        FakePreview::Options bopt{};
        bopt.subject = {ksf::SubjectMode::None, 0, 1, 0, 0};
        bopt.wanted_models[kHairSlot] = src1;
        bopt.wanted_models[kCapeSlot] = src2;
        int64_t bt = 1'000'000'000LL;
        for (int i = 0; i < 4; ++i) {
            bt += dt;
            bopt.turn_rad += 0.3f;
            bp.update(bmgr, bgame, routes.get(), bopt, bt, dt);
        }
        const uint32_t p50 = bmgr.pose_handle(bp.preview_id(), 50);
        const uint32_t p51 = bmgr.pose_handle(bp.preview_id(), 51);
        CHECK(p50 != 0 && p51 != 0);
        const kop::Joint last_own_51 = bp.scene.live_pose(p51)->locals[102];

        // Force budget exhaustion after first set (each clock_ns call advances 500 us > 100 us limit).
        bgame.clock_step_per_call_ns = 500'000;
        bopt.head_yaw_rad = 0.7f;  // NEW 102 joints!
        bt += dt;
        bp.update(bmgr, bgame, routes.get(), bopt, bt, dt);
        CHECK(bmgr.stats(bp.preview_id()).solver_skips_budget >= 1);
        // Both companions stay visible (neither snapped back to rest!); skipped set got NEW head joint + last() own joint!
        CHECK(bmgr.companion_handle(bp.preview_id(), {kss::SlotKind::GameSlot, kHairSlot}) != 0);
        CHECK(bmgr.companion_handle(bp.preview_id(), {kss::SlotKind::GameSlot, kCapeSlot}) != 0);
        const auto* skipped_pose = bp.scene.live_pose(p51);
        CHECK(std::fabs(skipped_pose->locals[17].turn[1] - std::sin(0.35f)) < 1e-5f);  // NEW 102 joint!
        CHECK(std::memcmp(&skipped_pose->locals[102], &last_own_51, sizeof last_own_51) == 0);  // last() preserved!
    }
}

// ---- Test 6: Device swap, mod reload/unload while open, shutdown, world isolation, figures without strands, faults ----
void test_lifecycle_world_isolation_no_strands_and_faults() {
    FakeModelManager models1, models2;
    std::map<kop::Uuid, uint32_t> skel_joints;
    const kpl::Guid src = make_guid(700, 0x1000), comp = make_guid(701, 0x2000);
    auto f_v1 = make_strand_file(60, "testmod:reloadhair", 1000, {{src, comp}});
    skel_joints[f_v1->set.skeleton] = f_v1->own();

    kss::RouteTable rt;
    rt.set_sets(1, {{60, 0, f_v1->set.name, "", f_v1}});
    rt.rebuild([](const kpl::Guid&) { return kss::SourceOwner{kss::SourceOwnerKind::Game, ""}; },
               [](const kpl::Guid&, const kop::Uuid&, uint32_t) { return kss::CompanionCheck::Ready; });
    auto snap_v1 = rt.snapshot();

    // 1. World Runtime running beside FigureManager: completely independent!
    FakeScene world_scene;
    const uint32_t world_base = world_scene.create_pose(kop::kGameJoints);
    const uint32_t world_orig = world_scene.create_instance(src, {}, &models1);
    world_scene.bind_pose(world_orig, world_base);
    kss::Runtime world_rt;
    FakePreviewGame world_game{};
    world_game.scene = &world_scene;
    world_game.models = &models1;
    world_game.skel_joints = &skel_joints;
    world_game.rest = make_player_rest();

    kss::EntityInput wei{};
    wei.entity = 42;
    wei.base_pose = world_base;
    wei.transform.xyz[0] = int64_t{50} << 32;
    kss::SlotInput wsi{};
    wsi.key = {kss::SlotKind::GameSlot, kHairSlot};
    wsi.source_model = src;
    wsi.orig_handle = world_orig;
    wsi.intended_views = kss::kAllViews;
    wsi.views_valid = true;
    wei.slots.push_back(wsi);

    // Stage 2 demand -> Stage 1 pose create -> Stage 2 handoff in world.
    world_rt.finish_slice(world_game, snap_v1.get(), 1, reinterpret_cast<uintptr_t>(&world_scene), &models1, 1, 16'666'667, true,
                          42, nullptr, {wei});
    kop::Joint id102[kop::kGameJoints]{};
    for (auto& j : id102) j = {{0, 0, 0, 1}, {0, 0, 0, 0}, {1, 1, 1, 0}};
    world_rt.prepare_pose_entity(world_game, 1, reinterpret_cast<uintptr_t>(&world_scene), 42, world_base, id102, true, 100);
    world_rt.finish_slice(world_game, snap_v1.get(), 1, reinterpret_cast<uintptr_t>(&world_scene), &models1, 2, 16'666'667, true,
                          42, nullptr, {wei});
    const uint32_t world_comp = world_rt.companion_handle(42, {kss::SlotKind::GameSlot, kHairSlot});
    const uint32_t world_pose = world_rt.pose_handle(42, 60);
    CHECK(world_comp != 0 && world_pose != 0);

    // Now run figure lifecycle: opening, reloading mod, device swap, unloading mod -> world untouched!
    FakePreview preview(&models1);
    FakePreviewGame game{};
    game.skel_joints = &skel_joints;
    game.rest = make_player_rest();
    ksf::FigureManager mgr;

    FakePreview::Options opt{};
    opt.subject = {ksf::SubjectMode::None, 0, 1, 0, 0};
    opt.wanted_models[kHairSlot] = src;
    int64_t t = 1'000'000'000LL;
    constexpr int64_t dt = 16'666'667LL;
    preview.update(mgr, game, snap_v1.get(), opt, t, dt);
    t += dt;
    preview.update(mgr, game, snap_v1.get(), opt, t, dt);
    const uint32_t fig_c1 = mgr.companion_handle(preview.preview_id(), {kss::SlotKind::GameSlot, kHairSlot});
    const uint32_t fig_p1 = mgr.pose_handle(preview.preview_id(), 60);
    CHECK(fig_c1 != 0 && fig_p1 != 0);

    // Mod reload while page is open (new set revision): old pose cleanly released, new pose & companion active!
    auto f_v2 = make_strand_file(60, "testmod:reloadhair", 1000, {{src, comp}});
    rt.set_sets(1, {{60, 0, f_v2->set.name, "", f_v2}});
    rt.rebuild([](const kpl::Guid&) { return kss::SourceOwner{kss::SourceOwnerKind::Game, ""}; },
               [](const kpl::Guid&, const kop::Uuid&, uint32_t) { return kss::CompanionCheck::Ready; });
    auto snap_v2 = rt.snapshot();
    t += dt;
    preview.update(mgr, game, snap_v2.get(), opt, t, dt);
    CHECK(mgr.companion_handle(preview.preview_id(), {kss::SlotKind::GameSlot, kHairSlot}) != 0);
    CHECK(mgr.pose_handle(preview.preview_id(), 60) != fig_p1);  // new pose for new revision!

    // Device swap: old scene & old model manager die, preview gets new scene & new models2 -> ZERO calls into dead ones!
    FakeScene dead_scene;
    const uintptr_t old_preview_id = preview.preview_id();
    preview.scene.alive = false;
    models1.alive = false;
    FakePreview rebuilt(&models2);
    // Simulate the same preview pointer getting a brand-new scene & model manager after device swap:
    {
        ksf::BeforeInput bi{};
        bi.preview = old_preview_id;
        bi.scene = rebuilt.scene_id();
        bi.renderer = rebuilt.renderer_id();
        bi.models_mgr = &models2;
        bi.valid = true;
        bi.enabled = true;
        bi.marked_subject = true;
        bi.subject = opt.subject;
        game.scene = &rebuilt.scene;
        game.models = &models2;
        const auto tok = mgr.on_before(game, bi);
        CHECK(tok.accept);
        CHECK(preview.scene.gone_scene_calls == 0);
        CHECK(models1.gone_calls == 0);
    }
    models1.alive = true;

    // Mod unloaded while page is open (enabled becomes false on live scene): restores rest model, releases pose & companion!
    {
        FakePreview live_p(&models2);
        ksf::FigureManager ul_mgr;
        t += dt;
        live_p.update(ul_mgr, game, snap_v2.get(), opt, t, dt);
        t += dt;
        live_p.update(ul_mgr, game, snap_v2.get(), opt, t, dt);
        CHECK(ul_mgr.companion_handle(live_p.preview_id(), {kss::SlotKind::GameSlot, kHairSlot}) != 0);
        opt.enabled = false;
        t += dt;
        live_p.update(ul_mgr, game, nullptr, opt, t, dt);
        CHECK(!ul_mgr.has_live_resources());
        CHECK(live_p.scene.live_pose_count() == 1);  // only base_pose!
        CHECK(live_p.scene.live_inst(live_p.records[kHairSlot].primary_handle)->views == kss::kAllViews);
        opt.enabled = true;
    }

    // World state is 100% untouched throughout all figure activity!
    CHECK(world_rt.companion_handle(42, {kss::SlotKind::GameSlot, kHairSlot}) == world_comp);
    CHECK(world_rt.pose_handle(42, 60) == world_pose);
    CHECK(world_scene.gone_scene_calls == 0);
    CHECK(world_scene.release_with_links_errors == 0);

    // 2. Figures WITHOUT strands (empty routes / unrouted model): ZERO pose or instance calls from Kiln!
    {
        FakeModelManager plain_models;
        FakePreview plain(&plain_models);
        FakePreviewGame plain_game{};
        plain_game.skel_joints = &skel_joints;
        plain_game.rest = make_player_rest();
        ksf::FigureManager plain_mgr;

        FakePreview::Options popt{};
        popt.subject = {ksf::SubjectMode::None, 0, 1, 0, 0};
        popt.wanted_models[kHairSlot] = make_guid(999, 0x9999);  // not routed
        const int base_poses_before = plain.scene.pose_creates;
        const int base_insts_before = plain.scene.inst_creates;
        for (int i = 0; i < 4; ++i) {
            t += dt;
            plain.update(plain_mgr, plain_game, snap_v2.get(), popt, t, dt);
        }
        // Only the game's own single primary instance was created; zero Kiln poses, zero Kiln instances, zero model acquires!
        CHECK(plain.scene.pose_creates == base_poses_before);
        CHECK(plain.scene.inst_creates == base_insts_before + 1);
        CHECK(!plain_mgr.has_live_resources());
        CHECK(plain_game.world_wind_calls == 0);
        CHECK(plain_game.thickness_publishes == 0);
    }

    // 1b. Same scene + renderer address reused with a different pose_store: must forget old scene without calling into it!
    {
        FakeModelManager ps_models;
        FakePreview ps_pv(&ps_models);
        FakePreviewGame ps_game{};
        ps_game.skel_joints = &skel_joints;
        ps_game.rest = make_player_rest();
        ksf::FigureManager ps_mgr;
        FakePreview::Options ps_opt{};
        ps_opt.subject = {ksf::SubjectMode::None, 0, 1, 0, 0};
        ps_opt.wanted_models[kHairSlot] = src;
        int64_t pt = 1'000'000'000LL;
        ps_pv.update(ps_mgr, ps_game, snap_v2.get(), ps_opt, pt, dt);
        pt += dt;
        ps_pv.update(ps_mgr, ps_game, snap_v2.get(), ps_opt, pt, dt);
        CHECK(ps_mgr.companion_handle(ps_pv.preview_id(), {kss::SlotKind::GameSlot, kHairSlot}) != 0);
        // Simulate scene allocation reused at the exact same address with a fresh pose_store!
        const int removes_before = ps_pv.scene.inst_removes;
        const int pose_rels_before = ps_pv.scene.pose_releases;
        ksf::BeforeInput ps_bi{};
        ps_bi.preview = ps_pv.preview_id();
        ps_bi.scene = ps_pv.scene_id();
        ps_bi.renderer = ps_pv.renderer_id();
        ps_bi.pose_store = ps_pv.pose_store_id() + 0x1000u;
        ps_bi.models_mgr = &ps_models;
        ps_bi.valid = false;
        ps_bi.enabled = true;
        ps_bi.marked_subject = true;
        ps_bi.subject = ps_opt.subject;
        const ksf::BeforeToken ps_tok = ps_mgr.on_before(ps_game, ps_bi);
        CHECK(!ps_tok.accept);
        // Must NOT have called remove_instance or release_pose on the old scene's handles!
        CHECK(ps_pv.scene.inst_removes == removes_before);
        CHECK(ps_pv.scene.pose_releases == pose_rels_before);
        CHECK(!ps_mgr.has_live_resources());
    }

    // 1c. Refused visibility handoffs (refuse_show and refuse_hide): read-back detects failure and rolls back to rest!
    for (int mode = 0; mode < 2; ++mode) {
        FakeModelManager vm;
        FakePreview vp(&vm);
        FakePreviewGame vg{};
        vg.skel_joints = &skel_joints;
        vg.rest = make_player_rest();
        ksf::FigureManager vmgr;
        FakePreview::Options vopt{};
        vopt.subject = {ksf::SubjectMode::Barber, 0, 1, 1, 0};
        vopt.wanted_models[kHairSlot] = src;
        int64_t vt = 1'000'000'000LL;
        vp.update(vmgr, vg, snap_v2.get(), vopt, vt, dt);  // frame 1 hold
        vt += dt;
        vg.refuse_show = (mode == 0);
        vg.refuse_hide = (mode == 1);
        vp.update(vmgr, vg, snap_v2.get(), vopt, vt, dt);
        // Must have rolled back: companion absent (or hidden), original STILL visible (neither blank nor double-visible)!
        CHECK(vp.scene.live_inst(vp.records[kHairSlot].primary_handle)->views == kss::kAllViews);
        const uint32_t ch = vmgr.companion_handle(vp.preview_id(), {kss::SlotKind::GameSlot, kHairSlot});
        CHECK(ch == 0 || vp.scene.live_inst(ch)->views == 0);
        // Recovery once renderer accepts visibility again (after bounded kLoadRetrySteps backoff).
        vg.refuse_show = false;
        vg.refuse_hide = false;
        for (int k = 0; k < static_cast<int>(kss::kLoadRetrySteps) + 2; ++k) {
            vt += dt;
            vp.update(vmgr, vg, snap_v2.get(), vopt, vt, dt);
        }
        const uint32_t ch2 = vmgr.companion_handle(vp.preview_id(), {kss::SlotKind::GameSlot, kHairSlot});
        CHECK(ch2 != 0 && vp.scene.live_inst(ch2)->views == kss::kAllViews);
        CHECK(vp.scene.live_inst(vp.records[kHairSlot].primary_handle)->views == 0);
        vopt.valid = false;
        vp.update(vmgr, vg, snap_v2.get(), vopt, 0, 0);
        CHECK(!vmgr.has_live_resources());
        CHECK(vp.scene.release_with_links_errors == 0);
    }

    // 3. Fault in EVERY single game call: clean stop, zero calls after fault, zero crash!
    const char* fault_sites[] = {
        "acquire_model",   "model_ready",     "release_model", "create_pose",   "read_pose_locals",
        "submit_pose",     "create_instance", "set_visibility", "bind_pose",    "read_instance_pose",
        "place_instance",  "set_color",       "set_gradient",  "set_blends",    "remove_instance",
        "release_pose", "after_bind", "instance_has_views", "refused_remove",
    };
    for (const char* site : fault_sites) {
        FakeModelManager fm;
        FakePreview fp(&fm);
        FakePreviewGame fg{};
        fg.skel_joints = &skel_joints;
        fg.rest = make_player_rest();
        ksf::FigureManager fmgr;
        FakePreview::Options fopt{};
        fopt.subject = {ksf::SubjectMode::Barber, 0, 1, 1, 0};
        fopt.wanted_models[kHairSlot] = src;
        fopt.colored[kHairSlot] = true;
        fopt.colors[kHairSlot] = {1, 2, 3};
        fopt.hair_gradient = 55;
        kss::BlendEntry be{};
        be.shape[0] = 7;
        be.weight = 1.0f;
        fopt.regions = {be};

        const bool is_warmup_fault = (std::strcmp(site, "acquire_model") == 0 || std::strcmp(site, "model_ready") == 0);
        const bool refused = std::strcmp(site, "refused_remove") == 0;
        const bool is_teardown_fault = refused || std::strcmp(site, "remove_instance") == 0 ||
                                       std::strcmp(site, "release_pose") == 0;
        int64_t ft = 1'000'000'000LL;
        if (is_warmup_fault) {
            fg.fault_on = site;
            fp.update(fmgr, fg, snap_v2.get(), fopt, ft, dt);
        } else if (is_teardown_fault) {
            fp.update(fmgr, fg, snap_v2.get(), fopt, ft, dt);
            ft += dt;
            fp.update(fmgr, fg, snap_v2.get(), fopt, ft, dt);
            fg.fault_on = site;
            fg.refuse_remove = refused;
            fopt.valid = false;
            fp.update(fmgr, fg, snap_v2.get(), fopt, 0, 0);
        } else {
            fp.update(fmgr, fg, snap_v2.get(), fopt, ft, dt);  // frame 1 hold
            fg.fault_on = site;
            ft += dt;
            fp.update(fmgr, fg, snap_v2.get(), fopt, ft, dt);
        }
        CHECK(fg.faulted() == !refused);
        CHECK(fg.calls_after_fault == 0);
        if (refused || fg.fault_on == "after_bind") CHECK(fmgr.has_live_resources());
        fg.did_fault = fg.refuse_remove = false;
        fg.fault_on.clear();
        fopt.valid = false;
        fp.update(fmgr, fg, snap_v2.get(), fopt, 0, 0);
        CHECK(!fmgr.has_live_resources());
        CHECK(fp.scene.live_instance_count() == 0);
        CHECK(fp.scene.release_with_links_errors == 0);
        CHECK(fg.published_thickness.empty());
        // A release itself may already have taken effect when it faults. Never replay it.
        if (std::strcmp(site, "release_pose") != 0) CHECK(fp.scene.live_pose_count() == 0);
        if (std::strcmp(site, "release_model") != 0) CHECK(fm.total_refs() == 0);
    }

    // Clean up world_rt.
    world_rt.world_gone();
}

// ---- Test 7: ThreadSanitizer concurrency (--threads-only) ----
void test_tsan_concurrency() {
    kss::RouteTable rt;
    const kpl::Guid src = make_guid(800, 0x1000), comp = make_guid(801, 0x2000);
    auto f = make_strand_file(70, "testmod:tsanhair", 1100, {{src, comp}});
    std::map<kop::Uuid, uint32_t> skel_joints;
    skel_joints[f->set.skeleton] = f->own();

    std::atomic<bool> stop{false};
    std::thread writer([&] {
        for (int i = 0; i < 60 && !stop.load(std::memory_order_relaxed); ++i) {
            if (i % 3 == 0) {
                rt.set_sets(1, {{70, 0, f->set.name, "", f}});
            } else if (i % 3 == 1) {
                rt.set_sets(1, {});
            } else {
                rt.set_sets(1, {{70, 0, f->set.name, "", f}});
            }
            rt.rebuild([](const kpl::Guid&) { return kss::SourceOwner{kss::SourceOwnerKind::Game, ""}; },
                       [](const kpl::Guid&, const kop::Uuid&, uint32_t) { return kss::CompanionCheck::Ready; });
        }
        stop.store(true, std::memory_order_release);
    });

    FakeModelManager models;
    FakePreview preview(&models);
    FakePreviewGame game{};
    game.skel_joints = &skel_joints;
    game.rest = make_player_rest();
    ksf::FigureManager mgr;
    FakePreview::Options opt{};
    opt.subject = {ksf::SubjectMode::None, 0, 1, 0, 0};
    opt.wanted_models[kHairSlot] = src;

    int64_t t = 1'000'000'000LL;
    constexpr int64_t dt = 16'666'667LL;
    for (int step = 0; step < 120; ++step) {
        const auto snap = rt.snapshot();
        opt.enabled = snap && !snap->routes.empty();
        opt.turn_rad = static_cast<float>(step) * 0.1f;
        t += dt;
        preview.update(mgr, game, snap.get(), opt, t, dt);
        if (stop.load(std::memory_order_acquire) && step > 40) break;
    }
    writer.join();
    opt.valid = false;
    preview.update(mgr, game, nullptr, opt, 0, 0);
    CHECK(!mgr.has_live_resources());
    CHECK(preview.scene.release_with_links_errors == 0);
    CHECK(preview.scene.cycle_errors == 0);
}

}  // namespace

// ---- A set with a KRG1 and no strands on the figure: its shape, the list's own shapes, proportions, another body ----
void test_rig_set_shapes_and_proportions() {
    FakeModelManager models;
    const kpl::Guid src = make_guid(140, 0x1000), comp = make_guid(240, 0x2000);
    auto file = std::const_pointer_cast<kst::File>(make_strand_file(70, "testmod:ears", 700, {{src, comp}}));
    file->has_strands = false;
    file->has_rig = file->set.has_companions = true;
    file->ext_version = file->solver_version = 0;
    file->set.bone_flags.assign(4, kop::kFollows | kop::kAdjustable);
    for (kst::Body& b : file->bodies) b.strands.clear();
    std::map<kop::Uuid, uint32_t> skel_joints{{file->set.skeleton, 4}};
    const auto routes = build_routes({file});
    CHECK(routes->routes.size() == 1);

    FakePreview preview(&models);
    FakePreviewGame game{};
    game.skel_joints = &skel_joints;
    game.have_rest = false;  // only strands need the player's
    ksf::FigureManager mgr;
    FakePreview::Options opt{};
    opt.subject = {ksf::SubjectMode::Creator, 0, 1, 1, 0};
    opt.wanted_models[kHairSlot] = src;
    int64_t t = 1'000'000'000LL;
    constexpr int64_t dt = 16'666'667LL;
    const kss::SlotKey slot{kss::SlotKind::GameSlot, kHairSlot};
    // One update. `elapsed` 0: the game draws the same moment again.
    const auto update = [&](int64_t elapsed = 16'666'667LL) {
        t += elapsed;
        preview.update(mgr, game, routes.get(), opt, t, elapsed);
        const uint32_t c = mgr.companion_handle(preview.preview_id(), slot);
        CHECK(preview.visible_count_for_slot(kHairSlot, c) == 1);
        std::array<kop::Joint, 106> out{};
        CHECK(c != 0 && preview.scene.live_inst(c) && game.read_pose_locals(preview.scene.live_inst(c)->pose, out.data(), 106));
        return out;
    };
    const auto same = [](const kop::Joint& a, const kop::Joint& b) { return std::memcmp(&a, &b, sizeof a) == 0; };
    preview.update(mgr, game, routes.get(), opt, t, dt);  // a new base pose is waited for once
    auto pose = update();
    for (uint32_t i = 0; i < 4; ++i) CHECK(same(pose[102 + i], file->bodies[0].rest[i]));

    // A slider: at once, also in an update that takes no time, and gone when the shape is.
    kop::ShapeRow row{70, 102, 0, {0, 0, 0, 1}, {0, 0.03f, 0}, {1.5f, 1.2f, 1.f}}, listed = row;
    listed.offset[1] = 0.05f;
    CHECK(game.table->preview_shapes(1, kop::kFigure, {row}) && game.table->preview_shapes(1, 2, {listed}));
    CHECK(std::fabs(update(0)[102].place[1] - (file->set.rest[0].place[1] + 0.03f)) < 1e-6f);
    pose = update();
    CHECK(pose[102].size[0] == 1.5f && pose[102].size[1] == 1.2f && same(pose[103], file->set.rest[1]));

    // The barber's other body: its own rest, the same shape.
    opt.blend_mask = kpl::kFemale;
    (void)update();
    pose = update();
    CHECK(std::fabs(pose[102].turn[0] - file->bodies[1].rest[0].turn[0]) < 1e-6f && pose[102].turn[0] > 0.1f && pose[102].size[0] == 1.5f);
    opt.blend_mask = 0;
    (void)update();

    // Proportions: the places here, the matrices by what is published with the pose.
    game.sizes.set(17, 1.25f, 1.25f);
    pose = update();
    CHECK(std::fabs(pose[102].place[2] - file->set.rest[0].place[2] * 1.25f) < 1e-6f);
    CHECK(std::fabs(pose[103].place[1] - file->set.rest[1].place[1] * 1.25f) < 1e-6f && pose[102].size[0] == 1.5f);
    CHECK(game.published_thickness.size() == 1 && game.published_thickness.begin()->second.has_flags);
    game.sizes = {};

    // A character of the main menu's list has its own.
    game.save_slot = 2;
    CHECK(std::fabs(update()[102].place[1] - (file->set.rest[0].place[1] + 0.05f)) < 1e-6f);
    game.save_slot = 1;
    CHECK(same(update()[102], file->set.rest[0]));
    game.save_slot = kop::kFigure;
    CHECK(game.table->preview_shapes(1, kop::kFigure, {}) && same(update()[102], file->set.rest[0]));

    opt.valid = false;
    preview.update(mgr, game, routes.get(), opt, 0, 0);
    CHECK(!mgr.has_live_resources() && preview.scene.live_instance_count() == 0 && preview.scene.live_pose_count() == 0);
    CHECK(models.total_refs() == 0 && game.published_thickness.empty());
}

// Springs on a figure: it is turned about, sliders are pulled, and the same moment is drawn twice.
void test_springs_on_a_figure() {
    FakeModelManager models;
    const kpl::Guid src = make_guid(150, 0x1000), comp = make_guid(250, 0x2000);
    auto file = std::const_pointer_cast<kst::File>(make_strand_file(71, "testmod:horns", 710, {{src, comp}}));
    file->has_strands = false;
    file->has_rig = file->set.has_companions = true;
    file->ext_version = file->solver_version = 0;
    file->set.bone_flags.assign(4, kop::kFollows | kop::kAdjustable);
    kst::Spring spring{};
    spring.joint = 102;
    spring.settings.omega = 14, spring.settings.damping = 0.7f, spring.settings.inertia = {1, 1, 1}, spring.settings.drag = 1, spring.settings.wind = 10;
    spring.settings.min_offset = {-0.1f, -0.1f, -0.1f}, spring.settings.max_offset = {0.1f, 0.1f, 0.1f};
    spring.settings.frame = {0, 0, 0, 1};
    for (kst::Body& b : file->bodies) b.strands.clear(), b.springs = {spring};
    std::map<kop::Uuid, uint32_t> skel_joints{{file->set.skeleton, 4}};
    const auto routes = build_routes({file});

    FakePreview preview(&models);
    FakePreviewGame game{};
    game.skel_joints = &skel_joints;
    game.have_rest = false;
    game.know_parents = true;
    ksf::FigureManager mgr;
    FakePreview::Options opt{};
    opt.subject = {ksf::SubjectMode::Creator, 0, 1, 1, 0};
    opt.wanted_models[kHairSlot] = src;
    int64_t t = 1'000'000'000LL;
    const kss::SlotKey slot{kss::SlotKind::GameSlot, kHairSlot};
    kop::Joint now{};
    const auto update = [&](int64_t elapsed = 16'666'667LL) {
        t += elapsed;
        preview.update(mgr, game, routes.get(), opt, t, elapsed);
        const uint32_t c = mgr.companion_handle(preview.preview_id(), slot);
        std::array<kop::Joint, 106> out{};
        CHECK(c != 0 && preview.scene.live_inst(c) && game.read_pose_locals(preview.scene.live_inst(c)->pose, out.data(), 106));
        for (uint32_t i = 1; i < 4; ++i) CHECK(std::memcmp(&out[102 + i], &file->bodies[0].rest[i], sizeof now) == 0);
        now = out[102];
        float off = 0;
        for (int a = 0; a < 3; ++a) off = std::max(off, std::fabs(now.place[a] - file->bodies[0].rest[0].place[a]));
        return off;
    };
    const auto most = [&](int frames, float turn_by = 0) {
        float m = 0;
        for (int i = 0; i < frames; ++i) opt.turn_rad += turn_by, m = std::max(m, update());
        return m;
    };
    preview.update(mgr, game, routes.get(), opt, t, 16'666'667LL);
    CHECK(most(30) == 0 && game.world_wind_calls == 0);  // no wind indoors: the rest, bit for bit
    CHECK(most(10, 0.15f) > 0.02f);                      // the player turns the figure
    const kop::Joint was = now;
    CHECK(update(0) > 0 && std::memcmp(&was, &now, sizeof now) == 0);  // the same moment once more
    (void)most(120);
    CHECK(most(5) < 1e-5f);

    // A slider moves the bone and is no movement, neither in an update of its own nor in one that takes no time.
    kop::ShapeRow row{71, 102, 0, {0, 0, 0, 1}, {0.03f, 0.05f, 0}, {1, 1, 1}};
    for (int64_t elapsed : {16'666'667LL, 0LL}) {
        CHECK(game.table->preview_shapes(1, kop::kFigure, {row}));
        (void)update(elapsed);
        for (int i = 0; i < 20; ++i)
            CHECK(std::fabs(update() - 0.05f) < 1e-5f && std::fabs(now.place[0] - file->bodies[0].rest[0].place[0] - 0.03f) < 1e-5f);
        CHECK(game.table->preview_shapes(1, kop::kFigure, {}));
        (void)update(elapsed);
        CHECK(most(20) < 1e-5f);
    }

    // How a mod tunes them counts here, and as cooked again without it.
    const float cooked = most(10, 0.15f);
    (void)most(120);
    CHECK(game.table->tune_springs(1, 71, {{0, 0, {.stiffness = 3.f}}}));
    (void)most(12);
    const float stiff = most(10, 0.15f);
    (void)most(120);
    CHECK(game.table->tune_springs(1, 71, {}) && stiff < 0.7f * cooked);
    (void)most(12);
    CHECK(std::fabs(most(10, 0.15f) - cooked) < 1e-4f);
    (void)most(120);

    // The player's strength counts here too. Another character in the preview, and a clock that goes back: from rest.
    CHECK(game.table->set_spring_strength(1, 0, 0));
    (void)most(12);
    CHECK(most(10, 0.15f) == 0);
    CHECK(game.table->set_spring_strength(1, 0, 1) && most(60) < 1e-5f && most(10, 0.15f) > 0.02f);
    opt.subject.figure_generation = 2;
    CHECK(update() < 1e-6f && most(20) < 1e-6f);
    CHECK(most(10, 0.15f) > 0.02f);
    t -= 5'000'000'000LL;
    CHECK(update() < 1e-6f && most(20) < 1e-6f && mgr.stats(preview.preview_id()).spring_steps > 0);

    // Every figure there is: inventory and dye window, barber, creator, a character of the main menu's list. Each from rest after
    // the one before, and the list's with the shape of its own save slot.
    (void)most(10, 0.15f);
    CHECK(game.table->preview_shapes(1, 2, {row}));
    for (ksf::SubjectMode mode : {ksf::SubjectMode::None, ksf::SubjectMode::Barber, ksf::SubjectMode::Creator, ksf::SubjectMode::Selection}) {
        const bool listed = mode == ksf::SubjectMode::Selection;
        opt.subject = {mode, uint16_t(listed ? 2 : 0), 1, 3, 0};
        game.save_slot = listed ? 2 : kop::kFigure;
        const auto swing = [&](int frames, float turn_by) {  // from where this figure's shape has the bone
            float m = 0;
            for (int i = 0; i < frames; ++i) {
                opt.turn_rad += turn_by;
                (void)update();
                for (int a = 0; a < 3; ++a)
                    m = std::max(m, std::fabs(now.place[a] - file->bodies[0].rest[0].place[a] - (listed ? row.offset[a] : 0.f)));
            }
            return m;
        };
        CHECK(swing(20, 0) < 1e-5f && swing(10, 0.15f) > 0.02f);
    }

    opt.valid = false;
    preview.update(mgr, game, routes.get(), opt, 0, 0);
    CHECK(!mgr.has_live_resources() && preview.scene.live_pose_count() == 0 && models.total_refs() == 0);
}

int main(int argc, char** argv) {
    const bool threads_only = argc > 1 && std::strcmp(argv[1], "--threads-only") == 0;
    if (threads_only) {
        test_tsan_concurrency();
    } else {
        test_ten_styles_rapid_browsing();
        test_two_previews_same_handles_and_identical_outfits();
        test_pure_guid_unmarked_secondary_and_shared_placed_pose();
        test_appearance_body_hat_turn_thickness();
        test_time_graphs_cancel_unwind_and_budget();
        test_lifecycle_world_isolation_no_strands_and_faults();
        test_rig_set_shapes_and_proportions();
        test_springs_on_a_figure();
    }
    std::printf("strand_figure_test (%s): %d checks, %d failed\n", threads_only ? "tsan" : "core", g_checks, g_fail);
    return g_fail != 0 ? 1 : 0;
}
