// SPDX-License-Identifier: MIT
// gate: binder visuals (game-free strand figure controller for the character previews in inventory, tinting, barber and
// character creator: per-preview scene isolation, subject/generation/sequence identity, update clock handling, first-update
// base-pose hold, clean-up in Update BEFORE while the matching scene is alive, delegating handoff/loading/dep-counting to
// strand_slots_core.h; docs/re/strand-figure.md, tests/strand_figure_test.cpp)
//
// Each live engine preview owns an isolated kss::Runtime (its own scene-local pose table and solver history). World and
// figure never share solver state, and updating one preview never calls into another preview's scene.
#pragma once

#if defined(__FAST_MATH__) || defined(_M_FP_FAST)
#error "strand_figure_core.h requires strict floating point (no -ffast-math or /fp:fast)"
#endif

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <utility>
#include <vector>

#include "body_places_core.h"
#include "own_pose_core.h"
#include "strand_motion_core.h"
#include "strand_slots_core.h"

namespace ksf {

// Synthetic entity id used inside each per-preview kss::Runtime (matches kpl::kPreviewCharacter).
inline constexpr uint32_t kFigureEntity = 1;

// Which figure the preview shows (matches KilnCharEditorState.mode and active creator slot).
enum class SubjectMode : uint8_t {
    None = 0,     // KILN_CHAR_EDITOR_MODE_NONE (inventory / tinting: local player's own equipment)
    Barber = 1,   // KILN_CHAR_EDITOR_MODE_BARBER
    Creator = 2,  // KILN_CHAR_EDITOR_MODE_CREATOR (uses creator_slot)
};

// Identity of the figure whose solver state is held on one live preview scene (C-figures.md #4).
// Any change in preview/scene, subject, link/figure generation, list sequence, base pose, set revision, or body (bit 0)
// starts a fresh solver state from rest.
struct Subject {
    SubjectMode mode = SubjectMode::None;
    uint16_t creator_slot = 0;       // active creator slot when mode == Creator; 0 otherwise
    uint32_t link_generation = 0;    // preview_subject.cpp marker round
    uint64_t figure_generation = 0;  // preview_parts.cpp figure revision (0 when no preview_parts figure)
    uint64_t list_sequence = 0;      // placed-parts editor list sequence where applicable (0 otherwise)

    Subject normalized() const noexcept {
        Subject out = *this;
        if (out.mode != SubjectMode::Creator) out.creator_slot = 0;
        return out;
    }
    bool operator==(const Subject&) const = default;
};

// Builds the figure's WorldTransform at the preview scene's origin, turned around Y by -turn_rad * 0.5
// (identical to preview_parts.cpp and preview/Update 0x246ec9).
inline kpl::Transform figure_transform(float turn_rad) noexcept {
    kpl::Transform tf{};
    if (!std::isfinite(turn_rad)) turn_rad = 0.0f;
    const float half = -turn_rad * 0.5f;
    tf.turn = {0.0f, std::sin(half), 0.0f, std::cos(half)};
    tf.scale = {1.0f, 1.0f, 1.0f};
    return tf;
}

struct TimeDecision {
    double dt_s = 0.0;
    bool step_nothing = false;  // repeated or zero update time: keep last() on new 102 joints without stepping solver
    bool jumped = false;        // backward clock: start_from_rest
};

// Tracks one preview's update clock (nowNs / elapsedNs).
// peek() is side-effect free so cancelled, unwinding or stale updates never advance or corrupt the clock;
// commit() records the timestamp only after an accepted update completes.
struct ClockState {
    bool has_now = false;
    bool saw_nonzero_now = false;
    int64_t last_now_ns = 0;

    void reset() noexcept {
        has_now = false;
        saw_nonzero_now = false;
        last_now_ns = 0;
    }

