// SPDX-License-Identifier: MIT
// gate: binder visuals (strand-solved companion models in world equipment slots and mods' placed parts: Option C handoff in two stages after update_animation_graph_pose_2 and render_equipment_models_ag2, plus independent Client Pre watchdog)
// gate: raw-function ownpose/{Create,Submit,Release}, visuals/{CreateInstance,RemoveInstances,AcquireModel,ReleaseModel} and body/Instance* called on the client world thread where RenderScene is exclusively writable, plus fault-site symbol lookup for kiln.log
//
// Game side of strand_slots_core.h (capability row visuals.strands).
// Never writes the game's RenderEquipment slot arrays, selection, or bindings; only reads them.
// Costs nothing while no bone set with strands is loaded (no stage wrapped, no Pre subscribed).
// Any fault or missing dependency disables ONLY visuals.strands and leaves characters on the game's rest model.
#include "strand_slots.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../assets/kiln_assets_internal.h"
#include "body_places.h"
#include "body_places_core.h"
#include "bone_layer.h"
#include "bone_layer_core.h"
#include "bone_run.h"
#include "game_functions/rules.g.h"
#include "game_functions/visuals.g.h"
#include "model_ref.h"
#include "nlohmann/json.hpp"
#include "own_pose.h"
#include "own_pose_core.h"
#include "seh.h"
#include "services/kiln_assets.h"
#include "services/kiln_client.h"
#include "services/kiln_own_bones.h"
#include "strand_file_core.h"
#include "strand_motion_core.h"
#include "strand_slots_core.h"

namespace gf = kiln::gate::functions;

namespace kss {
namespace {

constexpr const char* kCap = "visuals.strands";
// kiln-game-value: not a game value: Win64 null-guard page floor
constexpr uintptr_t kMinUser = 0x10000;
// kiln-game-value: not a game value: FNV-1a-32("keen::RenderModel"), kiln.assets type key (body_regions.cpp)
constexpr uint32_t kRenderModelType = 0x177394c7u;
// kiln-game-value: not a game value: cap on registry_entry JSON buffer size and unique companion warning lines
constexpr size_t kMaxRegistryEntryBytes = 256u * 1024u;
constexpr size_t kMaxCompanionWarns = 64u;
// kiln-game-value: not a game value: bitmask of all render views (same value as body_places_core.h kAllHidden)
constexpr uint32_t kAllViewsMask = 0xffffffffu;

const KilnApi* g_api = nullptr;
KilnOwner g_owner = 0;
const KilnCapsApi* g_caps = nullptr;
const KilnWorldApi* g_world = nullptr;
const KilnClientApi* g_client = nullptr;
const KilnAssetsApi* g_assets = nullptr;
std::atomic<bool> g_requested_resources{false};
const KilnAssetsInternalApi* g_assets_internal = nullptr;
std::atomic_flag g_rebuilding{};
std::atomic<FigureRoutesHook> g_figure_routes_hook{nullptr};
HairGradientOverrideFn g_gradient_override = nullptr;

std::atomic<bool> g_enabled{false};
std::atomic<bool> g_unloaded{false};
std::atomic<uint32_t> g_local_player{0};
std::atomic<uint64_t> g_assets_gen_seen{0};

struct Span {
    const void* data;
    uint64_t count;
};

struct Calls {
    uint32_t (*pose_create)(void* scene, const kop::Uuid* skeleton, const kop::Uuid* cloth) = nullptr;
    void (*pose_submit)(void* scene, uint32_t pose, const Span* joints) = nullptr;
    void (*pose_release)(void* scene, uint32_t pose) = nullptr;
    uint32_t (*inst_create)(void* renderer, const uint8_t* guid, const void* transform) = nullptr;
    void (*inst_remove)(void* renderer, const Span* handles) = nullptr;
    void (*inst_bind)(void* renderer, const Span* handles, uint32_t pose) = nullptr;
    void (*inst_place)(void* renderer, const Span* handles, const Span* transforms) = nullptr;
    void (*inst_teleport)(void* renderer, const Span* handles, const Span* transforms) = nullptr;
    void (*inst_color)(void* renderer, uint32_t handle, uint8_t index, uint32_t value) = nullptr;
    void (*inst_gradient)(void* renderer, uint32_t handle, uint32_t texture) = nullptr;
    void (*inst_blends)(void* renderer, uint32_t handle, const void* span) = nullptr;
    void (*inst_visible)(void* renderer, const Span* handles, uint32_t views, bool visible) = nullptr;
    void* (*inst_lookup)(void* renderer, uint32_t handle) = nullptr;
    void* (*model_acquire)(void* models, const uint8_t* guid) = nullptr;
    void (*model_release)(void* models, void* model) = nullptr;
} g_calls;

struct Constants {
    uint32_t render_instances = 0;
    uint32_t inst_pose = 0;
    uint32_t inst_views = 0;
    uint32_t inst_blend_count = 0;
    uint32_t inst_blend_entries = 0;
    uint32_t hair_slot = 0;
    uint32_t beard_slot = 0;
    uint32_t scene_models = 0;
    uint32_t model_ready = 0;
    uint32_t model_mesh = 0;
    uint32_t models_meshes = 0;
    uint32_t meshes_stride = 0;
    uint32_t meshes_entries = 0;
    uint32_t meshes_generation = 0;
    uint32_t meshes_loads = 0;
    uint32_t meshes_waiting = 0;
    uint32_t meshes_error = 0;
    uint32_t render_scene_poses = 0;
} g_cst;

kbl::StoreLayout g_store_layout{};

// Process-lifetime state (never destroyed at DLL unload so late callbacks cannot touch freed statics).
RouteTable& g_routes = *new RouteTable();
Runtime& g_runtime = *new Runtime(static_cast<int64_t>(kbr::kSliceTime.count()));
std::mutex g_rt_mu;  // protects g_runtime and g_live_*; lock order: body_places::g_stage_mu -> g_rt_mu -> kop/kbl

// Cached live scene handles from the current client world session (for independent Client Pre recovery).
uint64_t g_live_session = 0;
void* g_live_scene = nullptr;
void* g_live_renderer = nullptr;
void* g_live_models = nullptr;
uintptr_t g_live_store = 0;

// Reusable per-slice input buffer (client world thread only, inside body_places::g_stage_mu).
std::vector<EntityInput>& g_slice_entities = *new std::vector<EntityInput>();
double g_local_pos[3]{0.0, 0.0, 0.0};
bool g_have_local_pos = false;
uint64_t g_local_pos_session = 0, g_local_pos_step = 0, g_slice_step = 0;
uint32_t g_local_pos_entity = 0;

// Independent Client Pre subscription state.
std::mutex g_pre_mu;
KilnHandle g_pre_sub = 0;
bool g_pre_posted = false;
std::atomic<bool> g_pre_armed{false};

std::mutex g_warn_mu;
std::set<std::string>& g_warned_companions = *new std::set<std::string>();

KilnStr ks(const char* s) { return KilnStr{s, s ? std::strlen(s) : 0}; }

void logf(int level, const char* fmt, ...) {
    if (!g_api || !g_api->log) return;
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    const int n = std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n > 0) {
        const size_t len = static_cast<size_t>(n) < sizeof buf ? static_cast<size_t>(n) : sizeof buf - 1;
        g_api->log(g_owner, level, KilnStr{buf, len});
    }
}

void report(uint32_t state, uint32_t reason, const char* text) {
    if (g_caps && g_caps->report) g_caps->report(g_owner, ks(kCap), state, reason, ks(text));
}

template <class T>
bool read_mem(uintptr_t at, T* out) {
    return at >= kMinUser && kvis::seh::copy_in(at, out, sizeof *out);
}

uintptr_t read_ptr(uintptr_t at) {
    uintptr_t p = 0;
    return read_mem(at, &p) && p >= kMinUser ? p : 0;
}

int64_t steady_now_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(kbr::Clock::now().time_since_epoch()).count();
}

