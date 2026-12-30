// SPDX-License-Identifier: MIT
// gate: exempt kiln record (portable building-material pool pager state machine; no direct game memory access)
// Paging past the running game's native building-material pool width (64 on older builds, 105 on newer builds;
// LIMITS.md rows 5-6, PLAN-2.md part 2a step 2).
//
// Invariants:
//  1. When every served pool fits in native_width (clean or unpressured games), Pager::has_paged_pools() is false,
//     no paging hooks are installed, and zero paging memory is allocated.
//  2. Only building-material groups 2..5 (Terrain, Wall/custom non-roof, Roof/custom roof, Overgrowth) are ever paged.
//     Arrows (0), spells (1), and bait (6) are never touched.
//  3. Backing lists preserve deterministic original item IDs and per-item totals; no fake item IDs are ever inserted.
//  4. Every slice written to MaterialPoolLookup, SelectorGroup, or MaterialPreview is bounded by min(native_width, preview_cap).
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "pool_room.h"

namespace kwt::pool_pager {

inline constexpr uint32_t kSelectorGroups = 7;
inline constexpr uint32_t kFirstMaterialGroup = 2;
inline constexpr uint32_t kLastMaterialGroup = 5;
inline constexpr uint32_t kMaxActiveSlice = 255;
inline constexpr uint32_t kMaxBackingRows = 65535;

// ui/AmmoCycle sret status codes (verified across clients 26404966..27410447 under ui.ammo.list).
// kiln-game-value: kept: ui/AmmoCycle sret ok status byte (0x00), checked by ui/AmmoCycleReturn cmp byte [rsp+0x88], 0
inline constexpr uint8_t kCycleStatusOk = 0x00;
// kiln-game-value: kept: ui/AmmoCycle sret zero-delta status byte (0x06), checked across clients 26404966..27410447
inline constexpr uint8_t kCycleStatusZeroDelta = 0x06;
// kiln-game-value: kept: ui/AmmoCycle sret empty/unselected status byte (0x1f), checked across clients 26404966..27410447
inline constexpr uint8_t kCycleStatusEmpty = 0x1f;

// 24-byte row stored in SelectorGroup::inline_rows (item +0, container_key +4, slot +8, stock +16).
struct SelectorRow {
    uint32_t item = 0;
    uint32_t container_key = 0;
    uint8_t slot = 0;
    uint8_t pad[7]{};
    uint64_t stock = 0;
};
// kiln-game-value: sigdb build/pool.cache_count / build/pool.stack_max (24-byte selector row)
static_assert(sizeof(SelectorRow) == 24);
// kiln-game-value: sigdb build/client.MaterialRowAdd stock field offset (+0x10)
static_assert(offsetof(SelectorRow, stock) == 16);

struct PagedPoolConfig {
    uint32_t pool_id = 0;
    uint8_t group_index = 3;  // 2=Terrain, 3=Wall/custom non-roof, 4=Roof/custom roof, 5=Overgrowth
    std::string name;
    std::vector<uint32_t> items;  // deterministic served item order from pools.merged
    bool shared_group_full = false;
};

struct GatherFrame {
    uintptr_t groups_ptr = 0;
    bool current_only = false;
    bool finalized = false;
    std::array<bool, kSelectorGroups> rebuilding{};
    std::array<uint8_t, kSelectorGroups> mode{};
    std::array<uint32_t, kSelectorGroups> entry_selected_item{};
    std::array<std::vector<SelectorRow>, kSelectorGroups> staged{};

    void reset(uintptr_t ptr = 0, bool cur_only = false) noexcept {
        groups_ptr = ptr;
        current_only = cur_only;
        finalized = false;
        rebuilding.fill(false);
        mode.fill(0);
        entry_selected_item.fill(0);
        for (auto& v : staged) v.clear();
    }
};

struct CycleOutcome {
    uint8_t status = kCycleStatusEmpty;
    uint32_t item = 0;
    uint32_t page = 0;
    uint32_t page_count = 0;
    uint32_t slice_count = 0;
    uint64_t local_selected = 0;
    bool has_selected = false;
};

class Pager {
public:
    struct GroupState {
        bool paged = false;
        uint32_t active_page = 0;
        uint32_t remembered_item = 0;
        uint8_t last_mode = 0xff;
        std::vector<SelectorRow> backing;
    };

