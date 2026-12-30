// SPDX-License-Identifier: MIT
// gate: exempt kiln record (portable read-only watch state for LIMITS.md row 125, knowledge.triggers; touches no game memory)
#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "../../core/src/limits_internal.h"

namespace kiln::knowledge::watch {

inline constexpr uint64_t kTriggersFlushIntervalMs = 1000ULL;

inline uint64_t threshold_85(uint64_t cap) noexcept {
    if (cap == 0) return 0;
    const uint64_t fifteen = (cap / 100ULL) * 15ULL + ((cap % 100ULL) * 15ULL) / 100ULL;
    return cap - fifteen;
}

struct TriggersAction {
    bool need_end_prev = false;
    uint32_t prev_generation = 0;
    bool should_observe = false;
    bool warn_high = false;
    bool warn_full = false;
    bool dropped = false;
    uint32_t generation = 0;
    uint32_t capacity = 0;
    uint32_t peak = 0;
    uint32_t last = 0;
};

// Lock-free sample recorder (ECS job thread / push site) paired with 1 Hz tick-thread reporting to kiln.internal.limits.
class TriggersWatch {
    std::atomic<uint32_t> peak_{0};
    std::atomic<uint32_t> last_{0};
    std::atomic<bool> dropped_{false};

    // Tick-thread-only state.
    uint32_t world_gen_ = 0;
    uint64_t last_flush_ms_ = 0;
    uint32_t reported_peak_ = 0;
    bool reported_any_ = false;
    bool reported_dropped_ = false;
    bool warned_high_ = false;
    bool warned_full_ = false;

    void reset_counters() noexcept {
        peak_.store(0u, std::memory_order_release);
        last_.store(0u, std::memory_order_relaxed);
        dropped_.store(false, std::memory_order_release);
    }

    void reset_tick_state() noexcept {
        last_flush_ms_ = 0;
        reported_peak_ = 0;
        reported_any_ = false;
        reported_dropped_ = false;
        warned_high_ = false;
        warned_full_ = false;
    }

public:
    // Called from on_apply_queue_before (ECS job thread) with the count the game already keeps.
    void record_sample(uint32_t count) noexcept {
        last_.store(count, std::memory_order_relaxed);
        uint32_t cur = peak_.load(std::memory_order_relaxed);
        while (count > cur && !peak_.compare_exchange_weak(cur, count, std::memory_order_acq_rel,
                                                           std::memory_order_relaxed)) {
        }
    }

    // Called if a push to KnowledgeTriggerQueue returns false (queue full).
    void record_dropped() noexcept { dropped_.store(true, std::memory_order_release); }

    // Called on world stop (tick thread). Returns the generation to end() if one was active (0 if none).
    uint32_t on_world_stop() noexcept {
        const uint32_t prev = world_gen_;
        world_gen_ = 0;
        reset_counters();
        reset_tick_state();
        return prev;
    }

    // Called from on_pre (server tick thread). Emits warnings once per world and level, and throttles observe() to ~1 Hz.
    TriggersAction poll(uint32_t world_gen, uint32_t cap, uint64_t now_ms) noexcept {
        TriggersAction act{};
        if (world_gen == 0 || cap == 0) {
            if (world_gen_ != 0) {
                act.need_end_prev = true;
                act.prev_generation = world_gen_;
                world_gen_ = 0;
                reset_counters();
                reset_tick_state();
            }
            return act;
        }

        if (world_gen != world_gen_) {
            if (world_gen_ != 0) {
                act.need_end_prev = true;
                act.prev_generation = world_gen_;
                reset_counters();
            }
            world_gen_ = world_gen;
            reset_tick_state();
        }

        const uint32_t peak = peak_.load(std::memory_order_acquire);
        const uint32_t last = last_.load(std::memory_order_relaxed);
        const bool dropped = dropped_.load(std::memory_order_acquire);

        const bool hit_full = dropped || peak >= cap;
        const bool hit_high = peak >= threshold_85(cap);
        if (hit_full && !warned_full_) {
            warned_full_ = true;
            warned_high_ = true;
            act.warn_full = true;
        } else if (hit_high && !warned_high_) {
            warned_high_ = true;
            act.warn_high = true;
        }

        const bool changed = !reported_any_ || peak != reported_peak_ || dropped != reported_dropped_;
        const bool due = !reported_any_ || act.warn_high || act.warn_full ||
                         (now_ms >= last_flush_ms_ && (now_ms - last_flush_ms_) >= kTriggersFlushIntervalMs);
        if (changed && due) {
            act.should_observe = true;
            act.generation = world_gen_;
            act.capacity = cap;
            act.peak = peak;
            act.last = last;
            act.dropped = dropped;
            reported_any_ = true;
            reported_peak_ = peak;
            reported_dropped_ = dropped;
            last_flush_ms_ = now_ms;
        } else if (act.warn_high || act.warn_full) {
            act.generation = world_gen_;
            act.capacity = cap;
            act.peak = peak;
            act.last = last;
            act.dropped = dropped;
        }
        return act;
    }

    static KilnLimitScope world_scope(uint32_t generation) noexcept {
        return KilnLimitScope{KILN_LIMIT_SCOPE_WORLD, KILN_WORLD_SERVER, generation, 0u};
    }

    static KilnLimitObserve build_observe(KilnOwner owner, const TriggersAction& act) noexcept {
        KilnLimitObserve obs{};
        obs.size = sizeof obs;
        obs.flags = KILN_LIMIT_OBSERVE_PEAK_ONLY |
                    (act.dropped ? KILN_LIMIT_OBSERVE_REFUSAL : KILN_LIMIT_OBSERVE_NONE);
        obs.owner = owner;
        obs.key = KilnStr{"knowledge.triggers", 18};
        obs.scope = world_scope(act.generation);
        obs.readiness = KILN_CAPACITY_NOT_READY;
        obs.refusal_code = act.dropped ? KILN_LIMIT_REFUSAL_EXCEEDS_MAX : KILN_LIMIT_REFUSAL_NONE;
        obs.stock_capacity = act.capacity;
        obs.effective_capacity = act.capacity;
        obs.game_used = std::min(act.last, act.capacity);
        obs.peak_used = act.peak;
        obs.requested_add = act.dropped ? 1u : 0u;
        const char* phase = act.dropped ? "dropped" : "watch";
        obs.phase = KilnStr{phase, std::strlen(phase)};
        if (act.dropped) {
            static constexpr char kReason[] = "knowledge trigger queue filled and dropped triggers";
            obs.reason = KilnStr{kReason, sizeof(kReason) - 1};
        }
        return obs;
    }
};

}  // namespace kiln::knowledge::watch
