// SPDX-License-Identifier: MIT
// The build menu's Last Used and Favorites orders (kiln#538). The game keeps one of each for walls, roofs and terrain: six lists
// of 64 item ids without an allocator, saved with the character. It knows 62 walls itself, so the third wall material a mod
// adds and the player gets is the 65th id, and the game stops in the list's grow step ("No allocator set in
// BaseDynamicArray"). The lists stay at 64: the game reads a character's saved orders back into the same 64 places, so a
// longer one would stop it at the next join, with or without Kiln. Docs: docs/re/building.md, "Last Used and Favorites".
#pragma once

#include <cstdint>
#include <string>

#include "kiln_api.h"

namespace kwt::material_orders {

// The head of the game's list, as its own insert reads it.
struct List {
    uint32_t* items;
    uint64_t count;
    uint64_t capacity;
};
// kiln-game-value: sigdb ui/MaterialOrderInsert and @ui/MaterialOrderInsert.full pin items +0, count +8, capacity +0x10
static_assert(sizeof(List) == 24);

enum class Order { LastUsed, Favorites };
enum class Step {
    Insert,      // there is room: the game's own insert, untouched
    DropOldest,  // full: the last id goes, then the game's own insert
    Refuse,      // full: the new favorite is not taken
};

inline Step step(const List& list, Order order) noexcept {
    if (list.count < list.capacity || !list.capacity) return Step::Insert;
    return order == Order::Favorites ? Step::Refuse : Step::DropOldest;
}

// On a client, before a world loads. False with `why` when this build's code could not be recognized: the lists then stay as
// the game has them.
bool arm(const KilnApi* api, KilnOwner owner, std::string* why);

}  // namespace kwt::material_orders
