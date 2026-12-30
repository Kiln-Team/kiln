// SPDX-License-Identifier: MIT
// gate: exempt kiln record (portable read-only watch state for LIMITS.md row 89, water.display.messages; touches no game memory)
#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>

#include "../../core/src/limits_internal.h"
#include "voxel_store_dynamic.h"

namespace kb::watch {

inline constexpr uint64_t kWaterQueueWatchIntervalMs = 1000ULL;

struct WaterQueueSample {
    uint64_t pending = 0;
    uint64_t capacity = 0;
};

// Validates a consistent lock-free snapshot of WaterDisplay's SPSC message ring (read1 == read2, write >= read1).
inline bool water_queue_snapshot(uint64_t cap, uint64_t read1, uint64_t write, uint64_t read2,
                                 uint64_t expected_stock, WaterQueueSample* out) noexcept {
    if (!out || expected_stock == 0) return false;
    if (read1 != read2) return false;
    if (cap < expected_stock || cap > 65536ULL) return false;
    if (write < read1) return false;
    const uint64_t pending = write - read1;
    if (pending > cap) return false;
    out->pending = pending;
    out->capacity = cap;
    return true;
}

struct WaterQueueAction {
    bool need_end_prev = false;
    uint32_t prev_generation = 0;
    bool should_observe = false;
    bool warn_high = false;
    bool warn_full = false;
    bool dropped = false;
    uint32_t generation = 0;
    uint64_t stock = 0;
    uint64_t capacity = 0;
    uint64_t pending = 0;
    uint64_t peak = 0;
};

// Client-only watch for WaterDisplay's 1,024-message SPSC ring (water.display.messages).
// WaterDisplay's 6 MiB message store (water.display.bytes) is a bare free-list allocator with no used-byte counter.
class WaterDisplayWatch {
    std::atomic<bool> dropped_{false};

    uint32_t world_gen_ = 0;
    uint64_t last_sample_ms_ = 0;
    bool have_sample_ms_ = false;
    uint64_t peak_ = 0;
    uint64_t reported_peak_ = 0;
    uint64_t reported_cap_ = 0;
    bool reported_any_ = false;
    bool reported_dropped_ = false;
    bool saw_dropped_at_last_read_ = false;
    bool warned_high_ = false;
    bool warned_full_ = false;

    void reset_world() noexcept {
        last_sample_ms_ = 0;
        have_sample_ms_ = false;
        peak_ = 0;
        reported_peak_ = 0;
        reported_cap_ = 0;
        reported_any_ = false;
        reported_dropped_ = false;
        saw_dropped_at_last_read_ = false;
        warned_high_ = false;
        warned_full_ = false;
    }

public:
    // Called from water_store_dynamic.cpp's game-log mirror when "Declined Message. Message queue is full" appears.
    void note_dropped() noexcept { dropped_.store(true, std::memory_order_release); }

    bool due_to_read(uint32_t world_gen, uint64_t now_ms) const noexcept {
        if (world_gen == 0) return world_gen_ != 0 && reported_any_;
        if (world_gen != world_gen_ || !have_sample_ms_) return true;
        if (dropped_.load(std::memory_order_acquire) && !saw_dropped_at_last_read_) return true;
        return now_ms >= last_sample_ms_ && (now_ms - last_sample_ms_) >= kWaterQueueWatchIntervalMs;
    }

    uint32_t on_world_stop() noexcept {
        const uint32_t prev = reported_any_ ? world_gen_ : 0u;
        world_gen_ = 0;
        dropped_.store(false, std::memory_order_release);
        reset_world();
        return prev;
    }

