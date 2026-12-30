// SPDX-License-Identifier: MIT
// gate: exempt kiln record (portable read-only watch state for LIMITS.md row 129 map.menu.{altars,towers,water,npcs,seen}; touches no game memory)
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "../limits_internal.h"

namespace kiln::uivalues::mapmenu {

inline constexpr uint64_t kWatchIntervalMs = 1000ULL;
inline constexpr uint64_t kStockCap = 1024ULL;
inline constexpr uint64_t kSeenBuckets = 2048ULL;
inline constexpr size_t kRetainedCount = 3;  // altars, towers, water (retained from last completed rebuild)
inline constexpr size_t kSubmenuCount = 5;   // altars, towers, water, npcs, seen

inline uint64_t threshold_85(uint64_t cap) noexcept {
    if (cap == 0) return 0;
    const uint64_t fifteen = (cap / 100ULL) * 15ULL + ((cap % 100ULL) * 15ULL) / 100ULL;
    return cap - fifteen;
}

inline constexpr const char* kKeys[kSubmenuCount] = {
    "map.menu.altars",
    "map.menu.towers",
    "map.menu.water",
    "map.menu.npcs",
    "map.menu.seen",
};

inline constexpr const char* kLabels[kSubmenuCount] = {
    "altars",
    "ancient spires",
    "water sources",
    "NPCs",
    "seen markers",
};

// Layout resolved solely from qualified/markers.map_submenus (sigdb/symbols/client.d/limits-map.json)
// plus map/cache.dirty (already resolved alongside ui/MapRebuildMarkers).
struct Layout {
    bool valid = false;
    uintptr_t ui_app = 0;
    int64_t uiapp_data_off = -1;
    int64_t cache_dirty = -1;
    std::array<int64_t, 4> hdrs{-1, -1, -1, -1};  // altars, towers, water, npcs
    uint64_t stock_cap = 0;
    uint64_t seen_buckets = 0;
    int64_t seen_uidata_off = -1;
    int64_t seen_buckets_off = -1;
    int64_t seen_count_off = -1;
};

template <typename FeatureFn, typename SymFn, typename ConstFn>
inline Layout resolve_layout(FeatureFn&& feature_qualified, SymFn&& sig_sym, ConstFn&& sig_const) noexcept {
    Layout l{};
    if (!feature_qualified("markers.map_submenus")) return l;
    int64_t stock_cap = -1;
    int64_t seen_buckets = -1;
    const bool ok = sig_sym("ui/MapUiApp", &l.ui_app) && l.ui_app != 0 &&
                    sig_const("map/uiapp.data_off", &l.uiapp_data_off) &&
                    sig_const("map/cache.dirty", &l.cache_dirty) &&
                    sig_const("mapmenu/stock.cap", &stock_cap) &&
                    sig_const("mapmenu/altars.hdr", &l.hdrs[0]) &&
                    sig_const("mapmenu/towers.hdr", &l.hdrs[1]) &&
                    sig_const("mapmenu/water.hdr", &l.hdrs[2]) &&
                    sig_const("mapmenu/npcs.hdr", &l.hdrs[3]) &&
                    sig_const("mapmenu/seen.buckets", &seen_buckets) &&
                    sig_const("mapmenu/seen.uidata_off", &l.seen_uidata_off) &&
                    sig_const("mapmenu/seen.buckets_off", &l.seen_buckets_off) &&
                    sig_const("mapmenu/seen.count_off", &l.seen_count_off);
    if (!ok || stock_cap != static_cast<int64_t>(kStockCap) || seen_buckets != static_cast<int64_t>(kSeenBuckets)) {
        return {};
    }
    if (l.uiapp_data_off < 0 || l.uiapp_data_off > 0x1000 || l.cache_dirty < 0 || l.cache_dirty > 0x100000 ||
        l.seen_uidata_off <= 0 || l.seen_uidata_off > 0x100000 || l.seen_buckets_off < 0 ||
        l.seen_buckets_off > 0x100 || l.seen_count_off < 0 || l.seen_count_off > 0x100) {
        return {};
    }
    for (int64_t off : l.hdrs) {
        if (off < 0 || off > 0x100000) return {};
    }
    l.stock_cap = static_cast<uint64_t>(stock_cap);
    l.seen_buckets = static_cast<uint64_t>(seen_buckets);
    l.valid = true;
    return l;
}

inline bool checked_addr(uintptr_t base, int64_t off, size_t size, uintptr_t* out) noexcept {
    if (!out || base < 0x10000u || off < 0) return false;
    const auto uoff = static_cast<uintptr_t>(off);
    if (uoff > UINTPTR_MAX - base) return false;
    const uintptr_t addr = base + uoff;
    if (size > UINTPTR_MAX - addr) return false;
    *out = addr;
    return true;
}

struct SubmenuSample {
    bool valid = false;
    uint64_t count = 0;
    uint64_t capacity = 0;
};

inline SubmenuSample validate_submenu(uint64_t count, uint64_t cap, uint64_t expected_stock = kStockCap) noexcept {
    if (expected_stock == 0 || cap != expected_stock || count > expected_stock) return {};
    return {true, count, cap};
}

inline SubmenuSample validate_seen(uint64_t buckets, uint32_t count, uint64_t expected_buckets = kSeenBuckets,
                                   uint64_t expected_stock = kStockCap) noexcept {
    if (expected_buckets == 0 || expected_stock == 0 || buckets != expected_buckets || count > expected_stock) {
        return {};
    }
    return {true, static_cast<uint64_t>(count), expected_stock};
}

// Guarded read of all 5 row-129 counters using caller-provided read(dst, addr, n).
// Retained lists (altars, towers, water) are skipped whenever the screen is unbuilt or dirty (dirty != 0).
template <typename ReadFn>
inline std::array<SubmenuSample, kSubmenuCount> sample_memory(const Layout& l, uintptr_t state, ReadFn&& read,
                                                              bool* retained_clean = nullptr) noexcept {
    std::array<SubmenuSample, kSubmenuCount> out{};
    if (retained_clean) *retained_clean = false;
    if (!l.valid || state < 0x10000u) return out;

    // Retained lists (altars, towers, water): valid only when dirty == 0 (a completed rebuild ran).
    uintptr_t dirty_addr = 0;
    uint8_t dirty = 1;
    const bool clean = checked_addr(state, l.cache_dirty, sizeof(dirty), &dirty_addr) &&
                       read(&dirty, dirty_addr, sizeof(dirty)) && dirty == 0;
    if (retained_clean) *retained_clean = clean;
    if (clean) {
        for (size_t i = 0; i < kRetainedCount; ++i) {
            uintptr_t hdr = 0;
            uint64_t count = 0, cap = 0;
            if (checked_addr(state, l.hdrs[i], 24, &hdr) && read(&count, hdr + 8u, sizeof(count)) &&
                read(&cap, hdr + 16u, sizeof(cap))) {
                out[i] = validate_submenu(count, cap, l.stock_cap);
            }
        }
    }

    // Separately populated NPC list: read as it stands at entry.
    {
        uintptr_t hdr = 0;
        uint64_t count = 0, cap = 0;
        if (checked_addr(state, l.hdrs[3], 24, &hdr) && read(&count, hdr + 8u, sizeof(count)) &&
            read(&cap, hdr + 16u, sizeof(cap))) {
            out[3] = validate_submenu(count, cap, l.stock_cap);
        }
    }

    // Live SeenMapMarkers: app = *ui/MapUiApp, d = *(app + uiapp.data_off), require app, d, and *d live.
    {
        uintptr_t app = 0, data_ptr_addr = 0, d = 0, d0 = 0, set = 0;
        uintptr_t buckets_addr = 0, count_addr = 0;
        uint64_t buckets = 0;
        uint32_t count = 0;
        if (read(&app, l.ui_app, sizeof(app)) && app >= 0x10000u &&
            checked_addr(app, l.uiapp_data_off, sizeof(d), &data_ptr_addr) &&
            read(&d, data_ptr_addr, sizeof(d)) && d >= 0x10000u &&
            read(&d0, d, sizeof(d0)) && d0 != 0 &&
            checked_addr(d, l.seen_uidata_off, 0, &set) &&
            checked_addr(set, l.seen_buckets_off, sizeof(buckets), &buckets_addr) &&
            checked_addr(set, l.seen_count_off, sizeof(count), &count_addr) &&
            read(&buckets, buckets_addr, sizeof(buckets)) &&
            read(&count, count_addr, sizeof(count))) {
            out[4] = validate_seen(buckets, count, l.seen_buckets, l.stock_cap);
        }
    }
    return out;
}

struct SubmenuAction {
    const char* key = nullptr;
    const char* label = nullptr;
    bool need_end_prev = false;
    uint32_t prev_generation = 0;
    bool should_observe = false;
    bool warn_high = false;
    bool warn_full = false;
    uint32_t generation = 0;
    uint64_t capacity = 0;
    uint64_t last = 0;
    uint64_t peak = 0;
};

struct SubmenuBatch {
    std::array<SubmenuAction, kSubmenuCount> items{};
};

// UI-thread-only watch state for the five MapCanvas row-129 filter/seen counters (single owner in kiln-core).
class MapMenuWatch {
    struct Slot {
        uint64_t peak = 0;
        uint64_t reported_peak = 0;
        uint64_t reported_cap = 0;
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
    uint32_t epoch_ = 1;
    uint64_t last_session_ = 0;
    std::array<Slot, kSubmenuCount> slots_{};

public:
    void reset() noexcept {
        last_sample_ms_ = 0;
        have_sample_ms_ = false;
        epoch_ = 1;
        last_session_ = 0;
        for (auto& s : slots_) s.reset();
    }