std::string mod_of_set_name(const std::string& name) {
    const size_t colon = name.find(':');
    return colon == std::string::npos ? std::string() : name.substr(0, colon);
}

void sync_pre_soon();

void disable_strands(uint32_t reason, const char* why) {
    if (!g_enabled.exchange(false, std::memory_order_acq_rel)) return;
    logf(KILN_LOG_WARN, "strands: world strand slots are off here: %s (showing rest models)", why);
    report(KILN_CAP_UNAVAILABLE, reason, why);
    sync_pre_soon();
}

void emit_logs(const std::vector<LogMessage>& logs) {
    for (const LogMessage& m : logs) {
        logf(m.is_warn ? KILN_LOG_WARN : KILN_LOG_INFO, "%s", m.text.c_str());
    }
}

// ---- Route resolution against kiln.internal.assets and kmr::skeleton ----

uint64_t assets_resource_generation() {
    if (!g_assets_internal) return 0;
    if (g_assets_internal->header.size >=
            offsetof(KilnAssetsInternalApi, resource_generation) + sizeof g_assets_internal->resource_generation &&
        g_assets_internal->resource_generation) {
        return g_assets_internal->resource_generation();
    }
    return g_assets_internal->registry_generation ? g_assets_internal->registry_generation() : 0;
}

bool has_resource_owner_api() {
    return g_assets_internal &&
           g_assets_internal->header.size >=
               offsetof(KilnAssetsInternalApi, resource_owner) + sizeof g_assets_internal->resource_owner &&
           g_assets_internal->resource_owner != nullptr;
}

SourceOwner query_source_owner(const kpl::Guid& src) {
    if (!g_assets_internal) return {SourceOwnerKind::Unknown, ""};
    KilnAssetKey key{};
    src.put(key.guid);
    key.type = kRenderModelType;
    key.part = 0;
    if (has_resource_owner_api()) {
        uint32_t kind = KILN_ASSETS_OWNER_UNKNOWN;
        char stack_buf[128];
        size_t len = 0;
        KilnResult rc = g_assets_internal->resource_owner(g_owner, &key, &kind, stack_buf, sizeof stack_buf, &len);
        if (rc == KILN_OK) {
            if (kind == KILN_ASSETS_OWNER_GAME) return {SourceOwnerKind::Game, ""};
            if (kind == KILN_ASSETS_OWNER_MOD && len > 0) return {SourceOwnerKind::Mod, std::string(stack_buf, len)};
            return {SourceOwnerKind::Unknown, ""};
        }
        if (rc == KILN_ERR_BUFFER_TOO_SMALL && len > 0 && len < kMaxRegistryEntryBytes) {
            std::string mod(len + 1, '\0');
            rc = g_assets_internal->resource_owner(g_owner, &key, &kind, mod.data(), mod.size(), &len);
            if (rc == KILN_OK && kind == KILN_ASSETS_OWNER_MOD && len > 0 && len <= mod.size()) {
                mod.resize(len);
                return {SourceOwnerKind::Mod, std::move(mod)};
            }
        }
        return {SourceOwnerKind::Unknown, ""};
    }
    if (!g_assets_internal->registry_entry) return {SourceOwnerKind::Unknown, ""};
    std::string buf(2048, '\0');
    size_t len = 0;
    KilnResult rc = g_assets_internal->registry_entry(&key, buf.data(), buf.size(), &len);
    if (rc == KILN_ERR_NOT_FOUND) return {SourceOwnerKind::Game, ""};
    if (rc == KILN_ERR_BUFFER_TOO_SMALL && len > 0 && len < kMaxRegistryEntryBytes) {
        buf.resize(len + 1);
        rc = g_assets_internal->registry_entry(&key, buf.data(), buf.size(), &len);
    }
    if (rc != KILN_OK || len == 0 || len > buf.size()) return {SourceOwnerKind::Unknown, ""};
    buf.resize(len);
    try {
        const auto doc = nlohmann::json::parse(buf);
        const auto layers_it = doc.find("layers");
        if (layers_it == doc.end() || !layers_it->is_array()) return {};
        if (layers_it->empty()) return {SourceOwnerKind::Game, ""};
        // Find the winning active replacement layer beneath any kiln.visuals body-regions composition layer.
        bool have_active = false;
        bool our_composition = false;
        uint64_t best_gen = 0;
        std::string best_mod;
        for (const auto& l : *layers_it) {
            if (!l.is_object()) return {};
            const std::string state = l.value("state", std::string());
            if (state.starts_with("refused: ") || state.starts_with("skipped: ")) continue;
            if (!state.empty() && state != "beneath" && state != "pending") return {};
            const std::string who = l.value("who", std::string());
            const std::string mod = l.value("mod", std::string());
            // "who" is a display label. Only look through a served copy that actually belongs to this service.
            if (mod.empty() && who == "kiln.visuals" && l.value("served", false) &&
                l.value("via", std::string()) == "resource" && g_assets_internal->serves &&
                g_assets_internal->serves(g_owner, &key)) {
                our_composition = true;
                continue;
            }
            const uint64_t gen = l.value("generation", uint64_t{0});
            if (!have_active || gen >= best_gen) {
                have_active = true;
                best_gen = gen;
                best_mod = mod;
            }
        }
        if (have_active) {
            return best_mod.empty() ? SourceOwner{} : SourceOwner{SourceOwnerKind::Mod, best_mod};
        }
        // Only kiln.visuals body-regions composition and/or refused/skipped layers exist.
        // If kiln.assets marks the entry as a game asset ("game": true), the game's original model sits beneath.
        if (our_composition && doc.value("game", false)) {
            return {SourceOwnerKind::Game, ""};
        }
        return {};
    } catch (...) {
        return {SourceOwnerKind::Unknown, ""};
    }
}

CompanionCheck check_companion_model(const kpl::Guid& comp, const kop::Uuid& expected_skel, uint32_t,
                                     const std::string& set_name) {
    uint8_t bytes[16];
    comp.put(bytes);
    kmr::Skeleton skel{};
    const KilnResult rc = kmr::skeleton(bytes, &skel);
    if (rc == KILN_ERR_UNAVAILABLE) return CompanionCheck::NotReady;
    if (rc == KILN_OK && std::memcmp(skel.guid, expected_skel.data(), 16) == 0 && skel.joints != 0)
        return CompanionCheck::Ready;

    // A file often has several variants using the same skeleton. Report the first failure once.
    const char* why = rc == KILN_OK ? "does not use the extended skeleton" : "is not registered";
    {
        std::lock_guard lock(g_warn_mu);
        if (g_warned_companions.size() >= kMaxCompanionWarns ||
            !g_warned_companions.insert(set_name + "|" + why).second)
            return CompanionCheck::Invalid;
    }
    logf(KILN_LOG_WARN, "strands: %.200s.kbones companion %s %s. Showing the rest model.",
         set_name.c_str(), guid_hex(comp).c_str(), why);
    return CompanionCheck::Invalid;
}

void notify_figure_routes() {
    if (const FigureRoutesHook fn = g_figure_routes_hook.load(std::memory_order_acquire)) fn();
}

void KILN_CALL on_resources_ready(void*);

