// SPDX-License-Identifier: MIT
// gate: binder visuals (strand-solved companion models on the character preview figures in inventory, tinting, barber and character creator: before and after preview.update, optional observe tap on preview.update.hairGradient, client drawing only)
// gate: raw-function ownpose/{Create,Submit,Release}, visuals/{CreateInstance,RemoveInstances,AcquireModel,ReleaseModel} and body/Instance* called on the preview update thread where the preview RenderScene is writable, plus fault-site symbol lookup for kiln.log
//
// Game side of strand_figure_core.h (capability row visuals.strands_figure).
// Never writes the game's preview slot arrays or options; only reads them.
// Costs nothing while no bone set with strands is loaded (no preview/Update subscription, no preview_subject mark).
// Each live preview owns an isolated scene-local kss::Runtime; world and figure never share solver state, and updating
// one preview never touches another preview's scene. Any fault disables ONLY visuals.strands_figure and leaves figures
// on the game's rest models.
#include "strand_figure.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "body_places.h"
#include "body_places_core.h"
#include "bone_layer_core.h"
#include "bone_run.h"
#include "game_functions/preview.g.h"
#include "game_functions/visuals.g.h"
#ifdef _WIN32
#include "kiln_call_site.hpp"
#endif
#include "own_pose_core.h"
#include "preview_parts.h"
#include "preview_shape.h"
#include "preview_subject.h"
#include "seh.h"
#include "services/kiln_character_editor.h"
#include "strand_figure_core.h"
#include "strand_motion_core.h"
#include "strand_slots.h"
#include "strand_slots_core.h"

namespace gf = kiln::gate::functions;

namespace ksf {

static_assert(kFigureEntity == kpl::kPreviewCharacter, "kFigureEntity must match kpl::kPreviewCharacter");

namespace {

constexpr const char* kCap = "visuals.strands_figure";
// kiln-game-value: not a game value: Win64 null-guard page floor
constexpr uintptr_t kMinUser = 0x10000;
// kiln-game-value: not a game value: buffer room for preview options copy (matches preview_parts.cpp kMaxOptions)
constexpr uint32_t kMaxOptions = 0x1000;
// kiln-game-value: not a game value: Gate visits lower priorities last in BEFORE and taps, first in AFTER
constexpr int32_t kUpdatePriority = 100;
// kiln-game-value: not a game value: creation budget per preview update (matches body_places.cpp kMakesPerStep)
constexpr int kMakesPerUpdate = 4;
// kiln-game-value: not a game value: bitmask of all render views (same value as body_places_core.h kAllHidden)
constexpr uint32_t kAllViewsMask = 0xffffffffu;

const KilnApi* g_api = nullptr;
KilnOwner g_owner = 0;
const KilnCapsApi* g_caps = nullptr;
uintptr_t g_game_from = 0, g_game_to = 0;

std::atomic<bool> g_enabled{false};
std::atomic<bool> g_draw_on{false};
std::atomic<bool> g_unloaded{false};
std::atomic<bool> g_has_live{false};
std::atomic<bool> g_grad_tap_faulted{false};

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

struct PreviewLayout {
    uint32_t scene = 0;
    uint32_t graph = 0;
    uint32_t locals = 0;
    uint32_t count = 0;
    uint32_t pose = 0;
    uint32_t models = 0;
    uint32_t handles = 0;
    uint32_t stride = 0;
    uint32_t gradients = 0;
    uint32_t opt_valid = 0;
    uint32_t opt_hide = 0;
    uint32_t opt_blend = 0;
    uint32_t opt_hair_color = 0;
    uint32_t opt_beard_color = 0;
    uint32_t opt_turn = 0;
    uint32_t opt_stride = 0;
    uint32_t opt_color[3]{};
    uint32_t opt_colored = 0;
} g_at;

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
using Figures = std::map<uintptr_t, std::unique_ptr<FigureManager>>;
Figures& g_figures = *new Figures();
std::atomic<uint64_t> g_set_generation{0};
std::mutex g_fig_mu;  // protects g_figures; lock order: g_arm_mu -> g_fig_mu (never taken in reverse)

std::mutex g_arm_mu;  // protects subscriptions below
gf::Subscription& g_update_before = *new gf::Subscription();
gf::Subscription& g_update_after = *new gf::Subscription();
gf::Subscription& g_grad_tap = *new gf::Subscription();
bool g_subject_used = false;
bool g_said = false;

struct ActiveCall {
    bool active = false;
    const void* preview = nullptr;
    void* scene = nullptr;
    void* renderer = nullptr;
    uintptr_t pose_store = 0;
    void* models = nullptr;
    BeforeToken token{};
    uint32_t blend_mask = 0;
    uint32_t hair_color = 0;
    uint32_t beard_color = 0;
    float turn_rad = 0.0f;
    bool slot_colored[kss::kGameSlots]{};
    uint32_t slot_colors[kss::kGameSlots][3]{};
    bool have_tap_hair_grad = false;
    uint32_t tap_hair_grad = 0;
    bool have_tap_beard_grad = false;
    uint32_t tap_beard_grad = 0;
    alignas(16) uint8_t options[kMaxOptions]{};
};
thread_local ActiveCall t_call{};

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

uint32_t read_u32_buf(const uint8_t* p) {
    uint32_t v = 0;
    std::memcpy(&v, p, sizeof v);
    return v;
}

int64_t steady_now_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(kbr::Clock::now().time_since_epoch()).count();
}

void disable_figure(uint32_t reason, const char* why) {
    g_draw_on.store(false, std::memory_order_release);
    if (!g_enabled.exchange(false, std::memory_order_acq_rel)) return;
    logf(KILN_LOG_WARN, "strands: character preview figures are off here: %s (showing rest models)", why);
    report(KILN_CAP_UNAVAILABLE, reason, why);
}

void emit_logs(const std::vector<kss::LogMessage>& logs) {
    for (const kss::LogMessage& m : logs) {
        logf(m.is_warn ? KILN_LOG_WARN : KILN_LOG_INFO, "%s", m.text.c_str());
    }
}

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

uint32_t lookup_gradient(const void* gradients, uint32_t color_id) {
    if (!gradients || !color_id || !gf::visuals::gradientLookup::is_resolved()) return 0;
    const auto r = gf::visuals::gradientLookup::call(g_owner, gradients, color_id);
    return r.ok() ? r.value : 0u;
}

Subject subject_of(const kpw::Subject& sub, const kpp::PartsMeta& meta) {
    Subject s{};
    switch (sub.kind) {
        case kpw::Kind::Barber:
            s.mode = SubjectMode::Barber;
            break;
        case kpw::Kind::Creator:
            s.mode = SubjectMode::Creator;
            s.creator_slot = sub.slot;
            break;
        case kpw::Kind::Selection:
            s.mode = SubjectMode::Selection;
            s.creator_slot = sub.slot;
            break;
        default:
            s.mode = SubjectMode::None;
            break;
    }
    s.link_generation = kpw::current_round();
    s.figure_generation = meta.active ? meta.revision : 0u;
    s.list_sequence = meta.active ? meta.list_sequence : 0u;
    return s;
}

// ---- SEH-guarded game adapter for one live preview update (preview update thread only) ----

struct LiveFigureGame {
    const void* preview = nullptr;
    void* scene = nullptr;
    void* renderer = nullptr;
    void* models = nullptr;
    int32_t save_slot = kop::kFigure;  // whose bone shapes: a character of the main menu's list, else the one figure's
    int makes = 0;
    const char* fault_name = nullptr;
    kvis::seh::Fault fault{};

