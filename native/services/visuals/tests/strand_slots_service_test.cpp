// SPDX-License-Identifier: MIT
// End-to-end service integration test of real strand_slots.cpp + own_pose.cpp + body_places.cpp + body_regions.cpp
// against fake core services (kiln.world, kiln.types, kiln.assets, kiln.internal.assets, kiln.client, kiln.caps,
// kiln.gate.functions) and a real memory-laid-out RenderScene (pose store, model manager, mesh loader, renderer pool).
//
// Run: strand_slots_service_test <path/to/strand.kbones>
#undef NDEBUG
#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "../../assets/kiln_assets_internal.h"
#include "../../owner_retire.h"
#include "body_places.h"
#include "body_places_core.h"
#include "body_proportions_core.h"
#include "body_regions.h"
#include "bone_layer.h"
#include "bone_layer_core.h"
#include "game_functions/rules.g.h"
#include "game_functions/visuals.g.h"
#include "kiln_api.h"
#include "model_ref.h"
#include "own_pose.h"
#include "own_pose_core.h"
#include "own_pose_service.h"
#include "seh.h"
#include "services/kiln_assets.h"
#include "services/kiln_caps.h"
#include "services/kiln_client.h"
#include "services/kiln_gate_functions.h"
#include "services/kiln_own_bones.h"
#include "services/kiln_types.h"
#include "services/kiln_world.h"
#include "spring_set.h"
#include "strand_file_core.h"
#include "strand_slots.h"

namespace gf = kiln::gate::functions;

static int g_checks = 0;
static int g_fails = 0;
#define CHECK(cond)                                                                      \
    do {                                                                                 \
        ++g_checks;                                                                      \
        if (!(cond)) {                                                                   \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);         \
            ++g_fails;                                                                   \
        }                                                                                \
    } while (0)

// ---- Stubs for non-linked sibling TUs ----
namespace kvis::seh {
bool copy_in(uintptr_t addr, void* dst, size_t n) {
    if (!addr) return false;
    std::memcpy(dst, reinterpret_cast<const void*>(addr), n);
    return true;
}
bool copy_out(uintptr_t addr, const void* src, size_t n) {
    if (!addr) return false;
    std::memcpy(reinterpret_cast<void*>(addr), src, n);
    return true;
}
bool run_guarded(void (*fn)(void*), void* ctx, Fault* fault) {
    try {
        fn(ctx);
        return true;
    } catch (...) {
        if (fault) *fault = {0xc0000005u, 0};
        return false;
    }
}
}  // namespace kvis::seh

namespace kpp {
void parts_fault(const char*) {}
}  // namespace kpp

static int g_thickness_published = 0;
static const void* g_thickness_file = nullptr;
static const uint8_t* g_thickness_flags = nullptr;
static bool g_big_head = false;  // the character's head is twice as long and as thick
namespace kbl {
bool joint_matrix(const void*, uint32_t, uint32_t, float*) { return false; }
bool entity_thickness(uint32_t, float[102]) { return false; }
bool entity_sizes(uint32_t, Sizes* out) { return g_big_head && out->set(kHead, 2.f, 2.f); }
void publish_pose_thickness(uint32_t, uintptr_t, uint32_t, const uint16_t*, const uint8_t* own_flags, std::shared_ptr<const void> file, uint64_t) {
    g_thickness_file = file.get();
    g_thickness_flags = own_flags;
    ++g_thickness_published;
}
void withdraw_pose_thickness(uint32_t, const void* file) {
    if (g_thickness_file == file) g_thickness_file = nullptr;
}
}  // namespace kbl

static bool g_comp_ready = false;
static kop::Uuid g_comp_skel{};
static int32_t g_comp_joints = 104;
namespace kmr {
KilnResult skeleton(const uint8_t[16], Skeleton* out) {
    if (!g_comp_ready) return KILN_ERR_UNAVAILABLE;
    std::memcpy(out->guid, g_comp_skel.data(), 16);
    out->joints = g_comp_joints;
    return KILN_OK;
}
}  // namespace kmr

namespace {

constexpr KilnOwner kOwner = 7, kModOwner = 50;
constexpr uint32_t kEntity = 42;
constexpr uint32_t kAllViews = 0xffffffffu;
// Layout offsets matching client 27410447 sigdb constants.
constexpr uint32_t kOffRenderer = 0xa0;
constexpr uint32_t kOffSceneModels = 0x18;
constexpr uint32_t kOffInstViews = 0x114;
constexpr uint32_t kOffInstPose = 0x130;
constexpr uint32_t kOffInstBlendEntries = 0x14c;
constexpr uint32_t kOffInstBlendCount = 0x19c;
constexpr uint32_t kOffModelReady = 0x10;
constexpr uint32_t kOffModelMesh = 0x14;
constexpr uint32_t kOffModelsMeshes = 0x20;
constexpr uint32_t kMeshStride = 0xd0;

struct Span {
    const void* data;
    uint64_t count;
};

struct FakeInst {
    alignas(16) uint8_t mem[0x200]{};
    bool alive = false;
    uint8_t gen = 1;
    uint8_t model[16]{};
    kpl::Transform tf{};
    uint32_t color[3]{};
    uint32_t gradient = 0;
    uint32_t blend_count = 0;
    uint32_t views() const {
        uint32_t v = 0;
        std::memcpy(&v, mem + kOffInstViews, 4);
        return v;
    }
    void set_views(uint32_t v) { std::memcpy(mem + kOffInstViews, &v, 4); }
    uint32_t pose() const {
        uint32_t p = 0;
        std::memcpy(&p, mem + kOffInstPose, 4);
        return p;
    }
    void set_pose(uint32_t p) { std::memcpy(mem + kOffInstPose, &p, 4); }
};

// Real pose store laid out exactly as kbl::find_pose expects.
struct FakePoseStore {
    alignas(16) uint8_t store[0x100]{};
    alignas(16) uint8_t shard[0x40]{};
    alignas(16) uint8_t entries[16 * 0x98]{};
    std::vector<kop::Joint> locals_pool;
    uint32_t next_start = 0;
    std::array<uint16_t, 16> gens{};
    std::array<bool, 16> alive{};
    std::array<uint32_t, 16> bound_count{};
    int creates = 0, submits = 0, releases = 0, release_with_links = 0;

    FakePoseStore() : locals_pool(4096) {
        gens.fill(1);
        uint64_t shift = 4, mask = 15, scount = 1, sslots = 16;
        void* shards_ptr = shard;
        void* entries_ptr = entries;
        void* locals_ptr = locals_pool.data();
        std::memcpy(store + 8, &shift, 8);
        std::memcpy(store + 16, &mask, 8);
        std::memcpy(store + 24, &scount, 8);
        std::memcpy(store + 32, &shards_ptr, 8);
        std::memcpy(store + 64, &locals_ptr, 8);
        std::memcpy(shard + 8, &entries_ptr, 8);
        std::memcpy(shard + 16, &sslots, 8);
    }

    uint32_t create(uint32_t joint_count) {
        ++creates;
        for (uint32_t i = 1; i < 16; ++i) {
            if (alive[i]) continue;
            alive[i] = true;
            const uint32_t start = next_start;
            next_start += joint_count;
            uint8_t* ent = entries + i * 0x98;
            std::memset(ent, 0, 0x98);
            const uint32_t g = gens[i];
            std::memcpy(ent, &g, 4);
            std::memcpy(ent + 8 + 16, &start, 4);
            std::memcpy(ent + 8 + 20, &joint_count, 4);
            for (uint32_t j = 0; j < joint_count; ++j) locals_pool[start + j] = {{0, 0, 0, 1}, {0, 0, 0, 0}, {1, 1, 1, 0}};
            return (g << 16) | i;
        }
        return 0;
    }

    void submit(uint32_t h, const kop::Joint* data, uint32_t count) {
        ++submits;
        const uint32_t i = h & 0xffffu, g = h >> 16;
        if (!i || i >= 16 || !alive[i] || gens[i] != g) return;
        uint32_t start = 0, have = 0;
        const uint8_t* ent = entries + i * 0x98;
        std::memcpy(&start, ent + 8 + 16, 4);
        std::memcpy(&have, ent + 8 + 20, 4);
        if (have != count) return;
        std::memcpy(locals_pool.data() + start, data, static_cast<size_t>(count) * sizeof(kop::Joint));
    }