    bool due_to_read(uint64_t client_session, uint64_t now_ms) const noexcept {
        if (client_session == 0) return false;
        if (!have_sample_ms_ || client_session != last_session_) return true;
        return now_ms >= last_sample_ms_ && (now_ms - last_sample_ms_) >= kWatchIntervalMs;
    }

    // Call on world stop / session end to retire observed entries cleanly.
    SubmenuBatch on_session_ended(uint64_t active_session) noexcept {
        SubmenuBatch out{};
        if (active_session != 0 || last_session_ == 0) return out;
        const uint32_t prev = epoch_;
        bool any = false;
        for (size_t i = 0; i < kSubmenuCount; ++i) {
            out.items[i].key = kKeys[i];
            out.items[i].label = kLabels[i];
            if (slots_[i].observed_in_gen) {
                out.items[i].need_end_prev = true;
                out.items[i].prev_generation = prev;
                any = true;
            }
            slots_[i].reset();
        }
        if (any) ++epoch_;
        last_session_ = 0;
        have_sample_ms_ = false;
        return out;
    }

    SubmenuBatch update(uint64_t client_session, const std::array<SubmenuSample, kSubmenuCount>& samples,
                        uint64_t now_ms) noexcept {
        SubmenuBatch out{};
        if (client_session == 0) return out;

        if (last_session_ != 0 && client_session != last_session_) {
            const uint32_t prev = epoch_;
            ++epoch_;
            for (size_t i = 0; i < kSubmenuCount; ++i) {
                out.items[i].key = kKeys[i];
                out.items[i].label = kLabels[i];
                if (slots_[i].observed_in_gen) {
                    out.items[i].need_end_prev = true;
                    out.items[i].prev_generation = prev;
                }
                slots_[i].reset();
            }
        }
        last_session_ = client_session;
        last_sample_ms_ = now_ms;
        have_sample_ms_ = true;

        for (size_t i = 0; i < kSubmenuCount; ++i) {
            SubmenuAction& act = out.items[i];
            act.key = kKeys[i];
            act.label = kLabels[i];
            const SubmenuSample& s = samples[i];
            if (!s.valid) continue;
            Slot& slot = slots_[i];
            if (s.count > slot.peak) slot.peak = s.count;

            const bool hit_full = slot.peak >= s.capacity;
            const bool hit_high = slot.peak >= threshold_85(s.capacity);
            if (hit_full && !slot.warned_full) {
                slot.warned_full = true;
                slot.warned_high = true;
                act.warn_full = true;
            } else if (hit_high && !slot.warned_high) {
                slot.warned_high = true;
                act.warn_high = true;
            }

            act.generation = epoch_;
            act.capacity = s.capacity;
            act.last = s.count;
            act.peak = slot.peak;

            const bool changed = !slot.observed_in_gen || slot.peak != slot.reported_peak ||
                                 s.capacity != slot.reported_cap;
            if (changed || act.warn_high || act.warn_full) {
                act.should_observe = true;
                slot.observed_in_gen = true;
                slot.reported_peak = slot.peak;
                slot.reported_cap = s.capacity;
            }
        }
        return out;
    }

    static KilnLimitScope instance_scope(uint32_t generation) noexcept {
        return KilnLimitScope{KILN_LIMIT_SCOPE_INSTANCE, KILN_WORLD_CLIENT, generation, 0u};
    }

    static KilnLimitObserve build_observe(KilnOwner owner, const SubmenuAction& act) noexcept {
        KilnLimitObserve obs{};
        obs.size = sizeof obs;
        obs.flags = KILN_LIMIT_OBSERVE_PEAK_ONLY;
        obs.owner = owner;
        obs.key = KilnStr{act.key, act.key ? std::strlen(act.key) : 0u};
        obs.scope = instance_scope(act.generation);
        obs.readiness = KILN_CAPACITY_NOT_READY;
        obs.stock_capacity = kStockCap;
        obs.effective_capacity = act.capacity;
        obs.game_used = std::min(act.last, act.capacity);
        obs.peak_used = act.peak;
        static constexpr char kPhase[] = "watch";
        obs.phase = KilnStr{kPhase, sizeof(kPhase) - 1};
        return obs;
    }
};

}  // namespace kiln::uivalues::mapmenu
