// SPDX-License-Identifier: MIT
// gate: exempt kiln record (portable read-only watch state for LIMITS.md row 131 ui.widgets.*; touches no game memory)
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "../../core/src/limits_internal.h"

namespace kui::watch {

inline constexpr uint64_t kUiWatchIntervalMs = 1000ULL;
inline constexpr size_t kWidgetMapCount = 5;

inline uint64_t threshold_85(uint64_t cap) noexcept {
    if (cap == 0) return 0;
    const uint64_t fifteen = (cap / 100ULL) * 15ULL + ((cap % 100ULL) * 15ULL) / 100ULL;
    return cap - fifteen;
}

inline constexpr const char* kWidgetKeys[kWidgetMapCount] = {
    "ui.widgets.records",
    "ui.widgets.hit",
    "ui.widgets.press",
    "ui.widgets.layout",
    "ui.widgets.styles",
};

inline constexpr const char* kWidgetLabels[kWidgetMapCount] = {
    "records",
    "hit",
    "press",
    "layout",
    "styles",
};

struct CountSample {
    bool valid = false;
    uint32_t count = 0;
    uint32_t capacity = 0;
};

// Validates a UI fixed HashMap {max_entries at +0x50, count at +0x54} read.
inline CountSample validate_widget_map(uint32_t max_entries, uint32_t count, uint32_t expected_stock) noexcept {
    if (expected_stock == 0 || max_entries < expected_stock || max_entries > 65536u || count > max_entries) {
        return {};
    }
    return {true, count, max_entries};
}

struct WatchEntryAction {
    const char* key = nullptr;
    const char* label = nullptr;
    bool need_end_prev = false;
    uint32_t prev_generation = 0;
    bool should_observe = false;
    bool warn_high = false;
    bool warn_full = false;
    uint32_t generation = 0;
    uint32_t stock = 0;
    uint32_t capacity = 0;
    uint32_t last = 0;
    uint32_t peak = 0;
};

struct UiWatchBatch {
    std::array<WatchEntryAction, kWidgetMapCount> widgets{};
};

// UI-thread-only state tracking all 5 ui.widgets.* fixed maps with monotonic generations,
// ~1 Hz sampling throttle, and once-per-world-and-level 85% / full warnings.
class UiWatchState {
    struct Slot {
        uint32_t peak = 0;
        uint32_t reported_peak = 0;
        uint32_t reported_cap = 0;
        bool observed_in_gen = false;
        bool warned_high = false;
        bool warned_full = false;

        void reset() noexcept {
            peak = 0;
            reported_peak = 0;
            reported_cap = 0;
            observed_in_gen = false;
            warned_high = false;
            warned_full = false;
        }
    };

    uint64_t last_sample_ms_ = 0;
    bool have_sample_ms_ = false;
    uint32_t widgets_epoch_ = 1;
    uint32_t last_client_session_ = 0;
    bool last_in_world_ = false;
    std::array<Slot, kWidgetMapCount> widget_slots_{};

    static void apply_sample(Slot& slot, const char* key, const char* label, uint32_t epoch, uint32_t stock,
                             const CountSample& s, WatchEntryAction& out) noexcept {
        out.key = key;
        out.label = label;
        if (!s.valid) return;
        if (s.count > slot.peak) slot.peak = s.count;

        const bool hit_full = slot.peak >= s.capacity;
        const bool hit_high = slot.peak >= threshold_85(s.capacity);
        if (hit_full && !slot.warned_full) {
            slot.warned_full = true;
            slot.warned_high = true;
            out.warn_full = true;
        } else if (hit_high && !slot.warned_high) {
            slot.warned_high = true;
            out.warn_high = true;
        }

        out.generation = epoch;
        out.stock = stock;
        out.capacity = s.capacity;
        out.last = s.count;
        out.peak = slot.peak;

        const bool changed = !slot.observed_in_gen || slot.peak != slot.reported_peak ||
                             s.capacity != slot.reported_cap;
        if (changed || out.warn_high || out.warn_full) {
            out.should_observe = true;
            slot.observed_in_gen = true;
            slot.reported_peak = slot.peak;
            slot.reported_cap = s.capacity;
        }
    }

public:
    bool due_to_read(bool in_world, uint32_t client_session, uint64_t now_ms) const noexcept {
        if (!have_sample_ms_) return true;
        if (in_world != last_in_world_) return true;
        if (in_world && client_session != last_client_session_) return true;
        return now_ms >= last_sample_ms_ && (now_ms - last_sample_ms_) >= kUiWatchIntervalMs;
    }

    UiWatchBatch update(bool in_world, uint32_t client_session,
                        const std::array<uint32_t, kWidgetMapCount>& widget_stocks,
                        const std::array<CountSample, kWidgetMapCount>& widget_samples,
                        uint64_t now_ms) noexcept {
        UiWatchBatch batch{};

        const bool new_world = in_world && client_session != 0 && client_session != last_client_session_;
        if (new_world) {
            const uint32_t prev_w = widgets_epoch_;
            ++widgets_epoch_;
            for (size_t i = 0; i < kWidgetMapCount; ++i) {
                batch.widgets[i].key = kWidgetKeys[i];
                batch.widgets[i].label = kWidgetLabels[i];
                if (widget_slots_[i].observed_in_gen) {
                    batch.widgets[i].need_end_prev = true;
                    batch.widgets[i].prev_generation = prev_w;
                }
                widget_slots_[i].reset();
            }
            last_client_session_ = client_session;
        }

        last_in_world_ = in_world;
        last_sample_ms_ = now_ms;
        have_sample_ms_ = true;

        for (size_t i = 0; i < kWidgetMapCount; ++i) {
            apply_sample(widget_slots_[i], kWidgetKeys[i], kWidgetLabels[i], widgets_epoch_, widget_stocks[i],
                         widget_samples[i], batch.widgets[i]);
        }
        return batch;
    }

    static KilnLimitScope instance_scope(uint32_t generation) noexcept {
        return KilnLimitScope{KILN_LIMIT_SCOPE_INSTANCE, KILN_CAPACITY_NO_WORLD_KIND, generation, 0u};
    }

    static KilnLimitObserve build_observe(KilnOwner owner, const WatchEntryAction& act) noexcept {
        KilnLimitObserve obs{};
        obs.size = sizeof obs;
        obs.flags = KILN_LIMIT_OBSERVE_PEAK_ONLY;
        obs.owner = owner;
        obs.key = KilnStr{act.key, act.key ? std::strlen(act.key) : 0u};
        obs.scope = instance_scope(act.generation);
        obs.readiness = KILN_CAPACITY_NOT_READY;
        obs.stock_capacity = act.stock;
        obs.effective_capacity = act.capacity;
        obs.game_used = std::min(act.last, act.capacity);
        obs.peak_used = act.peak;
        static constexpr char kPhase[] = "watch";
        obs.phase = KilnStr{kPhase, sizeof(kPhase) - 1};
        return obs;
    }
};

}  // namespace kui::watch