    void release(uint32_t h) {
        ++releases;
        const uint32_t i = h & 0xffffu, g = h >> 16;
        if (!i || i >= 16 || !alive[i] || gens[i] != g) return;
        if (bound_count[i] != 0) ++release_with_links;
        alive[i] = false;
        gens[i] = static_cast<uint16_t>((gens[i] + 1u) & 0x7fffu);
        if (!gens[i]) gens[i] = 1;
        uint32_t dead_gen = 0;
        std::memcpy(entries + i * 0x98, &dead_gen, 4);
    }
};

struct FakeGameEnv {
    alignas(16) uint8_t scene_mem[0x100]{};
    alignas(16) uint8_t renderer_mem[0x100]{};
    alignas(16) uint8_t models_mem[0x100]{};
    alignas(16) uint8_t loader_mem[0x100]{};
    alignas(16) uint8_t mesh_entries[4 * kMeshStride]{};
    uint64_t waiting_bits[1]{0};
    FakePoseStore poses;
    std::array<FakeInst, 32> insts{};
    struct ModelRec {
        alignas(16) uint8_t mem[0x40]{};
        int refs = 0;
    };
    std::map<std::array<uint8_t, 16>, std::unique_ptr<ModelRec>> model_map;
    uint32_t base_pose = 0;
    std::vector<kop::Joint> graph_102;
    int creates = 0, removes = 0, binds = 0;

    FakeGameEnv() : graph_102(102) {
        void* rptr = renderer_mem;
        void* pptr = poses.store;
        void* mptr = models_mem;
        void* lptr = loader_mem;
        std::memcpy(scene_mem + kOffRenderer, &rptr, 8);
        // Note: anim/render_scene.poses uses a distinct offset 0xa8 in this test so RenderScene holds both renderer & pose store cleanly.
        std::memcpy(scene_mem + 0xa8, &pptr, 8);
        std::memcpy(renderer_mem + kOffSceneModels, &mptr, 8);
        std::memcpy(models_mem + kOffModelsMeshes, &lptr, 8);
        const Span ent_span{mesh_entries, 4}, wait_span{waiting_bits, 64};
        std::memcpy(loader_mem + 8, &ent_span, sizeof ent_span);
        std::memcpy(loader_mem + 24, &wait_span, sizeof wait_span);
        mesh_entries[1 * kMeshStride + 4] = 1;  // generation 1
        mesh_entries[1 * kMeshStride + 8] = 0;  // loads = 0 (ready)
        mesh_entries[1 * kMeshStride + 12] = 0; // error = 0
        for (uint32_t i = 0; i < 102; ++i) {
            graph_102[i] = {{0, 0, 0, 1}, {0, i == 0 ? 0.9f : 0.02f, 0, 0}, {1, 1, 1, 0}};
        }
        base_pose = poses.create(102);
        poses.submit(base_pose, graph_102.data(), 102);
    }

    FakeInst* live_inst(uint32_t h) {
        const uint32_t idx = h & 0xffffffu, gen = h >> 24;
        if (!idx || idx >= insts.size()) return nullptr;
        return insts[idx].alive && insts[idx].gen == gen ? &insts[idx] : nullptr;
    }

    uint32_t create_inst(const uint8_t guid[16], const void* tf) {
        ++creates;
        for (uint32_t i = 1; i < insts.size(); ++i) {
            if (insts[i].alive) continue;
            const auto gen = insts[i].gen;
            insts[i] = FakeInst{};
            insts[i].alive = true;
            insts[i].gen = gen;
            std::memcpy(insts[i].model, guid, 16);
            if (tf) std::memcpy(&insts[i].tf, tf, sizeof(insts[i].tf));
            insts[i].set_views(kAllViews);
            return (uint32_t{insts[i].gen} << 24) | i;
        }
        return 0;
    }

    void bind_inst(uint32_t h, uint32_t pose) {
        ++binds;
        FakeInst* in = live_inst(h);
        if (!in) return;
        const uint32_t old = in->pose();
        if (old == pose) return;
        if (old && (old & 0xffffu) < 16 && poses.alive[old & 0xffffu]) --poses.bound_count[old & 0xffffu];
        in->set_pose(pose);
        if (pose && (pose & 0xffffu) < 16 && poses.alive[pose & 0xffffu]) ++poses.bound_count[pose & 0xffffu];
    }

