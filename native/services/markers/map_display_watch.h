// SPDX-License-Identifier: MIT
// gate: exempt kiln record (portable read-only watch state for LIMITS.md row 128 map.display.{normal,custom,labels,special}; touches no game memory)
#ifndef KILN_MARKERS_MAP_DISPLAY_WATCH_H
#define KILN_MARKERS_MAP_DISPLAY_WATCH_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "../../core/src/limits_internal.h"

namespace kmk::displaywatch {

inline constexpr uint64_t kWatchIntervalMs = 1000ULL;
inline constexpr uint64_t kStockCap = 1024ULL;
inline constexpr size_t kListCount = 4;

struct HeaderWords {
    uint64_t data = 0;
    uint64_t count = 0;
    uint64_t cap = 0;
};

enum DisplayKind : size_t {
    kNormal = 0,
    kCustom = 1,
    kLabels = 2,
    kSpecial = 3,
};

inline constexpr const char* kKeys[kListCount] = {
    "map.display.normal",
    "map.display.custom",
    "map.display.labels",
    "map.display.special",
};

struct Layout {
    bool valid = false;
    uint64_t stock_cap = 0;
    int64_t hdr_cap = 0;
    int64_t hdr_buf = 0;
    std::array<int64_t, kListCount> hdrs{-1, -1, -1, -1};  // normal, custom, labels, special
};

// Resolves row 128 offsets strictly from qualified/markers.map_lists (sigdb/symbols/client.d/limits-map.json).
// Derives each header from maplist/<kind>.count - 8 and cross-checks every .cap and normal.inline equation.
template <typename FeatureFn, typename ConstFn>
inline Layout resolve_layout(FeatureFn&& feature_ok, ConstFn&& sig_const) noexcept {
    Layout l{};
    if (!feature_ok("qualified/markers.map_lists")) return l;
    int64_t stock_cap = -1, hdr_cap = -1, hdr_buf = -1, normal_inline = -1;
    std::array<int64_t, kListCount> counts{-1, -1, -1, -1};
    std::array<int64_t, kListCount> caps{-1, -1, -1, -1};
    const bool ok = sig_const("maplist/stock.cap", &stock_cap) &&
                    sig_const("maplist/hdr.cap", &hdr_cap) &&
                    sig_const("maplist/hdr.buf", &hdr_buf) &&
                    sig_const("maplist/normal.inline", &normal_inline) &&
                    sig_const("maplist/normal.count", &counts[kNormal]) &&
                    sig_const("maplist/normal.cap", &caps[kNormal]) &&
                    sig_const("maplist/custom.count", &counts[kCustom]) &&
                    sig_const("maplist/custom.cap", &caps[kCustom]) &&
                    sig_const("maplist/labels.count", &counts[kLabels]) &&
                    sig_const("maplist/labels.cap", &caps[kLabels]) &&
                    sig_const("maplist/special.count", &counts[kSpecial]) &&
                    sig_const("maplist/special.cap", &caps[kSpecial]);
    if (!ok || stock_cap != static_cast<int64_t>(kStockCap) ||
        hdr_cap != static_cast<int64_t>(offsetof(HeaderWords, cap)) ||
        hdr_buf < static_cast<int64_t>(sizeof(HeaderWords)) || hdr_buf > 0x100) {
        return {};
    }
    for (size_t i = 0; i < kListCount; ++i) {
        if (counts[i] < static_cast<int64_t>(offsetof(HeaderWords, count)) || counts[i] > 0x10000000) return {};
        const int64_t hdr = counts[i] - static_cast<int64_t>(offsetof(HeaderWords, count));
        if (hdr <= 0 || caps[i] != hdr + hdr_cap) return {};
        l.hdrs[i] = hdr;
    }
    if (normal_inline != l.hdrs[kNormal] + hdr_buf) return {};
    for (size_t i = 0; i < kListCount; ++i) {
        for (size_t j = i + 1; j < kListCount; ++j) {
            if (l.hdrs[i] == l.hdrs[j]) return {};
        }
    }
    l.stock_cap = static_cast<uint64_t>(stock_cap);
    l.hdr_cap = hdr_cap;
    l.hdr_buf = hdr_buf;
    l.valid = true;
    return l;
}

// Checked address arithmetic for reading one 40-byte stock display header at ui + hdr.
inline bool checked_header_addr(uintptr_t ui, int64_t hdr, int64_t hdr_buf, uintptr_t* out_hdr,
                                uintptr_t* out_inline) noexcept {
    if (!out_hdr || !out_inline || ui < 0x10000u || hdr <= 0 || hdr_buf < 24) return false;
    const auto uhdr = static_cast<uintptr_t>(hdr);
    const auto ubuf = static_cast<uintptr_t>(hdr_buf);
    if (uhdr > UINTPTR_MAX - ui) return false;
    const uintptr_t addr = ui + uhdr;
    if (ubuf > UINTPTR_MAX - addr) return false;
    *out_hdr = addr;
    *out_inline = addr + ubuf;
    return true;
}

struct DisplaySample {
    bool valid = false;
    bool attributed = false;  // true only when game_used / kiln_used / denied are proven
    uint64_t total = 0;       // observed list count (<= stock_cap)
    uint64_t game_used = 0;   // valid iff attributed
    uint64_t kiln_used = 0;   // valid iff attributed
    uint64_t demand = 0;      // base + eligible (valid iff attributed)
    uint64_t denied = 0;      // max(eligible - room, 0) (valid iff attributed)
};

// Validates one passive header read: exact stock inline pointer, stock capacity 1,024, and count in [0, 1,024].
inline DisplaySample validate_header_read(uintptr_t expected_inline, const HeaderWords& w,
                                          uint64_t stock_cap = kStockCap) noexcept {
    if (stock_cap == 0 || w.data != static_cast<uint64_t>(expected_inline) || w.cap != stock_cap ||
        w.count > stock_cap) {
        return {};
    }
    DisplaySample s{};
    s.valid = true;
    s.attributed = false;
    s.total = w.count;
    return s;
}

struct NormalAdmissionInput {
    bool have_read = false;
    uintptr_t read_ui = 0;
    uint64_t read_count = 0;
    uint64_t read_room = 0;
    uint32_t eligible = 0;
    uint32_t order_count = 0;
    bool had_prior_tail = false;
    bool attempted_append = false;
    bool append_ok = false;
    uintptr_t append_ui = 0;
    uint32_t append_written = 0;
    uint64_t append_base = 0;
};

// Builds a proven Post-admission sample for map.display.normal without a second walk.
// Any changed object, base mismatch, failed write, or short write invalidates attribution.
inline DisplaySample resolve_normal_admission(const NormalAdmissionInput& in,
                                              uint64_t stock_cap = kStockCap) noexcept {
    if (!in.have_read || in.read_ui < 0x10000u || stock_cap == 0 || in.read_room > stock_cap ||
        in.read_count > stock_cap) {
        return {};
    }
    const uint64_t base = stock_cap - in.read_room;
    const uint64_t eligible = static_cast<uint64_t>(in.eligible);
    const uint64_t demand = (eligible <= UINT64_MAX - base) ? (base + eligible) : UINT64_MAX;
    const uint64_t denied = eligible > in.read_room ? (eligible - in.read_room) : 0ULL;

    if (!in.attempted_append) {
        // Order and prior tail both empty: the unchanged validated header suffices.
        if (in.order_count != 0 || in.had_prior_tail || in.read_count != base) return {};
        DisplaySample s{};
        s.valid = true;
        s.attributed = true;
        s.total = base;
        s.game_used = base;
        s.kiln_used = 0;
        s.demand = demand;
        s.denied = denied;
        return s;
    }

    if (!in.append_ok || in.append_ui != in.read_ui || in.append_base != base ||
        in.append_written != in.order_count) {
        return {};
    }
    const uint64_t written = static_cast<uint64_t>(in.append_written);
    if (written > stock_cap || base > stock_cap - written) return {};

    DisplaySample s{};
    s.valid = true;
    s.attributed = true;
    s.total = base + written;
    s.game_used = base;
    s.kiln_used = written;
    s.demand = demand;
    s.denied = denied;
    return s;
}

struct EndBatch {
    uint32_t generation = 0;
    std::array<const char*, kListCount> keys{};
    size_t count = 0;
};

struct EntryAction {
    const char* key = nullptr;
    bool should_observe = false;
    bool warn_full = false;
    uint32_t generation = 0;
    uint64_t stock = 0;
    uint64_t peak = 0;
    bool attributed = false;
    uint64_t game_used = 0;
    uint64_t kiln_used = 0;
    uint64_t demand = 0;
    uint64_t denied = 0;
};

struct Batch {
    EndBatch end_prev{};
    std::array<EntryAction, kListCount> items{};
};

// Per-world scalar state for row 128 (map.display.{normal,custom,labels,special}).
// Retains no game pointers; flushes observations at most ~1 Hz (promptly on first valid sample and first full/denied normal list).
class MapDisplayWatch {
    struct Slot {
        uint64_t peak = 0;
        uint64_t last_observed_peak = 0;
        uint64_t last_observed_ms = 0;
        uint64_t last_game_used = 0;
        uint64_t last_kiln_used = 0;
        uint64_t last_denied = 0;
        bool observed = false;
        bool last_attributed = false;
        bool reported_full_promptly = false;
        bool reported_denied_promptly = false;

