// SPDX-License-Identifier: MIT
// gate: binder inventoryState (page_list.cpp's binder: the sigdb names its layout resolves through the constant lookup
// page_list.cpp passes in, and plain reads and writes of the list header bytes it is given)
// kiln.items: backpack page-list growth past 16 pages / 128 slots (kiln#533; docs/re/items.md). Plain logic: no
// Windows, no game memory of its own, so tests/page_list_test.cpp runs it under ASan/UBSan and TSan on Linux.
//
// Eight inventory routines (adding items, pickup, looting, Shift-click in, crafting, QuickStack, hotbar/backpack moves)
// allocate a 16-entry inline page list on their stack with allocator = 0 and pass it to items/CollectAddPages or
// items/CollectAllPages. Past 16 pages (128 slots), the collector's fallible grow sees no allocator and silently drops
// the 17th and later pages. At entry to both collectors, when the list matches the exact fresh 16-entry inline vector
// (data pointing at its own inline room, count 0, capacity 16, known grow function, allocator 0), Kiln writes its
// bounded tagged allocator into the allocator field. Lists of 16 pages or fewer never allocate; larger lists grow and
// are freed through the game's own resize and caller cleanup. Other callers' lists (such as MoveAll's 32-entry list) do
// not match and stay untouched.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "../ui/bounded_allocator.h"

