// SPDX-License-Identifier: MIT
// End-to-end service integration test of real strand_figure.cpp + strand_slots.cpp + own_pose.cpp +
// body_places.cpp + body_regions.cpp + preview_parts.cpp + preview_shape.cpp + preview_subject.cpp
// against fake core services and real memory-laid-out RenderScene + engine Preview objects (client 27410447 layout)
// with cooked strand.kbones.
//
// Run: strand_figure_service_test <path/to/strand.kbones>
#undef NDEBUG
#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../../assets/kiln_assets_internal.h"
#include "body_places.h"
#include "body_places_core.h"
#include "body_regions.h"
#include "bone_layer.h"
#include "bone_layer_core.h"
#include "game_functions/combat.g.h"
#include "game_functions/preview.g.h"
#include "game_functions/visuals.g.h"
#include "kiln_api.h"
#include "model_ref.h"
#include "own_pose.h"
#include "own_pose_core.h"
#include "own_pose_service.h"
#include "preview_parts.h"
#include "preview_shape.h"
#include "preview_subject.h"
#include "seh.h"
#include "services/kiln_assets.h"
#include "services/kiln_bone_layer.h"
#include "services/kiln_caps.h"
#include "services/kiln_character_editor.h"
#include "preview_slots.h"
#include "services/kiln_gate_functions.h"
#include "services/kiln_hooks.h"
#include "services/kiln_own_bones.h"
#include "services/kiln_types.h"
#include "services/kiln_world.h"
#include "strand_figure.h"
#include "strand_figure_core.h"
#include "spring_set.h"
#include "strand_file_core.h"
#include "strand_slots.h"
#include "strand_slots_core.h"

namespace gf = kiln::gate::functions;

static int g_checks = 0;
static int g_fails = 0;
#define CHECK(cond)                                                              \
    do {                                                                         \
        ++g_checks;                                                              \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++g_fails;                                                           \
        }                                                                        \
    } while (0)