    TimeDecision peek(int64_t now_ns, int64_t elapsed_ns) const noexcept {
        TimeDecision out{};
        if (now_ns < 0 || elapsed_ns < 0) {
            out.jumped = true;
            out.dt_s = 0.0;
            return out;
        }
        if (now_ns > 0 || saw_nonzero_now) {
            if (!has_now) {
                out.dt_s = static_cast<double>(elapsed_ns) * 1e-9;
                out.step_nothing = (elapsed_ns == 0);
                return out;
            }
            if (now_ns < last_now_ns) {
                out.jumped = true;
                out.dt_s = 0.0;
                return out;
            }
            if (now_ns == last_now_ns) {
                out.dt_s = 0.0;
                out.step_nothing = true;
                return out;
            }
            // Both now_ns and last_now_ns are >= 0 with now_ns > last_now_ns: signed subtraction cannot overflow.
            out.dt_s = static_cast<double>(now_ns - last_now_ns) * 1e-9;
            return out;
        }
        // now_ns == 0 and no non-zero now_ns has ever been observed on this subject: fall back to elapsed_ns.
        if (elapsed_ns == 0) {
            out.dt_s = 0.0;
            out.step_nothing = true;
            return out;
        }
        out.dt_s = static_cast<double>(elapsed_ns) * 1e-9;
        return out;
    }

    void commit(int64_t now_ns) noexcept {
        if (now_ns < 0) {
            reset();
            return;
        }
        if (now_ns > 0) saw_nonzero_now = true;
        if (now_ns > 0 || saw_nonzero_now) {
            has_now = true;
            last_now_ns = now_ns;
        }
    }
};

struct BeforeInput {
    uintptr_t preview = 0;            // preview object address (separates inventory/tinting from creator)
    uintptr_t scene = 0;              // preview's RenderScene address (0 if unreadable)
    uintptr_t renderer = 0;           // scene's renderer address (0 if unreadable)
    uintptr_t pose_store = 0;         // scene's pose store address (detects same-address scene reuse)
    const void* models_mgr = nullptr; // renderer's model manager (detects device swap)
    bool valid = false;               // options[valid] != 0
    bool enabled = false;             // feature active and at least one route exists
    bool marked_subject = false;      // preview_subject.cpp confirmed this is the player's own figure
    Subject subject{};                // mode, active creator slot, link/figure generation, list sequence
};

struct BeforeToken {
    bool accept = false;
    uintptr_t preview = 0;
    uintptr_t scene = 0;
    uintptr_t renderer = 0;
    uintptr_t pose_store = 0;
    const void* models_mgr = nullptr;
    Subject subject{};
};

struct AfterInput {
    BeforeToken token{};
    bool scene_changed = false;
    const void* live_models = nullptr;
    bool cancelled = false;
    bool unwinding = false;
    bool subject_still_current = true;  // false if preview_parts revision / subject changed mid-Update
    int64_t now_ns = 0;
    int64_t elapsed_ns = 0;

    bool has_graph = false;             // preview->graph != nullptr
    uint32_t base_pose = 0;             // preview->pose
    bool has_finished_102 = false;      // preview->locals != nullptr && preview->count == 102
    kop::Joint finished_102[kop::kGameJoints]{};

    uint32_t blend_mask = 0;            // bit 0 = kpl::kFemale (changed live in barber / creator)
    float turn_rad = 0.0f;              // options->turn
    std::vector<kss::SlotInput> slots;  // 24 preview records + any placed parts drawn on this preview
};

// Manages strand-solved companions across all live engine previews (inventory/tinting, barber, creator).
// Each preview has its own isolated kss::Runtime (scene-local pose table and solver history).
// Never calls into a gone scene and never touches another preview's scene during an update.
class FigureManager {
public:
    explicit FigureManager(int64_t budget_limit_us = ksm::kBudgetLimitUs) : budget_limit_us_(budget_limit_us) {}