        void reset() noexcept {
            peak = 0;
            last_observed_peak = 0;
            last_observed_ms = 0;
            last_game_used = 0;
            last_kiln_used = 0;
            last_denied = 0;
            observed = false;
            last_attributed = false;
            reported_full_promptly = false;
            reported_denied_promptly = false;
        }
    };

    uint32_t generation_ = 0;
    uint64_t last_extra_read_ms_ = 0;
    bool have_extra_read_ms_ = false;
    bool warned_normal_full_ = false;
    std::array<Slot, kListCount> slots_{};

    void clear_world() noexcept {
        generation_ = 0;
        last_extra_read_ms_ = 0;
        have_extra_read_ms_ = false;
        warned_normal_full_ = false;
        for (auto& s : slots_) s.reset();
    }

public:
    static bool valid_epoch(uint64_t epoch, uint32_t* out_gen) noexcept {
        if (epoch == 0 || epoch > UINT32_MAX) return false;
        if (out_gen) *out_gen = static_cast<uint32_t>(epoch);
        return true;
    }

    bool due_for_extra_read(uint64_t epoch, uint64_t now_ms) const noexcept {
        uint32_t gen = 0;
        if (!valid_epoch(epoch, &gen)) return false;
        if (gen != generation_ || !have_extra_read_ms_) return true;
        return now_ms >= last_extra_read_ms_ && (now_ms - last_extra_read_ms_) >= kWatchIntervalMs;
    }

