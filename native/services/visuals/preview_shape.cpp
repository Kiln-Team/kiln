// SPDX-License-Identifier: MIT
// gate: binder visuals (the figure in the game's own character preview: before and after preview.update and the pose tap
// combat.graphEval.poseReady, client drawing only)
// gate: raw-function hooks anim/PoseMatrices via kiln.hooks raw_detour (no gameFunctions id)
// kiln.visuals preview shape (KilnBoneLayerApi.preview / preview_slot; docs/re/bone-layer.md, "The character preview"):
//  - The game updates its preview on one thread: it evaluates the figure's graph, hands the joints to the figure's pose and
//    has the models drawn from it. While such a call runs, the tap lays the shape's lengths and height over that graph's
//    finished pose, the same way as in the world.
//  - Thickness: a link after anim/PoseMatrices scales the matrices made from the pose of that figure.
//  - Supports both the active figure (Own / Barber / Creator, including local Ui.CreateCharacterPreview) and per-slot
//    main-menu character selection shapes, with per-preview mesh tracking so concurrent previews never collide.
// Everything is in only while there is at least one shape, and is put in by the call that sets it: the character creator
// and main menu have no world and so no tick to wait for.
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "bone_run.h"
#include "game_functions/combat.g.h"
#include "game_functions/preview.g.h"
#include "kiln_hook.hpp"
#ifdef _WIN32
#include "kiln_call_site.hpp"
#endif
#include "../owner_retire.h"
#include "preview_shape.h"
#include "preview_subject.h"