    // Called in preview/Update BEFORE while the matching scene is guaranteed alive.
    // On invalid options, disabled/unloaded routes, unmarked figure, or replaced subject:
    // restores live originals, unbinds & removes companions, releases held model refs, releases poses,
    // and unpublishes thickness. On scene/renderer/device replacement: forgets old handles without calling into
    // the gone scene. Never touches any preview other than `in.preview`.
    template <class Game>
    BeforeToken on_before(Game& game, const BeforeInput& in) {
        if (!in.preview || game.faulted()) return {};
        const Subject subj = in.subject.normalized();

        const auto it = entries_.find(in.preview);
        if (it != entries_.end()) {
            Entry& e = it->second;
            const bool scene_changed = (e.scene != in.scene || e.renderer != in.renderer || e.pose_store != in.pose_store);
            const bool device_swapped = (e.models_mgr != nullptr && e.models_mgr != in.models_mgr);
            if (scene_changed || device_swapped) {
                const void* old_models = e.models_mgr;
                // Old scene is gone (or device swapped): NEVER call into it.
                e.runtime.world_gone();
                if (!device_swapped && in.models_mgr && old_models == in.models_mgr) {
                    e.runtime.release_leftover_models(game, in.models_mgr);
                    if (game.faulted()) {
                        unpublish_all(game);
                        entries_.erase(it);
                        return {};
                    }
                }
                unpublish_all(game);
                e.clock.reset();
                e.seen_base_pose = 0;
                e.has_subject = false;
                e.scene = in.scene;
                e.renderer = in.renderer;
                e.pose_store = in.pose_store;
                e.models_mgr = in.models_mgr;
                e.session_id = ++next_session_;
                if (!in.valid || !in.enabled || !in.marked_subject) {
                    if (!in.valid || !in.enabled) entries_.erase(it);
                    return {};
                }
            } else {
                const bool subject_replaced = e.has_subject && e.subject != subj;
                if (!in.valid || !in.enabled || !in.marked_subject || subject_replaced) {
                    if (e.runtime.has_live_resources()) {
                        if (in.scene && in.renderer) {
                            e.runtime.emergency_recover(game, e.session_id, in.scene);
                            if (game.faulted()) {
                                unpublish_all(game);
                                entries_.erase(it);
                                return {};
                            }
                        } else {
                            e.runtime.world_gone();
                        }
                    }
                    unpublish_all(game);
                    e.clock.reset();
                    e.has_subject = false;
                    if (!in.valid || !in.enabled || !in.marked_subject) {
                        e.seen_base_pose = 0;
                        if (!in.valid || !in.enabled) {
                            entries_.erase(it);
                            return {};
                        }
                        return {};
                    }
                    // Replaced subject on the same live scene: keep seen_base_pose if the game retains the live pose,
                    // while solver history, companions, poses and clock all start completely fresh from rest.
                    e.subject = subj;
                    e.has_subject = true;
                }
            }
        }

        if (!in.valid || !in.enabled || !in.marked_subject || !in.scene || !in.renderer || !in.models_mgr) {
            return {};
        }

        auto [ins_it, inserted] = entries_.try_emplace(in.preview, budget_limit_us_);
        Entry& e = ins_it->second;
        if (inserted) {
            e.session_id = ++next_session_;
            e.scene = in.scene;
            e.renderer = in.renderer;
            e.pose_store = in.pose_store;
            e.models_mgr = in.models_mgr;
            e.subject = subj;
            e.has_subject = true;
        }
        return BeforeToken{true, in.preview, in.scene, in.renderer, in.pose_store, in.models_mgr, subj};
    }

    // Called in preview/Update AFTER on the preview's own thread (never at Render).
    template <class Game>
    void on_after(Game& game, const kss::RouteSnapshot* routes, const AfterInput& in,
                  std::vector<kss::LogMessage>* logs = nullptr) {
        if (!in.token.accept || in.cancelled || game.faulted()) return;
        const auto it = entries_.find(in.token.preview);
        if (it == entries_.end()) return;
        Entry& e = it->second;
        if (e.scene != in.token.scene || e.renderer != in.token.renderer || e.pose_store != in.token.pose_store ||
            e.models_mgr != in.token.models_mgr)
            return;
        if (in.scene_changed) {
            // The scene disappeared inside Update. The old handles are meaningless even if the
            // new renderer happens to use the same numbers. Only the device may have survived.
            e.runtime.world_gone();
            unpublish_all(game);
            if (in.live_models && e.models_mgr == in.live_models)
                e.runtime.release_leftover_models(game, in.live_models);
            entries_.erase(it);
            return;
        }
        if (in.unwinding || !in.subject_still_current) return;

        // Without a live graph and base pose, preview/Update skips the 24-slot loop (and does not rewrite original
        // visibility): cleanly recover any live companions so originals are never left hidden.
        if (!in.has_graph || !in.base_pose) {
            if (e.runtime.has_live_resources()) {
                e.runtime.emergency_recover(game, e.session_id, e.scene);
                unpublish_all(game);
                if (game.faulted()) {
                    e.runtime.world_gone();
                    entries_.erase(it);
                    return;
                }
            }
            e.seen_base_pose = 0;
            e.clock.reset();
            return;
        }

        // First-update hold for a changed base pose (LOOK.md §3, matching body_places.cpp): a brand-new pose has no
        // figure populated on its very first update. Model loading still warms up during the hold.
        const bool pose_changed = (e.seen_base_pose != in.base_pose);
        const uint32_t effective_base_pose = !pose_changed ? in.base_pose : 0u;
        e.seen_base_pose = in.base_pose;

        const TimeDecision td = e.clock.peek(in.now_ns, in.elapsed_ns);

        kss::EntityInput ei{};
        ei.entity = kFigureEntity;
        ei.base_pose = effective_base_pose;
        ei.blend_mask = in.blend_mask;
        ei.transform = figure_transform(in.turn_rad);
        ei.teleport = false;
        ei.slots = in.slots;
        std::vector<kss::EntityInput> one;
        one.push_back(std::move(ei));

        kss::StepOptions opts{};
        opts.create_poses_inline = true;
        opts.use_explicit_dt = true;
        opts.explicit_dt_s = td.dt_s;
        opts.step_nothing = td.step_nothing;
        opts.force_jumped = td.jumped;
        opts.zero_wind = true;
        opts.have_finished_102 = in.has_graph && in.has_finished_102;
        opts.finished_102 = in.finished_102;
        opts.require_finished_match = true;
        opts.reset_motion_on_style_change = true;

        e.runtime.finish_slice(game, routes, e.session_id, e.scene, e.models_mgr, ++e.update_seq, 0, false, 0, nullptr, one,
                               logs, opts);
        if (game.faulted()) {
            unpublish_all(game);
            e.runtime.world_gone();
            entries_.erase(it);
            return;
        }
        e.subject = in.token.subject.normalized();
        e.has_subject = true;
        if (in.has_graph && in.base_pose != 0) e.clock.commit(in.now_ns);
    }