    void remove_inst(uint32_t h) {
        ++removes;
        FakeInst* in = live_inst(h);
        if (!in) return;
        bind_inst(h, 0);
        in->alive = false;
        in->gen = static_cast<uint8_t>((in->gen + 1u) & 0xffu);
        if (!in->gen) in->gen = 1;
    }
};

FakeGameEnv* g_env = nullptr;

static uint32_t g_parsed_own = 2;
static bool g_fail_graph = false;
static bool g_refuse_post = false;
static int g_delta_calls = 0, g_equipment_reads = 0;

// Game function thunks called by own_pose.cpp / body_places.cpp / strand_slots.cpp.
uint32_t fn_pose_create(void*, const kop::Uuid*, const kop::Uuid*) { return g_env->poses.create(102 + g_parsed_own); }
void fn_pose_submit(void*, uint32_t pose, const Span* s) {
    if (s && s->data) g_env->poses.submit(pose, static_cast<const kop::Joint*>(s->data), static_cast<uint32_t>(s->count));
}
void fn_pose_release(void*, uint32_t pose) {
    CHECK(!g_thickness_file);  // the next allocation can immediately reuse this locals address
    g_env->poses.release(pose);
}
void* fn_graph_instance(void*, uint32_t h) { return h ? reinterpret_cast<void*>(0x40000) : nullptr; }
Span* fn_graph_joints(Span* out, void*) {
    if (g_fail_graph) throw 1;
    out->data = g_env->graph_102.data();
    out->count = 102;
    return out;
}
uint8_t fn_graph_ready(void*) { return 1; }

uint32_t fn_inst_create(void*, const uint8_t* guid, const void* tf) { return g_env->create_inst(guid, tf); }
void fn_inst_remove(void*, const Span* handles) {
    const auto* p = static_cast<const uint32_t*>(handles->data);
    for (uint64_t i = 0; i < handles->count; ++i) g_env->remove_inst(p[i]);
}
void fn_inst_bind(void*, const Span* handles, uint32_t pose) {
    const auto* p = static_cast<const uint32_t*>(handles->data);
    for (uint64_t i = 0; i < handles->count; ++i) g_env->bind_inst(p[i], pose);
}
void fn_inst_place(void*, const Span* handles, const Span* tfs) {
    const auto* h = static_cast<const uint32_t*>(handles->data);
    const auto* t = static_cast<const kpl::Transform*>(tfs->data);
    for (uint64_t i = 0; i < handles->count; ++i)
        if (FakeInst* in = g_env->live_inst(h[i])) in->tf = t[i];
}
void fn_inst_teleport(void* r, const Span* h, const Span* t) { fn_inst_place(r, h, t); }
void fn_inst_color(void*, uint32_t h, uint8_t idx, uint32_t val) {
    if (FakeInst* in = g_env->live_inst(h); in && idx < 3) in->color[idx] = val;
}
void fn_inst_gradient(void*, uint32_t h, uint32_t tex) {
    if (FakeInst* in = g_env->live_inst(h)) in->gradient = tex;
}
void fn_inst_blends(void*, uint32_t h, const void* sp) {
    const auto* s = static_cast<const Span*>(sp);
    if (FakeInst* in = g_env->live_inst(h)) in->blend_count = static_cast<uint32_t>(s->count);
}
static uint32_t g_refuse_show = 0, g_refuse_hide = 0;
void fn_inst_visible(void*, const Span* handles, uint32_t views, bool visible) {
    const auto* p = static_cast<const uint32_t*>(handles->data);
    for (uint64_t i = 0; i < handles->count; ++i) {
        if (p[i] == (visible ? g_refuse_show : g_refuse_hide)) continue;
        if (FakeInst* in = g_env->live_inst(p[i])) {
            const uint32_t cur = in->views();
            in->set_views(visible ? (cur | views) : (cur & ~views));
        }
    }
}
void* fn_inst_lookup(void*, uint32_t h) {
    FakeInst* in = g_env->live_inst(h);
    return in ? static_cast<void*>(in->mem) : nullptr;
}
void* fn_model_acquire(void*, const uint8_t* guid) {
    std::array<uint8_t, 16> key{};
    std::memcpy(key.data(), guid, 16);
    auto& slot = g_env->model_map[key];
    if (!slot) {
        slot = std::make_unique<FakeGameEnv::ModelRec>();
        slot->mem[kOffModelReady] = 1;
        const uint32_t mesh_h = (1u << 16) | 1u;
        std::memcpy(slot->mem + kOffModelMesh, &mesh_h, 4);
    }
    ++slot->refs;
    return slot->mem;
}
void fn_model_release(void*, void* p) {
    for (auto& [k, m] : g_env->model_map) {
        if (m && m->mem == p) {
            --m->refs;
            return;
        }
    }
}

// ---- Fake Kiln Core Services ----
KilnStr ks(const char* s) { return {s, std::strlen(s)}; }
std::string str_of(KilnStr s) { return s.ptr ? std::string(s.ptr, s.len) : std::string(); }

struct WrapRec {
    KilnHandle h = 0;
    int32_t prog = -1;
    KilnWrapStageFn fn = nullptr;
    void* user = nullptr;
};
struct PreRec {
    KilnHandle h = 0;
    KilnTickFn fn = nullptr;
    void* user = nullptr;
};

KilnApi g_api{};
KilnCapsApi g_caps{};
KilnWorldApi g_world{};
KilnTypesApi g_types{};
KilnAssetsApi g_assets{};
KilnAssetsInternalApi g_assets_in{};
KilnClientApi g_client{};
KilnGateFunctionsApi g_gate{};
const KilnOwnBonesApi* g_own_bones = nullptr;

std::map<std::string, uint32_t> g_cap_states;
std::vector<WrapRec> g_wraps;
std::vector<PreRec> g_pre_subs;
std::vector<std::pair<KilnTaskFn, void*>> g_posted;
std::vector<std::pair<void(KILN_CALL*)(void*), void*>> g_res_ready_cbs;
uint64_t g_session = 1;
uint64_t g_reg_gen = 1;
std::string g_reg_entry_json;
int g_log_warns = 0;
std::string g_last_warning;
KilnHandle g_next_h = 1;

// Component layouts in memory for this test.
struct FakeRenderEquipment {
    uint32_t handles[24]{};
    uint8_t last_models[24][16]{};
    uint32_t colors[24][3]{};
    uint32_t hide_mask = 0;
    uint32_t ui_hide_mask = 0;
    uint32_t blend_mask = 0;
    uint32_t pose_handle = 0;
};
struct FakeAnimGraphComp {
    uint32_t graph_handle = 1;
    uint32_t pose_handle = 0;
};
struct FakeCharSetup {
    uint32_t hair_color = 0;
    uint32_t beard_color = 0;
};
struct FakeTeleport {
    uint8_t was_teleported = 0;
};

struct SliceData {
    uint32_t entity = kEntity;
    FakeRenderEquipment* eq = nullptr;
    kpl::Transform* tf = nullptr;
    FakeTeleport* tp = nullptr;
    FakeCharSetup* setup = nullptr;
    FakeAnimGraphComp* ag = nullptr;
};

struct TypeDesc {
    uint8_t kind;
    uint32_t size;
    std::vector<std::tuple<const char*, uint64_t, const TypeDesc*>> fields;
    std::vector<std::pair<const char*, int64_t>> enums;
};
const TypeDesc kU8{KILN_TYPE_U8, 1, {}, {}}, kU32{KILN_TYPE_U32, 4, {}, {}}, kHandles{KILN_TYPE_STATIC_ARRAY, 96, {}, {}},
    kLastModels{KILN_TYPE_STATIC_ARRAY, 384, {}, {}}, kColors{KILN_TYPE_STATIC_ARRAY, 288, {}, {}},
    kWt{KILN_TYPE_STRUCT, 56, {{"position", 0, nullptr}, {"orientation", 24, nullptr}, {"scale", 40, nullptr}}, {}};
const TypeDesc kRenderEq{KILN_TYPE_STRUCT, sizeof(FakeRenderEquipment),
                         {{"modelHandles", offsetof(FakeRenderEquipment, handles), &kHandles},
                          {"lastModels", offsetof(FakeRenderEquipment, last_models), &kLastModels},
                          {"colors", offsetof(FakeRenderEquipment, colors), &kColors},
                          {"hideMask", offsetof(FakeRenderEquipment, hide_mask), &kU32},
                          {"uiHideMask", offsetof(FakeRenderEquipment, ui_hide_mask), &kU32},
                          {"blendShapeMask", offsetof(FakeRenderEquipment, blend_mask), &kU32},
                          {"renderPoseHandle", offsetof(FakeRenderEquipment, pose_handle), &kU32}},
                         {}};
const TypeDesc kRenderTf{KILN_TYPE_STRUCT, sizeof(kpl::Transform), {{"transform", 0, &kWt}}, {}};
const TypeDesc kRenderTp{KILN_TYPE_STRUCT, sizeof(FakeTeleport), {{"wasTeleported", 0, &kU8}}, {}};
const TypeDesc kSetup{KILN_TYPE_STRUCT, sizeof(FakeCharSetup),
                      {{"hairColorId", 0, &kU32}, {"beardColorId", 4, &kU32}}, {}};
const TypeDesc kAnimGraph{KILN_TYPE_STRUCT, sizeof(FakeAnimGraphComp),
                          {{"animationGraphHandle", 0, &kU32}, {"renderPoseHandle", 4, &kU32}}, {}};
const TypeDesc kVisualEq{KILN_TYPE_ENUM, 1, {}, {{"BodyPart_Feet", 14}}};

void setup_services() {
    g_caps.header = {sizeof g_caps, KILN_CAPS_VERSION};
    g_caps.report = [](KilnOwner, KilnStr name, uint32_t state, uint32_t, KilnStr) -> KilnResult {
        g_cap_states[str_of(name)] = state;
        return KILN_OK;
    };
    g_caps.find = [](KilnStr, KilnCapRow*) -> KilnResult { return KILN_ERR_NOT_FOUND; };

    g_world.header = {sizeof g_world, KILN_WORLD_VERSION};
    g_world.game_world_session = [](uint32_t) { return g_session; };
    g_world.component_hash = [](KilnStr) { return uint32_t{1}; };
    g_world.entity_open = [](KilnOwner, uint64_t, uint32_t, uint64_t, KilnEntity, KilnObjectRef*) -> KilnResult {
        return KILN_ERR_NOT_FOUND;
    };
    g_world.ecs_snapshot = [](KilnOwner, const KilnObjectRef*, uint32_t, void*, uint32_t, uint32_t*) -> KilnResult {
        return KILN_ERR_NOT_FOUND;
    };
    g_world.game_program_find = [](uint32_t, KilnStr name) -> int32_t {
        const std::string n = str_of(name);
        if (n == "render_equipment_models_ag2") return 10;
        if (n == "update_animation_graph_pose_2") return 20;
        return -1;
    };
    g_world.game_program_list = [](uint32_t, int32_t prog, int32_t list, KilnStr* out, uint32_t cap) -> int32_t {
        std::vector<const char*> names;
        if (prog == 10) {
            if (list == KILN_GAME_LIST_WRITE) names = {"RenderEquipment"};
            if (list == KILN_GAME_LIST_READ) names = {"RenderTransform", "RenderTeleportCount", "CharacterSetup"};
            if (list == KILN_GAME_LIST_SYS_WRITE) names = {"RenderScene"};
            if (list == KILN_GAME_LIST_SYS_READ) names = {"ColorGradientRegistry"};
        } else if (prog == 20) {
            if (list == KILN_GAME_LIST_WRITE) names = {"AnimationGraphComponent2"};
            if (list == KILN_GAME_LIST_SYS_READ) names = {"AnimationGraphSystem"};
            if (list == KILN_GAME_LIST_SYS_WRITE) names = {"RenderScene"};
        }
        for (uint32_t i = 0; i < names.size() && i < cap; ++i) out[i] = ks(names[i]);
        return static_cast<int32_t>(names.size());
    };
    g_world.game_program_wrap = [](KilnOwner, uint32_t, int32_t prog, int32_t, int32_t, KilnWrapStageFn fn, void* user,
                                   KilnHandle* out) -> KilnResult {
        const KilnHandle h = g_next_h++;
        g_wraps.push_back({h, prog, fn, user});
        if (out) *out = h;
        return KILN_OK;
    };
    g_world.game_program_unwrap = [](KilnHandle h) -> KilnResult {
        return std::erase_if(g_wraps, [&](const WrapRec& w) { return w.h == h; }) ? KILN_OK : KILN_ERR_NOT_FOUND;
    };
    g_world.game_wrap_info = [](KilnHandle, KilnGameWrapInfo* out) -> KilnResult {
        out->state = KILN_WRAP_ACTIVE;
        out->disabled = KILN_WRAP_OK;
        return KILN_OK;
    };
    g_world.game_slice_iterate = [](KilnGameSlice* s, KilnSliceEntityFn each, void* user) -> KilnResult {
        const auto* d = static_cast<const SliceData*>(s->internal);
        uint64_t iter = 0;
        (void)each(&iter, 0, d->entity, user);
        return KILN_OK;
    };
    g_world.game_slice_slot = [](KilnGameSlice* s, const uint64_t*, int32_t list, int32_t idx, uint32_t* sz,
                                 uint8_t* w) -> void* {
        if (w) *w = 0;
        const auto* d = static_cast<const SliceData*>(s->internal);
        if (s->program_index == 10) {
            if (list == KILN_GAME_LIST_READ) ++g_equipment_reads;
            if (list == KILN_GAME_LIST_WRITE && idx == 0) { if (sz) *sz = sizeof(FakeRenderEquipment); return d->eq; }
            if (list == KILN_GAME_LIST_READ && idx == 0) { if (sz) *sz = sizeof(kpl::Transform); return d->tf; }
            if (list == KILN_GAME_LIST_READ && idx == 1) { if (sz) *sz = sizeof(FakeTeleport); return d->tp; }
            if (list == KILN_GAME_LIST_READ && idx == 2) { if (sz) *sz = sizeof(FakeCharSetup); return d->setup; }
            if (list == KILN_GAME_LIST_SYS_WRITE && idx == 0) return g_env->scene_mem;
        } else if (s->program_index == 20) {
            if (list == KILN_GAME_LIST_WRITE && idx == 0) { if (sz) *sz = sizeof(FakeAnimGraphComp); return d->ag; }
            if (list == KILN_GAME_LIST_SYS_READ && idx == 0) return reinterpret_cast<void*>(0x50000);
            if (list == KILN_GAME_LIST_SYS_WRITE && idx == 0) return g_env->scene_mem;
        }
        return nullptr;
    };

    g_types.header = {sizeof g_types, KILN_TYPES_VERSION};
    g_types.type_by_name = [](KilnStr name) -> const KilnType* {
        const std::string n = str_of(name);
        if (n == "keen::ecs::RenderEquipment") return reinterpret_cast<const KilnType*>(&kRenderEq);
        if (n == "keen::ecs::RenderTransform") return reinterpret_cast<const KilnType*>(&kRenderTf);
        if (n == "keen::ecs::RenderTeleportCount") return reinterpret_cast<const KilnType*>(&kRenderTp);
        if (n == "keen::ecs::CharacterSetup") return reinterpret_cast<const KilnType*>(&kSetup);
        if (n == "keen::ecs::AnimationGraphComponent2") return reinterpret_cast<const KilnType*>(&kAnimGraph);
        if (n == "keen::VisualEquippedItems") return reinterpret_cast<const KilnType*>(&kVisualEq);
        return nullptr;
    };
    g_types.type_info = [](const KilnType* t, KilnTypeInfo* out) -> KilnResult {
        const auto* d = reinterpret_cast<const TypeDesc*>(t);
        out->kind = d->kind;
        out->type_size = d->size;
        out->field_count = static_cast<uint32_t>(d->kind == KILN_TYPE_ENUM ? d->enums.size() : d->fields.size());
        return KILN_OK;
    };
    g_types.type_field = [](const KilnType* t, uint32_t i, KilnTypeField* out) -> KilnResult {
        const auto* d = reinterpret_cast<const TypeDesc*>(t);
        out->name = ks(std::get<0>(d->fields[i]));
        out->offset = std::get<1>(d->fields[i]);
        out->type = reinterpret_cast<const KilnType*>(std::get<2>(d->fields[i]));
        return KILN_OK;
    };
    g_types.type_enum = [](const KilnType* t, uint32_t i, KilnStr* n, int64_t* v) -> KilnResult {
        const auto* d = reinterpret_cast<const TypeDesc*>(t);
        *n = ks(d->enums[i].first);
        *v = d->enums[i].second;
        return KILN_OK;
    };

    g_assets.header = {sizeof g_assets, KILN_ASSETS_VERSION};
    g_assets.when_resources_ready = [](void(KILN_CALL* fn)(void*), void* u) -> KilnResult {
        g_res_ready_cbs.emplace_back(fn, u);
        return KILN_OK;
    };

    g_assets_in.header = {sizeof g_assets_in, KILN_ASSETS_INTERNAL_VERSION};
    g_assets_in.registry_generation = [] { return g_reg_gen; };
    g_assets_in.registry_entry = [](const KilnAssetKey*, char* out, size_t cap, size_t* out_len) -> KilnResult {
        if (g_reg_entry_json.empty()) return KILN_ERR_NOT_FOUND;
        if (out_len) *out_len = g_reg_entry_json.size();
        if (cap <= g_reg_entry_json.size()) return KILN_ERR_BUFFER_TOO_SMALL;
        std::memcpy(out, g_reg_entry_json.data(), g_reg_entry_json.size() + 1);
        return KILN_OK;
    };

    g_client.header = {sizeof g_client, KILN_CLIENT_VERSION};
    g_client.state = [](KilnClientState* out) -> KilnResult {
        out->side = KILN_SIDE_CLIENT;
        out->flags = KILN_CLIENT_LOCAL_PLAYER;
        out->local_player = kEntity;
        return KILN_OK;
    };

    g_gate.header = {sizeof g_gate, KILN_GATE_FUNCTIONS_VERSION};
    g_gate.state = [](uint32_t id) -> uint32_t {
        return id == gf::rules::stepDelta::kStableId ? KILN_GF_STATE_RESOLVED : 0u;
    };
    g_gate.call = [](KilnOwner, uint32_t id, KilnCallFrame* f) -> KilnResult {
        if (id == gf::rules::stepDelta::kStableId) {
            ++g_delta_calls;
            auto* out = reinterpret_cast<int64_t*>(static_cast<uintptr_t>(f->gpr[1]));
            *out = 16'666'667;
            f->rax = f->gpr[1];
            return KILN_OK;
        }
        return KILN_ERR_UNAVAILABLE;
    };

    g_api.abi_version = KILN_ABI_VERSION;
    g_api.size = sizeof g_api;
    g_api.side = [] { return uint32_t{KILN_SIDE_CLIENT}; };
    g_api.on_world_thread = [](uint32_t k) { return k == KILN_WORLD_CLIENT; };
    g_api.log = [](KilnOwner, int32_t lvl, KilnStr line) {
        if (lvl >= KILN_LOG_WARN) {
            ++g_log_warns;
            g_last_warning.assign(line.ptr, line.len);
        }
        std::fprintf(stderr, "  [log %d] %.*s\n", lvl, static_cast<int>(line.len), line.ptr);
    };
    g_api.service = [](KilnStr key, uint32_t) -> const void* {
        const std::string n = str_of(key);
        if (n == KILN_CAPS_SERVICE) return &g_caps;
        if (n == KILN_WORLD_SERVICE) return &g_world;
        if (n == KILN_TYPES_SERVICE) return &g_types;
        if (n == KILN_ASSETS_SERVICE) return &g_assets;
        if (n == KILN_ASSETS_INTERNAL_SERVICE) return &g_assets_in;
        if (n == KILN_CLIENT_SERVICE) return &g_client;
        if (n == KILN_GATE_FUNCTIONS_SERVICE) return &g_gate;
        return nullptr;
    };
    g_api.register_service = [](KilnOwner, KilnStr name, const void* t) -> KilnResult {
        if (str_of(name) == KILN_OWN_BONES_SERVICE) g_own_bones = static_cast<const KilnOwnBonesApi*>(t);
        return KILN_OK;
    };
    g_api.feature = [](KilnStr name) {
        const std::string n = str_of(name);
        return n == "qualified/visuals.strands" || n == "world.lifecycle" || n == "visuals.own_bones" ||
               n == "qualified/visuals.body_places" || n == "qualified/visuals.body_places_blend" ||
               n == "qualified/visuals.creature_model_loading";
    };
    g_api.symbol = [](KilnStr name, uintptr_t* out) -> KilnResult {
        static const std::map<std::string, uintptr_t> syms = {
            {"ownpose/Create", reinterpret_cast<uintptr_t>(&fn_pose_create)},
            {"ownpose/Submit", reinterpret_cast<uintptr_t>(&fn_pose_submit)},
            {"ownpose/Release", reinterpret_cast<uintptr_t>(&fn_pose_release)},
            {"ownpose/GraphInstance", reinterpret_cast<uintptr_t>(&fn_graph_instance)},
            {"ownpose/GraphJoints", reinterpret_cast<uintptr_t>(&fn_graph_joints)},
            {"ownpose/GraphReady", reinterpret_cast<uintptr_t>(&fn_graph_ready)},
            {"visuals/CreateInstance", reinterpret_cast<uintptr_t>(&fn_inst_create)},
            {"visuals/RemoveInstances", reinterpret_cast<uintptr_t>(&fn_inst_remove)},
            {"visuals/AcquireModel", reinterpret_cast<uintptr_t>(&fn_model_acquire)},
            {"visuals/ReleaseModel", reinterpret_cast<uintptr_t>(&fn_model_release)},
            {"body/InstanceBindPose", reinterpret_cast<uintptr_t>(&fn_inst_bind)},
            {"body/InstanceSetTransforms", reinterpret_cast<uintptr_t>(&fn_inst_place)},
            {"body/InstanceTeleport", reinterpret_cast<uintptr_t>(&fn_inst_teleport)},
            {"body/InstanceSetColor", reinterpret_cast<uintptr_t>(&fn_inst_color)},
            {"body/InstanceSetGradient", reinterpret_cast<uintptr_t>(&fn_inst_gradient)},
            {"body/InstanceSetBlendShapes", reinterpret_cast<uintptr_t>(&fn_inst_blends)},
            {"body/InstanceSetVisibility", reinterpret_cast<uintptr_t>(&fn_inst_visible)},
            {"body/InstanceLookup", reinterpret_cast<uintptr_t>(&fn_inst_lookup)},
        };
        const auto it = syms.find(str_of(name));
        if (it == syms.end()) return KILN_ERR_NOT_FOUND;
        *out = it->second;
        return KILN_OK;
    };
    g_api.constant = [](KilnStr name, int64_t* out) -> KilnResult {
        static const std::map<std::string, int64_t> csts = {
            {"body/render.instances", kOffRenderer},     {"body/instance.pose", kOffInstPose},
            {"body/instance.views", kOffInstViews},      {"body/instance.blend_count", kOffInstBlendCount},
            {"body/instance.blend_entries", kOffInstBlendEntries}, {"body/slot.hair", 1}, {"body/slot.beard", 3},
            {"visuals/scene.models", kOffSceneModels},   {"visuals/model.ready", kOffModelReady},
            {"visuals/model.mesh", kOffModelMesh},       {"visuals/models.meshes", kOffModelsMeshes},
            {"visuals/meshes.stride", kMeshStride},      {"visuals/meshes.entries", 8},
            {"visuals/meshes.generation", 4},            {"visuals/meshes.loads", 8},
            {"visuals/meshes.waiting", 24},              {"visuals/meshes.error", 12},
            {"anim/render_scene.poses", 0xa8},           {"anim/scene.shard_shift", 8},
            {"anim/scene.slot_mask", 16},                {"anim/scene.shard_count", 24},
            {"anim/scene.shards", 32},                   {"anim/scene.shard_size_shift", 6},
            {"anim/scene.shard_slots", 16},              {"anim/scene.shard_entries", 8},
            {"anim/scene.entry_stride", 0x98},           {"anim/scene.entry_pose", 8},
            {"anim/pose.start", 16},                     {"anim/pose.count", 20},
            {"anim/scene.locals", 64},
        };
        const auto it = csts.find(str_of(name));
        if (it == csts.end()) return KILN_ERR_NOT_FOUND;
        *out = it->second;
        return KILN_OK;
    };
    g_api.subscribe_world_tick = [](KilnOwner, uint32_t, int32_t, KilnTickFn fn, void* u, KilnHandle* out) -> KilnResult {
        const KilnHandle h = g_next_h++;
        g_pre_subs.push_back({h, fn, u});
        if (out) *out = h;
        return KILN_OK;
    };
    g_api.unsubscribe = [](KilnHandle h) -> KilnResult {
        return std::erase_if(g_pre_subs, [&](const PreRec& p) { return p.h == h; }) ? KILN_OK : KILN_ERR_NOT_FOUND;
    };
    g_api.post_world = [](KilnOwner, uint32_t, KilnTaskFn fn, void* u) -> KilnResult {
        if (g_refuse_post) return KILN_ERR_UNAVAILABLE;
        g_posted.emplace_back(fn, u);
        return KILN_OK;
    };
}

void flush_posted() {
    for (int i = 0; i < 4 && !g_posted.empty(); ++i) {
        auto batch = std::exchange(g_posted, {});
        for (auto& [fn, u] : batch) fn(u);
    }
}

void fire_pre(uint64_t step) {
    KilnTickInfo ti{};
    ti.size = sizeof ti;
    ti.world_kind = KILN_WORLD_CLIENT;
    ti.step = step;
    for (const PreRec p : std::vector<PreRec>(g_pre_subs)) p.fn(&ti, p.user);
    flush_posted();
}

void run_stage(int32_t prog, uint64_t step, SliceData& sd) {
    uint32_t eid = sd.entity;
    KilnGameSlice slice{};
    slice.size = sizeof slice;
    slice.world_kind = KILN_WORLD_CLIENT;
    slice.program_ctx = reinterpret_cast<KilnProgramCtx*>(0x60000);
    slice.count = 1;
    slice.thread_is_world = 1;
    slice.entity_ids = &eid;
    slice.entity_stride = 4;
    slice.program_index = prog;
    slice.step = step;
    slice.internal = &sd;
    for (const WrapRec w : std::vector<WrapRec>(g_wraps))
        if (w.prog == prog) w.fn(&slice, w.user);
    flush_posted();
}

// The cooked set again with a KRG1 in its KST1's place: the same bones, rests and first route, no strands. The first two bones
// follow the body, the first can be adjusted.
std::vector<uint8_t> as_rig(const std::vector<uint8_t>& cooked, const kst::File& f, uint16_t version) {
    size_t names_end = kop::kSetHeaderBytes + f.own() * kop::kSetBoneBytes;
    for (const std::string& name : f.names) names_end += name.size() + 1;
    std::vector<uint8_t> payload, out(cooked.begin(), cooked.begin() + static_cast<ptrdiff_t>(names_end));
    const auto put = [](std::vector<uint8_t>& to, const void* p, size_t n) {
        const auto* b = static_cast<const uint8_t*>(p);
        to.insert(to.end(), b, b + n);
    };
    const uint16_t bodies[2] = {1, 0}, versions[2] = {version, 1};
    const uint32_t head[3] = {1 /* its own rests */, 1 /* route */, 0}, no_springs = 0;
    put(payload, bodies, sizeof bodies);
    put(payload, head, sizeof head);
    for (uint32_t i = 0; i < f.own(); ++i) payload.push_back(i == 0 ? kop::kFollows | kop::kAdjustable : i == 1 ? kop::kFollows : 0);
    while (payload.size() % 4) payload.push_back(0);
    for (const kop::Joint& j : f.bind) put(payload, j.turn, 16), put(payload, j.place, 12);
    put(payload, &no_springs, 4);
    put(payload, f.routes[0].source.data(), 16);
    put(payload, f.routes[0].companion.data(), 16);
    const auto size = static_cast<uint32_t>(payload.size());
    put(out, "KRG1", 4);
    put(out, versions, sizeof versions);
    put(out, &size, 4);
    put(out, payload.data(), payload.size());
    return out;
}

}  // namespace