// Set up once at service readiness, before either world or figure is enabled. As with
// g_client, leave the table pointers immutable for callbacks already in flight at unload.
void attach_assets() {
    if (!g_api || !g_api->service) return;
    g_assets = static_cast<const KilnAssetsApi*>(g_api->service(ks(KILN_ASSETS_SERVICE), KILN_ASSETS_VERSION));
    const auto* inside =
        static_cast<const KilnAssetsInternalApi*>(g_api->service(ks(KILN_ASSETS_INTERNAL_SERVICE), KILN_ASSETS_INTERNAL_VERSION));
    const bool has_entry =
        inside && inside->header.size >= offsetof(KilnAssetsInternalApi, registry_entry) + sizeof inside->registry_entry &&
        inside->registry_generation && inside->registry_entry;
    const bool has_direct =
        inside && inside->header.size >= offsetof(KilnAssetsInternalApi, resource_owner) + sizeof inside->resource_owner &&
        inside->resource_generation && inside->resource_owner;
    if (has_entry || has_direct) {
        g_assets_internal = inside;
    }
}
void rebuild_routes_now() {
    std::vector<RouteConflict> conflicts;
    bool waiting;
    {
        // World Pre and preview Update may ask at once. The current rebuild owns the
        // generation sample. A newer registration invalidates it via RouteTable's ticket.
        if (g_rebuilding.test_and_set(std::memory_order_acquire)) return;
        struct Done { ~Done() { g_rebuilding.clear(std::memory_order_release); } } done;
        if (g_unloaded.load(std::memory_order_acquire)) return;
        if (g_assets_internal)
            g_assets_gen_seen.store(assets_resource_generation(), std::memory_order_release);
        waiting = g_routes.rebuild(&query_source_owner, &check_companion_model, &conflicts);
    }
    // Already ready: the assets service calls us back inline, including another rebuild.
    if (waiting && g_assets &&
        g_assets->header.size >= offsetof(KilnAssetsApi, when_resources_ready) + sizeof g_assets->when_resources_ready &&
        g_assets->when_resources_ready && !g_requested_resources.exchange(true)) {
        (void)g_assets->when_resources_ready(&on_resources_ready, nullptr);
    }
    for (const RouteConflict& c : conflicts) {
        logf(KILN_LOG_WARN, "strands: model %s is claimed by both %.120s and %.120s (%s); showing rest model",
             guid_hex(c.source).c_str(), c.first_mod.c_str(), c.second_mod.c_str(), c.detail.c_str());
    }
    if (g_enabled.load(std::memory_order_acquire) && g_routes.has_routes()) {
        kpl::wake_stage();
    }
}

void KILN_CALL on_resources_ready(void*) {
    if (g_unloaded.load(std::memory_order_acquire)) return;
    g_routes.mark_dirty();
    const bool want = g_enabled.load(std::memory_order_acquire) ||
                      g_figure_routes_hook.load(std::memory_order_acquire) != nullptr;
    if (want && g_routes.has_any_sets()) {
        rebuild_routes_now();
        if (g_enabled.load(std::memory_order_acquire)) sync_pre_soon();
    }
    notify_figure_routes();
}

// ---- SEH-guarded game adapters (client world thread only) ----

void format_fault(char (&out)[192], const char* call_name, const kvis::seh::Fault& f) {
    const char* prefix = "";
    if (std::strncmp(call_name, "Instance", 8) == 0) prefix = "body/";
    else if (std::strncmp(call_name, "Pose", 4) == 0) prefix = "ownpose/";
    else if (std::strncmp(call_name, "Acquire", 7) == 0 || std::strncmp(call_name, "Release", 7) == 0 ||
             std::strncmp(call_name, "Create", 6) == 0 || std::strncmp(call_name, "Remove", 6) == 0)
        prefix = "visuals/";
    char sym_name[80];
    if (*prefix) {
        const char* tail = std::strncmp(call_name, "Pose", 4) == 0 ? call_name + 4 : call_name;
        std::snprintf(sym_name, sizeof sym_name, "%s%s", prefix, tail);
    } else {
        std::snprintf(sym_name, sizeof sym_name, "%s", call_name);
    }
    uintptr_t start = 0;
    if (!g_api || !g_api->symbol || g_api->symbol(ks(sym_name), &start) != KILN_OK) start = 0;
    if (start && f.at) {
        const long long off = static_cast<long long>(f.at - start);
        std::snprintf(out, sizeof out, "the game's %s faulted (0x%08x, %s0x%llx from its start)", sym_name, f.code,
                      off < 0 ? "-" : "+", static_cast<unsigned long long>(off < 0 ? -off : off));
    } else {
        std::snprintf(out, sizeof out, "the game's %s faulted (0x%08x)", sym_name, f.code);
    }
}

struct LivePoseGame {
    void* scene = nullptr;
    const char* fault_name = nullptr;
    kvis::seh::Fault fault{};

    bool faulted() const { return fault_name != nullptr; }

    template <class F>
    bool call(const char* name, F&& fn) {
        if (fault_name) return false;
        if (!kvis::seh::guarded(fn, &fault)) {
            fault_name = name;
            return false;
        }
        return true;
    }

    uint32_t create_pose(const kop::Uuid& skel, const kop::Uuid& cloth) {
        uint32_t h = 0;
        if (!scene) return 0;
        (void)call("PoseCreate", [&] { h = g_calls.pose_create(scene, &skel, &cloth); });
        return h;
    }

    void release_pose(uint32_t pose) {
        if (!scene || !pose) return;
        (void)call("PoseRelease", [&] { g_calls.pose_release(scene, pose); });
    }

    void build_own_rest(uint32_t entity, const kop::Set& set, const kop::Joint* game_102, const kop::Joint* own_rest,
                        int64_t now_ms, std::vector<kop::Joint>& out) {
        kop::build_for_entity(entity, set, game_102, own_rest, now_ms, out);
    }
    bool entity_sizes(uint32_t entity, kbl::Sizes* out) { return kbl::entity_sizes(entity, out); }
    bool player_parents(uint16_t out[kop::kGameJoints]) { return kop::copy_player_parents(out); }
};

struct LiveEquipGame {
    void* scene = nullptr;
    void* renderer = nullptr;
    void* models = nullptr;
    int* makes_budget = nullptr;
    int max_makes = 0;
    const char* fault_name = nullptr;
    kvis::seh::Fault fault{};

    bool faulted() const { return fault_name != nullptr; }

    template <class F>
    bool call(const char* name, F&& fn) {
        if (fault_name) return false;
        if (!kvis::seh::guarded(fn, &fault)) {
            fault_name = name;
            return false;
        }
        return true;
    }

    void submit_pose(uint32_t pose, const kop::Joint* joints, uint32_t count) {
        if (!scene || !pose || !joints || !count) return;
        const Span span{joints, count};
        (void)call("PoseSubmit", [&] { g_calls.pose_submit(scene, pose, &span); });
    }

    void release_pose(uint32_t pose) {
        if (!scene || !pose) return;
        (void)call("PoseRelease", [&] { g_calls.pose_release(scene, pose); });
    }

    bool find_pose_record(uint32_t pose, kbl::PoseRecord* out) {
        if (!scene || !pose || fault_name) return false;
        bool ok = false;
        if (!call("PoseStore", [&] {
                const auto* store = reinterpret_cast<const uint8_t*>(
                    read_ptr(reinterpret_cast<uintptr_t>(scene) + g_cst.render_scene_poses));
                ok = store && kbl::find_pose(store, pose, g_store_layout, out);
            }))
            return false;
        return ok;
    }

    bool read_pose_locals(uint32_t pose, kop::Joint* out, uint32_t expected_count) {
        kbl::PoseRecord rec{};
        if (!find_pose_record(pose, &rec) || rec.joints != expected_count || !rec.locals) return false;
        return kvis::seh::copy_in(reinterpret_cast<uintptr_t>(rec.locals), out,
                                  static_cast<size_t>(expected_count) * sizeof(kop::Joint));
    }

    void publish_pose_thickness(uint32_t entity, uint32_t pose, uint32_t total_joints, const uint16_t* own_parents,
                                const uint8_t* own_flags, std::shared_ptr<const void> set_file, uint64_t step) {
        kbl::PoseRecord rec{};
        if (!find_pose_record(pose, &rec) || rec.joints != total_joints || !rec.locals) return;
        kbl::publish_pose_thickness(entity, reinterpret_cast<uintptr_t>(rec.locals), total_joints, own_parents,
                                    own_flags, std::move(set_file), step);
    }

    void withdraw_pose_thickness(uint32_t entity, const void* file) {
        kbl::withdraw_pose_thickness(entity, file);
    }

