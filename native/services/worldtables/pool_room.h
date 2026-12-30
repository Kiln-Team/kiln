// SPDX-License-Identifier: MIT
// gate: exempt kiln record (portable pool layout validation and room policy; no direct game memory access)
// Actual room in a building material pool (LIMITS.md rows 5-6, PLAN-2.md part 2a):
// Newer game builds widen all three material-pool consumers (MaterialPoolCacheFill, MaterialSelector, MaterialPreview)
// from 64 to 105 inline 24-byte entries. Every value comes from sigdb captures on the running executable; this header
// checks the captures against each other and derives the narrowest qualified width without hard-coding build hashes or
// struct offsets. A failed check or mismatched operand falls back to the 64-entry baseline.
#pragma once
#include <algorithm>
#include <cstdint>
#include <string>

#if defined(_WIN32) || defined(KWT_PAGER_HOST_TEST)
#include "kiln_api.h"
#include "services/kiln_hooks.h"
#endif

namespace kwt::pool_room {

inline constexpr uint32_t kFallbackCapacity = 64;
inline constexpr uint32_t kMaxLogicalCapacity = 65535;
inline constexpr uint32_t kMaxStackCounter = 255;  // MaterialPoolCacheFill uses an 8-bit counter (sil)

// Per-build captures from sigdb/symbols/{client,server}.d/material-pool-room.json.
struct Layout {
    // Shared (client + server): MaterialPoolLookup & MaterialPoolCacheFill
    int64_t stack_max = 0;       // cmp sil, imm8 (64 on 26404966..26430625, 105 from 27054636 on)
    int64_t cache_count = 0;     // u8 count offset in one cache entry (stack_max * row_bytes)
    int64_t cache_cells = 0;     // u64 cell_count offset (cache_count + 8)
    int64_t cache_stride = 0;    // one cache entry's stride (cache_cells + 8)
    int64_t item_pool_ref = 0;   // ItemInfo offset read by MaterialPoolLookup (cross-checked with reflection)

    // Client-only: SelectorGroup ctor / MaterialSelector
    int64_t selector_cap = 0;       // inline row capacity initialized in SelectorGroup ctor
    int64_t selector_inline = 0;    // offset of inline_rows from SelectorGroup start (0x28)
    int64_t selector_selected = 0;  // offset of selected u64 (selector_inline + selector_cap * row_bytes)
    int64_t selector_valid = 0;     // offset of has_selected u8 (selector_selected + 8)
    int64_t selector_mode = 0;      // offset of sort mode u8 (selector_valid + 8)
    int64_t selector_stride = 0;    // SelectorGroup stride (selector_mode + 16)
    int64_t ammo_group_stride = 0;  // optional cross-check against ui/ammo.group_stride (0 = absent)

    // Client-only: tools/MaterialPreview ctor + teardown
    int64_t preview_cap = 0;       // inline row capacity initialized in MaterialPreview
    int64_t preview_guard_lo = 0;  // teardown cmp rax, preview_cap
    int64_t preview_guard_hi = 0;  // teardown cmp rax, preview_cap + 1

    // Server-only: dedicated server player_ui program descriptor update pointer is null (never runs cache fill)
    bool server_player_ui_inactive = false;