    void clear() {
        native_width_ = pool_room::kFallbackCapacity;
        preview_cap_ = pool_room::kFallbackCapacity;
        pools_.clear();
        for (auto& g : groups_) g = GroupState{};
    }

    // Configures paging for the served pools that exceed page_size().
    // Returns true only when at least one building-material pool requires paging.
    bool configure(uint32_t native_width, uint32_t preview_cap, std::vector<PagedPoolConfig> pools) {
        clear();
        native_width_ = std::clamp<uint32_t>(native_width, 1, kMaxActiveSlice);
        preview_cap_ = std::clamp<uint32_t>(preview_cap ? preview_cap : native_width_, 1, 4096);
        const uint32_t psize = page_size();
        for (auto& p : pools) {
            if (p.group_index < kFirstMaterialGroup || p.group_index > kLastMaterialGroup) continue;
            if (p.items.size() <= psize && !p.shared_group_full) continue;
            groups_[p.group_index].paged = true;
            pools_.push_back(std::move(p));
        }
        return !pools_.empty();
    }

    bool has_paged_pools() const noexcept { return !pools_.empty(); }
    uint32_t native_width() const noexcept { return native_width_; }
    uint32_t preview_cap() const noexcept { return preview_cap_; }
    uint32_t page_size() const noexcept { return std::min(native_width_, preview_cap_); }
    size_t paged_pool_count() const noexcept { return pools_.size(); }

    bool is_group_paged(uint32_t g) const noexcept {
        return g >= kFirstMaterialGroup && g <= kLastMaterialGroup && groups_[g].paged;
    }

    const GroupState& group(uint32_t g) const noexcept {
        return groups_[g < kSelectorGroups ? g : 0];
    }

    uint32_t page_count(uint32_t g) const noexcept {
        if (!is_group_paged(g)) return 0;
        const size_t n = groups_[g].backing.size();
        const uint32_t ps = page_size();
        return n ? static_cast<uint32_t>((n + ps - 1) / ps) : 0;
    }

    void begin_group(GatherFrame& f, uint32_t g, uint8_t mode, uint32_t cur_selected_item) {
        if (!is_group_paged(g)) return;
        f.rebuilding[g] = true;
        f.mode[g] = mode;
        f.entry_selected_item[g] = cur_selected_item;
        f.staged[g].clear();
        if (cur_selected_item != 0 && groups_[g].remembered_item == 0)
            groups_[g].remembered_item = cur_selected_item;
    }

    // Mirrors build/client.MaterialRowAdd + its count helper (0xeb4380) without overflowing inline_rows.
    // Returns true when handled (caller cancels native MaterialRowAdd).
    bool record_row_add(GatherFrame& f, uint32_t g, uint8_t mode, uint32_t item, uint32_t raw_count,
                        uint32_t has_instance, uint32_t container_key, uint8_t slot, uint8_t pool_row) {
        if (!is_group_paged(g) || !f.rebuilding[g]) return false;
        if (item == 0) return true;
        const uint64_t amount = has_instance ? 1ull : static_cast<uint64_t>(raw_count);
        auto& rows = f.staged[g];
        for (auto& r : rows) {
            if (r.item == item) {
                r.stock = amount > UINT64_MAX - r.stock ? UINT64_MAX : r.stock + amount;
                return true;
            }
        }
        // Modes 1 (Last Used) and 4 (Favorites) only append when pool_row != 0.
        if (pool_row == 0 && (mode == 1 || mode == 4)) return true;
        if (rows.size() >= kMaxBackingRows) return true;
        SelectorRow row{};
        row.item = item;
        row.container_key = container_key;
        row.slot = slot;
        row.stock = amount;
        rows.push_back(row);
        return true;
    }