    void build_own_rest(uint32_t entity, const kop::Set& set, const kop::Joint* game_102, const kop::Joint* own_rest,
                        int64_t now_ms, std::vector<kop::Joint>& out) {
        kop::build_for_entity(entity, set, game_102, own_rest, now_ms, out);
    }

    bool entity_thickness(uint32_t entity, float out[kop::kGameJoints]) { return kbl::entity_thickness(entity, out); }
    bool entity_sizes(uint32_t entity, kbl::Sizes* out) { return kbl::entity_sizes(entity, out); }
    bool player_parents(uint16_t out[kop::kGameJoints]) { return kop::copy_player_parents(out); }
    std::vector<kop::ShapeRow> shapes(uint32_t entity, uint32_t set) { return kop::shapes_of(entity, set); }
    float spring_strength(uint32_t set) { return kop::spring_strength(set); }
    uint32_t spring_tunings(uint32_t set, uint32_t known, std::vector<kop::TuningRow>& out) { return kop::spring_tunings(set, known, out); }

    const void* acquire_model(const kpl::Guid& g) {
        if (!models) return nullptr;
        uint8_t bytes[16];
        g.put(bytes);
        void* out = nullptr;
        (void)call("AcquireModel", [&] { out = g_calls.model_acquire(models, bytes); });
        return out;
    }

    void release_model(const void* model) {
        if (!models || !model) return;
        (void)call("ReleaseModel", [&] { g_calls.model_release(models, const_cast<void*>(model)); });
    }

    bool model_ready(const void* model, bool* failed) {
        *failed = false;
        if (!models || !model || fault_name) return false;
        const auto m = reinterpret_cast<uintptr_t>(model);
        uint8_t set_up = 0;
        uint32_t mesh = 0;
        if (!read_mem(m + g_cst.model_ready, &set_up) || set_up != 1 || !read_mem(m + g_cst.model_mesh, &mesh)) return false;
        if (!mesh) return true;
        const uintptr_t loader = read_ptr(reinterpret_cast<uintptr_t>(models) + g_cst.models_meshes);
        const uint32_t index = mesh & 0xffffu;
        Span entries{}, waiting{};
        if (!loader || !read_mem(loader + g_cst.meshes_entries, &entries) || index >= entries.count ||
            reinterpret_cast<uintptr_t>(entries.data) < kMinUser)
            return false;
        const uintptr_t entry =
            reinterpret_cast<uintptr_t>(entries.data) + static_cast<uintptr_t>(index) * g_cst.meshes_stride;
        uint8_t generation = 0, loads = 0, error = 0;
        if (!read_mem(entry + g_cst.meshes_generation, &generation) || generation != (mesh >> 16) ||
            !read_mem(entry + g_cst.meshes_loads, &loads) || !read_mem(entry + g_cst.meshes_error, &error))
            return false;
        if (error) {
            *failed = true;
            return false;
        }
        uint64_t word = 0;
        if (!read_mem(loader + g_cst.meshes_waiting, &waiting) || index >= waiting.count ||
            reinterpret_cast<uintptr_t>(waiting.data) < kMinUser ||
            !read_mem(reinterpret_cast<uintptr_t>(waiting.data) + (index >> 6) * sizeof word, &word))
            return false;
        return !loads && !((word >> (index & 63u)) & 1u);
    }

    bool may_make() const { return !fault_name && makes_budget && *makes_budget < max_makes; }

    uint32_t create_instance(const kpl::Guid& g, const void* tf) {
        if (!renderer || !tf || fault_name) return 0;
        if (makes_budget) ++(*makes_budget);
        uint8_t bytes[16];
        g.put(bytes);
        uint32_t h = 0;
        (void)call("CreateInstance", [&] { h = g_calls.inst_create(renderer, bytes, tf); });
        return h;
    }

    void remove_instance(uint32_t h) {
        if (!renderer || !h) return;
        const Span one{&h, 1};
        (void)call("RemoveInstances", [&] { g_calls.inst_remove(renderer, &one); });
    }

    void bind_pose(uint32_t h, uint32_t pose) {
        if (!renderer || !h) return;
        const Span one{&h, 1};
        (void)call("InstanceBindPose", [&] { g_calls.inst_bind(renderer, &one, pose); });
    }

    bool read_instance_pose(uint32_t h, uint32_t* out_pose) {
        if (!renderer || !h || !out_pose) return false;
        void* raw = nullptr;
        if (!call("InstanceLookup", [&] { raw = g_calls.inst_lookup(renderer, h); })) return false;
        const auto inst = reinterpret_cast<uintptr_t>(raw);
        if (inst < kMinUser) return false;
        return read_mem(inst + g_cst.inst_pose, out_pose);
    }

    bool instance_alive(uint32_t h) {
        if (!renderer || !h) return false;
        void* raw = nullptr;
        if (!call("InstanceLookup", [&] { raw = g_calls.inst_lookup(renderer, h); })) return false;
        return reinterpret_cast<uintptr_t>(raw) >= kMinUser;
    }

    bool may_restore(uint64_t session, uint32_t entity, SlotKey key, uint32_t handle) const {
        return key.kind != SlotKind::GameSlot || kpl::may_restore_slot(session, entity, key.id, handle);
    }

    bool instance_has_views(uint32_t h, uint32_t expected) {
        void* raw = nullptr;
        if (!call("InstanceLookup", [&] { raw = g_calls.inst_lookup(renderer, h); })) return false;
        const auto inst = reinterpret_cast<uintptr_t>(raw);
        uint32_t current = 0;
        return inst >= kMinUser && read_mem(inst + g_cst.inst_views, &current) && current == expected;
    }

    void place_instance(uint32_t h, const void* tf, bool teleport) {
        if (!renderer || !h || !tf) return;
        const Span one{&h, 1}, at{tf, 1};
        (void)call(teleport ? "InstanceTeleport" : "InstanceSetTransforms",
                   [&] { (teleport ? g_calls.inst_teleport : g_calls.inst_place)(renderer, &one, &at); });
    }

    void set_color(uint32_t h, uint32_t index, uint32_t value) {
        if (!renderer || !h || index >= 3) return;
        (void)call("InstanceSetColor", [&] { g_calls.inst_color(renderer, h, static_cast<uint8_t>(index), value); });
    }

    void set_gradient(uint32_t h, uint32_t texture) {
        if (!renderer || !h) return;
        (void)call("InstanceSetGradient", [&] { g_calls.inst_gradient(renderer, h, texture); });
    }

    void set_blends(uint32_t h, const BlendEntry* entries, uint32_t count) {
        if (!renderer || !h || count > kMaxBlends) return;
        const Span span{entries, count};
        (void)call("InstanceSetBlendShapes", [&] { g_calls.inst_blends(renderer, h, &span); });
    }

    void set_visibility(uint32_t h, uint32_t views, bool visible) {
        if (!renderer || !h) return;
        const Span one{&h, 1};
        (void)call("InstanceSetVisibility", [&] { g_calls.inst_visible(renderer, &one, views, visible); });
    }

    bool player_rest(ksm::PlayerRest* out) { return ksm::player_rest(out); }
    int64_t clock_ns() const { return steady_now_ns(); }
    int64_t clock_ms() const { return kbr::clock_ms(); }

    void world_wind(float out[3]) const {
        out[0] = out[1] = out[2] = 0.0f;
        if (!gf::visuals::breezeDirection::is_resolved()) return;
        float dir[3]{0.0f, 0.0f, 0.0f};
        const auto res = gf::visuals::breezeDirection::call_unhooked(g_owner, dir);
        if (res.ok()) ksm::world_wind(dir, out);
    }
};