    int64_t row_bytes() const noexcept {
        return stack_max > 0 && cache_count > 0 && cache_count % stack_max == 0 ? cache_count / stack_max : 0;
    }
};

struct Resolution {
    bool qualified = false;
    bool paging_eligible = false;  // true only when native layout + paging sites/pairing qualify
    uint32_t native_width = kFallbackCapacity;
    uint32_t cache_width = 0;
    uint32_t selector_width = 0;
    uint32_t preview_width = 0;
    uint32_t row_bytes = 0;
    std::string reason;  // empty when qualified
};

inline std::string check_cache(const Layout& l, uint32_t expected_item_pool_ref = UINT32_MAX) {
    if (l.stack_max < 1 || l.stack_max > static_cast<int64_t>(kMaxStackCounter))
        return "pool cache stack maximum is outside 1..255";
    const int64_t rb = l.row_bytes();
    if (rb != 24)
        return "building material rows must be 24 bytes";
    if (l.cache_cells != l.cache_count + 8 || l.cache_stride != l.cache_cells + 8)
        return "pool cache count, cell-count and stride offsets do not form one cache entry";
    if (l.item_pool_ref <= 0 || l.item_pool_ref >= 0x10000 || (l.item_pool_ref % 4) != 0)
        return "pool lookup item-pool reference offset is out of range";
    if (expected_item_pool_ref != UINT32_MAX && l.item_pool_ref != static_cast<int64_t>(expected_item_pool_ref))
        return "pool lookup item-pool offset disagrees with reflected ItemInfo.equipment.voxelBlueprintMaterialPool";
    return "";
}

inline std::string check_selector(const Layout& l, int64_t rb) {
    if (l.selector_cap < 1 || l.selector_cap > 4096)
        return "material selector inline capacity is out of range";
    if (l.selector_inline <= 0 || l.selector_inline >= 0x100 || (l.selector_inline % 8) != 0)
        return "material selector inline buffer offset is out of range";
    if (l.selector_selected != l.selector_inline + l.selector_cap * rb)
        return "material selector selected-index offset disagrees with inline capacity and row size";
    if (l.selector_valid != l.selector_selected + 8 || l.selector_mode != l.selector_valid + 8 ||
        l.selector_stride != l.selector_mode + 16)
        return "material selector tail offsets and group stride do not form one group";
    if (l.ammo_group_stride != 0 && l.ammo_group_stride != l.selector_stride)
        return "material selector stride disagrees with ui/ammo.group_stride";
    return "";
}

inline std::string check_preview(const Layout& l) {
    if (l.preview_cap < 1 || l.preview_cap > 4096)
        return "material preview inline capacity is out of range";
    if (l.preview_guard_lo != l.preview_cap || l.preview_guard_hi != l.preview_cap + 1)
        return "material preview teardown guards disagree with inline capacity";
    return "";
}

// Resolves the narrowest qualified native pool width across all required consumers on this side.
// Any missing or inconsistent operand leaves qualified = false and native_width = kFallbackCapacity (64).
// A locally larger preview or selector alone never authorizes widening past the narrowest qualified consumer.
inline Resolution resolve(const Layout& l, bool is_client, uint32_t expected_item_pool_ref = UINT32_MAX) {
    Resolution r;
    if (std::string why = check_cache(l, expected_item_pool_ref); !why.empty()) {
        r.reason = std::move(why);
        return r;
    }
    const int64_t rb = l.row_bytes();
    r.cache_width = static_cast<uint32_t>(l.stack_max);
    r.row_bytes = static_cast<uint32_t>(rb);
    if (!is_client) {
        if (!l.server_player_ui_inactive) {
            r.reason = "dedicated server player_ui descriptor update pointer was not proved inactive";
            return r;
        }
        r.qualified = true;
        r.native_width = r.cache_width;
        return r;
    }
    if (std::string why = check_selector(l, rb); !why.empty()) {
        r.reason = std::move(why);
        return r;
    }
    if (std::string why = check_preview(l); !why.empty()) {
        r.reason = std::move(why);
        return r;
    }
    r.selector_width = static_cast<uint32_t>(l.selector_cap);
    r.preview_width = static_cast<uint32_t>(l.preview_cap);
    r.native_width = std::min({r.cache_width, r.selector_width, r.preview_width});
    r.qualified = true;
    return r;
}

// Effective capacity reported for one pool in budgets, status, and kiln.limits:
// clean/unpressured pools (total_used <= stock_capacity) report the running build's native width (64 or 105)
// so clean games stay unchanged rather than falsely reporting expanded=true; pools that exceed native width
// report the active paged/logical capacity (up to kMaxLogicalCapacity).
inline uint32_t reported_pool_capacity(uint64_t total_used, uint32_t stock_capacity,
                                       uint32_t logical_capacity) noexcept {
    return total_used > stock_capacity && logical_capacity > stock_capacity ? logical_capacity : stock_capacity;
}

// Sanitizes a pool debug name or mod:key into a valid lowercase kiln.limits catalogue instance key:
// "building.materials.<sanitized>" (allowed runtime characters per limits.h/Limits.cs: a-z, 0-9, '_', '.'; no '-' or 0x... pointer-like suffix).
inline std::string limit_key_for_pool(const std::string& pool) {
    std::string suffix;
    suffix.reserve(pool.size() + 2);
    for (char c : pool) {
        if (c >= 'A' && c <= 'Z') suffix.push_back(static_cast<char>(c - 'A' + 'a'));
        else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_') suffix.push_back(c);
        else suffix.push_back('_');
    }
    if (suffix.empty()) suffix = "unknown";
    if (suffix.size() >= 10 && suffix[0] == '0' && suffix[1] == 'x') suffix.insert(0, "p_");
    std::string out = "building.materials." + suffix;
    if (out.size() > 95) out.resize(95);
    return out;
}

#if defined(_WIN32) || defined(KWT_PAGER_HOST_TEST)
struct Probe {
    Resolution resolved;
    Layout layout;
};

inline bool code_clean(const KilnHooksApi* hooks, uintptr_t addr, size_t span) noexcept {
    if (!addr || !hooks || hooks->header.size < offsetof(KilnHooksApi, code_state) + sizeof(hooks->code_state) ||
        !hooks->code_state) return false;
    uint32_t state = KILN_CODE_UNKNOWN;
    uint64_t generation = 0;
    return hooks->code_state(addr, span, &state, &generation) == KILN_OK &&
           (state == KILN_CODE_ORIGINAL || state == KILN_CODE_MANAGED);
}

Probe probe(const KilnApi* api, uint32_t expected_item_pool_ref);
#endif

}  // namespace kwt::pool_room