    bool faulted() const { return fault_name != nullptr || g_unloaded.load(std::memory_order_acquire); }

    template <class F>
    bool call(const char* name, F&& fn) {
        if (faulted()) return false;
        if (!kvis::seh::guarded(fn, &fault)) {
            fault_name = name;
            return false;
        }
        return true;
    }

    uint32_t create_pose(const kop::Uuid& skel, const kop::Uuid& cloth) {
        if (!scene || fault_name) return 0;
        uint32_t h = 0;
        (void)call("PoseCreate", [&] { h = g_calls.pose_create(scene, &skel, &cloth); });
        return h;
    }

    void submit_pose(uint32_t pose, const kop::Joint* data, uint32_t count) {
        if (!scene || !pose || !data || !count) return;
        const Span sp{data, count};
        (void)call("PoseSubmit", [&] { g_calls.pose_submit(scene, pose, &sp); });
    }

    void release_pose(uint32_t pose) {
        if (!scene || !pose) return;
        (void)call("PoseRelease", [&] { g_calls.pose_release(scene, pose); });
    }

    bool find_pose_record(uint32_t pose, kbl::PoseRecord* out) {
        if (!scene || !pose || !out || fault_name) return false;
        bool ok = false;
        if (!call("find_pose", [&] {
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

    void publish_pose_thickness(uint32_t, uint32_t pose, uint32_t total_joints, const uint16_t* own_parents,
                                const uint8_t* own_flags, std::shared_ptr<const void> set_file, uint64_t) {
        if (!preview || !pose) return;
        kbl::PoseRecord rec{};
        if (!find_pose_record(pose, &rec) || rec.joints != total_joints || !rec.locals) return;
        kps::publish_preview_pose_thickness(preview, pose, reinterpret_cast<uintptr_t>(rec.locals), total_joints,
                                            own_parents, own_flags, std::move(set_file));
    }

    void unpublish_pose_thickness(uint32_t pose) {
        if (preview && pose) kps::clear_preview_pose_thickness(preview, pose);
    }

    void unpublish_all_thickness() {
        if (preview) kps::clear_preview_pose_thickness(preview, 0);
    }

    // Never query the world's entity clips/turns table for a preview figure (LOOK.md §3 / C-figures.md #3). Its bone shapes are a
    // list of the preview's own.
    void build_own_rest(uint32_t, const kop::Set& set, const kop::Joint* game_102, const kop::Joint* own_rest, int64_t,
                        std::vector<kop::Joint>& out) {
        kop::build_for_preview(save_slot, set, game_102, own_rest, out);
    }
    bool entity_sizes(uint32_t, kbl::Sizes* out) { return kps::preview_sizes(preview, out); }
    bool player_parents(uint16_t out[kop::kGameJoints]) { return kop::copy_player_parents(out); }
    std::vector<kop::ShapeRow> shapes(uint32_t, uint32_t set) { return kop::preview_shapes_of(save_slot, set); }
    float spring_strength(uint32_t set) { return kop::spring_strength(set); }
    uint32_t spring_tunings(uint32_t set, uint32_t known, std::vector<kop::TuningRow>& out) { return kop::spring_tunings(set, known, out); }

    bool entity_thickness(uint32_t, float out[kop::kGameJoints]) { return kps::preview_thickness(preview, out); }

    const void* acquire_model(const kpl::Guid& g) {
        if (!models || fault_name) return nullptr;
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

    bool may_make() const { return !fault_name && makes < kMakesPerUpdate; }

    uint32_t create_instance(const kpl::Guid& g, const void* tf) {
        if (!renderer || !tf || fault_name) return 0;
        ++makes;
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

    bool instance_has_views(uint32_t h, uint32_t expected) {
        if (!renderer || !h) return false;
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

    void set_blends(uint32_t h, const kss::BlendEntry* entries, uint32_t count) {
        if (!renderer || !h || count > kss::kMaxBlends) return;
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
    void world_wind(float out[3]) const { out[0] = out[1] = out[2] = 0.0f; }
};

// ---- Gate callbacks (preview update thread only) ----

void sync_hooks();

bool has_live_locked() {
    for (const auto& [id, manager] : g_figures)
        if (!manager || manager->has_live_resources()) return true;
    return false;
}

// A renderer call may synchronously retire a set. Keep only a busy marker in
// the table while this thread owns the preview, so retirement never waits for it.
template <class Visit>
void visit_figure(uintptr_t preview, Visit visit) {
    std::unique_ptr<FigureManager> manager;
    {
        std::lock_guard lock(g_fig_mu);
        if (g_unloaded.load(std::memory_order_acquire)) return;
        auto [it, fresh] = g_figures.try_emplace(preview);
        if (fresh) manager = std::make_unique<FigureManager>(static_cast<int64_t>(kbr::kSliceTime.count()));
        else manager = std::move(it->second);
        if (!manager) return;
    }
    visit(*manager);
    {
        std::lock_guard lock(g_fig_mu);
        if (g_unloaded.load(std::memory_order_acquire)) return;
        if (manager->preview_count()) g_figures[preview] = std::move(manager);
        else g_figures.erase(preview);
        g_has_live.store(has_live_locked(), std::memory_order_release);
    }
    if (!g_draw_on.load(std::memory_order_acquire) && !g_has_live.load(std::memory_order_acquire)) sync_hooks();
}

void on_update_disabled(KilnHandle) {
    disable_figure(KILN_CAP_REASON_FAULTED, "the preview/Update link faulted");
}

void on_grad_tap_disabled(KilnHandle) { g_grad_tap_faulted.store(true, std::memory_order_release); }

void on_subject_lost() {
    disable_figure(KILN_CAP_REASON_FAULTED, "the preview subject marker link faulted");
}

void on_hair_gradient_tap(const gf::preview::update::tap_hairGradient::Event& ev) {
    if (!t_call.active || ev.context != t_call.preview || g_grad_tap_faulted.load(std::memory_order_relaxed)) return;
    if (ev.slot == g_cst.hair_slot) {
        t_call.tap_hair_grad = ev.texture;
        t_call.have_tap_hair_grad = true;
    } else if (ev.slot == g_cst.beard_slot) {
        t_call.tap_beard_grad = ev.texture;
        t_call.have_tap_beard_grad = true;
    }
}

void on_update_before(gf::preview::update::BeforeEvent& ev) {
    t_call.active = false;
    t_call.have_tap_hair_grad = false;
    t_call.have_tap_beard_grad = false;
    if (g_unloaded.load(std::memory_order_acquire) || !ev.preview || !ev.options) return;
    const bool in_game = ev.caller() >= g_game_from && ev.caller() < g_game_to;

    const bool draw_on = g_draw_on.load(std::memory_order_acquire);
    if (!draw_on && !g_has_live.load(std::memory_order_acquire)) return;

    const auto preview_addr = reinterpret_cast<uintptr_t>(ev.preview);
    const auto options_addr = reinterpret_cast<uintptr_t>(ev.options);

    uint8_t valid = 0;
    if (!read_mem(options_addr + g_at.opt_valid, &valid)) return;

    bool marked = false;
    kpw::Subject sub{};
    KilnCharEditorState state{};
    kpp::PartsMeta meta{};
    bool effective_enabled = draw_on;
    if (valid && effective_enabled) {
        if (!kvis::seh::copy_in(options_addr, t_call.options, static_cast<size_t>(g_at.opt_valid) + 1u)) {
            effective_enabled = false;
        } else {
            bool fault = false;
            const bool shown = kpw::shows(t_call.options, &sub, &state, &fault);
            if (fault) {
                disable_figure(KILN_CAP_REASON_FAULTED, "reading the preview subject marker faulted");
                effective_enabled = false;
                marked = false;
            } else if (shown && (in_game || sub.kind == kpw::Kind::Own)) {
                // Accept game previews and local Ui.CreateCharacterPreview (caller outside game image with valid Own mark).
                // Ui.CreateEntityPreview is unmarked and skipped without touching FigureManager.
                marked = true;
                meta = kpp::parts_meta(sub, state);
            }
        }
    }
    if (!marked) {
        std::lock_guard lock(g_fig_mu);
        if (!g_figures.count(preview_addr)) return;
    }

    void* scene = reinterpret_cast<void*>(read_ptr(preview_addr + g_at.scene));
    void* renderer = scene ? reinterpret_cast<void*>(read_ptr(reinterpret_cast<uintptr_t>(scene) + g_cst.render_instances))
                           : nullptr;
    const uintptr_t pose_store = scene ? read_ptr(reinterpret_cast<uintptr_t>(scene) + g_cst.render_scene_poses) : 0;
    void* models =
        renderer ? reinterpret_cast<void*>(read_ptr(reinterpret_cast<uintptr_t>(renderer) + g_cst.scene_models)) : nullptr;

    BeforeInput bi{};
    bi.preview = preview_addr;
    bi.scene = pose_store ? reinterpret_cast<uintptr_t>(scene) : 0u;
    bi.renderer = pose_store ? reinterpret_cast<uintptr_t>(renderer) : 0u;
    bi.pose_store = pose_store;
    bi.models_mgr = models;
    bi.valid = (valid != 0);
    bi.enabled = effective_enabled;
    bi.marked_subject = marked;
    bi.subject = marked ? subject_of(sub, meta) : Subject{};

    LiveFigureGame game{ev.preview, scene, renderer, models};
    BeforeToken tok{};
    visit_figure(preview_addr, [&](FigureManager& manager) { tok = manager.on_before(game, bi); });
    if (g_unloaded.load(std::memory_order_acquire)) return;
    if (game.fault_name) {
        char msg[192];
        format_fault(msg, game.fault_name, game.fault);
        disable_figure(KILN_CAP_REASON_FAULTED, msg);
        sync_hooks();
        return;
    }
    if (!tok.accept) return;

    t_call.active = true;
    t_call.preview = ev.preview;
    t_call.scene = scene;
    t_call.renderer = renderer;
    t_call.pose_store = pose_store;
    t_call.models = models;
    t_call.token = tok;
    t_call.blend_mask = read_u32_buf(t_call.options + g_at.opt_blend);
    t_call.hair_color = read_u32_buf(t_call.options + g_at.opt_hair_color);
    t_call.beard_color = read_u32_buf(t_call.options + g_at.opt_beard_color);
    std::memcpy(&t_call.turn_rad, t_call.options + g_at.opt_turn, sizeof t_call.turn_rad);
    for (uint32_t s = 0; s < kss::kGameSlots; ++s) {
        const uint8_t* rec = t_call.options + static_cast<size_t>(s) * g_at.opt_stride;
        t_call.slot_colored[s] = (rec[g_at.opt_colored] != 0);
        for (int c = 0; c < 3; ++c) t_call.slot_colors[s][c] = read_u32_buf(rec + g_at.opt_color[c]);
    }
}

void on_update_after(gf::preview::update::AfterEvent& ev) {
    if (!t_call.active || t_call.preview != ev.preview) {
        t_call.active = false;
        return;
    }
    t_call.active = false;

    if (ev.cancelled() || g_unloaded.load(std::memory_order_acquire)) return;
    if (!ev.unwinding() && g_draw_on.load(std::memory_order_acquire)) kss::refresh_routes_if_dirty();
    const uint64_t generation = g_set_generation.load(std::memory_order_acquire);
    const auto snap = kss::route_snapshot();
    const bool has_routes = snap && !snap->routes.empty();

    const auto preview_addr = reinterpret_cast<uintptr_t>(ev.preview);
    void* scene = reinterpret_cast<void*>(read_ptr(preview_addr + g_at.scene));
    void* renderer = scene ? reinterpret_cast<void*>(read_ptr(reinterpret_cast<uintptr_t>(scene) + g_cst.render_instances))
                           : nullptr;
    const uintptr_t pose_store = scene ? read_ptr(reinterpret_cast<uintptr_t>(scene) + g_cst.render_scene_poses) : 0;
    void* models =
        renderer ? reinterpret_cast<void*>(read_ptr(reinterpret_cast<uintptr_t>(renderer) + g_cst.scene_models)) : nullptr;

    const Subject& subject = t_call.token.subject;
    LiveFigureGame game{ev.preview, scene, renderer, models,
                        subject.mode == SubjectMode::Selection ? int32_t{subject.creator_slot} : kop::kFigure};
    AfterInput ai{};
    ai.token = t_call.token;
    ai.unwinding = ev.unwinding();
    ai.now_ns = ev.nowNs;
    ai.elapsed_ns = ev.elapsedNs;
    ai.blend_mask = t_call.blend_mask;
    ai.turn_rad = t_call.turn_rad;

    const bool same_scene = (scene == t_call.scene && renderer == t_call.renderer && pose_store == t_call.pose_store &&
                             models == t_call.models && scene != nullptr && renderer != nullptr && pose_store != 0);
    ai.scene_changed = !same_scene;
    ai.live_models = models;
    kpw::Subject sub{};
    KilnCharEditorState state{};
    bool faulted = false;
    ai.subject_still_current = same_scene && !ai.unwinding && g_draw_on.load(std::memory_order_acquire) &&
                               kpw::shows(t_call.options, &sub, &state, &faulted) &&
                               subject_of(sub, kpp::parts_meta(sub, state)) == ai.token.subject;
    if (faulted) disable_figure(KILN_CAP_REASON_FAULTED, "reading the preview subject marker faulted");
    const bool read_figure = ai.subject_still_current;
    const uintptr_t graph = read_figure ? read_ptr(preview_addr + g_at.graph) : 0;
    uint32_t base_pose = 0;
    if (read_figure) (void)read_mem(preview_addr + g_at.pose, &base_pose);
    ai.has_graph = (graph != 0);
    ai.base_pose = same_scene ? base_pose : 0u;

    if (ai.has_graph && ai.base_pose != 0) {
        const uintptr_t finished_ptr = read_ptr(preview_addr + g_at.locals);
        uint64_t finished_count = 0;
        if (finished_ptr >= kMinUser && read_mem(preview_addr + g_at.count, &finished_count) &&
            finished_count == kop::kGameJoints &&
            kvis::seh::copy_in(finished_ptr, ai.finished_102, sizeof ai.finished_102)) {
            ai.has_finished_102 = true;
        }
    }

    const bool tracked_live = g_has_live.load(std::memory_order_acquire);
    if (same_scene && ai.has_graph && ai.base_pose != 0 && (has_routes || tracked_live)) {
        const void* gradients = reinterpret_cast<const void*>(read_ptr(preview_addr + g_at.gradients));
        uint32_t hair_grad = 0;
        bool hair_grad_resolved = false;
        uint32_t beard_grad = 0;
        bool beard_grad_resolved = false;

        for (uint32_t s = 0; s < kss::kGameSlots; ++s) {
            uint8_t model_bytes[16]{};
            uint32_t handle = 0;
            if (!kvis::seh::copy_in(preview_addr + g_at.models + static_cast<size_t>(s) * g_at.stride, model_bytes, 16) ||
                !read_mem(preview_addr + g_at.handles + static_cast<size_t>(s) * g_at.stride, &handle)) {
                ai.subject_still_current = false;
                break;
            }
            const kpl::Guid model = kpl::Guid::of(model_bytes);
            const bool matched = has_routes && handle != 0 && !model.zero() && snap->find(model) != nullptr;
            if (!matched && !tracked_live) continue;

            kss::SlotInput si{};
            si.key = {kss::SlotKind::GameSlot, s};
            si.source_model = model;
            si.orig_handle = handle;
            si.has_colors = t_call.slot_colored[s];
            si.colors[0] = t_call.slot_colors[s][0];
            si.colors[1] = t_call.slot_colors[s][1];
            si.colors[2] = t_call.slot_colors[s][2];

            if (matched) {
                if (s == g_cst.hair_slot) {
                    if (t_call.have_tap_hair_grad) {
                        si.gradient = t_call.tap_hair_grad;
                    } else {
                        if (!hair_grad_resolved) {
                            hair_grad = lookup_gradient(gradients, t_call.hair_color);
                            hair_grad_resolved = true;
                        }
                        si.gradient = hair_grad;
                    }
                } else if (s == g_cst.beard_slot) {
                    if (t_call.have_tap_beard_grad) {
                        si.gradient = t_call.tap_beard_grad;
                    } else {
                        if (!beard_grad_resolved) {
                            beard_grad = lookup_gradient(gradients, t_call.beard_color);
                            beard_grad_resolved = true;
                        }
                        si.gradient = beard_grad;
                    }
                }

                void* inst_raw = nullptr;
                kvis::seh::Fault fault{};
                if (!kvis::seh::guarded([&] { inst_raw = g_calls.inst_lookup(renderer, handle); }, &fault)) {
                    char msg[192];
                    format_fault(msg, "InstanceLookup", fault);
                    disable_figure(KILN_CAP_REASON_FAULTED, msg);
                    return;
                }
                const auto inst = reinterpret_cast<uintptr_t>(inst_raw);
                if (inst >= kMinUser) {
                    uint32_t pose = 0;
                    uint8_t bcount = 0;
                    if (read_mem(inst + g_cst.inst_pose, &pose) && pose == ai.base_pose &&
                        read_mem(inst + g_cst.inst_views, &si.intended_views) &&
                        read_mem(inst + g_cst.inst_blend_count, &bcount) && bcount <= kss::kMaxBlends &&
                        (!bcount || kvis::seh::copy_in(inst + g_cst.inst_blend_entries, si.blends,
                                                       static_cast<size_t>(bcount) * sizeof(kss::BlendEntry)))) {
                        si.blend_count = bcount;
                        si.views_valid = true;
                    }
                }
            }
            ai.slots.push_back(si);
        }

        // Placed parts drawn on this preview by body_places::preview_step (shares the same scene-local strand pose).
        std::vector<kpl::PreviewPlacedRef> placed;
        kpl::preview_placed_drawn(ev.preview, renderer, placed);
        for (const kpl::PreviewPlacedRef& d : placed) {
            if (!d.handle) continue;
            const kpl::Guid model = kpl::Guid::of(d.model);
            const bool matched = has_routes && !model.zero() && snap->find(model) != nullptr;
            if (!matched && !tracked_live) continue;
            kss::SlotInput si{};
            si.key = {kss::SlotKind::PlacedPart, d.place};
            si.source_model = model;
            si.orig_handle = d.handle;
            si.has_colors = true;
            si.colors[0] = d.color[0];
            si.colors[1] = d.color[1];
            si.colors[2] = d.color[2];
            si.gradient = d.gradient;
            if (d.visible >= 0) {
                si.intended_views = d.visible ? kAllViewsMask : 0u;
                si.views_valid = true;
            }
            ai.slots.push_back(si);
        }
    }

    std::vector<kss::LogMessage> logs;
    const auto current = [&] {
        return g_draw_on.load(std::memory_order_acquire) &&
               generation == g_set_generation.load(std::memory_order_acquire);
    };
    visit_figure(preview_addr, [&](FigureManager& manager) {
        ai.subject_still_current &= current();
        manager.on_after(game, snap.get(), ai, &logs);
        if (ai.subject_still_current && !current() && !game.faulted()) {
            // Revoked inside a game call. Withdraw this handoff before returning to the renderer.
            ai.subject_still_current = false;
            manager.on_after(game, nullptr, ai);
        }
    });
    if (g_unloaded.load(std::memory_order_acquire)) return;
    emit_logs(logs);

    if (game.fault_name) {
        char msg[192];
        format_fault(msg, game.fault_name, game.fault);
        disable_figure(KILN_CAP_REASON_FAULTED, msg);
        sync_hooks();
    }
}

// ---- Lazy hook arming ----

void disarm_all_locked() {
    g_draw_on.store(false, std::memory_order_release);
    if (g_subject_used) {
        (void)kpw::use(kpw::kStrands, false, nullptr);
        g_subject_used = false;
    }
    g_grad_tap.reset();
    g_update_before.reset();
    g_update_after.reset();
}

void sync_hooks() {
    if (g_unloaded.load(std::memory_order_acquire)) return;
    std::lock_guard arm(g_arm_mu);
    if (g_unloaded.load(std::memory_order_acquire)) return;

    const bool can_draw = g_enabled.load(std::memory_order_acquire) && kss::has_any_strand_sets();
    bool has_live = false;
    {
        std::lock_guard lock(g_fig_mu);
        has_live = has_live_locked();
        if (!can_draw && !has_live) g_figures.clear();
        g_has_live.store(has_live, std::memory_order_release);
    }

    if (can_draw) {
        if (!g_update_after) {
            g_update_after = gf::preview::update::after<&on_update_after>(
                g_owner, kUpdatePriority, 0, "visuals/StrandFigureUpdated", &on_update_disabled);
        }
        if (!g_update_before) {
            g_update_before = gf::preview::update::before<&on_update_before>(
                g_owner, -kUpdatePriority, 0, "visuals/StrandFigureUpdate", &on_update_disabled);
        }
        if (!g_grad_tap && !g_grad_tap_faulted.load(std::memory_order_acquire) &&
            gf::preview::update::tap_hairGradient::is_resolved()) {
            g_grad_tap = gf::preview::update::tap_hairGradient::observe<&on_hair_gradient_tap>(
                g_owner, -kUpdatePriority, 0, "visuals/StrandFigureGradient", &on_grad_tap_disabled);
        }
        if (!g_subject_used) {
            if (kpw::use(kpw::kStrands, true, &on_subject_lost) == KILN_OK) g_subject_used = true;
        }
        if (!g_update_after || !g_update_before || !g_subject_used) {
            disarm_all_locked();
            disable_figure(KILN_CAP_REASON_FAULTED, "the preview/Update links could not be armed");
            return;
        }
        g_draw_on.store(true, std::memory_order_release);
        if (!g_said) {
            g_said = true;
            logf(KILN_LOG_INFO, "strands: character preview figures show strand-solved companion models here");
        }
        return;
    }

    // Keep the pair through an in-flight Update, then disarm as soon as the last preview drains.
    g_draw_on.store(false, std::memory_order_release);
    if (g_subject_used) {
        (void)kpw::use(kpw::kStrands, false, nullptr);
        g_subject_used = false;
    }
    g_grad_tap.reset();
    if (!has_live) {
        g_update_after.reset();
        g_update_before.reset();
    } else if (!g_update_before) {
        g_update_before = gf::preview::update::before<&on_update_before>(
            g_owner, kUpdatePriority, 0, "visuals/StrandFigureCleanup", &on_update_disabled);
    }
}

void on_routes_changed() {
    if (g_unloaded.load(std::memory_order_acquire)) return;
    g_set_generation.fetch_add(1, std::memory_order_acq_rel);
    {
        std::lock_guard lock(g_fig_mu);
        for (auto& [id, manager] : g_figures)
            if (manager) manager->try_again();
    }
    sync_hooks();
}

// Replaces the preview zero at body_places.cpp::Live::pose_for: returns the figure's base pose for strand-set REST
// placed parts so body_places draws the REST model and strand_figure swaps in the companion on the shared strand pose.
uint32_t hook_preview_pose_for(const void*, uint32_t set, uint32_t base_pose) {
    // preview_parts has its own qualification. Its REST model needs only the
    // existing base pose, including when the finished-joints probe is absent.
    if (g_unloaded.load(std::memory_order_acquire) || !base_pose || !set) return 0;
    return kss::is_strand_set_any(set) ? base_pose : 0u;
}

const kpl::FigureStrandHooks kFigureHooks{&hook_preview_pose_for};

// ---- Symbol & constant resolution ----

bool resolve_symbols_and_constants() {
    if (!g_api || !g_api->symbol || !g_api->constant) return false;
    bool ok = true;
    const auto sym = [&](const char* name, auto* out) {
        uintptr_t at = 0;
        if (g_api->symbol(ks(name), &at) != KILN_OK || !at) {
            ok = false;
            return false;
        }
        std::memcpy(out, &at, sizeof at);
        return true;
    };
    const auto number = [&](const char* name) -> int32_t {
        int64_t v = 0;
        if (g_api->constant(ks(name), &v) != KILN_OK || v < INT32_MIN || v > INT32_MAX) {
            ok = false;
            return 0;
        }
        return static_cast<int32_t>(v);
    };
    const auto cst = [&](const char* name) -> uint32_t {
        const int32_t v = number(name);
        if (v < 0) {
            ok = false;
            return 0;
        }
        return static_cast<uint32_t>(v);
    };
    const auto one_byte = [&](const char* name) -> int32_t {
        const uint32_t v = cst(name);
        if (v > 0xffu) {
            ok = false;
            return 0;
        }
        return static_cast<int32_t>(static_cast<int8_t>(static_cast<uint8_t>(v)));
    };
    const auto sum = [&](int32_t a, int32_t b) -> uint32_t {
        const int64_t s = static_cast<int64_t>(a) + static_cast<int64_t>(b);
        if (s < 0 || s > UINT32_MAX) {
            ok = false;
            return 0;
        }
        return static_cast<uint32_t>(s);
    };

    if (!sym("ownpose/Create", &g_calls.pose_create) || !sym("ownpose/Submit", &g_calls.pose_submit) ||
        !sym("ownpose/Release", &g_calls.pose_release) || !sym("visuals/CreateInstance", &g_calls.inst_create) ||
        !sym("visuals/RemoveInstances", &g_calls.inst_remove) || !sym("body/InstanceBindPose", &g_calls.inst_bind) ||
        !sym("body/InstanceSetTransforms", &g_calls.inst_place) || !sym("body/InstanceTeleport", &g_calls.inst_teleport) ||
        !sym("body/InstanceSetColor", &g_calls.inst_color) || !sym("body/InstanceSetGradient", &g_calls.inst_gradient) ||
        !sym("body/InstanceSetBlendShapes", &g_calls.inst_blends) ||
        !sym("body/InstanceSetVisibility", &g_calls.inst_visible) || !sym("body/InstanceLookup", &g_calls.inst_lookup) ||
        !sym("visuals/AcquireModel", &g_calls.model_acquire) || !sym("visuals/ReleaseModel", &g_calls.model_release))
        return false;

    PreviewLayout a{};
    a.scene = cst("preview/figure.scene");
    a.graph = cst("preview/figure.graph");
    a.locals = cst("preview/figure.locals");
    a.count = cst("preview/figure.count");
    a.pose = cst("preview/figure.pose");
    const int32_t slots_cursor = number("preview/figure.slots");
    a.models = sum(slots_cursor, one_byte("preview/figure.slot_guid"));
    a.handles = sum(slots_cursor, one_byte("preview/figure.slot_handle"));
    a.stride = cst("preview/figure.slot_stride");
    a.gradients = cst("preview/update.gradients");
    a.opt_valid = cst("preview/options.valid");
    const int32_t opt_base = number("preview/update.options");
    a.opt_hide = sum(number("preview/update.hide"), -opt_base);
    a.opt_blend = sum(number("preview/update.blend"), -opt_base);
    a.opt_hair_color = sum(number("preview/update.hair_color"), -opt_base);
    a.opt_beard_color = sum(number("preview/update.beard_color"), -opt_base);
    a.opt_turn = sum(number("preview/update.turn"), -opt_base);

    const uint32_t sel_count = cst("preview/selection.count");
    a.opt_stride = cst("preview/prefix.stride");
    const int32_t pbase = number("preview/prefix.base");
    if (pbase < 0) ok = false;
    a.opt_color[0] = sum(pbase, one_byte("preview/prefix.color0_disp"));
    a.opt_color[1] = sum(pbase, one_byte("preview/prefix.color1_disp"));
    a.opt_color[2] = static_cast<uint32_t>(pbase);
    a.opt_colored = sum(pbase, one_byte("preview/prefix.flag_disp"));
    const uint32_t prefix_bytes = cst("preview/play.prefix_bytes");

    Constants c{};
    c.render_instances = cst("body/render.instances");
    c.inst_pose = cst("body/instance.pose");
    c.inst_views = cst("body/instance.views");
    c.inst_blend_count = cst("body/instance.blend_count");
    c.inst_blend_entries = cst("body/instance.blend_entries");
    c.hair_slot = cst("body/slot.hair");
    c.beard_slot = cst("body/slot.beard");
    c.scene_models = cst("visuals/scene.models");
    c.model_ready = cst("visuals/model.ready");
    c.model_mesh = cst("visuals/model.mesh");
    c.models_meshes = cst("visuals/models.meshes");
    c.meshes_stride = cst("visuals/meshes.stride");
    c.meshes_entries = cst("visuals/meshes.entries");
    c.meshes_generation = cst("visuals/meshes.generation");
    c.meshes_loads = cst("visuals/meshes.loads");
    c.meshes_waiting = cst("visuals/meshes.waiting");
    c.meshes_error = cst("visuals/meshes.error");
    c.render_scene_poses = cst("anim/render_scene.poses");

    kbl::StoreLayout sl{};
    sl.shard_shift = cst("anim/scene.shard_shift");
    sl.slot_mask = cst("anim/scene.slot_mask");
    sl.shard_count = cst("anim/scene.shard_count");
    sl.shards = cst("anim/scene.shards");
    sl.shard_size_shift = cst("anim/scene.shard_size_shift");
    sl.shard_slots = cst("anim/scene.shard_slots");
    sl.shard_entries = cst("anim/scene.shard_entries");
    sl.entry_stride = cst("anim/scene.entry_stride");
    sl.entry_pose = cst("anim/scene.entry_pose");
    sl.pose_start = cst("anim/pose.start");
    sl.pose_count = cst("anim/pose.count");
    sl.locals = cst("anim/scene.locals");

    if (!ok) return false;
    if (sel_count != kss::kGameSlots || a.opt_stride == 0 || a.opt_stride > 0x100u || a.opt_valid + 1u > kMaxOptions)
        return false;
    if (static_cast<uint64_t>(a.opt_stride) * kss::kGameSlots > prefix_bytes || prefix_bytes > a.opt_valid) return false;
    if (std::max({a.opt_color[0], a.opt_color[1], a.opt_color[2]}) + 4u > a.opt_stride || a.opt_colored + 1u > a.opt_stride)
        return false;
    if (std::max({a.opt_hide, a.opt_blend, a.opt_hair_color, a.opt_beard_color, a.opt_turn}) + 4u > a.opt_valid)
        return false;
    if (c.hair_slot >= kss::kGameSlots || c.beard_slot >= kss::kGameSlots) return false;

    int64_t matrices_v = -1;
    sl.matrices = (g_api->constant(ks("anim/scene.matrices"), &matrices_v) == KILN_OK && matrices_v >= 0 &&
                   matrices_v <= UINT32_MAX)
                      ? static_cast<uint32_t>(matrices_v)
                      : sl.locals;

    g_at = a;
    g_cst = c;
    g_store_layout = sl;
    return true;
}

}  // namespace

void figure_init(const KilnApi* api, KilnOwner owner) {
    g_api = api;
    g_owner = owner;
    g_unloaded.store(false, std::memory_order_release);
    g_enabled.store(false, std::memory_order_release);
    g_draw_on.store(false, std::memory_order_release);
    g_grad_tap_faulted.store(false, std::memory_order_release);
    kss::set_figure_routes_hook(&on_routes_changed);
    kpl::set_figure_strand_hooks(&kFigureHooks);
}

void figure_ready(const KilnCapsApi* caps) {
    g_caps = caps;
    if (!g_api) return;

    if (g_api->size >= offsetof(KilnApi, side) + sizeof g_api->side && g_api->side && g_api->side() == KILN_SIDE_SERVER) {
        report(KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_WRONG_SIDE, "client drawing only");
        return;
    }
    if (caps && kiln_caps_held(caps, ks(kCap))) {
        report(KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_POLICY, "held by the client gate");
        return;
    }
    if (!g_api->feature || !g_api->feature(ks("qualified/visuals.strands_figure"))) {
        report(KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_SYMBOL_MISSING,
               "character preview strand probes are not verified on this game build");
        return;
    }
    if (!g_api->feature(ks("qualified/visuals.body_places_blend")) ||
        !g_api->feature(ks("qualified/visuals.creature_model_loading"))) {
        report(KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_SYMBOL_MISSING,
               "need verified blend-shape list and model-loading readiness on this game build");
        return;
    }
    if (!gf::preview::update::is_resolved() || !kpw::ready(g_api, g_owner) || !resolve_symbols_and_constants()) {
        report(KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_SYMBOL_MISSING,
               "one or more preview figure strand symbols, subject anchors, or offsets did not resolve");
        return;
    }
#ifdef _WIN32
    kiln::game_image(&g_game_from, &g_game_to);
#else
    // kiln-game-value: not a game value: the host tests' stand-in for the game's code
    g_game_from = 0x1000, g_game_to = 0x2000;
#endif

    g_enabled.store(true, std::memory_order_release);
    report(KILN_CAP_AVAILABLE, KILN_CAP_REASON_NONE,
           "strand-solved companion models on inventory, tinting, barber and character creator figures");

    if (kss::has_any_strand_sets()) {
        sync_hooks();
    }
}

void figure_unload() {
    g_unloaded.store(true, std::memory_order_release);
    g_enabled.store(false, std::memory_order_release);
    g_draw_on.store(false, std::memory_order_release);
    kss::set_figure_routes_hook(nullptr);
    // Keep kpl::g_figure_strand_hooks immutable during shutdown (the hook checks g_unloaded).
    {
        std::lock_guard arm(g_arm_mu);
        disarm_all_locked();
        g_said = false;
    }
    {
        std::lock_guard lock(g_fig_mu);
        g_figures.clear();
        g_has_live.store(false, std::memory_order_release);
    }
}

bool figure_available() { return g_enabled.load(std::memory_order_acquire); }

}  // namespace ksf