uint32_t resolve_slot_gradient(const kpl::StrandEntityRaw& raw, uint32_t slot) {
    const bool is_hair = slot == g_cst.hair_slot;
    const bool is_beard = slot == g_cst.beard_slot;
    if ((!is_hair && !is_beard) || !raw.setup || !raw.gradients || !gf::visuals::gradientLookup::is_resolved()) return 0;
    const uint32_t off = is_hair ? raw.hair_color_off : raw.beard_color_off;
    if (raw.setup_size < off + sizeof(uint32_t)) return 0;
    uint32_t color_id = 0;
    if (!read_mem(raw.setup + off, &color_id)) return 0;
    if (g_gradient_override) {
        const uint32_t override_id = g_gradient_override(raw.entity, is_beard);
        if (override_id != 0) {
            const auto ov = gf::visuals::gradientLookup::call(g_owner, raw.gradients, override_id);
            if (ov.ok() && ov.value != 0) return ov.value;
        }
    }
    if (!color_id) return 0;
    const auto base = gf::visuals::gradientLookup::call(g_owner, raw.gradients, color_id);
    return base.ok() ? base.value : 0u;
}

// ---- Independent Client Pre Watchdog & Emergency Recovery ----

// Session changes invalidate even a numerically identical scene pointer. A renderer can also
// be replaced within one session. Only compare guarded pointer reads, never call stale objects.
bool still_live_locked(uint64_t session, void* scene) {
    if (!session || session != g_live_session || !scene || scene != g_live_scene || !g_live_renderer) return false;
    const auto at = reinterpret_cast<uintptr_t>(scene);
    const auto renderer = reinterpret_cast<uintptr_t>(g_live_renderer);
    return read_ptr(at + g_cst.render_instances) == renderer && g_live_store &&
           read_ptr(at + g_cst.render_scene_poses) == g_live_store &&
           read_ptr(renderer + g_cst.scene_models) == reinterpret_cast<uintptr_t>(g_live_models);
}

void run_emergency_recover_locked(uint64_t session) {
    if (still_live_locked(session, g_live_scene)) {
        int dummy_makes = 0;
        LiveEquipGame game{g_live_scene, g_live_renderer, g_live_models, &dummy_makes, 0};
        g_runtime.emergency_recover(game, session, reinterpret_cast<uintptr_t>(g_live_scene));
        if (game.faulted()) {
            char msg[192];
            format_fault(msg, game.fault_name, game.fault);
            disable_strands(KILN_CAP_REASON_FAULTED, msg);
        }
        if (g_runtime.active()) return;  // the next live Pre must finish a refused removal
    } else {
        g_runtime.world_gone();
    }
    g_live_session = 0;
    g_live_scene = nullptr;
    g_live_renderer = nullptr;
    g_live_models = nullptr;
    g_live_store = 0;
}

void KILN_CALL on_client_pre(const KilnTickInfo* tick, void*) {
    if (!tick || g_unloaded.load(std::memory_order_acquire)) return;
    if (!g_enabled.load(std::memory_order_acquire)) {
        // Already disabled: clean up any lingering live companions once while world is alive, then unsubscribe.
        const uint64_t session = g_world && g_world->game_world_session ? g_world->game_world_session(KILN_WORLD_CLIENT) : 0;
        std::lock_guard lock(g_rt_mu);
        if (g_runtime.active()) run_emergency_recover_locked(session);
        sync_pre_soon();
        return;
    }

    // Require RenderEquipment.lastModels once body_places has resolved kiln.types layout.
    if (kpl::layout_resolved() && !kpl::has_last_models()) {
        const uint64_t session = g_world->game_world_session(KILN_WORLD_CLIENT);
        {
            std::lock_guard lock(g_rt_mu);
            if (g_runtime.active()) run_emergency_recover_locked(session);
        }
        disable_strands(KILN_CAP_REASON_SYMBOL_MISSING,
                        "the game's reflection does not have RenderEquipment.lastModels as Kiln knows it");
        return;
    }

    // Refresh local player entity id for Budget priority & distant half-rate.
    if (g_client && g_client->state) {
        KilnClientState st{};
        st.size = sizeof st;
        if (g_client->state(&st) == KILN_OK && (st.flags & KILN_CLIENT_LOCAL_PLAYER) != 0) {
            g_local_player.store(st.local_player, std::memory_order_relaxed);
        } else {
            g_local_player.store(0, std::memory_order_relaxed);
        }
    }

    // Refresh routes when kiln.assets resource layers changed or companion models were not ready yet.
    bool want_rebuild = g_routes.dirty();
    if (!want_rebuild && g_routes.has_any_sets() && g_assets_internal) {
        const uint64_t gen = assets_resource_generation();
        if (gen != g_assets_gen_seen.load(std::memory_order_acquire)) want_rebuild = true;
    }
    if (want_rebuild) rebuild_routes_now();

    const uint64_t session = g_world->game_world_session(KILN_WORLD_CLIENT);
    const bool s1_ok = kop::stage_healthy();
    const bool s2_ok = kpl::stage_healthy();

    bool recover = false;
    {
        std::lock_guard lock(g_rt_mu);
        recover = g_runtime.pre_check(session, tick->step, s1_ok, s2_ok);
        if (recover) {
            static bool warned = false;  // client Pre only
            if (!warned) {
                warned = true;
                logf(KILN_LOG_WARN,
                     "strands: stage watchdog triggered recovery (pose_stage=%d equip_stage=%d): restoring rest models",
                     s1_ok ? 1 : 0, s2_ok ? 1 : 0);
            }
            run_emergency_recover_locked(session);
        }
    }

    if (!s1_ok || !s2_ok) {
        disable_strands(KILN_CAP_REASON_FAULTED,
                        !s1_ok ? "the pose stage (update_animation_graph_pose_2) stopped"
                               : "the equipment stage (render_equipment_models_ag2) stopped");
        return;
    }

    if (g_routes.has_routes()) kpl::wake_stage();
    if (g_runtime.pose_stage_wanted()) kop::wake_stage();
    if (!g_routes.has_any_sets() && !g_runtime.active()) sync_pre_soon();
}

bool pre_wanted() {
    if (g_unloaded.load(std::memory_order_acquire)) return false;
    if (g_runtime.active()) return true;
    return g_enabled.load(std::memory_order_acquire) && g_routes.has_any_sets();
}

void KILN_CALL sync_pre_on_world(void*) {
    KilnResult rc = KILN_OK;
    {
        std::lock_guard lock(g_pre_mu);
        g_pre_posted = false;
        const bool want = pre_wanted();
        if (want == (g_pre_sub != 0)) return;
        if (want) {
            rc = g_api->subscribe_world_tick(g_owner, KILN_WORLD_CLIENT, KILN_TICK_PRE, &on_client_pre, nullptr, &g_pre_sub);
            if (!g_pre_sub && rc == KILN_OK) rc = KILN_ERR_UNAVAILABLE;
            if (rc != KILN_OK) g_pre_sub = 0;
            g_pre_armed.store(g_pre_sub != 0, std::memory_order_release);
        } else {
            g_pre_armed.store(false, std::memory_order_release);
            (void)g_api->unsubscribe(g_pre_sub);
            g_pre_sub = 0;
        }
    }
    if (rc != KILN_OK) {
        disable_strands(KILN_CAP_REASON_SERVICE_MISSING, "the client world's Pre tick could not be subscribed");
    } else if (g_pre_armed.load(std::memory_order_acquire) && g_routes.has_any_sets()) {
        if (g_routes.dirty()) rebuild_routes_now();
        else if (g_routes.has_routes()) kpl::wake_stage();
    }
}

void sync_pre_soon() {
    if (!g_api || !g_api->post_world || g_unloaded.load(std::memory_order_acquire)) return;
    {
        std::lock_guard lock(g_pre_mu);
        const bool want = pre_wanted();
        if (g_pre_posted || want == (g_pre_sub != 0)) return;
        g_pre_posted = g_api->post_world(g_owner, KILN_WORLD_CLIENT, &sync_pre_on_world, nullptr) == KILN_OK;
        if (g_pre_posted || !want) return;
    }
    disable_strands(KILN_CAP_REASON_SERVICE_MISSING, "the client world's Pre tick could not be requested");
}