    WaterQueueAction note_unreadable(uint32_t world_gen, uint64_t now_ms) noexcept {
        WaterQueueAction act{};
        if (world_gen != world_gen_) {
            if (world_gen_ != 0 && reported_any_) {
                act.need_end_prev = true;
                act.prev_generation = world_gen_;
            }
            if (world_gen_ != 0) dropped_.store(false, std::memory_order_release);
            world_gen_ = world_gen;
            reset_world();
        }
        if (world_gen_ != 0) {
            last_sample_ms_ = now_ms;
            have_sample_ms_ = true;
            saw_dropped_at_last_read_ = dropped_.load(std::memory_order_acquire);
        }
        return act;
    }

    WaterQueueAction update(uint32_t world_gen, uint64_t stock, const WaterQueueSample& s,
                            uint64_t now_ms) noexcept {
        WaterQueueAction act{};
        if (world_gen == 0 || s.capacity == 0 || s.pending > s.capacity) {
            return note_unreadable(0, now_ms);
        }
        if (world_gen != world_gen_) {
            if (world_gen_ != 0 && reported_any_) {
                act.need_end_prev = true;
                act.prev_generation = world_gen_;
            }
            if (world_gen_ != 0) dropped_.store(false, std::memory_order_release);
            world_gen_ = world_gen;
            reset_world();
        }

        last_sample_ms_ = now_ms;
        have_sample_ms_ = true;
        if (s.pending > peak_) peak_ = s.pending;
        const bool dropped = dropped_.load(std::memory_order_acquire);
        saw_dropped_at_last_read_ = dropped;
        if (dropped && peak_ < s.capacity) peak_ = s.capacity;

        const bool hit_full = dropped || peak_ >= s.capacity;
        const bool hit_high = peak_ >= vstore_dyn::watch_85_threshold(s.capacity);
        if (hit_full && !warned_full_) {
            warned_full_ = true;
            warned_high_ = true;
            act.warn_full = true;
        } else if (hit_high && !warned_high_) {
            warned_high_ = true;
            act.warn_high = true;
        }

        act.generation = world_gen_;
        act.stock = stock;
        act.capacity = s.capacity;
        act.pending = s.pending;
        act.peak = peak_;
        act.dropped = dropped;

        const bool changed = !reported_any_ || peak_ != reported_peak_ || s.capacity != reported_cap_ ||
                             dropped != reported_dropped_;
        if (changed || act.warn_high || act.warn_full) {
            act.should_observe = true;
            reported_any_ = true;
            reported_peak_ = peak_;
            reported_cap_ = s.capacity;
            reported_dropped_ = dropped;
        }
        return act;
    }

    static KilnLimitScope scope(uint32_t generation) noexcept {
        return KilnLimitScope{KILN_LIMIT_SCOPE_WORLD, KILN_WORLD_CLIENT, generation, 0u};
    }

    static KilnLimitObserve build_observe(KilnOwner owner, const WaterQueueAction& act) noexcept {
        KilnLimitObserve obs{};
        obs.size = sizeof obs;
        obs.flags = KILN_LIMIT_OBSERVE_PEAK_ONLY |
                    (act.dropped ? KILN_LIMIT_OBSERVE_REFUSAL : KILN_LIMIT_OBSERVE_NONE);
        obs.owner = owner;
        obs.key = KilnStr{"water.display.messages", 22};
        obs.scope = scope(act.generation);
        obs.readiness = KILN_CAPACITY_NOT_READY;
        obs.refusal_code = act.dropped ? KILN_LIMIT_REFUSAL_EXCEEDS_MAX : KILN_LIMIT_REFUSAL_NONE;
        obs.stock_capacity = act.stock;
        obs.effective_capacity = act.capacity;
        obs.game_used = std::min(act.pending, act.capacity);
        obs.peak_used = act.peak;
        obs.requested_add = act.dropped ? 1u : 0u;
        const char* phase = act.dropped ? "dropped" : "watch";
        obs.phase = KilnStr{phase, std::strlen(phase)};
        if (act.dropped) {
            static constexpr char kReason[] = "water display message queue filled and dropped updates";
            obs.reason = KilnStr{kReason, sizeof(kReason) - 1};
        }
        return obs;
    }
};

}  // namespace kb::watch