int main(int argc, char** argv) {
    assert(argc >= 2);
    const std::string mode = argc > 2 ? argv[2] : "";
    std::ifstream in(argv[1], std::ios::binary);
    std::vector<uint8_t> kbones((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    assert(!kbones.empty());

    kst::File parsed{};
    const char* why = nullptr;
    assert(kst::parse(kbones.data(), kbones.size(), parsed, &why) && parsed.has_strands && !parsed.routes.empty());
    if (mode == "springs") {
        kbones = with_a_spring(kbones, parsed);
        assert(!parsed.has_strands && parsed.bodies[0].springs.size() == 1);
    }
    g_comp_skel = parsed.set.skeleton;
    g_parsed_own = parsed.own();

    FakeGameEnv env;
    g_env = &env;
    setup_services();
    gf::bind_from(&g_api);

    kop::init(&g_api, kOwner);
    kpl::places_init(&g_api, kOwner);
    kbr::regions_init(&g_api, kOwner);
    kss::strands_init(&g_api, kOwner);
    assert(kop::pose_register(&g_api, kOwner) == KILN_OK && g_own_bones != nullptr);

    kop::ready(&g_caps, &g_world);
    kpl::places_ready(&g_caps, &g_world);
    kbr::regions_ready(&g_caps, kpl::places_drawn());
    kss::strands_ready(&g_caps, &g_world, kop::available(), kpl::places_drawn());

    CHECK(g_cap_states["visuals.strands"] == KILN_CAP_AVAILABLE);
    CHECK(kss::strands_available());
    // Zero cost while no strand set loaded: no wraps, no Pre subs!
    CHECK(g_wraps.empty() && g_pre_subs.empty() && g_posted.empty());
    CHECK(g_res_ready_cbs.empty());

    // Register player skeleton + player rest pose through real kiln.internal.own_bones API.
    uint16_t parents[102]{};
    parents[0] = 0xffffu;
    for (uint32_t i = 1; i < 102; ++i) parents[i] = static_cast<uint16_t>(i - 1);
    CHECK(g_own_bones->set_player_skeleton(kModOwner, parents, 102) == KILN_OK);
    KilnOwnBonesRestJoint rest[102]{};
    for (uint32_t i = 0; i < 102; ++i) {
        rest[i].orientation[3] = 1.0f;
        rest[i].position[1] = (i == 0) ? 0.9f : 0.02f;
        rest[i].scale[0] = rest[i].scale[1] = rest[i].scale[2] = 1.0f;
    }
    const bool rig = mode == "rig";
    // only strands need the player's resting skeleton
    if (!rig) CHECK(g_own_bones->set_player_rest(kModOwner, rest, 102, sizeof rest[0]) == KILN_OK);

    // Send the real cooked KST1 .kbones file via own_bones->set_sets!
    const std::string set_name = "testmod:hair";
    KilnOwnBonesFile bf{};
    bf.number = parsed.set.number;
    bf.name = KilnStr{set_name.data(), set_name.size()};
    bf.bytes = kbones.data();
    bf.size = static_cast<uint32_t>(kbones.size());
    if (mode == "revoked") {
        kiln::retire::mark(kModOwner);
        CHECK(g_own_bones->set_sets(kModOwner, &bf, 1, sizeof bf) == KILN_ERR_REVOKED);
        CHECK(!kop::is_strand_set(bf.number) && g_posted.empty());
        return g_fails != 0;
    }
    if (mode == "legacy") {
        // Old native providers can give only the KBN1 table and an unused string pool. A bone
        // named KST1 alone is not a strand block. Old providers need no packed name offsets.
        const size_t end = kop::kSetHeaderBytes + parsed.own() * kop::kSetBoneBytes;
        std::vector<uint8_t> legacy(kbones.begin(), kbones.begin() + end);
        std::fill_n(legacy.begin() + kop::kSetHeaderBytes + kop::kSetBoneBytes - 4, 4, 0);
        const char tail[] = "legacy_KST1_joint";
        legacy.insert(legacy.end(), tail, tail + sizeof tail);
        bf.bytes = legacy.data();
        bf.size = static_cast<uint32_t>(legacy.size());
        CHECK(g_own_bones->set_sets(kModOwner, &bf, 1, sizeof bf) == KILN_OK);
        CHECK(!kop::is_strand_set(bf.number) && g_posted.empty() && g_log_warns == 0);
        return g_fails != 0;
    }
    std::vector<uint8_t> rig_bytes;
    if (rig || mode == "rig_broken") {
        rig_bytes = as_rig(kbones, parsed, rig ? 1 : 2);
        bf.bytes = rig_bytes.data();
        bf.size = static_cast<uint32_t>(rig_bytes.size());
    }
    if (mode == "rig_broken") {
        // A block this Kiln can't read: the set stays, its parts keep the resting model, and the log names the file.
        CHECK(g_own_bones->set_sets(kModOwner, &bf, 1, sizeof bf) == KILN_OK);
        CHECK(kop::is_strand_set(bf.number));
        CHECK(g_log_warns == 1 && g_last_warning.find("testmod:hair.kbones") != std::string::npos &&
              g_last_warning.find("KRG1 rig block version") != std::string::npos &&
              g_last_warning.find("rest model") != std::string::npos);
        flush_posted();
        g_comp_ready = true;
        for (auto& [cb, u] : g_res_ready_cbs) cb(u);
        fire_pre(1);
        CHECK(!kss::has_strand_routes() && g_wraps.empty() && kss::strands_available());
        return g_fails != 0;
    }
    if (rig) {
        g_big_head = true;
        KilnOwnBonesShape up{};
        up.set = bf.number;
        up.joint = 102;
        up.turn[3] = 1.f;
        up.offset[1] = 0.01f;
        up.scale[0] = up.scale[1] = up.scale[2] = 1.f;
        CHECK(g_own_bones->set_shapes(kModOwner, kEntity, &up, 1, sizeof up) == KILN_OK);
    }
    g_refuse_post = mode == "post";
    CHECK(g_own_bones->set_sets(kModOwner, &bf, 1, sizeof bf) == KILN_OK);
    if (g_refuse_post) {
        CHECK(!kss::strands_available());
        CHECK(kop::available() && kpl::places_drawn());
        return g_fails != 0;
    }
    flush_posted();
    CHECK(!g_pre_subs.empty());  // independent Pre subscribed once strand set arrived!

    // Companion skeleton isn't ready yet -> no routes yet; resources_ready flips it ready!
    g_comp_ready = true;
    if (mode == "bad_skeleton") g_comp_skel[0] ^= 1;
    for (auto& [cb, u] : g_res_ready_cbs) cb(u);
    flush_posted();
    fire_pre(1);
    if (mode == "bad_skeleton") {
        ++g_reg_gen;
        fire_pre(2);
        CHECK(g_log_warns == 1 && g_last_warning.find("testmod:hair.kbones") != std::string::npos &&
              g_last_warning.find("rest model") != std::string::npos);
        CHECK(g_wraps.empty());
        return g_fails != 0;
    }
    // Equipment stage (prog 10) is now wrapped!
    CHECK(std::any_of(g_wraps.begin(), g_wraps.end(), [](const WrapRec& w) { return w.prog == 10; }));

    // Character wears the routed source model in Hair slot (slot 1).
    kpl::Transform tf{};
    tf.xyz[0] = static_cast<int64_t>(10.0 * 4294967296.0);
    tf.xyz[1] = static_cast<int64_t>(2.0 * 4294967296.0);
    tf.xyz[2] = static_cast<int64_t>(5.0 * 4294967296.0);
    tf.turn = {0, 0, 0, 1};
    tf.scale = {1, 1, 1};

    FakeRenderEquipment eq{};
    eq.pose_handle = env.base_pose;
    std::memcpy(eq.last_models[1], parsed.routes[0].source.data(), 16);
    eq.handles[1] = env.create_inst(parsed.routes[0].source.data(), &tf);
    env.bind_inst(eq.handles[1], env.base_pose);
    eq.colors[1][0] = 0x112233u;
    eq.colors[1][1] = 0x445566u;
    eq.colors[1][2] = 0x778899u;

    FakeTeleport tp{0};
    FakeCharSetup setup{};
    FakeAnimGraphComp ag{1, env.base_pose};
    SliceData sd{kEntity, &eq, &tf, &tp, &setup, &ag};

    auto unworn = eq;
    std::memset(unworn.last_models, 0, sizeof unworn.last_models);
    sd.eq = &unworn;
    run_stage(10, 1, sd);
    CHECK(g_delta_calls == 0 && g_equipment_reads == 0);
    sd.eq = &eq;

    // Frame 1: Stage 2 discovers demand & wakes Stage 1 (prog 20)!
    run_stage(10, 1, sd);
    CHECK(std::any_of(g_wraps.begin(), g_wraps.end(), [](const WrapRec& w) { return w.prog == 20; }));
    CHECK(env.live_inst(eq.handles[1])->views() == kAllViews);  // REST still visible!

    // Frame 2: Stage 1 creates extended strand pose WITHOUT submitting; Stage 2 solves, submits, creates companion & switches!
    const int submits_before_s1 = env.poses.submits;
    g_fail_graph = mode == "graph";
    run_stage(20, 2, sd);
    if (g_fail_graph) {
        fire_pre(2);
        CHECK(kop::available() && kpl::places_drawn());
        CHECK(g_cap_states["visuals.own_bones"] == KILN_CAP_AVAILABLE);
        return g_fails != 0;
    }
    CHECK(env.poses.submits == submits_before_s1);  // Stage 1 NEVER submits strand poses!
    CHECK(env.poses.creates == 2);                  // base pose + 1 strand pose!

    // EquipmentWorker rewrites original views on every visit before Stage 2 runs.
    const uint32_t comp_h = (1u << 24) | 2u;
    if (mode == "show") g_refuse_show = comp_h;
    if (mode == "hide") g_refuse_hide = eq.handles[1];
    env.live_inst(eq.handles[1])->set_views(kAllViews);
    run_stage(10, 2, sd);
    CHECK(env.poses.submits == submits_before_s1 + 1);          // Stage 2 submitted once!
    if (mode == "hide" || mode == "show") {
        CHECK(env.live_inst(eq.handles[1])->views() == kAllViews);
        CHECK(!env.live_inst(comp_h) || !env.live_inst(comp_h)->views());
        return g_fails != 0;
    }
    CHECK(env.live_inst(eq.handles[1])->views() == 0);          // original hidden in same visit!
    CHECK(env.creates == 2);                                    // original + companion!
    CHECK(env.live_inst(comp_h) != nullptr);
    CHECK(env.live_inst(comp_h)->views() == kAllViews);         // companion visible!
    CHECK(env.live_inst(comp_h)->color[0] == 0x112233u);        // colors copied!
    CHECK(g_thickness_published >= 1);                          // thickness published before first visible use!

    // Real kiln.internal.own_bones->drawn() returns Stage 2's world-space joint!
    KilnOwnBonesDrawn drawn{};
    drawn.size = sizeof drawn;
    CHECK(g_own_bones->drawn(kEntity, parsed.set.number, 102, &drawn) == KILN_OK);
    CHECK(std::fabs(drawn.position[0] - 10.0) < 1.0 && std::fabs(drawn.position[2] - 5.0) < 1.0);
    CHECK((g_thickness_flags != nullptr) == (rig || mode == "springs"));
    if (rig) {
        const auto high = [&](uint32_t joint) {
            KilnOwnBonesDrawn d{};
            d.size = sizeof d;
            return g_own_bones->drawn(kEntity, parsed.set.number, joint, &d) == KILN_OK ? d.local_position[1] : 1e9f;
        };
        const auto is = [](float a, float b) { return std::fabs(a - b) < 1e-6f; };
        CHECK(g_thickness_flags[0] == (kop::kFollows | kop::kAdjustable) && g_thickness_flags[1] == kop::kFollows && !g_thickness_flags[2]);
        // 5 cm down at rest; the character's own shape lifts the first by one, then the head's size counts for the two that follow
        CHECK(is(high(102), -0.08f) && is(high(103), -0.10f) && is(high(104), -0.05f));
        CHECK(g_own_bones->set_shapes(kModOwner, kEntity, nullptr, 0, sizeof(KilnOwnBonesShape)) == KILN_OK);
        env.live_inst(eq.handles[1])->set_views(kAllViews);
        run_stage(20, 3, sd);
        run_stage(10, 3, sd);
        CHECK(is(high(102), -0.10f) && env.live_inst(eq.handles[1])->views() == 0);
        g_big_head = false;
        env.live_inst(eq.handles[1])->set_views(kAllViews);
        run_stage(20, 4, sd);
        run_stage(10, 4, sd);
        CHECK(is(high(102), -0.05f) && is(high(103), -0.05f));
    }

    if (mode == "springs") {
        // The whole way: the set's file, the character's place, the shape and the strength through the real service.
        double x = 10;
        uint64_t step = 2;
        const kop::Joint& rest = parsed.bodies[0].rest[0];
        const auto off = [&](double speed, int axis = 0) {
            x += speed / 60;
            tf.xyz[0] = static_cast<int64_t>(x * 4294967296.0);
            ++step;
            run_stage(20, step, sd);
            env.live_inst(eq.handles[1])->set_views(kAllViews);
            run_stage(10, step, sd);
            CHECK(env.live_inst(comp_h) && env.live_inst(comp_h)->views() == kAllViews && !env.live_inst(eq.handles[1])->views());
            CHECK(g_own_bones->drawn(kEntity, parsed.set.number, 102, &drawn) == KILN_OK);
            return drawn.local_position[axis] - rest.place[axis];
        };
        const auto most = [&](double speed, int frames) {
            float m = 0;
            for (int i = 0; i < frames; ++i) m = std::max(m, std::fabs(off(speed)));
            return m;
        };
        CHECK(most(0, 10) == 0);
        CHECK(off(3) == 0 || off(3) < 0);
        CHECK(most(3, 20) > 0.02f && most(3, 100) > 0 && most(3, 5) < 1e-4f && off(0) > 0 && most(0, 20) > 0.02f);
        CHECK(g_own_bones->set_spring_strength(kModOwner, 0, 0) == KILN_OK && most(0, 20) < 0.05f && most(3, 20) == 0 && most(0, 20) == 0);
        CHECK(g_own_bones->set_spring_strength(kModOwner, 0, 1) == KILN_OK && most(0, 5) == 0 && most(3, 20) > 0.02f && most(0, 120) > 0);
        KilnOwnBonesTuning stiff{0, 0, 1, 10, 1, 1, 1, 1, 1};
        CHECK(g_own_bones->set_spring_tuning(kModOwner, parsed.set.number, &stiff, 1, sizeof stiff) == KILN_OK && most(0, 20) == 0);
        CHECK(most(3, 20) < 0.015f && most(0, 120) > 0);
        CHECK(g_own_bones->set_spring_tuning(kModOwner, parsed.set.number, nullptr, 0, sizeof stiff) == KILN_OK && most(0, 20) == 0);
        CHECK(most(3, 20) > 0.02f && most(0, 120) > 0);
        const KilnOwnBonesShape slider{parsed.set.number, 102, 0, {0, 0, 0, 1}, {0, 0.04f, 0}, {1, 1, 1}};
        CHECK(g_own_bones->set_shapes(kModOwner, kEntity, &slider, 1, sizeof slider) == KILN_OK);
        for (int i = 0; i < 20; ++i) CHECK(std::fabs(off(0, 1) - 0.04f) < 1e-5f);
        kss::strands_unload();
        return g_fails != 0;
    }
    if (mode == "unload") {
        // Drawn can run on a mod thread while the client is shutting down.
        std::atomic<bool> started{false}, stop{false};
        std::thread reader([&] {
            KilnOwnBonesDrawn read{};
            read.size = sizeof read;
            do {
                (void)g_own_bones->drawn(kEntity, parsed.set.number, 102, &read);
                started.store(true, std::memory_order_relaxed);
            } while (!stop.load(std::memory_order_relaxed));
        });
        while (!started.load(std::memory_order_relaxed)) std::this_thread::yield();
        kss::strands_unload();
        stop.store(true, std::memory_order_relaxed);
        reader.join();
        CHECK(!env.live_inst(comp_h) && env.live_inst(eq.handles[1])->views() == kAllViews);
        return g_fails != 0;
    }
    if (mode == "renderer") {
        // Same session, renderer replaced while both programs are silent.
        void* gone = nullptr;
        std::memcpy(env.scene_mem + kOffRenderer, &gone, sizeof gone);
        for (int step = 2; step <= 6; ++step) fire_pre(step);
        CHECK(env.removes == 0 && env.poses.releases == 0 && env.live_inst(eq.handles[1])->views() == 0);
        return g_fails != 0;
    }
    if (mode == "hidden") {
        // The game worker keeps running after the wrap is lost. The current game mask wins.
        eq.hide_mask = 1u << 1;
        g_world.entity_open = [](KilnOwner, uint64_t, uint32_t, uint64_t, KilnEntity, KilnObjectRef*) -> KilnResult {
            return KILN_OK;
        };
        static FakeRenderEquipment hidden = eq;
        g_world.ecs_snapshot = [](KilnOwner, const KilnObjectRef*, uint32_t, void* dst, uint32_t cap, uint32_t* n) -> KilnResult {
            if (cap < sizeof hidden) return KILN_ERR_BUFFER_TOO_SMALL;
            std::memcpy(dst, &hidden, sizeof hidden);
            *n = sizeof hidden;
            return KILN_OK;
        };
        for (int step = 2; step <= 6; ++step) fire_pre(step);
        CHECK(env.live_inst(eq.handles[1])->views() == 0 && !env.live_inst(comp_h));
        return g_fails != 0;
    }
    if (mode == "empty") {
        CHECK(g_own_bones->set_sets(kModOwner, nullptr, 0, sizeof bf) == KILN_OK);
        env.live_inst(eq.handles[1])->set_views(kAllViews);
        run_stage(10, 3, sd);  // before next Pre
        CHECK(!env.live_inst(comp_h) && env.live_inst(eq.handles[1])->views() == kAllViews);
        return g_fails != 0;
    }
    if (mode == "blend") {
        env.live_inst(eq.handles[1])->mem[kOffInstBlendCount] = 5;
        env.live_inst(eq.handles[1])->set_views(kAllViews);
        run_stage(20, 3, sd);
        run_stage(10, 3, sd);
        CHECK(!env.live_inst(comp_h) && env.live_inst(eq.handles[1])->views() == kAllViews);
        return g_fails != 0;
    }

    // Real independent Client Pre staleness recovery: 4 Pre ticks without Stage 2 restores original & removes companion!
    fire_pre(2);
    fire_pre(3);
    fire_pre(4);
    CHECK(env.live_inst(comp_h) != nullptr);
    fire_pre(5);  // 4th Pre tick without Stage 2 -> emergency_recover!
    CHECK(env.live_inst(comp_h) == nullptr);
    CHECK(env.live_inst(eq.handles[1])->views() == kAllViews);  // REST restored!
    CHECK(env.poses.release_with_links == 0);                   // pose released ONLY after companion detached!

    // Composed body-regions layer ("kiln.visuals" with empty mod) sits atop "other-mod" -> "other-mod" owns source,
    // so "testmod" route is refused while registry reports that ownership.
    g_assets_in.serves = [](KilnOwner owner, const KilnAssetKey*) -> uint32_t { return owner == kOwner; };
    g_reg_entry_json = R"({"game":true,"layers":[{"who":"other-mod","mod":"other-mod","state":"beneath"},{"who":"kiln.visuals","via":"resource","served":true}]})";
    g_reg_gen = 2;
    fire_pre(6);
    const int creates_before_block = env.creates;
    run_stage(10, 6, sd);
    run_stage(20, 7, sd);
    run_stage(10, 7, sd);
    CHECK(env.creates == creates_before_block);
    CHECK(env.live_inst(eq.handles[1])->views() == kAllViews);

    // Active unnamed non-kiln.visuals layer (e.g. Gate override) -> unidentified owner -> stays at rest!
    g_reg_entry_json = R"({"game":true,"layers":[{"who":"gate","mod":"","served":true}]})";
    g_reg_gen = 3;
    fire_pre(8);
    run_stage(10, 8, sd);
    CHECK(env.creates == creates_before_block);
    CHECK(env.live_inst(eq.handles[1])->views() == kAllViews);

    // Non-game entry ("game":false) with only a kiln.visuals composition layer -> unidentified -> stays at rest!
    g_reg_entry_json = R"({"game":false,"layers":[{"who":"kiln.visuals","via":"resource","served":true}]})";
    g_reg_gen = 4;
    fire_pre(9);
    run_stage(10, 9, sd);
    CHECK(env.creates == creates_before_block);
    CHECK(env.live_inst(eq.handles[1])->views() == kAllViews);

    // Matching display label on another owner's resource cannot establish a game model.
    g_reg_entry_json = R"({"game":true,"layers":[{"who":"kiln.visuals","via":"resource","served":true}]})";
    g_assets_in.serves = [](KilnOwner, const KilnAssetKey*) -> uint32_t { return 0; };
    ++g_reg_gen;
    fire_pre(10);
    CHECK(!kss::has_strand_routes());

    // Game model ("game":true) whose ONLY active layer is kiln.visuals body-regions composition -> Game owns source,
    // so the single strand route resumes and shows its companion!
    g_reg_entry_json = R"({"game":true,"layers":[{"who":"kiln.visuals","generation":0,"via":"resource","served":true}]})";
    g_assets_in.serves = [](KilnOwner owner, const KilnAssetKey*) -> uint32_t { return owner == kOwner; };
    ++g_reg_gen;
    fire_pre(10);  // rebuilds routes and wakes body_places' Pre
    fire_pre(11);  // body_places' Pre re-wraps prog 10
    run_stage(10, 11, sd);
    run_stage(20, 12, sd);
    env.live_inst(eq.handles[1])->set_views(kAllViews);
    run_stage(10, 12, sd);
    CHECK(env.creates == creates_before_block + 1);
    CHECK(env.live_inst(eq.handles[1])->views() == 0);

    // Clean shutdown while companion is live restores REST and detaches before pose release.
    kss::strands_unload();
    CHECK(env.live_inst(eq.handles[1])->views() == kAllViews);
    kbr::regions_unload();
    kpl::places_unload();
    kop::unload();
    CHECK(g_wraps.empty() && g_pre_subs.empty());
    CHECK(env.poses.release_with_links == 0);

    if (g_fails) {
        std::fprintf(stderr, "strand_slots_service_test: %d failure(s) out of %d checks\n", g_fails, g_checks);
        return 1;
    }
    std::printf("strand_slots_service_test: PASS (%d checks)\n", g_checks);
    return 0;
}