    // Finalizes a staged paged group, applies mode filtering/sorting (and optional tool-policy filter),
    // reconciles or clears focus by original item ID, and writes the active page slice (<= min(page_size(), out_cap)).
    void finalize_group(const GatherFrame& f, uint32_t g, uint8_t mode, SelectorRow* out_rows, uint32_t out_cap,
                        uint32_t* out_count, uint64_t* out_selected, uint8_t* out_has_selected,
                        const std::vector<uint32_t>* allowed_items = nullptr) {
        if (out_count) *out_count = 0;
        if (out_selected) *out_selected = 0;
        if (out_has_selected) *out_has_selected = 0;
        if (!is_group_paged(g) || !f.rebuilding[g]) return;

        auto& st = groups_[g];
        std::vector<SelectorRow> next;
        next.reserve(f.staged[g].size());
        for (const auto& r : f.staged[g]) {
            if (allowed_items != nullptr &&
                std::find(allowed_items->begin(), allowed_items->end(), r.item) == allowed_items->end())
                continue;
            // Modes 0 (Backpack & Magic Chests) and 2 (By Amount) drop zero-stock entries.
            if ((mode == 0 || mode == 2) && r.stock == 0) continue;
            next.push_back(r);
        }
        if (mode == 2) {
            std::stable_sort(next.begin(), next.end(),
                             [](const SelectorRow& a, const SelectorRow& b) { return a.stock > b.stock; });
        }

        const uint32_t eff_ps = std::max<uint32_t>(1, std::min(page_size(), out_cap ? out_cap : page_size()));
        const uint32_t want_item = st.remembered_item ? st.remembered_item : f.entry_selected_item[g];
        const bool mode_changed = (st.last_mode != 0xff && st.last_mode != mode);
        const bool filter_applied = (allowed_items != nullptr);

        st.backing = std::move(next);
        st.last_mode = mode;

        const size_t total = st.backing.size();
        const uint32_t pages = total ? static_cast<uint32_t>((total + eff_ps - 1) / eff_ps) : 0;

        size_t focus_idx = SIZE_MAX;
        if (want_item != 0) {
            for (size_t i = 0; i < total; ++i) {
                if (st.backing[i].item == want_item) {
                    focus_idx = i;
                    break;
                }
            }
        }

        if (focus_idx == SIZE_MAX) {
            // Selected item was removed, depleted in mode 0/2, or filtered out: clear focus.
            st.remembered_item = 0;
            if (pages == 0) st.active_page = 0;
            else if (st.active_page >= pages) st.active_page = pages - 1;
        } else {
            st.remembered_item = st.backing[focus_idx].item;
            if (mode_changed || filter_applied || st.active_page >= pages) {
                st.active_page = static_cast<uint32_t>(focus_idx / eff_ps);
            }
        }

        write_active_slice(st, eff_ps, out_rows, out_cap, out_count, out_selected, out_has_selected);
    }

    // Steps across the full backing list (wrapping cleanly across pages for both positive and negative deltas),
    // updates active_page & remembered_item, and writes the new page's slice into out_rows.
    CycleOutcome cycle_group(uint32_t g, int8_t delta, uint64_t cur_selected_idx, bool cur_has_selected,
                             SelectorRow* out_rows, uint32_t out_cap) {
        CycleOutcome res{};
        if (!is_group_paged(g)) return res;
        auto& st = groups_[g];
        const size_t total = st.backing.size();
        if (total == 0) {
            res.status = kCycleStatusEmpty;
            return res;
        }
        if (delta == 0) {
            res.status = kCycleStatusZeroDelta;
            return res;
        }

        const uint32_t eff_ps = std::max<uint32_t>(1, std::min(page_size(), out_cap ? out_cap : page_size()));
        const uint32_t pages = static_cast<uint32_t>((total + eff_ps - 1) / eff_ps);
        if (st.active_page >= pages) st.active_page = pages - 1;

        size_t start_idx = SIZE_MAX;
        if (cur_has_selected) {
            const size_t cand = static_cast<size_t>(st.active_page) * eff_ps + static_cast<size_t>(cur_selected_idx);
            if (cand < total) start_idx = cand;
        }
        if (start_idx == SIZE_MAX && st.remembered_item != 0) {
            for (size_t i = 0; i < total; ++i) {
                if (st.backing[i].item == st.remembered_item) {
                    start_idx = i;
                    break;
                }
            }
        }

        size_t next_idx = 0;
        if (start_idx == SIZE_MAX) {
            // Focus was cleared (e.g. previously selected item was removed): recover cleanly without sticking.
            next_idx = delta > 0 ? 0 : (total - 1);
        } else {
            const int64_t mod = static_cast<int64_t>(total);
            int64_t pos = (static_cast<int64_t>(start_idx) + static_cast<int64_t>(delta)) % mod;
            if (pos < 0) pos += mod;
            next_idx = static_cast<size_t>(pos);
        }

        st.active_page = static_cast<uint32_t>(next_idx / eff_ps);
        st.remembered_item = st.backing[next_idx].item;

        uint32_t written = 0;
        uint64_t local_sel = 0;
        uint8_t has_sel = 0;
        write_active_slice(st, eff_ps, out_rows, out_cap, &written, &local_sel, &has_sel);

        res.status = kCycleStatusOk;
        res.item = st.remembered_item;
        res.page = st.active_page;
        res.page_count = pages;
        res.slice_count = written;
        res.local_selected = local_sel;
        res.has_selected = has_sel != 0;
        return res;
    }

