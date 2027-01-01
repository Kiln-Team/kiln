// SPDX-License-Identifier: MIT
// gate: binder materials (room in the building menu's shape pages for the shapes of mods, and the order they are shown in)
// gate: raw-function the cast calls the original that gameFunctions' wrap of ui.shapePageFill hands back; no lookup or hook of its own
#include "shape_menu.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include <utility>

#include "game_functions/ui.g.h"

namespace kwt::shape_menu {
namespace {
namespace gf = kiln::gate::functions;
using Fill = void(__fastcall*)(Page* page, const Guid16* pool, const Guid16* size_tag);

// The drawer has six pages. A page keeps its room until eight others were filled, so for as long as it is drawn.
constexpr size_t kRooms = 8;
constexpr uint32_t kNone = UINT32_MAX;
struct Room {
    const Page* page = nullptr;
    uint64_t used = 0;
    std::unique_ptr<Row[]> rows;
};
struct Slot {
    uint32_t place, row;
    bool mods;
};

const KilnApi* g_api = nullptr;
KilnOwner g_owner = 0;
KilnHandle g_wrap = 0;
bool g_served = false;
void* g_next = nullptr;
// Everything below is made by arm and then used by the menu's thread only: a fill allocates nothing.
Menu g_menu;
std::vector<std::pair<uint32_t, uint32_t>> g_index;  // item id -> its place in the list, by id
std::vector<uint32_t> g_was;                         // place in the list -> the row it had before this fill
std::array<Room, kRooms> g_rooms;
std::unique_ptr<Slot[]> g_slots;
std::unique_ptr<Row[]> g_sorted;
uint64_t g_room = 0, g_clock = 0;
bool g_told_long = false, g_told_odd = false;

KilnStr ks(const char* s) noexcept { return KilnStr{s, std::strlen(s)}; }
void call_game(Page* page, const Guid16* pool, const Guid16* tag) noexcept { reinterpret_cast<Fill>(g_next)(page, pool, tag); }

uint32_t place_of(uint32_t item) noexcept {
    const auto it = std::lower_bound(g_index.begin(), g_index.end(), std::pair{item, 0u});
    return it != g_index.end() && it->first == item ? it->second : static_cast<uint32_t>(g_menu.listed.size());
}

// Moves the page's rows into a room of Kiln's. Null when the page's rows are neither its own nor lent before.
Room* lend(Page* page) noexcept {
    Room* room = &g_rooms[0];
    for (Room& r : g_rooms) {
        if (r.page == page) {
            room = &r;
            break;
        }
        if (r.used < room->used) room = &r;
    }
    const bool lent = room->page == page && page->rows == room->rows.get();
    if (!lent && (page->rows != page->own || page->count > kPlaces)) return nullptr;
    if (!lent && page->count) std::memcpy(room->rows.get(), page->own, page->count * sizeof(Row));
    room->page = page;
    room->used = ++g_clock;
    page->rows = room->rows.get();
    page->capacity = g_room;
    return room;
}

// The game's shapes first, in the game's order: by size, then as they came. The game sorts that way up to 16 rows; past
// them its sort no longer keeps equal sizes in order. Then the mods' shapes in the order of the list. So a shape of the game keeps its
// place and its number key, and a mod's shape is always in the same place.
void arrange(Page* page, uint64_t before) noexcept {
    const uint64_t n = page->count;
    uint64_t of_mods = 0;
    for (uint64_t i = 0; i < n; ++i) {
        const uint32_t place = place_of(page->rows[i].item);
        const bool mod = place >= g_menu.game;
        of_mods += mod;
        const uint32_t came = mod ? place : g_was[place] != kNone ? g_was[place] : static_cast<uint32_t>(before) + place;
        g_slots[i] = {came, static_cast<uint32_t>(i), mod};
    }
    if (!of_mods && n <= kPlaces) return;  // as the game left it
    Slot* const mods = std::partition(g_slots.get(), g_slots.get() + n, [](const Slot& s) { return !s.mods; });
    const auto by_place = [](const Slot& a, const Slot& b) { return a.place < b.place; };
    std::sort(g_slots.get(), mods, by_place);
    std::sort(mods, g_slots.get() + n, by_place);
    const auto smaller = [&](const Slot& a, const Slot& b) {
        const Row &x = page->rows[a.row], &y = page->rows[b.row];
        return uint64_t{x.nominator} * y.denominator < uint64_t{y.nominator} * x.denominator;
    };
    for (Slot* s = g_slots.get(); s < mods; ++s)
        for (Slot* t = s; t > g_slots.get() && smaller(t[0], t[-1]); --t) std::swap(t[0], t[-1]);
    const uint64_t shown = std::min(n, kPageRows);
    for (uint64_t i = 0; i < shown; ++i) g_sorted[i] = page->rows[g_slots[i].row];
    std::memcpy(page->rows, g_sorted.get(), shown * sizeof(Row));
    page->count = shown;
    if (n > shown && !std::exchange(g_told_long, true)) {
        char line[224];
        std::snprintf(line, sizeof line, "worldtables: a page of the building menu shows %llu shapes, and the mods have more for one of them: those past it are left out. They still place from the hotbar",
                      static_cast<unsigned long long>(shown));
        g_api->log(g_owner, KILN_LOG_WARN, ks(line));
    }
}

void add(Page* page, const Guid16* pool, const Guid16* tag) noexcept {
    const uint64_t before = page->count;
    for (uint64_t i = 0; i < before; ++i)
        if (const uint32_t place = place_of(page->rows[i].item); place < g_menu.game) g_was[place] = static_cast<uint32_t>(i);
    call_game(page, pool, tag);
    arrange(page, before);
    std::fill(g_was.begin(), g_was.end(), kNone);
}

void __fastcall fill(Page* page, const Guid16* pool, const Guid16* tag) {
    // A page that can grow by itself is the game's business.
    if (!page || !pool || !tag || page->allocator) return call_game(page, pool, tag);
    if (!lend(page)) {
        if (!std::exchange(g_told_odd, true))
            g_api->log(g_owner, KILN_LOG_WARN, ks("worldtables: the building menu filled a page Kiln does not know: it may miss shapes this session"));
        if (page->capacity >= page->count && page->capacity - page->count >= g_menu.listed.size()) call_game(page, pool, tag);
        return;
    }
    add(page, pool, tag);
    for (const OwnPool& own : g_menu.pools)
        if (own.game == *pool) add(page, &own.pool, tag);
    // What the drawer does with a page afterwards: it reads rows and count, and at its end it sets the page to no places. With a
    // capacity of 16 or less that frees nothing, and it must not free a room of Kiln's.
    if (page->count <= kPlaces) {
        std::memcpy(page->own, page->rows, page->count * sizeof(Row));
        page->rows = page->own;
    }
    page->capacity = kPlaces;
}
}  // namespace

bool supported(const KilnApi* api) { return api->feature(ks("ui.shape_menu")); }
bool armed() noexcept { return g_wrap != 0; }

bool arm(const KilnApi* api, KilnOwner owner, Menu menu, std::string* why) {
    if (g_wrap) return true;
    const KilnGateFunctionsApi* gate = gf::bound() ? gf::bound() : gf::bind_from(api);
    if (!gate) {
        *why = "kiln.gate.functions is unavailable";
        return false;
    }
    if (!supported(api)) {
        *why = "the building menu's shape pages were not recognized on this build";
        return false;
    }
    try {
        // A page never keeps more than kPageRows, and one fill adds each listed shape at most once.
        g_room = kPageRows + menu.listed.size();
        for (Room& r : g_rooms) {
            r.page = nullptr, r.used = 0;
            r.rows = std::make_unique<Row[]>(g_room);
        }
        g_slots = std::make_unique<Slot[]>(g_room);
        g_sorted = std::make_unique<Row[]>(kPageRows);
        g_index.clear();
        for (size_t i = 0; i < menu.listed.size(); ++i) g_index.emplace_back(menu.listed[i], static_cast<uint32_t>(i));
        std::sort(g_index.begin(), g_index.end());
        g_was.assign(menu.game, kNone);
        g_menu = std::move(menu);
    } catch (const std::bad_alloc&) {
        *why = "no memory for the building menu's shape pages";
        return false;
    }
    g_api = api;
    g_owner = owner;
    if (gate->header.size < offsetof(KilnGateFunctionsApi, wrap) + sizeof gate->wrap ||
        gate->wrap(owner, gf::ui::shapePageFill::kStableId, nullptr, reinterpret_cast<void*>(&fill), &g_next, &g_wrap) != KILN_OK || !g_wrap) {
        g_wrap = 0;
        *why = "the hook on the building menu's shape pages could not be set";
        return false;
    }
    return true;
}

void served() noexcept { g_served = true; }

void disarm() noexcept {
    if (!g_wrap || g_served) return;
    if (const KilnGateFunctionsApi* gate = gf::bound()) gate->unsubscribe(g_wrap);
    g_wrap = 0;
}

}  // namespace kwt::shape_menu
