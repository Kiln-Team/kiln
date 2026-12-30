// SPDX-License-Identifier: MIT
// gate: exempt kiln record (portable read-only watch state for LIMITS.md row 75, animation.graph.bytes; touches no game memory)
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string_view>

#include "../../core/src/limits_internal.h"
#include "voxel_store_dynamic.h"

namespace kb::watch {

inline constexpr uint64_t kAnimWatchIntervalMs = 1000ULL;

enum class AnimRole : uint8_t {
    Server = 0,
    ClientDisplay = 1,
    ClientPrediction = 2,
};

inline const char* anim_role_name(AnimRole role) noexcept {
    switch (role) {
        case AnimRole::Server: return "server";
        case AnimRole::ClientDisplay: return "display";
        case AnimRole::ClientPrediction: return "prediction";
    }
    return "unknown";
}

inline std::string_view anim_expected_heap_name(AnimRole role) noexcept {
    switch (role) {
        case AnimRole::Server: return "AnimationGraph_Server";
        case AnimRole::ClientDisplay: return "AnimationGraph_Client";
        case AnimRole::ClientPrediction: return "AnimationGraph_Prediction";
    }
    return {};
}

inline KilnLimitScope anim_scope(AnimRole role, uint32_t generation) noexcept {
    const uint32_t world_kind = (role == AnimRole::Server) ? KILN_WORLD_SERVER : KILN_WORLD_CLIENT;
    const uint32_t instance_id = (role == AnimRole::ClientPrediction) ? 1u : 0u;
    return KilnLimitScope{KILN_LIMIT_SCOPE_WORLD, world_kind, generation, instance_id};
}

struct AnimGraphSample {
    uint64_t used_bytes = 0;
    uint64_t peak_bytes = 0;
    uint64_t capacity_bytes = 0;
    uint64_t fallback_bytes = 0;
    uint32_t fallback_count = 0;
};

// Checks that two consecutive unlocked reads of AllocatorStatsSnapshot agree and fall within sane bounds.
inline bool anim_stats_consistent(const vstore_dyn::AllocatorStatsSnapshot& a,
                                  const vstore_dyn::AllocatorStatsSnapshot& b,
                                  uint64_t expected_stock, AnimGraphSample* out) noexcept {
    if (!out || expected_stock == 0) return false;
    if (a.total_capacity_bytes != b.total_capacity_bytes || a.used_bytes != b.used_bytes ||
        a.peak_used_bytes != b.peak_used_bytes || a.fallback_used_bytes != b.fallback_used_bytes ||
        a.fallback_live_count != b.fallback_live_count) {
        return false;
    }
    constexpr uint64_t kMaxSaneBytes = uint64_t{16} << 30;
    const uint64_t cap = a.total_capacity_bytes;
    if (cap < expected_stock || cap > kMaxSaneBytes) return false;
    if (a.used_bytes > cap || a.peak_used_bytes > cap) return false;
    out->used_bytes = a.used_bytes;
    out->peak_bytes = std::max(a.peak_used_bytes, a.used_bytes);
    out->capacity_bytes = cap;
    out->fallback_bytes = a.fallback_used_bytes;
    out->fallback_count = a.fallback_live_count;
    return true;
}

struct AnimWatchAction {
    bool need_end_prev = false;
    uint32_t prev_generation = 0;
    bool should_observe = false;
    bool warn_high = false;
    bool warn_full = false;
    bool spilled = false;
    AnimRole role = AnimRole::Server;
    uint32_t generation = 0;
    uint64_t stock_bytes = 0;
    AnimGraphSample sample{};
};

// Per-heap state (Server, ClientDisplay, ClientPrediction): throttles sampling/observation to ~1 Hz and emits at most
// one 85% warning and one full/spill warning per world generation.
class AnimGraphWatchSlot {
    AnimRole role_ = AnimRole::Server;
    uint32_t world_gen_ = 0;
    uint64_t last_sample_ms_ = 0;
    bool have_sample_ms_ = false;
    uint64_t reported_used_ = 0;
    uint64_t reported_peak_ = 0;
    uint64_t reported_cap_ = 0;
    bool reported_any_ = false;
    bool reported_spilled_ = false;
    bool warned_high_ = false;
    bool warned_full_ = false;

    void reset_world() noexcept {
        last_sample_ms_ = 0;
        have_sample_ms_ = false;
        reported_used_ = 0;
        reported_peak_ = 0;
        reported_cap_ = 0;
        reported_any_ = false;
        reported_spilled_ = false;
        warned_high_ = false;
        warned_full_ = false;
    }

public:
    explicit AnimGraphWatchSlot(AnimRole role) noexcept : role_(role) {}

    AnimRole role() const noexcept { return role_; }