namespace kps {
namespace {

namespace gf = kiln::gate::functions;
using Update = gf::preview::update::BeforeEvent;
using PoseTap = gf::combat::graphEval::tap_poseReady;
// Built by the setter. Every preview of this layer shares the base skeleton's immutable factors.
struct Layer : kbl::Layer {
    kbl::Thickness base{};
};
using kbl::Posed;
using kbl::Published;
using kbl::Sizes;
using kbl::Thickness;
using kbl::read;
using kbr::guarded;

constexpr char kRow[] = "visuals.body_preview";

Shared g_with;  // written once, before anything can be linked
const KilnCapsApi* g_caps = nullptr;
struct At {
    uint32_t graph = 0, pose = 0, scene = 0, valid = 0;  // in a preview; in its options
} g_at;
uintptr_t g_game_from = 0, g_game_to = 0;  // the game's own code

// ---- what the drawing threads read (heap for the process: never destroyed under a game thread) ----
Published<Thickness>& g_thickness = *new Published<Thickness>();  // by the pose's local joints
std::atomic<bool> g_can{false}, g_on{false};
void* g_matrices_orig = nullptr;  // written by the first link, before the link is in the chain

// The preview whose update runs on this thread, and since when: a call that was under way as the links went out is none.
thread_local const uint8_t* t_preview = nullptr;
thread_local kpw::Subject t_subject{};
thread_local std::shared_ptr<const Layer> t_shape;
thread_local uint32_t t_round = 0;
std::atomic<uint32_t> g_round{0};

std::mutex g_mu;  // the shapes and what was made of them; held for a copy or a publish, never over the game
KilnOwner g_shape_owner = 0;
std::shared_ptr<const Layer>& g_now = *new std::shared_ptr<const Layer>();
struct SlotShape {
    KilnOwner owner = 0;
    std::shared_ptr<const Layer> layer;
};
std::map<uint16_t, SlotShape>& g_slot_shapes = *new std::map<uint16_t, SlotShape>();

struct Mesh {
    const uint8_t* preview = nullptr;
    kpw::Subject subject{};
    uintptr_t locals = 0;
    std::shared_ptr<const Layer> of;
    std::shared_ptr<const Thickness> thickness;
};
std::vector<Mesh>& g_meshes = *new std::vector<Mesh>();
struct StrandMesh {
    const uint8_t* preview = nullptr;
    kpw::Subject subject{};
    uint32_t pose_handle = 0;
    uintptr_t locals = 0;
    uint32_t total_joints = 0;
    const uint16_t* own_parents = nullptr;
    const uint8_t* own_flags = nullptr;
    std::shared_ptr<const void> set_file;
    std::shared_ptr<const Layer> of;
    std::shared_ptr<const Thickness> thickness;
};
std::vector<StrandMesh>& g_strand_meshes = *new std::vector<StrandMesh>();

std::mutex g_arm_mu;  // the links; taken before g_mu
gf::Subscription& g_before = *new gf::Subscription();
gf::Subscription& g_after = *new gf::Subscription();
gf::Subscription& g_tap = *new gf::Subscription();
KilnHandle g_link = 0;
bool g_said = false;

KilnStr ks(const char* s) { return KilnStr{s, std::strlen(s)}; }
void say(int level, const std::string& text) {
    if (g_with.api && g_with.api->log) g_with.api->log(g_with.owner, level, KilnStr{text.data(), text.size()});
}
void report(uint32_t state, uint32_t reason, const std::string& text) {
    if (g_caps && g_caps->report) g_caps->report(g_with.owner, ks(kRow), state, reason, KilnStr{text.data(), text.size()});
}
// The game's figure from here on. The links stay in, quiet, until the next call or the unload: this can be a game thread.
void fail(const std::string& why) {
    g_on.store(false, std::memory_order_release);
    if (!g_can.exchange(false)) return;
    say(KILN_LOG_WARN, std::string("visuals: ") + kRow + " is off here: " + why);
    report(KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_FAULTED, why);
}
void faulted() { fail("a read or write in the game faulted; the character preview shows the game's body"); }
void link_disabled(KilnHandle) { faulted(); }

// Caller holds g_mu.
std::shared_ptr<const Layer> layer_for_locked(const kpw::Subject& sub) {
    if (sub.kind == kpw::Kind::Selection) {
        const auto it = g_slot_shapes.find(sub.slot);
        return it != g_slot_shapes.end() ? it->second.layer : nullptr;
    }
    return sub.kind == kpw::Kind::None ? nullptr : g_now;
}

bool any_shape_locked() { return g_now != nullptr || !g_slot_shapes.empty(); }

bool any_thickness_locked() {
    if (g_now && g_now->sized && g_now->sizes.any_thickness()) return true;
    for (const auto& [_, entry] : g_slot_shapes)
        if (entry.layer && entry.layer->sized && entry.layer->sizes.any_thickness()) return true;
    return false;
}

std::vector<Published<Thickness>::Row>& g_rows = *new std::vector<Published<Thickness>::Row>();
std::vector<std::shared_ptr<Thickness>>& g_factors = *new std::vector<std::shared_ptr<Thickness>>();

// Caller holds g_mu. Rebuilds the published thickness table for all live preview base poses and strand poses.
void rebuild_thickness_locked() {
    auto& rows = g_rows;
    rows.clear();
    for (Mesh& m : g_meshes) {
        if (!m.locals) continue;
        const std::shared_ptr<const Layer> want = layer_for_locked(m.subject);
        if (!want || !want->sized || !want->sizes.any_thickness()) {
            m.of.reset();
            m.thickness.reset();
            continue;
        }
        // A live slider can replace the layer between graph evaluation and PoseMatrices.
        if (m.of != want || !m.thickness) {
            m.thickness = std::shared_ptr<const Thickness>(want, &want->base);
            m.of = want;
        }
        rows.push_back({m.locals, m.thickness});
    }
    for (StrandMesh& sm : g_strand_meshes) {
        if (!sm.locals) continue;
        const std::shared_ptr<const Layer> want = layer_for_locked(sm.subject);
        if (!want || !want->sized || !want->sizes.any_thickness()) {
            sm.of.reset();
            sm.thickness.reset();
            continue;
        }
        if (sm.of != want || !sm.thickness) {
            // Both published tables can still be read. Only reuse amounts held by the pool alone.
            const auto free = std::find_if(g_factors.begin(), g_factors.end(), [](const auto& t) { return t.use_count() == 1; });
            if (free == g_factors.end() || !kbl::thickness_of(want->sizes, sm.total_joints, sm.own_parents, **free, sm.own_flags)) {
                sm.thickness.reset();
                sm.of.reset();
                continue;
            }
            sm.thickness = *free;
            sm.of = want;
        }
        rows.push_back({sm.locals, sm.thickness});
    }
    g_thickness.publish(rows);
    rows.clear();
}

// The pose the matrices of this figure are made from, where thickness goes: once for each shape and pose.
void publish_mesh(const uint8_t* preview, const kpw::Subject& sub, const std::shared_ptr<const Layer>& shape) {
    const uint8_t* store = nullptr;
    kbl::PoseRecord record;
    bool found = false;
    if (!guarded([&] {
            const auto* scene = read<const uint8_t*>(preview + g_at.scene);
            if (scene) store = read<const uint8_t*>(scene + g_with.scene_poses);
            found = kbl::find_pose(store, read<uint32_t>(preview + g_at.pose), *g_with.store, &record) && record.joints == kbl::kJoints;
        }))
        return faulted();
    const uintptr_t locals = found && shape->sizes.any_thickness() ? reinterpret_cast<uintptr_t>(record.locals) : 0;
    std::lock_guard lock(g_mu);
    if (layer_for_locked(sub) != shape) return;  // another shape came meanwhile: the next frame is its own
    Mesh* found_mesh = nullptr;
    for (Mesh& m : g_meshes) {
        if (m.preview == preview) {
            found_mesh = &m;
            break;
        }
    }
    if (found_mesh && found_mesh->subject == sub && found_mesh->locals == locals && found_mesh->of == shape) return;
    std::shared_ptr<const Thickness> t;
    if (locals) t = std::shared_ptr<const Thickness>(shape, &shape->base);
    if (found_mesh) {
        *found_mesh = {preview, sub, locals, shape, std::move(t)};
    } else {
        g_meshes.push_back({preview, sub, locals, shape, std::move(t)});
    }
    rebuild_thickness_locked();
}

// ---- the links (the thread the game updates its preview on; the matrices: any) ----
void on_update(Update& ev) {
    t_preview = nullptr;
    t_subject = {};
    t_shape.reset();
    t_round = g_round.load();
    if (!g_on.load(std::memory_order_acquire) || !ev.preview) return;
    const auto* pv = static_cast<const uint8_t*>(ev.preview);
    if (ev.options && !ev.cancelled()) {
        const bool in_game = ev.caller() >= g_game_from && ev.caller() < g_game_to;
        uint8_t valid = 0;
        bool fault = !guarded([&] { valid = read<uint8_t>(static_cast<const uint8_t*>(ev.options) + g_at.valid); });
        KilnCharEditorState state;
        kpw::Subject sub{};
        // Accept all valid subjects from the game's own code, and valid current-round Own marks from Kiln's local UiCharacterPreview.
        if (!fault && valid && kpw::shows(ev.options, &sub, &state, &fault) && (in_game || sub.kind == kpw::Kind::Own)) {
            std::shared_ptr<const Layer> shape;
            {
                std::lock_guard lock(g_mu);
                if (t_round == g_round.load()) {
                    shape = layer_for_locked(sub);
                    if (shape) {
                        // A different subject can keep the same preview and pose even if the graph skips a frame.
                        const auto stale = [&](const auto& m) { return m.preview == pv && m.subject != sub; };
                        const auto removed = std::erase_if(g_meshes, stale);
                        if (std::erase_if(g_strand_meshes, stale) || removed) rebuild_thickness_locked();
                    }
                }
            }
            if (shape) {
                t_preview = pv;
                t_subject = sub;
                t_shape = std::move(shape);
            }
        }
        if (fault) return faulted();
    }
    // Invalid options release the pose. Switching to an unsized slot or another subject must also drop prior thickness.
    if (!t_preview) {
        std::lock_guard lock(g_mu);
        if (t_round == g_round.load()) {
            const size_t rm_mesh = std::erase_if(g_meshes, [&](const Mesh& m) { return m.preview == pv; });
            const size_t rm_strand = std::erase_if(g_strand_meshes, [&](const StrandMesh& m) { return m.preview == pv; });
            if (rm_mesh || rm_strand) rebuild_thickness_locked();
        }
    }
}
void on_updated(gf::preview::update::AfterEvent&) {
    t_preview = nullptr;
    t_subject = {};
    t_shape.reset();
}

void on_pose_ready(const PoseTap::Event& ev) {
    const uint8_t* preview = t_preview;
    if (!preview || !g_on.load(std::memory_order_acquire) || t_round != g_round.load()) return;
    const void* instance = nullptr;
    if (!guarded([&] { instance = read<const void*>(preview + g_at.graph); })) return faulted();
    if (!instance || instance != ev.instance) return;
    std::shared_ptr<const Layer> shape;
    const kpw::Subject sub = t_subject;
    {
        std::lock_guard lock(g_mu);
        if (t_round != g_round.load()) return;
        shape = layer_for_locked(sub);
    }
    if (!shape) return;
    const Posed r = kbl::lay_over(static_cast<uint8_t*>(ev.instance), static_cast<const uint8_t*>(ev.poseStack), ev.pass, *shape,
                                  *g_with.layout, &kbr::run_guarded);
    if (r == Posed::Faulted) return faulted();
    if (r == Posed::Applied) publish_mesh(preview, sub, shape);
}

void hk_pose_matrices(void* out_span, void* in_span, const void* hierarchy) {
    const uint32_t round = g_round.load();
    void (*orig)(void*, void*, const void*) = nullptr;
    std::memcpy(&orig, &g_matrices_orig, sizeof orig);
    orig(out_span, in_span, hierarchy);
    if (!g_on.load(std::memory_order_acquire) || round != g_round.load()) return;
    if (kbl::on_matrices(static_cast<void* const*>(out_span), static_cast<void* const*>(in_span),
                         static_cast<const uint8_t*>(hierarchy), g_thickness, *g_with.layout, &kbr::run_guarded) == Posed::Faulted)
        faulted();
}

// ---- in and out (g_arm_mu held) ----
void disarm() {
    g_on.store(false, std::memory_order_release);
    g_round.fetch_add(1);
    (void)kpw::use(kpw::kShape, false, nullptr);
    g_tap.reset();
    g_before.reset();
    g_after.reset();
    if (g_link) (void)g_with.hooks->revoke(g_link);
    g_link = 0;
}

KilnResult arm(bool thickness) {
    if (!g_after) {
        g_after = gf::preview::update::after<&on_updated>(g_with.owner, 0, 0, "visuals/PreviewUpdated", &link_disabled);
        g_before = gf::preview::update::before<&on_update>(g_with.owner, 0, 0, "visuals/PreviewUpdate", &link_disabled);
        g_tap = PoseTap::observe<&on_pose_ready>(g_with.owner, 0, 0, "visuals/PreviewPose", &link_disabled);
        const KilnResult subject = kpw::use(kpw::kShape, true, &faulted);
        if (!g_after || !g_before || !g_tap || subject != KILN_OK) {
            const int rc = !g_after ? g_after.status() : !g_before ? g_before.status() : !g_tap ? g_tap.status() : subject;
            disarm();
            fail("the preview's update could not be linked (rc=" + std::to_string(rc) + ")");
            return KILN_ERR_UNAVAILABLE;
        }
        if (!g_said) {
            g_said = true;
            say(KILN_LOG_INFO, "visuals: the game's character preview shows a body shape here");
        }
    }
    if (thickness && !g_link) {
        KilnHookOrder order{};
        order.size = sizeof order;
        order.label = ks("visuals/PreviewMatrices");
        void* again = nullptr;
        void** orig = g_matrices_orig ? &again : &g_matrices_orig;
        const KilnResult rc = g_with.hooks->raw_detour(g_with.owner, g_with.matrices_fn, &order,
                                                       reinterpret_cast<void*>(&hk_pose_matrices), orig, &g_link);
        if (rc != KILN_OK) {
            g_link = 0;
            disarm();
            fail("the pose's matrices could not be linked (rc=" + std::to_string(static_cast<int>(rc)) + ")");
            return KILN_ERR_UNAVAILABLE;
        }
    } else if (!thickness && g_link) {
        (void)g_with.hooks->revoke(g_link);
        g_link = 0;
    }
    g_on.store(true, std::memory_order_release);
    return KILN_OK;
}

KilnResult sync_arm_locked() {
    bool any = false, thick = false;
    {
        std::lock_guard lock(g_mu);
        any = any_shape_locked();
        thick = any_thickness_locked();
        if (any) {
            g_meshes.reserve(KILN_CHAR_EDITOR_MAX_SLOTS);
            g_strand_meshes.reserve(KILN_CHAR_EDITOR_MAX_SLOTS);
            g_rows.reserve(2 * KILN_CHAR_EDITOR_MAX_SLOTS);
        }
        if (thick && g_factors.empty()) {
            // One strand pose per scene, two published generations and the next write.
            for (size_t i = 0; i < 3 * KILN_CHAR_EDITOR_MAX_SLOTS; ++i)
                g_factors.push_back(std::make_shared<Thickness>());
        }
        rebuild_thickness_locked();
    }
    if (!any) {
        disarm();
        std::lock_guard lock(g_mu);
        g_meshes.clear();
        g_strand_meshes.clear();
        g_thickness.publish({});
        return KILN_OK;
    }
    if (!g_can.load()) {
        disarm();
        return KILN_ERR_UNAVAILABLE;
    }
    return arm(thick);
}

std::shared_ptr<Layer> parse_shape(float height, const KilnBoneSizeRow* rows, uint32_t count, uint32_t row_size, bool* ok) {
    *ok = false;
    if (!Sizes::usable(height) || (count && (!rows || row_size < sizeof(KilnBoneSizeRow)))) return nullptr;
    auto shape = std::make_shared<Layer>();
    for (uint32_t i = 0; i < count; ++i) {
        KilnBoneSizeRow r;
        std::memcpy(&r, reinterpret_cast<const uint8_t*>(rows) + size_t{i} * row_size, sizeof r);
        if (!shape->sizes.set(r.joint, r.length, r.thickness)) return nullptr;
    }
    shape->height = height;
    shape->sized = shape->sizes.any();
    if (shape->sizes.any_thickness() && !kbl::thickness_of(shape->sizes, kbl::kJoints, nullptr, shape->base)) return nullptr;
    *ok = true;
    return shape;
}

bool cst(const char* name, uint32_t* out) {
    int64_t v = -1;
    if (!g_with.api->constant || g_with.api->constant(ks(name), &v) != KILN_OK || v < 0 || v > UINT32_MAX) return false;
    *out = static_cast<uint32_t>(v);
    return true;
}

}  // namespace

KilnResult KILN_CALL preview_set(KilnOwner owner, float height, const KilnBoneSizeRow* rows, uint32_t count, uint32_t row_size) {
    bool parsed = false;
    auto shape = parse_shape(height, rows, count, row_size, &parsed);
    if (!owner || !parsed) return KILN_ERR_INVALID_ARGUMENT;
    const bool any = shape->sized || height != 1.f;
    std::lock_guard arming(g_arm_mu);
    if (any && kiln::retire::gone(owner)) return KILN_ERR_REVOKED;
    if (!any) {
        {
            std::lock_guard lock(g_mu);
            if (owner != g_shape_owner) return KILN_OK;
            g_shape_owner = 0;
            g_now.reset();
            std::erase_if(g_meshes, [](const Mesh& m) { return m.subject.kind != kpw::Kind::Selection; });
            std::erase_if(g_strand_meshes, [](const StrandMesh& m) { return m.subject.kind != kpw::Kind::Selection; });
        }
        return sync_arm_locked();
    }
    if (!g_can.load()) {
        (void)sync_arm_locked();
        return KILN_ERR_UNAVAILABLE;
    }
    {
        std::lock_guard lock(g_mu);
        const bool keep = g_shape_owner == owner && shape->sizes.any_thickness();
        g_shape_owner = owner;
        g_now = std::move(shape);
        if (!keep) {
            std::erase_if(g_meshes, [](const Mesh& m) { return m.subject.kind != kpw::Kind::Selection; });
            std::erase_if(g_strand_meshes, [](const StrandMesh& m) { return m.subject.kind != kpw::Kind::Selection; });
        }
    }
    const KilnResult rc = sync_arm_locked();
    if (rc != KILN_OK) {
        std::lock_guard lock(g_mu);
        g_shape_owner = 0;
        g_now.reset();
        rebuild_thickness_locked();
    }
    return rc;
}

KilnResult KILN_CALL preview_slot_set(KilnOwner owner, uint32_t save_slot, float height, const KilnBoneSizeRow* rows,
                                      uint32_t count, uint32_t row_size) {
    if (!owner) return KILN_ERR_INVALID_ARGUMENT;
    if (save_slot == UINT32_MAX) {
        std::lock_guard arming(g_arm_mu);
        {
            std::lock_guard lock(g_mu);
            std::erase_if(g_slot_shapes, [owner](const auto& kv) { return kv.second.owner == owner; });
            std::erase_if(g_meshes, [&](const Mesh& m) {
                return m.subject.kind == kpw::Kind::Selection && !g_slot_shapes.count(m.subject.slot);
            });
            std::erase_if(g_strand_meshes, [&](const StrandMesh& m) {
                return m.subject.kind == kpw::Kind::Selection && !g_slot_shapes.count(m.subject.slot);
            });
        }
        return sync_arm_locked();
    }
    if (save_slot > UINT16_MAX) return KILN_ERR_INVALID_ARGUMENT;
    bool parsed = false;
    auto shape = parse_shape(height, rows, count, row_size, &parsed);
    if (!parsed) return KILN_ERR_INVALID_ARGUMENT;
    const bool any = shape->sized || height != 1.f;
    const auto slot = static_cast<uint16_t>(save_slot);
    std::lock_guard arming(g_arm_mu);
    if (any && kiln::retire::gone(owner)) return KILN_ERR_REVOKED;
    if (!any) {
        {
            std::lock_guard lock(g_mu);
            if (auto it = g_slot_shapes.find(slot); it != g_slot_shapes.end() && it->second.owner == owner) {
                g_slot_shapes.erase(it);
                std::erase_if(g_meshes, [&](const Mesh& m) { return m.subject.kind == kpw::Kind::Selection && m.subject.slot == slot; });
                std::erase_if(g_strand_meshes, [&](const StrandMesh& m) { return m.subject.kind == kpw::Kind::Selection && m.subject.slot == slot; });
            }
        }
        return sync_arm_locked();
    }
    if (!g_can.load()) {
        (void)sync_arm_locked();
        return KILN_ERR_UNAVAILABLE;
    }
    {
        std::lock_guard lock(g_mu);
        g_slot_shapes[slot] = {owner, std::move(shape)};
    }
    const KilnResult rc = sync_arm_locked();
    if (rc != KILN_OK) {
        std::lock_guard lock(g_mu);
        g_slot_shapes.erase(slot);
        rebuild_thickness_locked();
    }
    return rc;
}

bool preview_draws() { return g_can.load(); }

// The shape the figure of `pv` is drawn with now. Caller holds g_mu.
static std::shared_ptr<const Layer> layer_of_preview_locked(const uint8_t* pv) {
    if (t_preview == pv && t_shape) return t_shape;
    for (const Mesh& m : g_meshes)
        if (m.preview == pv) return layer_for_locked(m.subject);
    return nullptr;
}

bool preview_sizes(const void* preview, kbl::Sizes* out) {
    if (!preview || !out || !g_on.load(std::memory_order_acquire)) return false;
    std::lock_guard lock(g_mu);
    const auto layer = layer_of_preview_locked(static_cast<const uint8_t*>(preview));
    if (!layer || !layer->sized || !layer->sizes.any()) return false;
    *out = layer->sizes;
    return true;
}

bool preview_thickness(const void* preview, float out[102]) {
    if (!preview || !out || !g_on.load(std::memory_order_acquire)) return false;
    std::lock_guard lock(g_mu);
    const auto layer = layer_of_preview_locked(static_cast<const uint8_t*>(preview));
    if (!layer || !layer->sized || !layer->sizes.any_thickness()) return false;
    std::memcpy(out, layer->base.factor, size_t{kbl::kJoints} * sizeof(float));
    return true;
}

void publish_preview_pose_thickness(const void* preview, uint32_t pose_handle, uintptr_t locals_at, uint32_t total_joints,
                                    const uint16_t* own_parents, const uint8_t* own_flags, std::shared_ptr<const void> set_file) {
    if (!preview || !pose_handle || !locals_at || total_joints < kbl::kJoints || total_joints > kbl::kMaxJoints ||
        !g_on.load(std::memory_order_acquire))
        return;
    const auto* pv = static_cast<const uint8_t*>(preview);
    std::lock_guard lock(g_mu);
    kpw::Subject sub{};
    if (t_preview == pv && t_subject.kind != kpw::Kind::None) {
        sub = t_subject;
    } else {
        for (const Mesh& m : g_meshes) {
            if (m.preview == pv) {
                sub = m.subject;
                break;
            }
        }
    }
    const std::shared_ptr<const Layer> want = layer_for_locked(sub);
    if (!want || !want->sized || !want->sizes.any_thickness()) return;
    for (StrandMesh& sm : g_strand_meshes) {
        if (sm.preview == pv && sm.pose_handle == pose_handle) {
            if (sm.subject == sub && sm.locals == locals_at && sm.total_joints == total_joints &&
                sm.set_file == set_file && sm.of == want)
                return;
            sm.subject = sub;
            sm.locals = locals_at;
            sm.total_joints = total_joints;
            sm.own_parents = own_parents;
            sm.own_flags = own_flags;
            sm.set_file = std::move(set_file);
            sm.of.reset();
            sm.thickness.reset();
            rebuild_thickness_locked();
            return;
        }
    }
    g_strand_meshes.push_back({pv, sub, pose_handle, locals_at, total_joints, own_parents, own_flags, std::move(set_file), {}, {}});
    rebuild_thickness_locked();
}

void clear_preview_pose_thickness(const void* preview, uint32_t pose_handle) {
    if (!preview) return;
    const auto* pv = static_cast<const uint8_t*>(preview);
    std::lock_guard lock(g_mu);
    const size_t removed = std::erase_if(g_strand_meshes, [&](const StrandMesh& sm) {
        return sm.preview == pv && (!pose_handle || sm.pose_handle == pose_handle);
    });
    if (removed) rebuild_thickness_locked();
}

void preview_ready(const KilnCapsApi* caps, const Shared& shared) {
    g_caps = caps;
    g_with = shared;
    if (caps && kiln_caps_held(caps, ks(kRow))) return report(KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_POLICY, "held by the client gate");
    if (!shared.api->feature || !shared.api->feature(ks(kRow)) || !gf::preview::update::is_resolved() ||
        !cst("preview/figure.graph", &g_at.graph) || !cst("preview/figure.pose", &g_at.pose) ||
        !cst("preview/figure.scene", &g_at.scene) || !cst("preview/options.valid", &g_at.valid) || !kpw::ready(shared.api, shared.owner))
        return report(KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_SYMBOL_MISSING, "sigdb feature visuals.body_preview is off on this build");
#ifdef _WIN32
    kiln::game_image(&g_game_from, &g_game_to);
#else
    // kiln-game-value: not a game value: the host tests' stand-in for the game's code
    g_game_from = 0x1000, g_game_to = 0x2000;
#endif
    g_can.store(true);
    report(KILN_CAP_AVAILABLE, KILN_CAP_REASON_NONE, "");
}

void preview_retire(KilnOwner owner) {
    std::lock_guard arming(g_arm_mu);
    bool changed = false;
    {
        std::lock_guard lock(g_mu);
        if (g_now && g_shape_owner == owner) {
            g_shape_owner = 0;
            g_now.reset();
            std::erase_if(g_meshes, [](const Mesh& m) { return m.subject.kind != kpw::Kind::Selection; });
            std::erase_if(g_strand_meshes, [](const StrandMesh& m) { return m.subject.kind != kpw::Kind::Selection; });
            changed = true;
        }
        const size_t removed = std::erase_if(g_slot_shapes, [owner](const auto& kv) { return kv.second.owner == owner; });
        if (removed) {
            std::erase_if(g_meshes, [&](const Mesh& m) {
                return m.subject.kind == kpw::Kind::Selection && !g_slot_shapes.count(m.subject.slot);
            });
            std::erase_if(g_strand_meshes, [&](const StrandMesh& m) {
                return m.subject.kind == kpw::Kind::Selection && !g_slot_shapes.count(m.subject.slot);
            });
            changed = true;
        }
    }
    if (changed) (void)sync_arm_locked();
}

void preview_unload() {
    std::lock_guard arming(g_arm_mu);
    g_can.store(false);
    disarm();
    std::lock_guard lock(g_mu);
    g_shape_owner = 0;
    g_now.reset();
    g_slot_shapes.clear();
    g_meshes.clear();
    g_strand_meshes.clear();
    g_thickness.publish({});
}

}  // namespace kps