    void mark_extra_read(uint64_t now_ms) noexcept {
        last_extra_read_ms_ = now_ms;
        have_extra_read_ms_ = true;
    }

    EndBatch end_world() noexcept {
        EndBatch out{};
        if (generation_ != 0) {
            out.generation = generation_;
            for (size_t i = 0; i < kListCount; ++i) {
                if (slots_[i].observed) out.keys[out.count++] = kKeys[i];
            }
        }
        clear_world();
        return out;
    }

    Batch record(uint64_t epoch, uint64_t stock_cap, const std::array<DisplaySample, kListCount>& samples,
                 uint64_t now_ms) noexcept {
        Batch out{};
        uint32_t gen = 0;
        if (!valid_epoch(epoch, &gen) || stock_cap == 0) return out;

        if (gen != generation_) {
            if (generation_ != 0) out.end_prev = end_world();
            generation_ = gen;
        }

        for (size_t i = 0; i < kListCount; ++i) {
            EntryAction& act = out.items[i];
            act.key = kKeys[i];
            const DisplaySample& s = samples[i];
            if (!s.valid || s.total > stock_cap) continue;

            Slot& slot = slots_[i];
            if (s.total > slot.peak) slot.peak = s.total;

            const bool is_normal = (i == kNormal);
            const bool is_full = (s.total >= stock_cap);
            const bool has_denied = (s.attributed && s.denied > 0);
            const bool normal_full_or_denied = is_normal && (is_full || has_denied);
            if (normal_full_or_denied && !warned_normal_full_) {
                warned_normal_full_ = true;
                act.warn_full = true;
            }

            const bool first_sample = !slot.observed;
            const bool prompt_full = is_normal && is_full && !slot.reported_full_promptly;
            const bool prompt_denied = is_normal && has_denied && !slot.reported_denied_promptly;
            const bool interval_elapsed =
                !slot.observed || (now_ms >= slot.last_observed_ms && (now_ms - slot.last_observed_ms) >= kWatchIntervalMs);
            const bool changed = first_sample || slot.peak != slot.last_observed_peak ||
                                 (s.attributed && !slot.last_attributed) ||
                                 (s.attributed && (s.game_used != slot.last_game_used ||
                                                   s.kiln_used != slot.last_kiln_used ||
                                                   s.denied != slot.last_denied));

            act.generation = generation_;
            act.stock = stock_cap;
            act.peak = slot.peak;
            act.attributed = s.attributed;
            act.game_used = s.attributed ? s.game_used : 0;
            act.kiln_used = s.attributed ? s.kiln_used : 0;
            act.demand = s.attributed ? s.demand : 0;
            act.denied = s.attributed ? s.denied : 0;

            if (first_sample || prompt_full || prompt_denied || (changed && interval_elapsed)) {
                act.should_observe = true;
                slot.observed = true;
                slot.last_observed_peak = slot.peak;
                slot.last_observed_ms = now_ms;
                slot.last_attributed = s.attributed;
                slot.last_game_used = act.game_used;
                slot.last_kiln_used = act.kiln_used;
                slot.last_denied = act.denied;
                if (is_normal && is_full) slot.reported_full_promptly = true;
                if (is_normal && has_denied) slot.reported_denied_promptly = true;
            }
        }
        return out;
    }