// ---- Stubs for sibling TUs not linked here ----
namespace kvis::seh {
bool copy_in(uintptr_t addr, void* dst, size_t n) {
    if (addr < 0x10000) return false;
    std::memcpy(dst, reinterpret_cast<const void*>(addr), n);
    return true;
}
bool copy_out(uintptr_t addr, const void* src, size_t n) {
    if (addr < 0x10000) return false;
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

namespace kbl {
bool joint_matrix(const void*, uint32_t, uint32_t, float*) { return false; }
bool entity_thickness(uint32_t, float[102]) { return false; }
bool entity_sizes(uint32_t, Sizes*) { return false; }
void publish_pose_thickness(uint32_t, uintptr_t, uint32_t, const uint16_t*, const uint8_t*, std::shared_ptr<const void>, uint64_t) {}
void withdraw_pose_thickness(uint32_t, const void*) {}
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
constexpr uint32_t kAllViews = 0xffffffffu;
constexpr uint32_t kHairSlot = 1, kEyebrowSlot = 2, kBeardSlot = 3;
constexpr uintptr_t kGameCaller = 0x1500, kExternalCaller = 0x9000;
constexpr uintptr_t kLocalRet = 0x1100, kTintingRet = 0x1150, kBarberRet = 0x1200, kCreatorRet = 0x1300, kJournalRet = 0x1400;

// Exact client 27410447 layout offsets.
constexpr uint32_t kOffRenderer = 0xa0;
constexpr uint32_t kOffScenePoses = 0xa0;
constexpr uint32_t kOffSceneModels = 0x18;
constexpr uint32_t kOffInstViews = 0x114;
constexpr uint32_t kOffInstPose = 0x130;
constexpr uint32_t kOffInstBlendEntries = 0x14c;
constexpr uint32_t kOffInstBlendCount = 0x19c;
constexpr uint32_t kOffModelReady = 0x10;
constexpr uint32_t kOffModelMesh = 0x14;
constexpr uint32_t kOffModelsMeshes = 0x20;
constexpr uint32_t kMeshStride = 0xd0;

constexpr uint32_t kOffPvGradients = 0x18;
constexpr uint32_t kOffPvScene = 0x20;
constexpr uint32_t kOffPvGraph = 0xd8;
constexpr uint32_t kOffPvLocals = 0xe8;
constexpr uint32_t kOffPvCount = 0xf0;
constexpr uint32_t kOffPvPose = 0xf8;
constexpr uint32_t kOffPvSlotGuid0 = 0xfc;    // 0x102 + (-6)
constexpr uint32_t kOffPvSlotHandle0 = 0x10c; // 0x102 + (+10)
constexpr uint32_t kPvSlotStride = 0x28;

constexpr uint32_t kOptStride = 0x58;
constexpr uint32_t kOptColor0 = 0x48;
constexpr uint32_t kOptColor1 = 0x4c;
constexpr uint32_t kOptColor2 = 0x50;
constexpr uint32_t kOptColored = 0x54;
constexpr uint32_t kOptHairColor = 0xa10 - 0x160;   // 0x8b0
constexpr uint32_t kOptBeardColor = 0xa14 - 0x160;  // 0x8b4
constexpr uint32_t kOptTurn = 0xa1c - 0x160;        // 0x8bc
constexpr uint32_t kOptBlend = 0xa28 - 0x160;       // 0x8c8
constexpr uint32_t kOptHide = 0xa2c - 0x160;        // 0x8cc
constexpr uint32_t kOptValid = 0x8d0;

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
    int color_writes = 0;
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

struct FakePoseStore {
    alignas(16) uint8_t store[0x100]{};
    alignas(16) uint8_t shard[0x40]{};
    alignas(16) uint8_t entries[16 * 0x98]{};
    std::vector<kop::Joint> locals_pool;
    std::vector<float> matrices_pool;
    uint32_t next_start = 0;
    std::array<uint16_t, 16> gens{};
    std::array<bool, 16> alive{};
    std::array<uint32_t, 16> bound_count{};
    std::array<uint32_t, 16> starts{};
    std::array<uint32_t, 16> counts{};
    int creates = 0, submits = 0, releases = 0, release_with_links = 0;

    FakePoseStore() : locals_pool(4096), matrices_pool(4096 * 16, 0.0f) {
        gens.fill(1);
        uint64_t shift = 4, mask = 15, scount = 1, sslots = 16;
        void* shards_ptr = shard;
        void* entries_ptr = entries;
        void* locals_ptr = locals_pool.data();
        void* mats_ptr = matrices_pool.data();
        std::memcpy(store + 8, &shift, 8);
        std::memcpy(store + 16, &mask, 8);
        std::memcpy(store + 24, &scount, 8);
        std::memcpy(store + 32, &shards_ptr, 8);
        std::memcpy(store + 64, &locals_ptr, 8);
        std::memcpy(store + 72, &mats_ptr, 8);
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
            starts[i] = start;
            counts[i] = joint_count;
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
        const uint32_t i = h & 0xffffu;
        if (!i || i >= 16 || !alive[i] || (h >> 16) != gens[i]) return;
        if (counts[i] != count) return;
        std::memcpy(locals_pool.data() + starts[i], data, count * sizeof(kop::Joint));
    }

    void release(uint32_t h) {
        ++releases;
        const uint32_t i = h & 0xffffu;
        if (!i || i >= 16 || !alive[i] || (h >> 16) != gens[i]) return;
        if (bound_count[i] != 0) ++release_with_links;
        alive[i] = false;
        ++gens[i];
        std::memset(entries + i * 0x98, 0, 4);
    }

    kop::Joint* locals_of(uint32_t h) {
        const uint32_t i = h & 0xffffu;
        if (!i || i >= 16 || !alive[i] || (h >> 16) != gens[i]) return nullptr;
        return locals_pool.data() + starts[i];
    }

    float* matrices_of(uint32_t h) {
        const uint32_t i = h & 0xffffu;
        if (!i || i >= 16 || !alive[i] || (h >> 16) != gens[i]) return nullptr;
        return matrices_pool.data() + static_cast<size_t>(starts[i]) * 16u;
    }
};

struct FakeModelObj {
    alignas(16) uint8_t mem[0x40]{};
    uint8_t guid[16]{};
    int refs = 0;
};

struct FakeModelMgr {
    alignas(16) uint8_t mem[0x40]{};
    alignas(16) uint8_t loader[0x40]{};
    alignas(16) uint8_t mesh_entries[8 * kMeshStride]{};
    uint64_t waiting_bits[2]{};
    std::vector<std::unique_ptr<FakeModelObj>> pool;
    int acquires = 0, releases = 0;

    FakeModelMgr() {
        void* lptr = loader;
        std::memcpy(mem + kOffModelsMeshes, &lptr, 8);
        Span ent{mesh_entries, 8};
        Span wait{waiting_bits, 128};
        std::memcpy(loader + 8, &ent, sizeof ent);
        std::memcpy(loader + 24, &wait, sizeof wait);
        // Mesh slot 1: gen 1, ready, no error.
        mesh_entries[1 * kMeshStride + 4] = 1;
    }

    FakeModelObj* acquire(const uint8_t g[16]) {
        ++acquires;
        for (auto& m : pool) {
            if (std::memcmp(m->guid, g, 16) == 0) {
                ++m->refs;
                return m.get();
            }
        }
        auto m = std::make_unique<FakeModelObj>();
        std::memcpy(m->guid, g, 16);
        m->mem[kOffModelReady] = 1;
        const uint32_t mesh_h = (1u << 16) | 1u;
        std::memcpy(m->mem + kOffModelMesh, &mesh_h, 4);
        m->refs = 1;
        pool.push_back(std::move(m));
        return pool.back().get();
    }

    void release(void* raw) {
        ++releases;
        auto* m = static_cast<FakeModelObj*>(raw);
        if (m) --m->refs;
    }

    int total_refs() const {
        int sum = 0;
        for (const auto& m : pool) sum += m->refs;
        return sum;
    }
};

struct FakePreviewScene {
    alignas(16) uint8_t scene_mem[0x120]{};
    alignas(16) uint8_t renderer_mem[0x40]{};
    FakePoseStore poses;
    std::array<FakeInst, 64> insts{};
    int creates = 0, removes = 0, binds = 0, sets_vis = 0, sets_grad = 0;

    void init(FakeModelMgr* models) {
        void* rptr = renderer_mem;
        void* pptr = poses.store;
        // body/render.instances == 0xa0 AND anim/render_scene.poses == 0xa0 in client 27410447:
        // keep them distinct here by using 0xa0 for renderer and 0xb0 for poses in the fake constant table.
        std::memcpy(scene_mem + kOffRenderer, &rptr, 8);
        std::memcpy(scene_mem + 0xb0, &pptr, 8);
        void* mptr = models->mem;
        std::memcpy(renderer_mem + kOffSceneModels, &mptr, 8);
    }

    FakeInst* lookup(uint32_t h) {
        const uint32_t i = h & 0xffffu;
        if (!i || i >= insts.size() || !insts[i].alive || (h >> 16) != insts[i].gen) return nullptr;
        return &insts[i];
    }

    uint32_t create_inst(const uint8_t g[16], const void* tf) {
        ++creates;
        for (uint32_t i = 1; i < insts.size(); ++i) {
            if (insts[i].alive) continue;
            FakeInst& fi = insts[i];
            std::memset(fi.mem, 0, sizeof fi.mem);
            fi.alive = true;
            std::memcpy(fi.model, g, 16);
            if (tf) std::memcpy(&fi.tf, tf, sizeof fi.tf);
            fi.set_views(kAllViews);
            fi.set_pose(0);
            fi.color[0] = fi.color[1] = fi.color[2] = 0;
            fi.color_writes = 0;
            fi.gradient = 0;
            fi.blend_count = 0;
            return (static_cast<uint32_t>(fi.gen) << 16) | i;
        }
        return 0;
    }

    void bind_pose(uint32_t h, uint32_t pose) {
        ++binds;
        FakeInst* fi = lookup(h);
        if (!fi) return;
        const uint32_t old = fi->pose();
        if (old == pose) return;
        if (old) {
            const uint32_t pi = old & 0xffffu;
            if (pi < 16 && poses.alive[pi] && poses.bound_count[pi] > 0) --poses.bound_count[pi];
        }
        if (pose) {
            const uint32_t pi = pose & 0xffffu;
            if (pi < 16 && poses.alive[pi]) ++poses.bound_count[pi];
        }
        fi->set_pose(pose);
    }

    void remove_inst(uint32_t h) {
        ++removes;
        FakeInst* fi = lookup(h);
        if (!fi) return;
        if (fi->pose()) bind_pose(h, 0);
        fi->alive = false;
        ++fi->gen;
    }

    int live_inst_count() const {
        int n = 0;
        for (const auto& fi : insts)
            if (fi.alive) ++n;
        return n;
    }

    uint32_t find_inst_with_model(const uint8_t g[16]) const {
        for (uint32_t i = 1; i < insts.size(); ++i)
            if (insts[i].alive && std::memcmp(insts[i].model, g, 16) == 0)
                return (static_cast<uint32_t>(insts[i].gen) << 16) | i;
        return 0;
    }
};

// Active scenes lookup by pointer.
FakeModelMgr g_models_mgr;
FakePreviewScene g_scene1;
std::map<const void*, FakePreviewScene*> g_scenes_by_scene;
std::map<const void*, FakePreviewScene*> g_scenes_by_renderer;

FakePreviewScene* scene_from_scene(const void* s) {
    const auto it = g_scenes_by_scene.find(s);
    return it == g_scenes_by_scene.end() ? nullptr : it->second;
}
FakePreviewScene* scene_from_renderer(const void* r) {
    const auto it = g_scenes_by_renderer.find(r);
    return it == g_scenes_by_renderer.end() ? nullptr : it->second;
}

// Game function implementations exposed via g_api.symbol.
uint32_t g_pose_create_joints = 104;
uint32_t game_pose_create(void* scene, const kop::Uuid*, const kop::Uuid*) {
    auto* s = scene_from_scene(scene);
    return s ? s->poses.create(g_pose_create_joints) : 0;
}
void game_pose_submit(void* scene, uint32_t pose, const Span* sp) {
    auto* s = scene_from_scene(scene);
    if (s && sp) s->poses.submit(pose, static_cast<const kop::Joint*>(sp->data), static_cast<uint32_t>(sp->count));
}
void game_pose_release(void* scene, uint32_t pose) {
    auto* s = scene_from_scene(scene);
    if (s) s->poses.release(pose);
}
void (*on_instance_create)() = nullptr;
uint32_t game_inst_create(void* r, const uint8_t* g, const void* tf) {
    if (on_instance_create) on_instance_create();
    auto* s = scene_from_renderer(r);
    return s ? s->create_inst(g, tf) : 0;
}
void game_inst_remove(void* r, const Span* sp) {
    auto* s = scene_from_renderer(r);
    if (!s || !sp) return;
    const auto* hs = static_cast<const uint32_t*>(sp->data);
    for (uint64_t i = 0; i < sp->count; ++i) s->remove_inst(hs[i]);
}
void game_inst_bind(void* r, const Span* sp, uint32_t pose) {
    auto* s = scene_from_renderer(r);
    if (!s || !sp) return;
    const auto* hs = static_cast<const uint32_t*>(sp->data);
    for (uint64_t i = 0; i < sp->count; ++i) s->bind_pose(hs[i], pose);
}
void game_inst_place(void* r, const Span* hs_sp, const Span* tfs_sp) {
    auto* s = scene_from_renderer(r);
    if (!s || !hs_sp || !tfs_sp) return;
    const auto* hs = static_cast<const uint32_t*>(hs_sp->data);
    const auto* tfs = static_cast<const kpl::Transform*>(tfs_sp->data);
    for (uint64_t i = 0; i < hs_sp->count; ++i)
        if (auto* fi = s->lookup(hs[i])) fi->tf = tfs[i];
}
void game_inst_color(void* r, uint32_t h, uint8_t idx, uint32_t val) {
    auto* s = scene_from_renderer(r);
    if (auto* fi = s ? s->lookup(h) : nullptr) {
        if (idx < 3) {
            fi->color[idx] = val;
            ++fi->color_writes;
        }
    }
}
void game_inst_gradient(void* r, uint32_t h, uint32_t tex) {
    auto* s = scene_from_renderer(r);
    if (auto* fi = s ? s->lookup(h) : nullptr) {
        ++s->sets_grad;
        fi->gradient = tex;
    }
}
void game_inst_blends(void* r, uint32_t h, const void* sp_raw) {
    auto* s = scene_from_renderer(r);
    const auto* sp = static_cast<const Span*>(sp_raw);
    if (auto* fi = s && sp ? s->lookup(h) : nullptr) {
        const uint8_t n = static_cast<uint8_t>(std::min<uint64_t>(sp->count, 4));
        fi->blend_count = n;
        fi->mem[kOffInstBlendCount] = n;
        if (n) std::memcpy(fi->mem + kOffInstBlendEntries, sp->data, n * sizeof(kss::BlendEntry));
    }
}
void game_inst_vis(void* r, const Span* sp, uint32_t views, bool vis) {
    auto* s = scene_from_renderer(r);
    if (!s || !sp) return;
    const auto* hs = static_cast<const uint32_t*>(sp->data);
    for (uint64_t i = 0; i < sp->count; ++i) {
        if (auto* fi = s->lookup(hs[i])) {
            ++s->sets_vis;
            fi->set_views(vis ? (fi->views() | views) : (fi->views() & ~views));
        }
    }
}
void* game_inst_lookup(void* r, uint32_t h) {
    auto* s = scene_from_renderer(r);
    FakeInst* fi = s ? s->lookup(h) : nullptr;
    return fi ? fi->mem : nullptr;
}
void* game_model_acquire(void*, const uint8_t* g) { return g_models_mgr.acquire(g); }
void game_model_release(void*, void* m) { g_models_mgr.release(m); }

// Raw PoseMatrices function hooked by preview_shape.cpp.
void orig_pose_matrices(void* out_span, void*, const void*) {
    auto* sp = static_cast<Span*>(out_span);
    auto* mats = static_cast<float*>(const_cast<void*>(sp->data));
    for (uint64_t j = 0; j < sp->count; ++j) {
        float* m = mats + j * 16;
        std::memset(m, 0, 16 * sizeof(float));
        m[0] = m[5] = m[10] = m[15] = 1.0f;
    }
}
using MatricesFn = void (*)(void*, void*, const void*);
MatricesFn g_matrices_hook = nullptr;

// ---- Fake core services ----
struct FuncSub {
    KilnHandle handle = 0;
    KilnGameFuncSubDesc desc{};
    KilnGameFuncFn fn = nullptr;
    void* user = nullptr;
};
struct TapSub {
    KilnHandle handle = 0;
    KilnGameFuncTapDesc desc{};
    KilnGameTapFn fn = nullptr;
    void* user = nullptr;
};
std::vector<FuncSub> g_func_subs;
std::vector<TapSub> g_tap_subs;
KilnHandle g_next_sub = 1;

KilnApi g_api{};
KilnCapsApi g_caps{};
KilnWorldApi g_world{};
KilnAssetsApi g_assets{};
KilnAssetsInternalApi g_assets_internal{};
KilnCharacterEditorApi g_editor{};
KilnHooksApi g_hooks{};
KilnGateFunctionsApi g_gate{};
KilnTypesApi g_types{};

const KilnOwnBonesApi* g_own_api = nullptr;
std::map<std::string, uint32_t> g_cap_states;
KilnCharEditorState g_editor_state{};
using ResourcesReadyFn = void (*)(void*);
ResourcesReadyFn g_res_ready_fn = nullptr;
bool g_replay_ready = false;
void* g_res_ready_user = nullptr;
uint64_t g_reg_gen = 1;
std::map<std::string, std::string> g_reg_entries;

// Minimal types needed by preview_parts.cpp.
struct FakeType {
    std::string name;
    uint32_t size;
    uint8_t kind;
};
FakeType g_type_arr[] = {
    {"keen::ItemInstanceInfo", 48, KILN_TYPE_STRUCT},
    {"keen::ecs::CharacterSetup", 24, KILN_TYPE_STRUCT},
    {"keen::VisualEquippedItems", 1, KILN_TYPE_ENUM},
    {"uint32", 4, KILN_TYPE_U32},
};

std::string sv(KilnStr s) { return s.ptr ? std::string(s.ptr, s.len) : std::string(); }

// Preset & character setup memory for preview_parts (contiguous so int32 rel offset always fits).
struct PresetBlock {
    alignas(16) uint8_t reg[0x100]{};
    struct {
        int32_t rel = 0;
        uint32_t count = 1;
    } list;
    alignas(16) uint8_t rec[0x220]{};
} g_presets;
alignas(16) uint8_t g_char_setup[24]{};
alignas(16) uint8_t g_selections[24 * 48]{};
uint8_t g_dummy_items[64]{};

void setup_core() {
    g_func_subs.clear();
    g_tap_subs.clear();
    g_cap_states.clear();
    g_matrices_hook = nullptr;

    g_caps.header = {sizeof g_caps, KILN_CAPS_VERSION};
    g_caps.report = [](KilnOwner, KilnStr name, uint32_t state, uint32_t, KilnStr why) -> KilnResult {
        g_cap_states[sv(name)] = state;
        if (state != KILN_CAP_AVAILABLE) std::fprintf(stderr, "cap %s = %u (%s)\n", sv(name).c_str(), state, sv(why).c_str());
        return KILN_OK;
    };
    g_caps.find = [](KilnStr, KilnCapRow*) -> KilnResult { return KILN_ERR_NOT_FOUND; };

    g_editor_state = {};
    g_editor_state.size = sizeof g_editor_state;
    g_editor_state.mode = KILN_CHAR_EDITOR_MODE_CREATOR;
    g_editor_state.slot = 0;
    g_editor.header = {sizeof g_editor, KILN_CHARACTER_EDITOR_VERSION};
    g_editor.get_slots = &preview_slots::get;
    g_editor.state = [](KilnCharEditorState* out) -> KilnResult {
        *out = g_editor_state;
        return KILN_OK;
    };

    g_hooks.header = {sizeof g_hooks, 2};
    g_hooks.raw_detour = [](KilnOwner, uintptr_t, const KilnHookOrder*, void* detour, void** orig, KilnHandle* out) -> KilnResult {
        g_matrices_hook = reinterpret_cast<MatricesFn>(detour);
        if (orig) *orig = reinterpret_cast<void*>(&orig_pose_matrices);
        *out = 77;
        return KILN_OK;
    };
    g_hooks.revoke = [](KilnHandle) -> KilnResult {
        g_matrices_hook = nullptr;
        return KILN_OK;
    };

    g_world.header = {sizeof g_world, KILN_WORLD_VERSION};
    g_world.game_world_session = [](uint32_t) -> uint64_t { return 0; };  // main-menu creator: NO world!
    g_world.game_program_find = [](uint32_t, KilnStr) -> int32_t { return -1; };
    g_world.game_program_list = [](uint32_t, int32_t, int32_t, KilnStr*, uint32_t) -> int32_t { return 0; };
    g_world.game_program_wrap = [](KilnOwner, uint32_t, int32_t, int32_t, int32_t, KilnWrapStageFn, void*, KilnHandle* out) -> KilnResult {
        *out = 1;
        return KILN_OK;
    };
    g_world.game_program_unwrap = [](KilnHandle) -> KilnResult { return KILN_OK; };
    g_world.game_wrap_info = [](KilnHandle, KilnGameWrapInfo*) -> KilnResult { return KILN_ERR_NOT_FOUND; };
    g_world.game_slice_iterate = [](KilnGameSlice*, KilnSliceEntityFn, void*) -> KilnResult { return KILN_OK; };
    g_world.game_slice_slot = [](KilnGameSlice*, const uint64_t*, int32_t, int32_t, uint32_t*, uint8_t*) -> void* { return nullptr; };

    g_assets.header = {sizeof g_assets, KILN_ASSETS_VERSION};
    g_assets.when_resources_ready = [](ResourcesReadyFn fn, void* user) -> KilnResult {
        if (g_replay_ready) {
            g_comp_ready = true;
            fn(user);  // assets/store.cpp replays synchronously after resource publication
            return KILN_OK;
        }
        g_res_ready_fn = fn;
        g_res_ready_user = user;
        return KILN_OK;
    };
    g_assets_internal.header = {sizeof g_assets_internal, KILN_ASSETS_INTERNAL_VERSION};
    g_assets_internal.registry_generation = []() -> uint64_t { return g_reg_gen; };
    g_assets_internal.serves = [](KilnOwner owner, const KilnAssetKey*) -> uint32_t { return owner == kOwner; };
    g_assets_internal.registry_entry = [](const KilnAssetKey* key, char* buf, size_t cap, size_t* out_len) -> KilnResult {
        const std::string hex = kss::guid_hex(kpl::Guid::of(key->guid));
        const auto it = g_reg_entries.find(hex);
        if (it == g_reg_entries.end()) return KILN_ERR_NOT_FOUND;
        if (out_len) *out_len = it->second.size();
        if (cap < it->second.size()) return KILN_ERR_BUFFER_TOO_SMALL;
        std::memcpy(buf, it->second.data(), it->second.size());
        return KILN_OK;
    };

    g_types.header = {sizeof g_types, KILN_TYPES_VERSION};
    g_types.type_by_name = [](KilnStr name) -> const KilnType* {
        for (auto& t : g_type_arr)
            if (t.name == sv(name)) return reinterpret_cast<const KilnType*>(&t);
        return nullptr;
    };
    g_types.type_info = [](const KilnType* raw, KilnTypeInfo* out) -> KilnResult {
        const auto& t = *reinterpret_cast<const FakeType*>(raw);
        out->type_size = t.size;
        out->kind = t.kind;
        out->field_count = 1;
        return KILN_OK;
    };
    g_types.type_field = [](const KilnType*, uint32_t, KilnTypeField* out) -> KilnResult {
        *out = {{"itemId", 6}, reinterpret_cast<const KilnType*>(&g_type_arr[3]), 8};
        return KILN_OK;
    };
    g_types.type_enum = [](const KilnType*, uint32_t, KilnStr* name, int64_t* val) -> KilnResult {
        *name = {"BodyPart_EyeBrow", 16};
        *val = kEyebrowSlot;
        return KILN_OK;
    };

    g_gate.header = {sizeof g_gate, KILN_GATE_FUNCTIONS_VERSION};
    g_gate.state = [](uint32_t) -> uint32_t { return KILN_GF_STATE_RESOLVED; };
    g_gate.tap_state = [](uint32_t, uint32_t) -> uint32_t { return KILN_GF_STATE_RESOLVED; };
    g_gate.subscribe = [](KilnOwner, const KilnGameFuncSubDesc* d, KilnGameFuncFn fn, void* user, KilnHandle* out) -> KilnResult {
        g_func_subs.push_back({g_next_sub, *d, fn, user});
        *out = g_next_sub++;
        return KILN_OK;
    };
    g_gate.subscribe_tap = [](KilnOwner, const KilnGameFuncTapDesc* d, KilnGameTapFn fn, void* user, KilnHandle* out) -> KilnResult {
        g_tap_subs.push_back({g_next_sub, *d, fn, user});
        *out = g_next_sub++;
        return KILN_OK;
    };
    g_gate.unsubscribe = [](KilnHandle h) -> KilnResult {
        for (auto it = g_func_subs.begin(); it != g_func_subs.end(); ++it) {
            if (it->handle == h) {
                if (it->desc.destroy_user) it->desc.destroy_user(it->user);
                g_func_subs.erase(it);
                return KILN_OK;
            }
        }
        for (auto it = g_tap_subs.begin(); it != g_tap_subs.end(); ++it) {
            if (it->handle == h) {
                if (it->desc.destroy_user) it->desc.destroy_user(it->user);
                g_tap_subs.erase(it);
                return KILN_OK;
            }
        }
        return KILN_ERR_NOT_FOUND;
    };
    g_gate.call = [](KilnOwner, uint32_t id, KilnCallFrame* f) -> KilnResult {
        if (id == gf::visuals::gradientLookup::kStableId) {
            const uint32_t cid = static_cast<uint32_t>(f->gpr[1]);
            f->rax = cid ? cid * 10u : 0u;
            return KILN_OK;
        }
        return KILN_ERR_UNAVAILABLE;
    };
    g_gate.call_ex = [](KilnOwner, uint32_t, KilnCallFrame* f, int32_t, uint32_t) -> KilnResult {
        f->rax = 1;
        return KILN_OK;
    };

    g_api.size = sizeof g_api;
    g_api.abi_version = KILN_ABI_VERSION;
    g_api.side = []() -> uint32_t { return KILN_SIDE_CLIENT; };
    g_api.feature = [](KilnStr) -> bool { return true; };
    g_api.log = [](KilnOwner, int level, KilnStr msg) {
        if (level >= KILN_LOG_WARN) std::fprintf(stderr, "log[%d]: %s\n", level, sv(msg).c_str());
    };
    g_api.on_world_thread = [](uint32_t) -> bool { return false; };
    g_api.subscribe_world_tick = [](KilnOwner, uint32_t, int32_t, KilnTickFn, void*, KilnHandle* out) -> KilnResult {
        *out = 1;
        return KILN_OK;
    };
    g_api.unsubscribe = [](KilnHandle) -> KilnResult { return KILN_OK; };
    g_api.post_world = [](KilnOwner, uint32_t, KilnTaskFn, void*) -> KilnResult { return KILN_OK; };
    g_api.register_service = [](KilnOwner, KilnStr name, const void* table) -> KilnResult {
        if (sv(name) == KILN_OWN_BONES_SERVICE) g_own_api = static_cast<const KilnOwnBonesApi*>(table);
        return KILN_OK;
    };
    g_api.service = [](KilnStr name, uint32_t) -> const void* {
        const std::string n = sv(name);
        if (n == KILN_CAPS_SERVICE) return &g_caps;
        if (n == KILN_WORLD_SERVICE) return &g_world;
        if (n == KILN_ASSETS_SERVICE) return &g_assets;
        if (n == KILN_ASSETS_INTERNAL_SERVICE) return &g_assets_internal;
        if (n == KILN_CHARACTER_EDITOR_SERVICE) return &g_editor;
        if (n == KILN_GATE_FUNCTIONS_SERVICE) return &g_gate;
        if (n == KILN_TYPES_SERVICE) return &g_types;
        if (n == KILN_HOOKS_SERVICE) return &g_hooks;
        return nullptr;
    };
    g_api.constant = [](KilnStr name, int64_t* out) -> KilnResult {
        static const std::map<std::string, int64_t> csts = {
            {"preview/figure.scene", kOffPvScene},
            {"preview/figure.graph", kOffPvGraph},
            {"preview/figure.locals", kOffPvLocals},
            {"preview/figure.count", kOffPvCount},
            {"preview/figure.pose", kOffPvPose},
            {"preview/figure.slots", 0x102},
            {"preview/figure.slot_guid", 0xfa},
            {"preview/figure.slot_handle", 0xa},
            {"preview/figure.slot_stride", kPvSlotStride},
            {"preview/update.gradients", kOffPvGradients},
            {"preview/options.valid", kOptValid},
            {"preview/update.options", 0x160},
            {"preview/update.hide", 0xa2c},
            {"preview/update.blend", 0xa28},
            {"preview/update.hair_color", 0xa10},
            {"preview/update.beard_color", 0xa14},
            {"preview/update.turn", 0xa1c},
            {"preview/prefix.stride", kOptStride},
            {"preview/prefix.base", 0x50},
            {"preview/prefix.guid_disp", 0xb0},
            {"preview/prefix.color0_disp", 0xf8},
            {"preview/prefix.color1_disp", 0xfc},
            {"preview/prefix.flag_disp", 0x04},
            {"preview/play.prefix_bytes", 0x840},
            {"preview/selection.count", 24},
            {"preview/selection.stride", 48},
            {"preview/presets.list", 0x20},
            {"preview/preset.stride", 0x214},
            {"preview/preset.id", 0x1a8},
            {"preview/preset.head", 0x1c8},
            {"preview/preset.hair", 0x1cc},
            {"preview/preset.beard", 0x1d0},
            {"preview/setup.preset", 0x08},
            {"preview/setup.hair", 0x0c},
            {"preview/setup.beard", 0x10},
            {"ui/selection_preview.slot", 0x10},
            {"ui/selection_preview.records", 0x20},
            {"body/color_map.count", 0x40},
            {"body/color_map.capacity", 0x48},
            {"body/color_map.bits", 0x50},
            {"body/color_map.keys", 0x58},
            {"body/color_map.values", 0x60},
            {"body/slot.hair", kHairSlot},
            {"body/slot.beard", kBeardSlot},
            {"body/slot.body_last", 14},
            {"body/render.instances", kOffRenderer},
            {"body/instance.pose", kOffInstPose},
            {"body/instance.views", kOffInstViews},
            {"body/instance.blend_count", kOffInstBlendCount},
            {"body/instance.blend_entries", kOffInstBlendEntries},
            {"visuals/scene.models", kOffSceneModels},
            {"visuals/model.ready", kOffModelReady},
            {"visuals/model.mesh", kOffModelMesh},
            {"visuals/models.meshes", kOffModelsMeshes},
            {"visuals/meshes.stride", kMeshStride},
            {"visuals/meshes.entries", 8},
            {"visuals/meshes.generation", 4},
            {"visuals/meshes.loads", 8},
            {"visuals/meshes.waiting", 24},
            {"visuals/meshes.error", 12},
            {"anim/render_scene.poses", 0xb0},  // separate from body/render.instances in FakePreviewScene
            {"anim/scene.shard_shift", 8},
            {"anim/scene.slot_mask", 16},
            {"anim/scene.shard_count", 24},
            {"anim/scene.shards", 32},
            {"anim/scene.shard_size_shift", 6},
            {"anim/scene.shard_slots", 16},
            {"anim/scene.shard_entries", 8},
            {"anim/scene.entry_stride", 0x98},
            {"anim/scene.entry_pose", 8},
            {"anim/pose.start", 16},
            {"anim/pose.count", 20},
            {"anim/scene.locals", 64},
            {"anim/scene.matrices", 72},
        };
        const auto it = csts.find(sv(name));
        if (it == csts.end()) return KILN_ERR_NOT_FOUND;
        *out = it->second;
        return KILN_OK;
    };
    g_api.symbol = [](KilnStr name, uintptr_t* out) -> KilnResult {
        const std::string n = sv(name);
        if (n == "preview/LocalAppearancePrefixRet") return *out = kLocalRet, KILN_OK;
        if (n == "ui/TintingAppearancePrefixRet") return *out = kTintingRet, KILN_OK;
        if (n == "ui/BarberAppearancePrefixRet") return *out = kBarberRet, KILN_OK;
        if (n == "ui/CharSelAppearancePrefixRet") return *out = kCreatorRet, KILN_OK;
        if (n == "ownpose/Create") return *out = reinterpret_cast<uintptr_t>(&game_pose_create), KILN_OK;
        if (n == "ownpose/Submit") return *out = reinterpret_cast<uintptr_t>(&game_pose_submit), KILN_OK;
        if (n == "ownpose/Release") return *out = reinterpret_cast<uintptr_t>(&game_pose_release), KILN_OK;
        if (n == "ownpose/GraphInstance" || n == "ownpose/GraphJoints" || n == "ownpose/GraphReady")
            return *out = 0x200000, KILN_OK;
        if (n == "visuals/CreateInstance") return *out = reinterpret_cast<uintptr_t>(&game_inst_create), KILN_OK;
        if (n == "visuals/RemoveInstances") return *out = reinterpret_cast<uintptr_t>(&game_inst_remove), KILN_OK;
        if (n == "body/InstanceBindPose") return *out = reinterpret_cast<uintptr_t>(&game_inst_bind), KILN_OK;
        if (n == "body/InstanceSetTransforms") return *out = reinterpret_cast<uintptr_t>(&game_inst_place), KILN_OK;
        if (n == "body/InstanceTeleport") return *out = reinterpret_cast<uintptr_t>(&game_inst_place), KILN_OK;
        if (n == "body/InstanceSetColor") return *out = reinterpret_cast<uintptr_t>(&game_inst_color), KILN_OK;
        if (n == "body/InstanceSetGradient") return *out = reinterpret_cast<uintptr_t>(&game_inst_gradient), KILN_OK;
        if (n == "body/InstanceSetBlendShapes") return *out = reinterpret_cast<uintptr_t>(&game_inst_blends), KILN_OK;
        if (n == "body/InstanceSetVisibility") return *out = reinterpret_cast<uintptr_t>(&game_inst_vis), KILN_OK;
        if (n == "body/InstanceLookup") return *out = reinterpret_cast<uintptr_t>(&game_inst_lookup), KILN_OK;
        if (n == "visuals/AcquireModel") return *out = reinterpret_cast<uintptr_t>(&game_model_acquire), KILN_OK;
        if (n == "visuals/ReleaseModel") return *out = reinterpret_cast<uintptr_t>(&game_model_release), KILN_OK;
        return KILN_ERR_NOT_FOUND;
    };
}

// Gate enters in descending priority order and leaves in reverse order.
void run_phase(uint32_t func_id, uint32_t phase, KilnGameFuncCall* call) {
    std::vector<FuncSub> matching;
    for (const FuncSub& s : g_func_subs)
        if (s.desc.func_id == func_id && s.desc.phase == phase) matching.push_back(s);
    std::stable_sort(matching.begin(), matching.end(),
                     [](const FuncSub& a, const FuncSub& b) { return a.desc.priority > b.desc.priority; });
    if (phase == KILN_GF_PHASE_AFTER) std::reverse(matching.begin(), matching.end());
    for (const FuncSub& s : matching) s.fn(call, s.user);
}

void run_tap(uint32_t func_id, uint32_t tap_index, KilnRegisters* regs, uintptr_t caller) {
    std::vector<TapSub> matching;
    for (const TapSub& s : g_tap_subs)
        if (s.desc.func_id == func_id && s.desc.tap_index == tap_index) matching.push_back(s);
    std::stable_sort(matching.begin(), matching.end(),
                     [](const TapSub& a, const TapSub& b) { return a.desc.priority > b.desc.priority; });
    for (const TapSub& s : matching) s.fn(regs, caller, s.user);
}

uint32_t editor_texture = 0;
bool switch_slot_in_tap = false;
void editor_gradient(gf::preview::update::tap_hairGradient::ModifyEvent& ev) {
    ev.texture = editor_texture;
    if (switch_slot_in_tap) g_editor_state.slot = 1;
}

// Fake memory-laid-out engine Preview object + Selection slot wrapper + Graph pose stack.
struct EnginePreview {
    alignas(16) uint8_t preview_mem[0x600]{};
    // Selection preview wrapper: slot at +0x10, records at +0x20 (for ui/selection_preview.*).
    alignas(16) uint8_t wrapper[0x20 + 0x900]{};
    alignas(16) uint8_t graph_mem[0x200]{};
    alignas(16) uint8_t pose_stack_mem[0x100]{};
    alignas(16) uint8_t stack_buf[104 * 3 * 16]{};
    alignas(16) uint8_t player_hier[0x200]{};
    alignas(16) uint8_t strand_hier[0x100]{};
    kop::Joint finished_102[102]{};
    uint32_t base_pose = 0;
    uint32_t slot_handles[24]{};
    uint8_t slot_models[24][16]{};
    FakePreviewScene* scene = nullptr;
    int gradients_dummy = 1;

    uint8_t* options() { return wrapper + 0x20; }

    void init(FakePreviewScene* sc, uint32_t strand_total_joints) {
        scene = sc;
        void* sptr = sc->scene_mem;
        void* gptr = graph_mem;
        void* grptr = &gradients_dummy;
        void* lptr = finished_102;
        const uint64_t cnt = 102;
        std::memcpy(preview_mem + kOffPvGradients, &grptr, 8);
        std::memcpy(preview_mem + kOffPvScene, &sptr, 8);
        std::memcpy(preview_mem + kOffPvGraph, &gptr, 8);
        std::memcpy(preview_mem + kOffPvLocals, &lptr, 8);
        std::memcpy(preview_mem + kOffPvCount, &cnt, 8);
        base_pose = sc->poses.create(102);
        std::memcpy(preview_mem + kOffPvPose, &base_pose, 4);

        for (uint32_t j = 0; j < 102; ++j) {
            finished_102[j] = {{0, 0, 0, 1}, {0, j == 0 ? 0.9f : 0.02f, 0, 0}, {1, 1, 1, 0}};
            auto* turns = reinterpret_cast<float*>(stack_buf);
            auto* places = reinterpret_cast<float*>(stack_buf + 104 * 16);
            auto* sizes = reinterpret_cast<float*>(stack_buf + 104 * 2 * 16);
            turns[j * 4 + 3] = 1.0f;
            places[j * 4 + 1] = j == 0 ? 0.9f : 0.02f;
            sizes[j * 4 + 0] = sizes[j * 4 + 1] = sizes[j * 4 + 2] = 1.0f;
        }
        // Wire fake graph pose stack matching kbl::top_frame:
        // stack+0: hierarchy*, +8: depth=1, +16: stride=104, +24: frame_bytes, +32: {buf*, buf_bytes}.
        // player_hier+0: count=102, +4: rel=+4 -> parents[102] at +8.
        const uint32_t j102 = 102;
        const int32_t par_rel = 4;
        std::memcpy(player_hier + 0, &j102, 4);
        std::memcpy(player_hier + 4, &par_rel, 4);
        for (uint32_t j = 0; j < 102; ++j) {
            const uint16_t p = j == 0 ? 0xffffu : static_cast<uint16_t>(j - 1);
            std::memcpy(player_hier + 8 + j * 2, &p, 2);
        }
        std::memcpy(strand_hier + 0, &strand_total_joints, 4);

        const uint8_t* hptr = player_hier;
        const uint64_t depth = 1, stride = 104, fbytes = sizeof(stack_buf), room = sizeof(stack_buf);
        void* bptr = stack_buf;
        std::memcpy(pose_stack_mem + 0, &hptr, 8);
        std::memcpy(pose_stack_mem + 8, &depth, 8);
        std::memcpy(pose_stack_mem + 16, &stride, 8);
        std::memcpy(pose_stack_mem + 24, &fbytes, 8);
        std::memcpy(pose_stack_mem + 32, &bptr, 8);
        std::memcpy(pose_stack_mem + 40, &room, 8);
    }

    // Runs AppearancePrefix so preview_subject.cpp marks (or clears) options records.
    void produce_prefix(uintptr_t ret_addr, uint16_t creator_slot, const uint8_t hair_guid[16], uint32_t hair_color,
                        float turn_rad, uint32_t blend_mask, bool valid = true) {
        std::memset(wrapper, 0, sizeof wrapper);
        std::memcpy(wrapper + 0x10, &creator_slot, 2);
        uint8_t* opt = options();
        std::memcpy(opt + kHairSlot * kOptStride, hair_guid, 16);
        const uint32_t c0 = 0x112233u, c1 = 0x445566u, c2 = 0x778899u;
        std::memcpy(opt + kHairSlot * kOptStride + kOptColor0, &c0, 4);
        std::memcpy(opt + kHairSlot * kOptStride + kOptColor1, &c1, 4);
        std::memcpy(opt + kHairSlot * kOptStride + kOptColor2, &c2, 4);
        opt[kHairSlot * kOptStride + kOptColored] = 1;
        std::memcpy(opt + kOptHairColor, &hair_color, 4);
        std::memcpy(opt + kOptTurn, &turn_rad, 4);
        std::memcpy(opt + kOptBlend, &blend_mask, 4);
        opt[kOptValid] = valid ? 1u : 0u;

        // Fire preview/AppearancePrefix BEFORE + AFTER so preview_subject marks records (and preview_parts tracks).
        KilnCallFrame frame{};
        uint32_t out_mask = blend_mask;
        uint64_t stack_args[2] = {
            reinterpret_cast<uintptr_t>(g_dummy_items),
            reinterpret_cast<uintptr_t>(g_presets.reg),
        };
        frame.gpr[0] = reinterpret_cast<uintptr_t>(opt);
        frame.gpr[1] = reinterpret_cast<uintptr_t>(&out_mask);
        frame.gpr[2] = reinterpret_cast<uintptr_t>(g_char_setup);
        frame.gpr[3] = reinterpret_cast<uintptr_t>(g_selections);
        frame.stack = stack_args;
        frame.rax = 1;
        KilnGameFuncCall call{};
        call.size = sizeof call;
        call.func_id = gf::preview::appearancePrefix::kStableId;
        call.caller = ret_addr;
        call.frame = &frame;
        run_phase(gf::preview::appearancePrefix::kStableId, KILN_GF_PHASE_BEFORE, &call);
        run_phase(gf::preview::appearancePrefix::kStableId, KILN_GF_PHASE_AFTER, &call);
    }

    // Runs one full preview/Update cycle (BEFORE -> graph/pose/slots/grad tap -> AFTER).
    void run_update(int64_t now_ns, int64_t elapsed_ns, uintptr_t caller = kGameCaller, uint32_t tap_grad_override = 0,
                    bool lose_store = false) {
        KilnCallFrame frame{};
        frame.gpr[0] = reinterpret_cast<uintptr_t>(preview_mem);
        frame.gpr[1] = reinterpret_cast<uintptr_t>(options());
        frame.gpr[2] = static_cast<uint64_t>(now_ns);
        frame.gpr[3] = static_cast<uint64_t>(elapsed_ns);
        KilnGameFuncCall call{};
        call.size = sizeof call;
        call.func_id = gf::preview::update::kStableId;
        call.caller = caller;
        call.frame = &frame;

        run_phase(gf::preview::update::kStableId, KILN_GF_PHASE_BEFORE, &call);

        const uint8_t* opt = reinterpret_cast<const uint8_t*>(frame.gpr[1]);
        const uint8_t valid = opt[kOptValid];
        if (!valid) {
            for (uint32_t s = 0; s < 24; ++s) {
                if (slot_handles[s]) {
                    scene->remove_inst(slot_handles[s]);
                    slot_handles[s] = 0;
                    std::memset(slot_models[s], 0, 16);
                }
                std::memset(preview_mem + kOffPvSlotGuid0 + s * kPvSlotStride, 0, 16);
                std::memset(preview_mem + kOffPvSlotHandle0 + s * kPvSlotStride, 0, 4);
            }
            if (base_pose) {
                scene->poses.release(base_pose);
                base_pose = 0;
                std::memset(preview_mem + kOffPvPose, 0, 4);
            }
        } else {
            if (!base_pose) {
                base_pose = scene->poses.create(102);
                std::memcpy(preview_mem + kOffPvPose, &base_pose, 4);
            }
            // Fire combat.graphEval.poseReady so preview_shape applies lengths & publishes base pose thickness!
            KilnRegisters gregs{};
            gregs.rdi = reinterpret_cast<uintptr_t>(graph_mem);
            gregs.rcx = reinterpret_cast<uintptr_t>(pose_stack_mem);
            gregs.r14 = reinterpret_cast<uintptr_t>(graph_mem);
            gregs.r15 = 0;
            run_tap(gf::combat::graphEval::kStableId, gf::combat::graphEval::tap_poseReady::kTapIndex, &gregs, caller);

            // Submit finished 102 joints to base_pose.
            scene->poses.submit(base_pose, finished_102, 102);

            float turn = 0.0f;
            std::memcpy(&turn, opt + kOptTurn, 4);
            const kpl::Transform tf = ksf::figure_transform(turn);
            uint32_t hide = 0;
            std::memcpy(&hide, opt + kOptHide, 4);

            for (uint32_t s = 0; s < 24; ++s) {
                uint8_t want[16]{};
                if (!((hide >> s) & 1u)) std::memcpy(want, opt + s * kOptStride, 16);
                const bool zero = std::all_of(want, want + 16, [](uint8_t b) { return b == 0; });
                if (slot_handles[s] && std::memcmp(slot_models[s], want, 16) != 0) {
                    scene->remove_inst(slot_handles[s]);
                    slot_handles[s] = 0;
                }
                std::memcpy(slot_models[s], want, 16);
                if (!slot_handles[s] && !zero) {
                    slot_handles[s] = scene->create_inst(want, &tf);
                    if (slot_handles[s]) scene->bind_pose(slot_handles[s], base_pose);
                }
                if (slot_handles[s]) {
                    if (auto* fi = scene->lookup(slot_handles[s])) {
                        fi->tf = tf;
                        fi->set_views(kAllViews);
                    }
                    if (s == kHairSlot && tap_grad_override) {
                        editor_texture = tap_grad_override;
                        KilnRegisters tregs{};
                        tregs.r12 = kHairSlot;
                        tregs.r14 = reinterpret_cast<uintptr_t>(preview_mem);
                        tregs.rax = 5;
                        run_tap(gf::preview::update::kStableId, gf::preview::update::tap_hairGradient::kTapIndex, &tregs, caller);
                    }
                }
                std::memcpy(preview_mem + kOffPvSlotGuid0 + s * kPvSlotStride, slot_models[s], 16);
                std::memcpy(preview_mem + kOffPvSlotHandle0 + s * kPvSlotStride, &slot_handles[s], 4);
            }
        }

        if (lose_store) std::memset(scene->scene_mem + 0xb0, 0, sizeof(void*));
        run_phase(gf::preview::update::kStableId, KILN_GF_PHASE_AFTER, &call);
    }
};

std::vector<uint8_t> read_file_bytes(const char* path) {
    std::ifstream in(path, std::ios::binary);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <strand.kbones>\n", argv[0]);
        return 2;
    }
    std::vector<uint8_t> kbones = read_file_bytes(argv[1]);
    CHECK(!kbones.empty());
    kst::File parsed{};
    const char* perr = nullptr;
    CHECK(kst::parse(kbones.data(), kbones.size(), parsed, &perr));
    CHECK(parsed.has_strands && !parsed.routes.empty());
    const bool springs = argc > 2 && std::string_view(argv[2]) == "--springs";
    if (springs) kbones = with_a_spring(kbones, parsed);
    const uint32_t strand_total_joints = kop::kGameJoints + parsed.own();
    g_pose_create_joints = strand_total_joints;
    g_comp_skel = parsed.set.skeleton;
    g_comp_joints = static_cast<int32_t>(strand_total_joints);
    const kpl::Guid src_guid = kpl::Guid::of(parsed.routes[0].source.data());
    const kpl::Guid comp_guid = kpl::Guid::of(parsed.routes[0].companion.data());
    uint8_t src_bytes[16]{}, comp_bytes[16]{}, plain_bytes[16]{};
    src_guid.put(src_bytes);
    comp_guid.put(comp_bytes);
    plain_bytes[0] = 0x55;

    // 1. Initialize all real visuals subsystems (main-menu creator: no world running!).
    setup_core();
    const bool rest_only = argc > 2 && std::string_view(argv[2]) == "--rest-only";
    if (rest_only) g_api.feature = [](KilnStr n) -> bool { return sv(n) != "qualified/visuals.strands_figure"; };
    gf::bind_from(&g_api);
    g_scene1.init(&g_models_mgr);
    g_scenes_by_scene[g_scene1.scene_mem] = &g_scene1;
    g_scenes_by_renderer[g_scene1.renderer_mem] = &g_scene1;

    // Prepare preview_shape Shared layout matching EnginePreview's fake pose stack (kbl::Layout).
    kbl::Layout bl_layout{};
    bl_layout.stack_depth = 8;
    bl_layout.stack_joints = 16;
    bl_layout.stack_frame = 24;
    bl_layout.stack_buffer = 32;
    bl_layout.hierarchy_count = 0;
    bl_layout.hierarchy_parents = 4;
    bl_layout.two_pass = 0x10;
    bl_layout.force = 0x14;
    kbl::StoreLayout bl_store{};
    bl_store.shard_shift = 8;
    bl_store.slot_mask = 16;
    bl_store.shard_count = 24;
    bl_store.shards = 32;
    bl_store.shard_size_shift = 6;
    bl_store.shard_slots = 16;
    bl_store.shard_entries = 8;
    bl_store.entry_stride = 0x98;
    bl_store.entry_pose = 8;
    bl_store.pose_start = 16;
    bl_store.pose_count = 20;
    bl_store.locals = 64;
    bl_store.matrices = 72;

    kop::init(&g_api, kOwner);
    CHECK(kop::pose_register(&g_api, kOwner) == KILN_OK && g_own_api != nullptr);
    kpl::places_init(&g_api, kOwner);
    kbr::regions_init(&g_api, kOwner);
    kss::strands_init(&g_api, kOwner, nullptr);
    ksf::figure_init(&g_api, kOwner);

    kop::ready(&g_caps, &g_world);
    kpl::places_ready(&g_caps, &g_world);
    kbr::regions_ready(&g_caps, kpl::places_drawn());
    kss::strands_ready(&g_caps, &g_world, kop::available(), kpl::places_drawn());
    ksf::figure_ready(&g_caps);
    kps::preview_ready(&g_caps, {&g_api, kOwner, &g_hooks, &bl_layout, &bl_store, 0xb0, 0x300000});
    kpp::parts_ready(&g_api, kOwner, &g_caps,
                     {[](uint32_t, uint32_t*) { return false; }, [](uint32_t, kpp::Outfit&) { return false; },
                      [](uint32_t, const void*) { return 0u; }, [](uint32_t, const void*) { return true; }},
                     nullptr);

    CHECK(ksf::figure_available() == !rest_only);
    CHECK(g_cap_states["visuals.strands_figure"] == (rest_only ? KILN_CAP_UNAVAILABLE : KILN_CAP_AVAILABLE));
    // Zero cost before any strand set is loaded: zero preview/Update or AppearancePrefix subscriptions!
    CHECK(g_func_subs.empty() && g_tap_subs.empty());

    // Baseline call counts for a figure without any strand sets loaded (abbfd00eac parity).
    EnginePreview pv{};
    pv.init(&g_scene1, strand_total_joints);
    const int base_creates_0 = g_scene1.creates;
    const int base_poses_0 = g_scene1.poses.creates;
    pv.produce_prefix(kCreatorRet, 0, plain_bytes, 5, 0.0f, 0);
    pv.run_update(1'000'000'000LL, 16'666'667LL);
    CHECK(g_scene1.creates == base_creates_0 + 1);  // only the game's own primary instance
    CHECK(g_scene1.poses.creates == base_poses_0);  // zero extra poses
    CHECK(g_models_mgr.acquires == 0);

    // 2. The cooked set can arrive before the hierarchy can be read in the menu.
    const auto deliver_hierarchy = [] {
        uint16_t parents[102]{};
        parents[0] = 0xffffu;
        for (uint32_t i = 1; i < 102; ++i) parents[i] = static_cast<uint16_t>(i - 1);
        CHECK(g_own_api->set_player_skeleton(kModOwner, parents, 102) == KILN_OK);
        KilnOwnBonesRestJoint rest[102]{};
        for (uint32_t i = 0; i < 102; ++i) {
            rest[i].orientation[3] = 1.0f;
            rest[i].position[1] = (i == 0) ? 0.9f : 0.02f;
            rest[i].scale[0] = rest[i].scale[1] = rest[i].scale[2] = 1.0f;
        }
        CHECK(g_own_api->set_player_rest(kModOwner, rest, 102, sizeof rest[0]) == KILN_OK);
    };
    g_comp_ready = true;
    KilnOwnBonesFile bf{};
    bf.number = parsed.set.number;
    bf.size = static_cast<uint32_t>(kbones.size());
    bf.bytes = kbones.data();
    bf.name = {parsed.set.name.data(), parsed.set.name.size()};
    CHECK(g_own_api->set_sets(kModOwner, &bf, 1, sizeof bf) == KILN_OK);
    if (g_res_ready_fn) g_res_ready_fn(g_res_ready_user);
    if (rest_only) {
        CHECK(g_func_subs.empty() && g_tap_subs.empty());
        KilnVisualsPlacedModel model{};
        std::memcpy(model.model, src_bytes, 16);
        model.bone_set = parsed.set.number;
        KilnVisualsPlacedPartDef def{};
        def.item_id = 7001;
        def.place_id = 99;
        def.models = &model;
        def.model_count = 1;
        CHECK(kpl::placed_part_defs(kModOwner, &def, 1, sizeof def) == KILN_OK);
        KilnVisualsPlacedPart part{};
        part.place_id = 99;
        part.item_id = 7001;
        CHECK(kpl::placed_parts(kModOwner, 500, &part, 1, sizeof part, nullptr, 0) == KILN_OK);
        kpl::PreviewFigure figure{};
        figure.list = 500;
        figure.scene = g_scene1.scene_mem;
        figure.pose = pv.base_pose;
        alignas(16) const auto tf = ksf::figure_transform(0);
        figure.transform = &tf;
        kpp::Loads loads;
        kpl::PreviewMasks masks{};
        for (int i = 0; i < 3; ++i) CHECK(kpl::preview_step(figure, loads, &masks));
        const auto* rest = g_scene1.lookup(g_scene1.find_inst_with_model(src_bytes));
        CHECK(rest && rest->pose() == pv.base_pose && rest->views() == kAllViews);
        CHECK(!g_scene1.find_inst_with_model(comp_bytes));
        CHECK(kpl::preview_drop(figure.preview, figure.scene, loads));
        CHECK(g_models_mgr.total_refs() == 0);
        kpp::parts_unload();
        ksf::figure_unload();
        kss::strands_unload();
        kbr::regions_unload();
        kpl::places_unload();
        kps::preview_unload();
        kop::unload();
        return g_fails == 0 ? 0 : 1;
    }
    // Hooks armed automatically on set load even in main-menu creator!
    CHECK(!g_func_subs.empty());
    auto editor = gf::preview::update::tap_hairGradient::modify<&editor_gradient>(
        kModOwner, 0, 0, "editor.gradient", nullptr);

    // 3. Unmarked preview (journal producer) and non-game caller keep rest model!
    pv.produce_prefix(kJournalRet, 0, src_bytes, 5, 0.0f, 0);
    pv.run_update(1'016'666'667LL, 16'666'667LL);
    CHECK(g_scene1.find_inst_with_model(comp_bytes) == 0);
    pv.produce_prefix(kCreatorRet, 0, src_bytes, 5, 0.0f, 0);
    pv.run_update(1'033'333'334LL, 16'666'667LL, kExternalCaller);
    CHECK(g_scene1.find_inst_with_model(comp_bytes) == 0);

    // 4. Marked creator slot 0 wearing routed style (pure GUID, NO placed list), including when kiln.assets
    //    records a kiln.visuals body-regions composition layer over the game's model:
    //    Remain on the original even after the first-update hold until the managed retry.
    g_reg_entries[kss::guid_hex(src_guid)] =
        R"({"game":true,"layers":[{"who":"kiln.visuals","generation":0,"via":"resource","served":true}]})";
    ++g_reg_gen;
    g_comp_ready = false;
    g_replay_ready = true;
    int64_t t = 2'000'000'000LL;
    constexpr int64_t dt = 16'666'667LL;
    pv.produce_prefix(kCreatorRet, 0, src_bytes, 5, 0.0f, 0);
    pv.run_update(t, dt, kGameCaller, 0x7788u);  // Frame 1 hold
    CHECK(g_comp_ready && kss::has_strand_routes());
    CHECK(g_scene1.find_inst_with_model(comp_bytes) == 0);
    CHECK(g_scene1.lookup(pv.slot_handles[kHairSlot])->views() == kAllViews);
    pv.run_update(t += dt, dt, kGameCaller, 0x7788u);
    CHECK((g_scene1.find_inst_with_model(comp_bytes) == 0) == !springs);  // only strands wait for the hierarchy
    CHECK(g_scene1.lookup(pv.slot_handles[kHairSlot])->views() == (springs ? 0u : kAllViews));
    deliver_hierarchy();  // no world, second set submission or new route registration

    t += dt;
    pv.produce_prefix(kCreatorRet, 0, src_bytes, 5, 0.25f, 0);
    pv.run_update(t, dt, kGameCaller, 0x7788u);
    const uint32_t comp_h = g_scene1.find_inst_with_model(comp_bytes);
    CHECK(comp_h != 0);
    CHECK(g_scene1.lookup(comp_h)->views() == kAllViews);
    CHECK(g_scene1.lookup(pv.slot_handles[kHairSlot])->views() == 0);
    // Modded barber/creator gradient captured via optional preview/HairGradientTap!
    CHECK(g_scene1.lookup(comp_h)->gradient == 0x7788u);
    // Turning the figure moved the companion transform!
    const kpl::Transform want_tf = ksf::figure_transform(0.25f);
    CHECK(std::fabs(g_scene1.lookup(comp_h)->tf.turn.y - want_tf.turn.y) < 1e-5f);
    const uint32_t strand_pose = g_scene1.lookup(comp_h)->pose();
    CHECK(strand_pose != 0 && strand_pose != pv.base_pose);

    if (springs) {
        // A slider puts the bone 10 cm beside the figure's axis, and that is no swing. Then the player turns the figure about.
        const KilnOwnBonesShape slider{parsed.set.number, 102, 0, {0, 0, 0, 1}, {0.1f, 0.04f, 0}, {1, 1, 1}};
        float angle = 0.25f;
        const kop::Joint& rest = parsed.bodies[0].rest[0];
        const auto most = [&](float by, int frames) {  // how far the bone gets from where the slider has put it
            float m = 0;
            for (int i = 0; i < frames; ++i) {
                angle += by;
                t += dt;
                pv.produce_prefix(kCreatorRet, 0, src_bytes, 5, angle, 0);
                pv.run_update(t, dt, kGameCaller, 0x7788u);
                const kop::Joint& now = g_scene1.poses.locals_of(strand_pose)[102];
                for (int k = 0; k < 3; ++k) m = std::max(m, std::fabs(now.place[k] - rest.place[k] - slider.offset[k]));
            }
            return m;
        };
        CHECK(g_own_api->set_preview_shapes(kModOwner, -1, &slider, 1, sizeof slider) == KILN_OK);
        CHECK(most(0, 60) < 1e-5f);
        const float swing = most(0.1f, 10);
        CHECK(swing > 0.005f && swing < 0.05f);
        KilnOwnBonesTuning stiff{0, 0, 1, 4, 1, 1, 1, 1, 1};
        CHECK(g_own_api->set_spring_tuning(kModOwner, parsed.set.number, &stiff, 1, sizeof stiff) == KILN_OK && most(0, 60) < 0.05f);
        CHECK(most(0.1f, 10) < 0.6f * swing);
        CHECK(g_own_api->set_spring_tuning(kModOwner, parsed.set.number, nullptr, 0, sizeof stiff) == KILN_OK && most(0, 120) < 0.05f);
        CHECK(std::fabs(most(0.1f, 10) - swing) < 1e-3f);
        CHECK(g_own_api->set_spring_strength(kModOwner, 0, 0) == KILN_OK && most(0, 12) < 0.05f && most(0.1f, 10) < 1e-6f);
        CHECK(g_own_api->set_spring_strength(kModOwner, 0, 1) == KILN_OK && most(0, 10) < 1e-6f);
        CHECK(std::fabs(most(0.1f, 10) - swing) < 1e-3f);
        CHECK(g_own_api->set_sets(kModOwner, nullptr, 0, sizeof bf) == KILN_OK);
        kpp::parts_unload();
        ksf::figure_unload();
        kss::strands_unload();
        kbr::regions_unload();
        kpl::places_unload();
        kps::preview_unload();
        kop::unload();
        if (g_fails == 0) std::printf("strand_figure_service_test --springs: PASS (%d checks)\n", g_checks);
        return g_fails == 0 ? 0 : 1;
    }

    // 5. Preview body thickness via real preview_shape.cpp: thickens BOTH base pose AND strand pose matrices!
    KilnBoneSizeRow thick_row{};
    thick_row.joint = 17;  // head/neck parent
    thick_row.length = 1.0f;
    thick_row.thickness = 1.6f;
    CHECK(kps::preview_set(kModOwner, 1.0f, &thick_row, 1, sizeof thick_row) == KILN_OK);
    CHECK(g_matrices_hook != nullptr);
    t += dt;
    pv.produce_prefix(kCreatorRet, 0, src_bytes, 5, 0.5f, 0);
    pv.run_update(t, dt, kGameCaller, 0x7788u);
    {
        // Invoke hooked PoseMatrices on the strand pose's locals -> extended joints must be thickened!
        Span out_sp{g_scene1.poses.matrices_of(strand_pose), strand_total_joints};
        Span in_sp{g_scene1.poses.locals_of(strand_pose), strand_total_joints};
        g_matrices_hook(&out_sp, &in_sp, pv.strand_hier);
        const float* m17 = g_scene1.poses.matrices_of(strand_pose) + 17 * 16;
        const float axis_len = std::sqrt(m17[0] * m17[0] + m17[1] * m17[1] + m17[2] * m17[2]);
        CHECK(std::fabs(axis_len - 1.6f) < 0.05f);
        // A live slider edit can arrive before another graph pass. Both rows must survive.
        thick_row.thickness = 1.3f;
        CHECK(kps::preview_set(kModOwner, 1.0f, &thick_row, 1, sizeof thick_row) == KILN_OK);
        Span base_out{g_scene1.poses.matrices_of(pv.base_pose), 102};
        Span base_in{g_scene1.poses.locals_of(pv.base_pose), 102};
        g_matrices_hook(&base_out, &base_in, pv.player_hier);
        g_matrices_hook(&out_sp, &in_sp, pv.strand_hier);
        CHECK(std::fabs(g_scene1.poses.matrices_of(pv.base_pose)[17 * 16] - 1.3f) < 0.05f);
        CHECK(std::fabs(m17[0] - 1.3f) < 0.05f);
    }

    // 6. Preview placed part bound to the same strand set via real body_places + preview_parts:
    //    shares the SAME single scene-local strand pose!
    KilnVisualsPlacedModel pm{};
    pm.fits = 0;
    std::memcpy(pm.model, src_bytes, 16);
    pm.bone_set = parsed.set.number;
    KilnVisualsPlacedPartDef pdef{};
    pdef.item_id = 7001;
    pdef.place_id = 99;
    pdef.models = &pm;
    pdef.model_count = 1;
    CHECK(kpl::placed_part_defs(kModOwner, &pdef, 1, sizeof pdef) == KILN_OK);
    KilnVisualsPlacedPart pp{};
    pp.place_id = 99;
    pp.item_id = 7001;
    CHECK(kpl::placed_parts(kModOwner, 500, &pp, 1, sizeof pp, nullptr, 0) == KILN_OK);
    KilnVisualsFigure fig{};
    fig.size = sizeof fig;
    fig.kind = KILN_VISUALS_FIGURE_EDITOR;
    fig.list = 500;
    fig.save_slot = 0;
    fig.flags = KILN_VISUALS_FIGURE_ROWS;
    // Set up preset registry for preview_parts::on_prefix (1 preset matching id=0).
    {
        g_presets.list.rel = static_cast<int32_t>(
            reinterpret_cast<uint8_t*>(g_presets.rec) - reinterpret_cast<uint8_t*>(&g_presets.list));
        g_presets.list.count = 1;
        void* lptr = &g_presets.list;
        std::memcpy(g_presets.reg + 0x20, &lptr, 8);
    }
    CHECK(kpp::figure(kModOwner, &fig, nullptr) == KILN_OK);
    // Three frames after figure change (frame 1 = preview_parts base_pose hold + new subject revision reset;
    // frame 2 = placed part drawn + companion swapped on shared strand pose; frame 3 = steady state).
    const int poses_before_placed = g_scene1.poses.creates;
    for (int f = 0; f < 4; ++f) {
        t += dt;
        pv.produce_prefix(kCreatorRet, 0, src_bytes, 5, 0.5f + 0.1f * static_cast<float>(f), 0);
        pv.run_update(t, dt, kGameCaller, 0x7788u);
    }
    // Count live companions with comp_bytes: BOTH the hair game slot AND the placed part have companions bound to ONE pose!
    std::set<uint32_t> comp_poses;
    int comp_visible = 0;
    for (uint32_t i = 1; i < g_scene1.insts.size(); ++i) {
        const auto& fi = g_scene1.insts[i];
        if (fi.alive && std::memcmp(fi.model, comp_bytes, 16) == 0 && fi.views() == kAllViews) {
            ++comp_visible;
            comp_poses.insert(fi.pose());
        }
    }
    CHECK(comp_visible == 2);
    CHECK(comp_poses.size() == 1);  // shared single scene-local strand pose between slot and placed part!
    CHECK(g_scene1.poses.creates <= poses_before_placed + 1);

    // 7. Switching creator slot (0 -> 1, identical outfit!) cleans up in BEFORE while scene is alive!
    const int rel_before_slot = g_scene1.poses.releases;
    g_editor_state.slot = 1;
    t += dt;
    pv.produce_prefix(kCreatorRet, 1, src_bytes, 5, 0.0f, 0);
    pv.run_update(t, dt, kGameCaller, 0x7788u);
    CHECK(g_scene1.poses.releases > rel_before_slot);
    CHECK(g_scene1.poses.release_with_links == 0);

    // 8. Invalid update (options.valid = 0) cleans up everything cleanly in BEFORE!
    t += dt;
    pv.produce_prefix(kCreatorRet, 1, src_bytes, 5, 0.0f, 0, /*valid=*/false);
    pv.run_update(0, 0);
    CHECK(g_scene1.live_inst_count() == 0);
    CHECK(g_scene1.poses.release_with_links == 0);
    CHECK(g_models_mgr.total_refs() == 0);

    CHECK(kpp::figure(kModOwner, nullptr, nullptr) == KILN_OK);
    CHECK(kps::preview_set(kModOwner, 1.0f, nullptr, 0, 0) == KILN_OK);
    // The editor switches away after BEFORE, while the game has already shown the original.
    g_editor_state.slot = 0;
    pv.produce_prefix(kCreatorRet, 0, src_bytes, 5, 0.0f, 0);
    pv.run_update(t += dt, dt);
    pv.run_update(t += dt, dt);
    CHECK(g_scene1.find_inst_with_model(comp_bytes) != 0);
    switch_slot_in_tap = true;
    pv.run_update(t += dt, dt, kGameCaller, 0x7788u);
    switch_slot_in_tap = false;
    CHECK(g_scene1.find_inst_with_model(comp_bytes) == 0);
    CHECK(g_scene1.lookup(pv.slot_handles[kHairSlot])->views() == kAllViews);
    CHECK(g_scene1.poses.release_with_links == 0);
    // Retirement from inside CreateInstance must not wait on the running Update.
    editor.reset();
    on_instance_create = [] {
        on_instance_create = nullptr;
        CHECK(g_own_api->set_sets(kModOwner, nullptr, 0, sizeof(KilnOwnBonesFile)) == KILN_OK);
    };
    pv.produce_prefix(kCreatorRet, 1, src_bytes, 5, 0.0f, 0);
    pv.run_update(t += dt, dt);
    pv.run_update(t += dt, dt);
    CHECK(!on_instance_create);
    CHECK(g_scene1.find_inst_with_model(comp_bytes) == 0);
    CHECK(g_scene1.lookup(pv.slot_handles[kHairSlot])->views() == kAllViews);
    CHECK(g_scene1.poses.release_with_links == 0 && g_models_mgr.total_refs() == 0);
    CHECK(g_func_subs.empty() && g_tap_subs.empty());
    CHECK(g_own_api->set_sets(kModOwner, &bf, 1, sizeof bf) == KILN_OK);
    // 8b. Item tinting (mode == NONE, kTintingRet), main-menu Selection slots (mode == NONE, kCreatorRet), and local
    //     Ui.CreateCharacterPreview (kLocalRet + kExternalCaller) all receive strand-solved companions; unmarked
    //     Ui.CreateEntityPreview (kExternalCaller prefix + kExternalCaller update) keeps rest model!
    g_editor_state.mode = KILN_CHAR_EDITOR_MODE_NONE;
    CHECK(g_scene1.find_inst_with_model(comp_bytes) == 0);
    pv.produce_prefix(kTintingRet, 0, src_bytes, 5, 0.0f, 0);
    pv.run_update(t += dt, dt);
    pv.run_update(t += dt, dt);
    CHECK(g_scene1.find_inst_with_model(comp_bytes) != 0);
    pv.produce_prefix(kCreatorRet, 0, src_bytes, 5, 0.0f, 0);
    pv.run_update(t += dt, dt);
    pv.run_update(t += dt, dt);
    CHECK(g_scene1.find_inst_with_model(comp_bytes) != 0);
    const int rel_before_sel_switch = g_scene1.poses.releases;
    pv.produce_prefix(kCreatorRet, 1, src_bytes, 5, 0.0f, 0);
    pv.run_update(t += dt, dt);
    CHECK(g_scene1.poses.releases > rel_before_sel_switch);
    pv.run_update(t += dt, dt);
    CHECK(g_scene1.find_inst_with_model(comp_bytes) != 0);
    // Local Ui.CreateCharacterPreview (Own mark + external caller) gets companions; unmarked external stays on rest.
    pv.produce_prefix(kLocalRet, 0, src_bytes, 5, 0.0f, 0);
    pv.run_update(t += dt, dt, kExternalCaller);
    pv.run_update(t += dt, dt, kExternalCaller);
    CHECK(g_scene1.find_inst_with_model(comp_bytes) != 0);
    pv.produce_prefix(kExternalCaller, 0, src_bytes, 5, 0.0f, 0);
    pv.run_update(t += dt, dt, kExternalCaller);
    CHECK(g_scene1.find_inst_with_model(comp_bytes) == 0);
    pv.produce_prefix(kLocalRet, 0, src_bytes, 5, 0.0f, 0, /*valid=*/false);
    pv.run_update(0, 0, kExternalCaller);
    CHECK(g_scene1.live_inst_count() == 0 && g_models_mgr.total_refs() == 0);
    g_editor_state.mode = KILN_CHAR_EDITOR_MODE_CREATOR;

    // Destroy the scene only after the live preview cases. A lost store deliberately leaves its old
    // instances untouched, so a lookup in that scene would also find a previous subject's companion.
    // Losing the pose store between BEFORE and AFTER must never look like a missing graph
    // on the old scene. Only the still-live model manager can be called.
    pv.produce_prefix(kCreatorRet, 1, src_bytes, 5, 0.0f, 0);
    pv.run_update(t += dt, dt);
    pv.run_update(t += dt, dt);
    CHECK(g_scene1.find_inst_with_model(comp_bytes) != 0);
    const int old_removes = g_scene1.removes, old_releases = g_scene1.poses.releases;
    pv.run_update(t += dt, dt, kGameCaller, 0, true);
    CHECK(g_scene1.removes == old_removes && g_scene1.poses.releases == old_releases);
    CHECK(g_models_mgr.total_refs() == 0);

    // 9. Remove strand set -> hooks disarm cleanly back to zero subscriptions!
    CHECK(g_own_api->set_sets(kModOwner, nullptr, 0, sizeof(KilnOwnBonesFile)) == KILN_OK);
    CHECK(g_func_subs.empty() && g_tap_subs.empty());

    // 10. Clean unload order (matches visuals.cpp on_unload).
    kpp::parts_unload();
    ksf::figure_unload();
    kss::strands_unload();
    kbr::regions_unload();
    kpl::places_unload();
    kps::preview_unload();
    kop::unload();
    CHECK(g_func_subs.empty() && g_tap_subs.empty());
    CHECK(g_scene1.poses.release_with_links == 0);

    std::printf("strand_figure_service_test: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails == 0 ? 0 : 1;
}