namespace kitems::page_list {

// The allocator table's room (slots of 8 bytes): its two slots must fall inside it.
inline constexpr size_t kTableSlots = 32;
// Kiln's own 1 KiB ceiling for one page-list buffer (up to 64 entries of 16 bytes; a player has at most 31 pages).
inline constexpr size_t kMaxBufferBytes = 1024;  // kiln-game-value: not a game value: Kiln's own 1 KiB bound for one page-list buffer

// Vector header offsets, inline room offset/capacity, grow function address, and allocator interface, all from sigdb
// (feature items.page_list_growth).
struct Layout {
    size_t vec_count = 0, vec_cap = 0, vec_grow = 0, vec_alloc = 0, inline_off = 0;
    uint64_t inline_cap = 0;
    size_t entry_bytes = 0;
    uintptr_t grow_fn = 0;
    size_t alloc_slot = 0, free_slot = 0, alloc_align = 0;
    uintptr_t alloc_tag = 0;
};

// Reads and checks every capture; returns nullptr when the layout holds, else a short reason (leaving *out untouched).
template <class Constant>
const char* resolve_layout(Constant constant, uintptr_t grow_fn, Layout* out) {
    if (!out) return "no layout";
    if (!grow_fn) return "items/PageListGrow did not resolve";
    const char* const names[] = {
        "items/page_list.vec_count",  "items/page_list.vec_cap",    "items/page_list.vec_grow",
        "items/page_list.vec_alloc",  "items/page_list.inline_off", "items/page_list.inline_cap",
        "items/page_list.entry_shift", "items/sort_ws.alloc_tag",   "items/sort_ws.alloc_align",
        "items/sort_ws.alloc_slot",   "items/sort_ws.free_slot"};
    enum { v_count, v_cap, v_grow, v_alloc, v_inl_off, v_inl_cap, v_shift, a_tag, a_align, a_slot, f_slot, kCount };
    static_assert(sizeof names / sizeof *names == kCount);
    int64_t v[kCount]{};
    for (int i = 0; i < kCount; ++i)
        if (!constant(names[i], &v[i])) return "a capture of items.page_list_growth did not resolve";

    if (v[v_count] <= 0 || v[v_cap] <= v[v_count] || v[v_grow] <= v[v_cap] || v[v_alloc] <= v[v_grow] ||
        v[v_count] % 8 || v[v_cap] % 8 || v[v_grow] % 8 || v[v_alloc] % 8 || v[v_alloc] >= 0x100)
        return "the page list's header is not one small vector";
    if (v[v_inl_off] < v[v_alloc] + 8 || v[v_inl_off] >= 0x100 || v[v_inl_off] % 8)
        return "the page list's inline room overlaps its header";
    if (v[v_inl_cap] <= 0 || v[v_inl_cap] > 4096) return "the page list's inline capacity is not plausible";
    if (v[v_shift] < 3 || v[v_shift] > 8) return "the page list's entry stride is not plausible";
    const size_t entry_bytes = size_t{1} << static_cast<unsigned>(v[v_shift]);
    const uint64_t inline_cap = static_cast<uint64_t>(v[v_inl_cap]);
    if (inline_cap * 2 > kMaxBufferBytes / entry_bytes)
        return "the page list's first growth would exceed Kiln's buffer limit";

    if (v[a_tag] <= 0 || v[a_tag] >= 8 || (v[a_tag] & (v[a_tag] - 1)))
        return "the allocator tag is not a low bit of a pointer";
    if (v[a_align] < 8 || v[a_align] > static_cast<int64_t>(kiln::bounded_allocator::kMaxAllocAlign) ||
        (v[a_align] & (v[a_align] - 1)))
        return "the allocator alignment is not a small power of two";
    if (v[a_slot] <= 0 || v[f_slot] <= 0 || v[a_slot] % 8 || v[f_slot] % 8 || v[a_slot] == v[f_slot] ||
        v[a_slot] >= static_cast<int64_t>(kTableSlots * 8) || v[f_slot] >= static_cast<int64_t>(kTableSlots * 8))
        return "the allocator's functions are not two slots of its table";

    Layout L{};
    L.vec_count = static_cast<size_t>(v[v_count]);
    L.vec_cap = static_cast<size_t>(v[v_cap]);
    L.vec_grow = static_cast<size_t>(v[v_grow]);
    L.vec_alloc = static_cast<size_t>(v[v_alloc]);
    L.inline_off = static_cast<size_t>(v[v_inl_off]);
    L.inline_cap = inline_cap;
    L.entry_bytes = entry_bytes;
    L.grow_fn = grow_fn;
    L.alloc_tag = static_cast<uintptr_t>(v[a_tag]);
    L.alloc_align = static_cast<size_t>(v[a_align]);
    L.alloc_slot = static_cast<size_t>(v[a_slot]);
    L.free_slot = static_cast<size_t>(v[f_slot]);
    *out = L;
    return nullptr;
}

inline uint64_t read_u64(const uint8_t* p) {
    uint64_t v = 0;
    std::memcpy(&v, p, sizeof v);
    return v;
}
inline void write_u64(uint8_t* p, uint64_t v) { std::memcpy(p, &v, sizeof v); }

// Exact recognition of the fresh 16-entry inline page list built by the eight callers:
// data points to its own inline room, count is 0, capacity is the measured inline cap (16), grow is the resolved
// items/PageListGrow address, and allocator is 0. Anything else (including MoveAll's 32-entry list) returns false.
inline bool is_fresh_target(const uint8_t* list, const Layout& l) {
    if (!list || !l.grow_fn) return false;
    const uintptr_t inline_room = reinterpret_cast<uintptr_t>(list + l.inline_off);
    return read_u64(list) == inline_room && read_u64(list + l.vec_count) == 0 &&
           read_u64(list + l.vec_cap) == l.inline_cap && read_u64(list + l.vec_grow) == l.grow_fn &&
           read_u64(list + l.vec_alloc) == 0;
}

enum class Arm {
    armed,      // exact match: allocator word written
    untouched,  // not the fresh 16-entry list (e.g. MoveAll's 32-entry list, non-empty, already armed, other grow fn)
};

// At entry to items/CollectAddPages or items/CollectAllPages: writes only the allocator word when every check holds.
inline Arm arm(uint8_t* list, const Layout& l, uintptr_t tagged_allocator) {
    if (!tagged_allocator || !is_fresh_target(list, l)) return Arm::untouched;
    write_u64(list + l.vec_alloc, tagged_allocator);
    return Arm::armed;
}

}  // namespace kitems::page_list