    // Shutdown / DLL unload: forgets every preview without calling into any scene.
    void forget_all() {
        for (auto& [p, e] : entries_) e.runtime.world_gone();
        entries_.clear();
    }

    void clear_style_caches() {
        for (auto& [p, e] : entries_) e.runtime.clear_style_cache();
    }

    void try_again() {
        for (auto& [p, e] : entries_) e.runtime.try_again();
    }

    bool has_live_resources() const {
        for (const auto& [p, e] : entries_)
            if (e.runtime.has_live_resources()) return true;
        return false;
    }

    bool has_live_resources(uintptr_t preview) const {
        const auto it = entries_.find(preview);
        return it != entries_.end() && it->second.runtime.has_live_resources();
    }

    size_t preview_count() const noexcept { return entries_.size(); }

    // Inspection helpers for tests.
    kss::SlotState slot_state(uintptr_t preview, kss::SlotKey key) const {
        const auto it = entries_.find(preview);
        return it == entries_.end() ? kss::SlotState::Rest : it->second.runtime.slot_state(kFigureEntity, key);
    }

    uint32_t companion_handle(uintptr_t preview, kss::SlotKey key) const {
        const auto it = entries_.find(preview);
        return it == entries_.end() ? 0u : it->second.runtime.companion_handle(kFigureEntity, key);
    }

    uint32_t pose_handle(uintptr_t preview, uint32_t set_number) const {
        const auto it = entries_.find(preview);
        return it == entries_.end() ? 0u : it->second.runtime.pose_handle(kFigureEntity, set_number);
    }

    uint32_t pose_dep_count(uintptr_t preview, uint32_t pose) const {
        const auto it = entries_.find(preview);
        return it == entries_.end() ? 0u : it->second.runtime.pose_dep_count(pose);
    }

    kss::Stats stats(uintptr_t preview) const {
        const auto it = entries_.find(preview);
        return it == entries_.end() ? kss::Stats{} : it->second.runtime.stats();
    }

private:
    struct Entry {
        explicit Entry(int64_t budget_limit_us) : runtime(budget_limit_us) {}
        uint64_t session_id = 0;
        uintptr_t scene = 0;
        uintptr_t renderer = 0;
        uintptr_t pose_store = 0;
        const void* models_mgr = nullptr;
        bool has_subject = false;
        Subject subject{};
        uint32_t seen_base_pose = 0;
        uint64_t update_seq = 0;
        ClockState clock{};
        kss::Runtime runtime;
    };

    template <class Game>
    static void unpublish_all(Game& game) {
        if constexpr (requires { game.unpublish_all_thickness(); }) {
            game.unpublish_all_thickness();
        }
    }

    int64_t budget_limit_us_ = ksm::kBudgetLimitUs;
    uint64_t next_session_ = 0;
    std::map<uintptr_t, Entry> entries_;
};

}  // namespace ksf