    // Explicit page turn (e.g. page next/prev outside the item list): preserves remembered_item off-page.
    bool set_page(uint32_t g, uint32_t page, SelectorRow* out_rows = nullptr, uint32_t out_cap = 0,
                  uint32_t* out_count = nullptr, uint64_t* out_selected = nullptr,
                  uint8_t* out_has_selected = nullptr) {
        if (!is_group_paged(g)) return false;
        auto& st = groups_[g];
        const size_t total = st.backing.size();
        const uint32_t eff_ps = std::max<uint32_t>(1, std::min(page_size(), out_cap ? out_cap : page_size()));
        const uint32_t pages = total ? static_cast<uint32_t>((total + eff_ps - 1) / eff_ps) : 0;
        st.active_page = pages ? std::min(page, pages - 1) : 0;
        if (out_rows || out_count || out_selected || out_has_selected) {
            write_active_slice(st, eff_ps, out_rows, out_cap, out_count, out_selected, out_has_selected);
        }
        return pages > 0;
    }

    // Tracks direct picks (e.g. eyedropper, hotbar event, or UI selection): jumps active_page to hold item.
    bool on_pick(uint32_t g, uint32_t item) {
        if (!is_group_paged(g) || item == 0) return false;
        auto& st = groups_[g];
        st.remembered_item = item;
        const uint32_t ps = page_size();
        for (size_t i = 0; i < st.backing.size(); ++i) {
            if (st.backing[i].item == item) {
                st.active_page = static_cast<uint32_t>(i / ps);
                return true;
            }
        }
        for (const auto& p : pools_) {
            if (p.group_index != g) continue;
            for (size_t i = 0; i < p.items.size(); ++i) {
                if (p.items[i] == item) {
                    st.active_page = static_cast<uint32_t>(i / ps);
                    return true;
                }
            }
        }
        return false;
    }

    // Syncs remembered_item after ui/AmmoFinalizer without disturbing active_page.
    void sync_selection(uint32_t g, uint32_t item, bool has_selected) {
        if (!is_group_paged(g)) return;
        if (has_selected && item != 0) groups_[g].remembered_item = item;
    }

    // Intercepts build/MaterialPoolLookup's {data, count} span BEFORE MaterialPoolCacheFill's stack loop.
    // Returns false when raw_count <= native_width_ (clean/unpressured path untouched).
    // Returns true and fills slice_buf[0..*out_count) (<= native_width_) when raw_count > native_width_.
    bool slice_for_pool_lookup(const uint32_t* raw_data, uint64_t raw_count, uint32_t* slice_buf,
                               uint32_t slice_cap, uint64_t* out_count) const {
        if (!raw_data || raw_count <= native_width_ || !slice_buf || !slice_cap || !out_count) return false;
        const uint32_t cap = std::min<uint32_t>({native_width_, page_size(), slice_cap});

        const PagedPoolConfig* matched = nullptr;
        for (const auto& p : pools_) {
            if (p.items.size() == raw_count && p.items.front() == raw_data[0] &&
                p.items.back() == raw_data[raw_count - 1] &&
                std::memcmp(p.items.data(), raw_data, static_cast<size_t>(raw_count) * sizeof(uint32_t)) == 0) {
                matched = &p;
                break;
            }
        }

        if (matched) {
            const auto& st = groups_[matched->group_index];
            uint64_t n = 0;
            const auto in_pool = [&](uint32_t id) {
                return std::find(matched->items.begin(), matched->items.end(), id) != matched->items.end();
            };
            const auto emit_unique = [&](uint32_t id) {
                if (n >= cap) return;
                for (uint64_t i = 0; i < n; ++i) {
                    if (slice_buf[i] == id) return;
                }
                slice_buf[n++] = id;
            };

            // 1. Prioritize items currently visible on the selector's active page that actually belong to this pool
            //    (preserves mode 2 sort-by-amount winners and mode 0 owned items without ever leaking rows from a
            //    different pool that shares the same selector group).
            if (!st.backing.empty()) {
                const uint32_t bpages = static_cast<uint32_t>((st.backing.size() + cap - 1) / cap);
                const uint32_t bpage = bpages ? std::min(st.active_page, bpages - 1) : 0;
                const size_t bstart = static_cast<size_t>(bpage) * cap;
                const size_t bend = std::min(st.backing.size(), bstart + cap);
                for (size_t i = bstart; i < bend && n < cap; ++i) {
                    if (in_pool(st.backing[i].item)) emit_unique(st.backing[i].item);
                }
            }
            // 2. Include remembered_item when it belongs to this pool and room remains (e.g. direct pick before gather).
            if (st.remembered_item != 0 && in_pool(st.remembered_item)) {
                emit_unique(st.remembered_item);
            }
            // 3. Fill remaining room (or the full active page before first gather) from this pool's own active page so
            //    MaterialPoolCacheFill always caches real members of this pool and never returns cross-pool items.
            const size_t total = matched->items.size();
            const uint32_t pages = static_cast<uint32_t>((total + cap - 1) / cap);
            const uint32_t page = pages ? std::min(st.active_page, pages - 1) : 0;
            const size_t start = static_cast<size_t>(page) * cap;
            const size_t end = std::min(total, start + cap);
            for (size_t i = start; i < end && n < cap; ++i) {
                emit_unique(matched->items[i]);
            }
            *out_count = n;
            return true;
        }

        // Defensive fallback for an unrecognized >native_width span: bound to cap so cache fill never traps.
        const uint32_t n = static_cast<uint32_t>(std::min<uint64_t>(raw_count, cap));
        if (n) std::memcpy(slice_buf, raw_data, size_t{n} * sizeof(uint32_t));
        *out_count = n;
        return true;
    }