// ---- Hooks invoked by own_pose.cpp (Stage 1) and body_places.cpp (Stage 2) ----

void hook_on_sets(KilnOwner owner, std::vector<std::shared_ptr<const kst::File>> files) {
    if (g_unloaded.load(std::memory_order_acquire)) return;
    if (files.empty() && !g_routes.has_any_sets()) return;
    std::vector<StrandSetRecord> records;
    records.reserve(files.size());
    for (auto& f : files) {
        if (!f || !f->is_ours()) continue;
        records.push_back({f->set.number, 0, f->set.name, mod_of_set_name(f->set.name), std::move(f)});
    }
    // RouteTable owns the sole revision sequence. The resource reads happen on the client,
    // outside the registration lock, after the watchdog is armed.
    g_routes.set_sets(owner, std::move(records));
    if (g_unloaded.load(std::memory_order_acquire)) {
        g_routes.retire(owner);
        return;
    }
    if (g_enabled.load(std::memory_order_acquire)) sync_pre_soon();
    notify_figure_routes();
}

void hook_on_retire(KilnOwner owner) {
    if (!g_routes.has_any_sets()) return;
    g_routes.retire(owner);
    if (g_enabled.load(std::memory_order_acquire)) sync_pre_soon();
    notify_figure_routes();
}

bool hook_pose_stage_wanted() {
    return g_enabled.load(std::memory_order_acquire) && g_runtime.pose_stage_wanted();
}

bool hook_needs_pose_prepare(uint32_t entity) {
    return hook_pose_stage_wanted() && g_runtime.needs_pose_prepare(entity);
}

void hook_prepare_entity(void* scene, uint64_t session, uint32_t entity, uint32_t base_pose, int64_t now_ms) {
    if (!g_enabled.load(std::memory_order_acquire) || !scene || !session) return;
    LivePoseGame game{scene};
    std::vector<LogMessage> logs;
    {
        std::lock_guard lock(g_rt_mu);
        if (!g_enabled.load(std::memory_order_acquire)) return;
        if (!still_live_locked(session, scene)) {
            g_runtime.world_gone();
            return;
        }
        // The program just submitted the finished joints. Read those through the strand guard.
        // Re-entering the legacy Graph calls here would trip the shared own_bones fault latch.
        kop::Joint finished[kop::kGameJoints];
        LiveEquipGame reader{scene};
        const bool ready = reader.read_pose_locals(base_pose, finished, kop::kGameJoints);
        if (reader.faulted()) {
            game.fault = reader.fault;
            game.fault_name = reader.fault_name;
        } else {
            g_runtime.prepare_pose_entity(game, session, reinterpret_cast<uintptr_t>(scene), entity, base_pose, finished,
                                          ready, now_ms, &logs);
        }
    }
    emit_logs(logs);
    if (game.faulted()) {
        char msg[192];
        format_fault(msg, game.fault_name, game.fault);
        disable_strands(KILN_CAP_REASON_FAULTED, msg);
    }
}

void hook_flush_retiring(void* scene, uint64_t session) {
    if (!g_enabled.load(std::memory_order_acquire) || !scene || !session) return;
    LivePoseGame game{scene};
    {
        std::lock_guard lock(g_rt_mu);
        if (!g_enabled.load(std::memory_order_acquire)) return;
        if (!still_live_locked(session, scene)) return;
        g_runtime.flush_retiring_poses(game, session, reinterpret_cast<uintptr_t>(scene));
    }
    if (game.faulted()) {
        char msg[192];
        format_fault(msg, game.fault_name, game.fault);
        disable_strands(KILN_CAP_REASON_FAULTED, msg);
    }
}

bool hook_own_poses(uint32_t entity, kop::OwnPoseRef* out, uint32_t capacity, uint32_t* count) {
    if (!hook_pose_stage_wanted()) {
        if (count) *count = 0;
        return false;
    }
    return g_runtime.own_poses(entity, out, capacity, count);
}

bool hook_drawn(uint32_t entity, uint32_t set, uint32_t joint, KilnOwnBonesDrawn* out) {
    if (!hook_pose_stage_wanted()) return false;
    uint16_t parents[kop::kGameJoints]{};
    if (!kop::copy_player_parents(parents)) return false;
    return g_runtime.drawn(entity, set, joint, parents, out);
}

void hook_stage_unhealthy() {
    if (g_runtime.active()) sync_pre_soon();
}

bool hook_is_strand_set(uint32_t set) { return kop::is_strand_set(set) || g_routes.is_strand_set(set); }

bool hook_equip_stage_wanted() {
    if (!g_enabled.load(std::memory_order_acquire) || !g_pre_armed.load(std::memory_order_acquire)) return false;
    return g_routes.has_routes() || g_runtime.active();
}

std::shared_ptr<const RouteSnapshot> g_slice_routes;

void hook_equip_begin(KilnGameSlice* slice) {
    g_slice_entities.clear();
    g_slice_routes = g_routes.snapshot();
    const uint64_t session = g_world->game_world_session(KILN_WORLD_CLIENT);
    if (session != g_local_pos_session || g_local_player.load(std::memory_order_relaxed) != g_local_pos_entity ||
        slice->step - g_local_pos_step > 1 || !g_runtime.active()) g_have_local_pos = false;
    g_local_pos_session = session;
    g_slice_step = slice->step;
}

bool hook_equip_match(kpl::StrandEntityRaw& raw) {
    if (!g_enabled.load(std::memory_order_acquire) || !raw.entity) return false;
    const bool active = g_runtime.active();
    if (active) {
        std::lock_guard lock(g_rt_mu);
        raw.tracked = g_runtime.has_entity(raw.entity);
    }
    const auto& snap = g_slice_routes;
    if (snap && !snap->routes.empty()) {
        static_assert(sizeof raw.models == kGameSlots * sizeof(kpl::Guid));
        if (kvis::seh::copy_in(raw.equipment + raw.last_models_off, raw.models, sizeof raw.models)) {
            for (uint32_t s = 0; s < kGameSlots; ++s)
                if (snap->find(kpl::Guid::of(raw.models[s]))) raw.matched_slots |= 1u << s;
        }
        if (raw.matched_slots) return true;
        if (const auto* drawn = raw.runner ? raw.runner->drawn_of(raw.entity) : nullptr)
            for (const auto& d : *drawn)
                if (d.skinned() && snap->find(d.model)) return true;
    }
    return raw.tracked || (active && raw.entity == g_local_player.load(std::memory_order_relaxed));
}