    static KilnLimitScope scope(uint32_t generation) noexcept {
        return KilnLimitScope{KILN_LIMIT_SCOPE_INSTANCE, KILN_WORLD_CLIENT, generation, 0u};
    }

    static KilnLimitObserve build_observe(KilnOwner owner, const EntryAction& act) noexcept {
        KilnLimitObserve obs{};
        obs.size = sizeof obs;
        const bool denied_refusal = act.attributed && act.denied > 0;
        obs.flags = KILN_LIMIT_OBSERVE_PEAK_ONLY |
                    (denied_refusal ? KILN_LIMIT_OBSERVE_REFUSAL : KILN_LIMIT_OBSERVE_NONE);
        obs.owner = owner;
        obs.key = KilnStr{act.key, act.key ? std::strlen(act.key) : 0u};
        obs.scope = scope(act.generation);
        obs.readiness = KILN_CAPACITY_NOT_READY;
        obs.refusal_code = denied_refusal ? KILN_LIMIT_REFUSAL_EXCEEDS_MAX : KILN_LIMIT_REFUSAL_NONE;
        obs.stock_capacity = act.stock;
        obs.effective_capacity = act.stock;
        obs.game_used = act.attributed ? std::min(act.game_used, act.stock) : 0;
        obs.kiln_used = act.attributed ? std::min(act.kiln_used, act.stock) : 0;
        obs.peak_used = std::min(act.peak, act.stock);
        obs.requested_add = denied_refusal ? act.denied : 0;
        const char* phase = act.attributed ? "post admission" : "header read";
        obs.phase = KilnStr{phase, std::strlen(phase)};
        if (denied_refusal) {
            static constexpr char kReason[] = "normal map display list filled (1,024); extra markers omitted for MapCapacity";
            obs.reason = KilnStr{kReason, sizeof(kReason) - 1};
        }
        return obs;
    }
};

}  // namespace kmk::displaywatch

#endif