    uint64_t bound_preview_count(uint64_t count) const noexcept {
        return std::min<uint64_t>(count, static_cast<uint64_t>(preview_cap_));
    }

private:
    static void write_active_slice(const GroupState& st, uint32_t eff_ps, SelectorRow* out_rows, uint32_t out_cap,
                                   uint32_t* out_count, uint64_t* out_selected, uint8_t* out_has_selected) {
        const size_t total = st.backing.size();
        if (total == 0) {
            if (out_count) *out_count = 0;
            if (out_selected) *out_selected = 0;
            if (out_has_selected) *out_has_selected = 0;
            return;
        }
        const size_t start = static_cast<size_t>(st.active_page) * eff_ps;
        const size_t end = std::min(total, start + eff_ps);
        const size_t n = std::min<size_t>(end > start ? end - start : 0, out_cap ? out_cap : eff_ps);
        if (out_rows && n) std::memcpy(out_rows, st.backing.data() + start, n * sizeof(SelectorRow));
        if (out_count) *out_count = static_cast<uint32_t>(n);

        uint64_t local_sel = 0;
        uint8_t has_sel = 0;
        if (st.remembered_item != 0) {
            for (size_t i = 0; i < n; ++i) {
                if (st.backing[start + i].item == st.remembered_item) {
                    local_sel = static_cast<uint64_t>(i);
                    has_sel = 1;
                    break;
                }
            }
        }
        if (out_selected) *out_selected = local_sel;
        if (out_has_selected) *out_has_selected = has_sel;
    }

    uint32_t native_width_ = pool_room::kFallbackCapacity;
    uint32_t preview_cap_ = pool_room::kFallbackCapacity;
    std::vector<PagedPoolConfig> pools_;
    std::array<GroupState, kSelectorGroups> groups_{};
};

#ifdef _WIN32
struct HookProbe {
    bool ready = false;
    int64_t group_active_offset = 0;
    std::string reason;
};

// Verifies every client hook target and sigdb constant needed to page pools past native_width.
// Does NOT install any hooks. Always returns ready=false on dedicated servers (servers never install UI hooks).
HookProbe probe_hooks(const KilnApi* api, const pool_room::Probe& room);

// Installs paging hooks on the client ONLY when paged_pools has at least one pool > native_width.
// Atomic: on any failure, unsubscribes all already-installed hooks in reverse order and returns false.
bool arm(const KilnApi* api, KilnOwner owner, const pool_room::Probe& room, const HookProbe& hooks_probe,
         std::vector<PagedPoolConfig> paged_pools, std::string* why);

void disarm() noexcept;
bool armed() noexcept;
#endif

}  // namespace kwt::pool_pager