void hook_equip_collect(const kpl::StrandEntityRaw& raw) {
    if (!g_enabled.load(std::memory_order_acquire) || !raw.renderer) return;
    const auto& snap = g_slice_routes;
    const auto* drawn = raw.runner ? raw.runner->drawn_of(raw.entity) : nullptr;

    // Track local player position even if the local player isn't wearing strands (for NPC distance half-rate).
    const uint32_t local_id = g_local_player.load(std::memory_order_relaxed);
    if (raw.transform && local_id && raw.entity == local_id) {
        kpl::Transform ltf{};
        if (kvis::seh::copy_in(reinterpret_cast<uintptr_t>(raw.transform), &ltf, sizeof ltf)) {
            constexpr double kFixed = 1.0 / 4294967296.0;
            g_local_pos[0] = static_cast<double>(ltf.xyz[0]) * kFixed;
            g_local_pos[1] = static_cast<double>(ltf.xyz[1]) * kFixed;
            g_local_pos[2] = static_cast<double>(ltf.xyz[2]) * kFixed;
            g_have_local_pos = true;
            g_local_pos_step = g_slice_step;
            g_local_pos_entity = local_id;
        }
    }

    if (!raw.tracked && !raw.matched_slots && !drawn) return;
    // Even a failed row must retire a previous copy. The game has already rewritten this original.
    auto& ei = g_slice_entities.emplace_back();
    ei.entity = raw.entity;
    ei.teleport = raw.teleport;
    // Retain the runner's current visibility decision even if a later game read fails.
    if (drawn) {
        for (const auto& d : *drawn) {
            if (!d.skinned() || (!raw.tracked && (!snap || !snap->find(d.model)))) continue;
            SlotInput si{};
            si.key = {SlotKind::PlacedPart, d.place};
            si.source_model = d.model;
            si.orig_handle = d.handle;
            si.colors[0] = d.color[0];
            si.colors[1] = d.color[1];
            si.colors[2] = d.color[2];
            si.gradient = d.gradient;
            if (d.visible >= 0) {
                si.intended_views = d.visible ? kAllViewsMask : 0u;
                si.views_valid = true;
            }
            ei.slots.push_back(si);
        }
    }
    if (!raw.transform || !read_mem(raw.equipment + raw.pose_off, &ei.base_pose) ||
        !read_mem(raw.equipment + raw.blend_off, &ei.blend_mask) ||
        !kvis::seh::copy_in(reinterpret_cast<uintptr_t>(raw.transform), &ei.transform, sizeof ei.transform)) {
        ei.base_pose = 0;
        return;
    }

    uint32_t handles[kGameSlots]{}, colors[kGameSlots][3]{};
    if (raw.matched_slots && (!kvis::seh::copy_in(raw.equipment + raw.handles_off, handles, sizeof handles) ||
        !kvis::seh::copy_in(raw.equipment + raw.colors_off, colors, sizeof colors))) return;
    for (uint32_t s = 0; s < kGameSlots; ++s) {
        if (!(raw.matched_slots & (1u << s)) || !handles[s]) continue;
        SlotInput si{};
        si.key = {SlotKind::GameSlot, s};
        si.source_model = kpl::Guid::of(raw.models[s]);
        si.orig_handle = handles[s];
        si.colors[0] = colors[s][0];
        si.colors[1] = colors[s][1];
        si.colors[2] = colors[s][2];
        {
            si.gradient = resolve_slot_gradient(raw, s);
            void* inst_raw = nullptr;
            kvis::seh::Fault fault{};
            if (!kvis::seh::guarded([&] { inst_raw = g_calls.inst_lookup(raw.renderer, handles[s]); }, &fault)) {
                char msg[192];
                format_fault(msg, "InstanceLookup", fault);
                disable_strands(KILN_CAP_REASON_FAULTED, msg);
                return;
            }
            const auto inst = reinterpret_cast<uintptr_t>(inst_raw);
            if (inst >= kMinUser) {
                uint32_t pose = 0;
                uint8_t bcount = 0;
                if (read_mem(inst + g_cst.inst_pose, &pose) && pose == ei.base_pose &&
                    read_mem(inst + g_cst.inst_views, &si.intended_views) &&
                    read_mem(inst + g_cst.inst_blend_count, &bcount) && bcount <= kMaxBlends &&
                    (!bcount || kvis::seh::copy_in(inst + g_cst.inst_blend_entries, si.blends,
                                                   static_cast<size_t>(bcount) * sizeof(BlendEntry)))) {
                    si.blend_count = bcount;
                    si.views_valid = true;
                }
            }
        }
        ei.slots.push_back(si);
    }

}

void hook_equip_finish(KilnGameSlice* slice, void* scene, void* renderer, void* models, int* makes_budget, int max_makes) {
    if (!g_enabled.load(std::memory_order_acquire) || !slice || !scene || !renderer || !g_world) return;
    if (g_slice_entities.empty() && !g_runtime.active()) return;
    const uint64_t session = g_world->game_world_session(KILN_WORLD_CLIENT);
    if (!session || session != g_local_pos_session) return;

    int64_t step_delta_ns = 0;
    bool have_step_delta = false;
    if (slice->program_ctx && gf::rules::stepDelta::is_resolved()) {
        const auto res = gf::rules::stepDelta::call(g_owner, slice->program_ctx, &step_delta_ns);
        if (res.ok() && step_delta_ns >= 0) have_step_delta = true;
    }

    auto snap = g_routes.snapshot();
    if (snap != g_slice_routes) snap.reset();  // a reload during collection invalidates the old selection
    g_slice_routes.reset();
    const uint32_t local_id = g_local_player.load(std::memory_order_relaxed);
    const double* local_pos = g_have_local_pos ? g_local_pos : nullptr;

    LiveEquipGame game{scene, renderer, models, makes_budget, max_makes};
    std::vector<LogMessage> logs;
    bool want_pose_stage = false;
    {
        std::lock_guard lock(g_rt_mu);
        if (!g_enabled.load(std::memory_order_acquire)) return;
        if (g_live_scene && !still_live_locked(session, scene)) g_runtime.world_gone();
        g_live_session = session;
        g_live_scene = scene;
        g_live_renderer = renderer;
        g_live_models = models;
        g_live_store = read_ptr(reinterpret_cast<uintptr_t>(scene) + g_cst.render_scene_poses);
        if (!g_live_store) return;
        g_runtime.finish_slice(game, snap.get(), session, reinterpret_cast<uintptr_t>(scene), models, slice->step,
                               step_delta_ns, have_step_delta, local_id, local_pos, g_slice_entities, &logs);
        want_pose_stage = g_runtime.pose_stage_wanted();
    }
    g_slice_entities.clear();
    emit_logs(logs);

    if (game.faulted()) {
        char msg[192];
        format_fault(msg, game.fault_name, game.fault);
        disable_strands(KILN_CAP_REASON_FAULTED, msg);
        return;
    }
    if (want_pose_stage) kop::wake_stage();
    if (!g_routes.has_any_sets() && !g_runtime.active()) sync_pre_soon();
}

const kop::StrandHooks kKopHooks{
    &hook_on_sets,        &hook_on_retire,  &hook_pose_stage_wanted, &hook_needs_pose_prepare, &hook_prepare_entity,
    &hook_flush_retiring, &hook_own_poses,  &hook_drawn,             &hook_stage_unhealthy,
};

const kpl::StrandHooks kKplHooks{
    &hook_is_strand_set, &hook_equip_stage_wanted, &hook_equip_begin,
    &hook_equip_match, &hook_equip_collect, &hook_equip_finish, &hook_stage_unhealthy,
};

// ---- Resolution of symbols and constants ----

