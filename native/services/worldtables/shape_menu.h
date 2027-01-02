// SPDX-License-Identifier: MIT
// The shapes of mods in the building menu (kiln#541). The menu's shape pages list what ItemRegistryResource.blueprints lists,
// by the material pool and the size tag of each item, so a mod's shape needs its item there (merge.h merge_shape_list). The
// menu's drawer keeps six pages on its stack with 16 rows each and no allocator: a 17th row stops the game ("No allocator set
// in BaseDynamicArray"), and its flat roofs, walls and blocks have 5 to 10 already. So the list is served only with this
// wrapper around the game's own fill, which lends a page room while the menu is drawn. Docs: docs/re/building.md, "The shape menu".
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "kiln_api.h"

namespace kwt::shape_menu {

inline constexpr uint64_t kPlaces = 16;    // what the game's page has behind it
inline constexpr uint64_t kPageRows = 127; // the mouse wheel counts a page's rows in a signed byte: one more and it stops turning

// A shape in a page, as the game's fill writes it.
struct Row {
    uint64_t head;
    uint32_t item;
    uint32_t rest[13];
    uint32_t nominator, denominator;  // of the size tag: the page is sorted by it
};
// kiln-game-value: sigdb @ui/ShapePageFill.item, .size and .row pin the item id at +8, the size at +0x40 and +0x44, 72 bytes a row
static_assert(sizeof(Row) == 72 && offsetof(Row, item) == 8 && offsetof(Row, nominator) == 0x40 && offsetof(Row, denominator) == 0x44);

// BaseDynamicArray<row, 16>: one page of the menu, on its drawer's stack.
struct Page {
    Row* rows;
    uint64_t count;
    uint64_t capacity;
    void* grow;
    uint64_t allocator;
    Row own[kPlaces];
};
// kiln-game-value: sigdb @ui/ShapePageFill.full and @ui/ShapePageResize.none pin count +8, capacity +0x10, grow +0x18, allocator +0x20, places +0x28
static_assert(offsetof(Page, capacity) == 0x10 && offsetof(Page, allocator) == 0x20 && offsetof(Page, own) == 0x28);

using Guid16 = std::array<uint8_t, 16>;
// A material pool of a mod's own: its shapes are shown on the pages of the game's pool they were made with.
struct OwnPool {
    Guid16 pool, game;
};
struct Menu {
    std::vector<uint32_t> listed;  // item ids, as the served list has them: the game's, then the mods'
    size_t game = 0;               // how many of them are the game's
    std::vector<OwnPool> pools;
};

// On a client whose mods have shapes, before the longer list is served. False with `why` when this build's menu could not be
// recognized: the list must then stay the game's.
bool arm(const KilnApi* api, KilnOwner owner, Menu menu, std::string* why);
bool armed() noexcept;
void served() noexcept;  // the game has the longer list: from now on the wrapper stays, whatever fails later
void disarm() noexcept;  // the longer list was not served after all. Does nothing once it was: a page's 17th shape would stop the game
bool supported(const KilnApi* api);

}  // namespace kwt::shape_menu
