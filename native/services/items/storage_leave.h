// SPDX-License-Identifier: MIT
#pragma once
#include "engine.h"
#include "storage_guard.h"

#include <cstring>
#include <vector>
namespace kitems {
// `slot` (an item entity's ItemState.containedInSlotId) is one of a storage or a backpack whose player has left. A gem in
// a weapon lies in the weapon's own slot: then the weapon's place answers. item_state(entity) -> its ItemState, or null.
// Inside the items program, like read_pages.
template <class ItemState> bool slot_departed(const Access& a, uint64_t slot, ItemState item_state) {
    const uint32_t players = storage_departed_players();
    std::vector<PageSet> pages;  // each leaving player's, read at most once; too large for the stack
    for (int depth = 0; depth < 3 && KILN_SLOT_INVENTORY(slot); ++depth) {
        const KilnEntity inventory = KILN_SLOT_INVENTORY(slot);
        if (storage_departed(inventory)) return true;
        if (players && pages.empty()) {
            for (uint32_t i = 0; i < 16; ++i) {
                bool initialized = false;
                if (!(players >> i & 1u)) continue;
                pages.emplace_back();
                if (!read_pages(a, i + 1, &pages.back(), &initialized) || !initialized) pages.back().n = 0;
            }
        }
        for (const PageSet& of : pages)
            for (uint32_t i = 0; i < of.n; ++i)
                if (of.p[i].entity == inventory) return true;
        const auto* holder = static_cast<const uint8_t*>(item_state(inventory));
        if (!holder) return false;
        std::memcpy(&slot, holder, sizeof slot);
    }
    return false;
}
}  // namespace kitems