bool resolve_symbols_and_constants() {
    if (!g_api || !g_api->symbol || !g_api->constant) return false;
    const auto sym = [](const char* name, auto* out) {
        uintptr_t at = 0;
        if (g_api->symbol(ks(name), &at) != KILN_OK || !at) return false;
        std::memcpy(out, &at, sizeof at);
        return true;
    };
    const auto cst = [](const char* name, uint32_t* out) {
        int64_t v = -1;
        if (g_api->constant(ks(name), &v) != KILN_OK || v < 0 || v > 0xffffffffLL) return false;
        *out = static_cast<uint32_t>(v);
        return true;
    };

    const bool syms_ok =
        sym("ownpose/Create", &g_calls.pose_create) && sym("ownpose/Submit", &g_calls.pose_submit) &&
        sym("ownpose/Release", &g_calls.pose_release) && sym("visuals/CreateInstance", &g_calls.inst_create) &&
        sym("visuals/RemoveInstances", &g_calls.inst_remove) && sym("body/InstanceBindPose", &g_calls.inst_bind) &&
        sym("body/InstanceSetTransforms", &g_calls.inst_place) && sym("body/InstanceTeleport", &g_calls.inst_teleport) &&
        sym("body/InstanceSetColor", &g_calls.inst_color) && sym("body/InstanceSetGradient", &g_calls.inst_gradient) &&
        sym("body/InstanceSetBlendShapes", &g_calls.inst_blends) &&
        sym("body/InstanceSetVisibility", &g_calls.inst_visible) && sym("body/InstanceLookup", &g_calls.inst_lookup) &&
        sym("visuals/AcquireModel", &g_calls.model_acquire) && sym("visuals/ReleaseModel", &g_calls.model_release);
    if (!syms_ok) return false;

    const bool csts_ok =
        cst("body/render.instances", &g_cst.render_instances) && cst("body/instance.pose", &g_cst.inst_pose) &&
        cst("body/instance.views", &g_cst.inst_views) && cst("body/instance.blend_count", &g_cst.inst_blend_count) &&
        cst("body/instance.blend_entries", &g_cst.inst_blend_entries) && cst("body/slot.hair", &g_cst.hair_slot) &&
        cst("body/slot.beard", &g_cst.beard_slot) && cst("visuals/scene.models", &g_cst.scene_models) &&
        cst("visuals/model.ready", &g_cst.model_ready) && cst("visuals/model.mesh", &g_cst.model_mesh) &&
        cst("visuals/models.meshes", &g_cst.models_meshes) && cst("visuals/meshes.stride", &g_cst.meshes_stride) &&
        cst("visuals/meshes.entries", &g_cst.meshes_entries) &&
        cst("visuals/meshes.generation", &g_cst.meshes_generation) && cst("visuals/meshes.loads", &g_cst.meshes_loads) &&
        cst("visuals/meshes.waiting", &g_cst.meshes_waiting) && cst("visuals/meshes.error", &g_cst.meshes_error) &&
        cst("anim/render_scene.poses", &g_cst.render_scene_poses) &&
        cst("anim/scene.shard_shift", &g_store_layout.shard_shift) &&
        cst("anim/scene.slot_mask", &g_store_layout.slot_mask) &&
        cst("anim/scene.shard_count", &g_store_layout.shard_count) && cst("anim/scene.shards", &g_store_layout.shards) &&
        cst("anim/scene.shard_size_shift", &g_store_layout.shard_size_shift) &&
        cst("anim/scene.shard_slots", &g_store_layout.shard_slots) &&
        cst("anim/scene.shard_entries", &g_store_layout.shard_entries) &&
        cst("anim/scene.entry_stride", &g_store_layout.entry_stride) &&
        cst("anim/scene.entry_pose", &g_store_layout.entry_pose) && cst("anim/pose.start", &g_store_layout.pose_start) &&
        cst("anim/pose.count", &g_store_layout.pose_count) && cst("anim/scene.locals", &g_store_layout.locals);
    if (!csts_ok) return false;

    if (!cst("anim/scene.matrices", &g_store_layout.matrices)) g_store_layout.matrices = g_store_layout.locals;
    return g_cst.hair_slot < kGameSlots && g_cst.beard_slot < kGameSlots;
}

}  // namespace

void strands_init(const KilnApi* api, KilnOwner owner, HairGradientOverrideFn gradient_override) {
    g_api = api;
    g_owner = owner;
    g_gradient_override = gradient_override;
    g_unloaded.store(false, std::memory_order_release);
    kop::set_strand_hooks(&kKopHooks);
    kpl::set_strand_hooks(&kKplHooks);
}

void strands_ready(const KilnCapsApi* caps, const KilnWorldApi* world, bool own_bones_ok, bool body_places_ok) {
    g_caps = caps;
    g_world = world;
    if (!g_api) return;

    if (g_api->size >= offsetof(KilnApi, side) + sizeof g_api->side && g_api->side && g_api->side() == KILN_SIDE_SERVER) {
        report(KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_WRONG_SIDE, "client drawing only");
        return;
    }
    attach_assets();
    if (caps && kiln_caps_held(caps, ks(kCap))) {
        report(KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_POLICY, "held by the client gate");
        return;
    }
    if (!g_api->feature || !g_api->feature(ks("qualified/visuals.strands"))) {
        report(KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_SYMBOL_MISSING,
               "strand slot probes and instance calls are not verified on this game build");
        return;
    }
    if (!g_api->feature(ks("world.lifecycle"))) {
        report(KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_SYMBOL_MISSING,
               "world.lifecycle is off: Kiln cannot guarantee safe cleanup on world end");
        return;
    }
    if (!own_bones_ok || !body_places_ok) {
        report(KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_SERVICE_MISSING,
               !own_bones_ok ? "visuals.own_bones is unavailable" : "visuals.body_places is unavailable");
        return;
    }
    if (!g_api->feature(ks("qualified/visuals.body_places_blend")) ||
        !g_api->feature(ks("qualified/visuals.creature_model_loading"))) {
        report(KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_SYMBOL_MISSING,
               "need verified blend-shape list and model-loading readiness on this game build");
        return;
    }
    if (!world || world->header.size < offsetof(KilnWorldApi, game_world_session) + sizeof world->game_world_session ||
        !world->game_world_session || !world->game_program_wrap || !world->game_program_unwrap ||
        !world->game_wrap_info || !g_api->subscribe_world_tick || !g_api->unsubscribe || !g_api->post_world) {
        report(KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_SERVICE_MISSING,
               "kiln.world or client tick/wrap APIs required for independent cleanup are unavailable");
        return;
    }
    if (!resolve_symbols_and_constants()) {
        report(KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_SYMBOL_MISSING,
               "one or more strand pose or instance symbols/offsets did not resolve");
        return;
    }

    g_client = static_cast<const KilnClientApi*>(g_api->service(ks(KILN_CLIENT_SERVICE), KILN_CLIENT_VERSION));
    g_enabled.store(true, std::memory_order_release);
    report(KILN_CAP_AVAILABLE, KILN_CAP_REASON_NONE,
           "world strand-solved companion models in equipment slots and placed parts");

    if (g_routes.has_any_sets()) {
        sync_pre_soon();
    }
}

void strands_retire(KilnOwner owner) { hook_on_retire(owner); }

void strands_unload() {
    // The hooks are immutable functions in this DLL. A mod can still be inside Drawn.
    // Close admission atomically and let each running stage own its slice until it returns.
    g_unloaded.store(true, std::memory_order_release);
    g_enabled.store(false, std::memory_order_release);

    KilnHandle sub = 0;
    {
        std::lock_guard lock(g_pre_mu);
        sub = g_pre_sub;
        g_pre_armed.store(false, std::memory_order_release);
        g_pre_sub = 0;
        g_pre_posted = false;
    }
    if (sub && g_api && g_api->unsubscribe) (void)g_api->unsubscribe(sub);

    const bool on_client = g_api && g_api->on_world_thread && g_api->on_world_thread(KILN_WORLD_CLIENT);
    const uint64_t session =
        on_client && g_world && g_world->game_world_session ? g_world->game_world_session(KILN_WORLD_CLIENT) : 0;
    {
        std::lock_guard lock(g_rt_mu);
        if (on_client && session && session == g_live_session && g_live_scene && g_live_renderer) {
            run_emergency_recover_locked(session);
        } else {
            g_runtime.world_gone();
            g_live_session = 0;
            g_live_scene = nullptr;
            g_live_renderer = nullptr;
            g_live_models = nullptr;
        }
    }
    g_routes.clear();
    g_requested_resources.store(false, std::memory_order_release);
    g_figure_routes_hook.store(nullptr, std::memory_order_release);
}

bool strands_available() { return g_enabled.load(std::memory_order_acquire); }

void set_figure_routes_hook(FigureRoutesHook fn) { g_figure_routes_hook.store(fn, std::memory_order_release); }

std::shared_ptr<const RouteSnapshot> route_snapshot() { return g_routes.snapshot(); }

bool has_any_strand_sets() { return g_routes.has_any_sets(); }

bool has_strand_routes() { return g_routes.has_routes(); }

void refresh_routes_if_dirty() {
    if (g_unloaded.load(std::memory_order_acquire)) return;
    if (!g_routes.has_any_sets()) return;
    bool want = g_routes.dirty();
    if (!want && g_assets_internal) {
        const uint64_t gen = assets_resource_generation();
        if (gen != g_assets_gen_seen.load(std::memory_order_acquire)) want = true;
    }
    if (want) rebuild_routes_now();
}

bool is_strand_set_any(uint32_t set) { return kop::is_strand_set(set) || g_routes.is_strand_set(set); }

}  // namespace kss