    // Cheap ~1 Hz gate before touching game memory (always allows the first sample of a new world).
    bool due_to_read(uint32_t world_gen, uint64_t now_ms) const noexcept {
        if (world_gen == 0) return world_gen_ != 0;
        if (world_gen != world_gen_ || !have_sample_ms_) return true;
        return now_ms >= last_sample_ms_ && (now_ms - last_sample_ms_) >= kAnimWatchIntervalMs;
    }

    uint32_t on_world_stop() noexcept {
        const uint32_t prev = world_gen_;
        world_gen_ = 0;
        reset_world();
        return prev;
    }

    // Call when the world generation changed before a sample could be read, or when read failed.
    AnimWatchAction note_unreadable(uint32_t world_gen, uint64_t now_ms) noexcept {
        AnimWatchAction act{};
        act.role = role_;
        if (world_gen != world_gen_) {
            if (world_gen_ != 0) {
                act.need_end_prev = true;
                act.prev_generation = world_gen_;
            }
            world_gen_ = world_gen;
            reset_world();
        }
        if (world_gen_ != 0) {
            last_sample_ms_ = now_ms;
            have_sample_ms_ = true;
        }
        return act;
    }

    AnimWatchAction update(uint32_t world_gen, uint64_t stock_bytes, const AnimGraphSample& s,
                           uint64_t now_ms) noexcept {
        AnimWatchAction act{};
        act.role = role_;
        if (world_gen == 0 || s.capacity_bytes == 0 || s.used_bytes > s.capacity_bytes) {
            return note_unreadable(0, now_ms);
        }
        if (world_gen != world_gen_) {
            if (world_gen_ != 0) {
                act.need_end_prev = true;
                act.prev_generation = world_gen_;
            }
            world_gen_ = world_gen;
            reset_world();
        }

        last_sample_ms_ = now_ms;
        have_sample_ms_ = true;

        const uint64_t high_mark = std::max(s.used_bytes, s.peak_bytes);
        const bool spilled = (s.fallback_bytes > 0) || (s.fallback_count > 0);
        const bool hit_full = spilled || high_mark >= s.capacity_bytes;
        const bool hit_high = high_mark >= vstore_dyn::watch_85_threshold(s.capacity_bytes);

        if (hit_full && !warned_full_) {
            warned_full_ = true;
            warned_high_ = true;
            act.warn_full = true;
        } else if (hit_high && !warned_high_) {
            warned_high_ = true;
            act.warn_high = true;
        }

        const bool changed = !reported_any_ || s.used_bytes != reported_used_ || s.peak_bytes != reported_peak_ ||
                             s.capacity_bytes != reported_cap_ || spilled != reported_spilled_;
        act.generation = world_gen_;
        act.stock_bytes = stock_bytes;
        act.sample = s;
        act.spilled = spilled;
        if (changed || act.warn_high || act.warn_full) {
            act.should_observe = true;
            reported_any_ = true;
            reported_used_ = s.used_bytes;
            reported_peak_ = s.peak_bytes;
            reported_cap_ = s.capacity_bytes;
            reported_spilled_ = spilled;
        }
        return act;
    }

    static KilnLimitObserve build_observe(KilnOwner owner, const AnimWatchAction& act,
                                          char phase_buf[64]) noexcept {
        const unsigned long long peak_mib = static_cast<unsigned long long>(act.sample.peak_bytes >> 20);
        const int pn = act.spilled
                           ? std::snprintf(phase_buf, 64, "%s, peak %llu MiB, fallback", anim_role_name(act.role),
                                           peak_mib)
                           : std::snprintf(phase_buf, 64, "%s, peak %llu MiB", anim_role_name(act.role), peak_mib);
        const KilnStr phase = (pn > 0 && static_cast<size_t>(pn) < 64)
                                  ? KilnStr{phase_buf, static_cast<size_t>(pn)}
                                  : KilnStr{nullptr, 0};

        KilnLimitObserve obs{};
        obs.size = sizeof obs;
        obs.flags = act.spilled ? KILN_LIMIT_OBSERVE_REFUSAL : KILN_LIMIT_OBSERVE_NONE;
        obs.owner = owner;
        obs.key = KilnStr{"animation.graph.bytes", 21};
        obs.scope = anim_scope(act.role, act.generation);
        obs.readiness = KILN_CAPACITY_VALID;
        obs.refusal_code = act.spilled ? KILN_LIMIT_REFUSAL_EXCEEDS_MAX : KILN_LIMIT_REFUSAL_NONE;
        obs.stock_capacity = act.stock_bytes;
        obs.effective_capacity = act.sample.capacity_bytes;
        obs.game_used = act.sample.used_bytes;
        obs.kiln_used = 0;
        obs.peak_used = act.sample.peak_bytes;
        obs.requested_add = act.spilled ? act.sample.fallback_bytes : 0ULL;
        obs.phase = phase;
        if (act.spilled) {
            static constexpr char kReason[] = "animation graph heap spilled to fallback memory";
            obs.reason = KilnStr{kReason, sizeof(kReason) - 1};
        }
        return obs;
    }
};

}  // namespace kb::watch
