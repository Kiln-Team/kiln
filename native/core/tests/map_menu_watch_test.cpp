// SPDX-License-Identifier: MIT
// The map's filter lists (map_menu_watch.h, LIMITS.md row 129) read from a laid-out map screen.
#include "limits_watch_check.h"
#include "services/map_menu_watch.h"

using namespace kiln::uivalues::mapmenu;
using watchtest::Constants;
using watchtest::Memory;

namespace {

constexpr uintptr_t kScreen = 0x100000, kApp = 0x200000, kData = 0x300000, kLive = 0x400000, kGlobal = 0x500000;
const Constants kConstants{{"map/uiapp.data_off", 0xd0},    {"map/cache.dirty", 0xc1b4},      {"mapmenu/stock.cap", 1024},
                           {"mapmenu/altars.hdr", 0x110},   {"mapmenu/towers.hdr", 0x2138},   {"mapmenu/water.hdr", 0x4160},
                           {"mapmenu/npcs.hdr", 0x6188},    {"mapmenu/seen.uidata_off", 0x140}, {"mapmenu/seen.buckets", 2048},
                           {"mapmenu/seen.buckets_off", 16}, {"mapmenu/seen.count_off", 0x38}};

Layout resolve(const Constants& all, bool open = true) {
    return layout([&](const char* row) { return open && std::string(row) == "markers.map_submenus"; },
                  [](const char* name, uintptr_t* out) { return *out = kGlobal, std::string(name) == "ui/MapUiApp"; },
                  watchtest::lookup(all));
}

Memory map_screen() {
    Memory m;
    m.block(kScreen, 0x10000);
    m.block(kApp, 0x100);
    m.block(kData, 0x200);
    m.block(kLive, 8);
    m.block(kGlobal, 8);
    m.put<uint64_t>(kGlobal, kApp);
    m.put<uint64_t>(kApp + 0xd0, kData);
    m.put<uint64_t>(kData, kLive);
    m.put<uint64_t>(kLive, 1);
    uint64_t used = 11;
    for (const char* list : {"mapmenu/altars.hdr", "mapmenu/towers.hdr", "mapmenu/water.hdr", "mapmenu/npcs.hdr"}) {
        m.put<uint64_t>(kScreen + kConstants.at(list) + 8, used++);
        m.put<uint64_t>(kScreen + kConstants.at(list) + 16, 1024);
    }
    m.put<uint64_t>(kData + 0x140 + 16, 2048);
    m.put<uint32_t>(kData + 0x140 + 0x38, 750);
    return m;
}

}  // namespace

int main() {
    watchtest::every_constant_is_needed(kConstants, [](const Constants& c) { return resolve(c).ok; });
    CHECK(!resolve(kConstants, false).ok);
    const Layout l = resolve(kConstants);

    Memory m = map_screen();
    auto n = read_lists(l, kScreen, m);
    CHECK(n[0].used == 11 && n[1].used == 12 && n[2].used == 13 && n[kNpcs].used == 14 && n[kSeen].used == 750);
    for (const auto& s : n) CHECK(s.capacity == 1024);

    // Before a rebuild the first three still hold the last one's; NPCs and the seen set stand on their own.
    m.put<uint8_t>(kScreen + 0xc1b4, 1);
    n = read_lists(l, kScreen, m);
    CHECK(!n[0].capacity && !n[1].capacity && !n[2].capacity && n[kNpcs].used == 14 && n[kSeen].used == 750);

    // Numbers that cannot be this list's are no count, and the others still are.
    m = map_screen();
    m.put<uint64_t>(kScreen + 0x110 + 8, 1025);
    m.put<uint64_t>(kScreen + 0x2138 + 16, 4096);
    m.put<uint64_t>(kData + 0x140 + 16, 4096);
    n = read_lists(l, kScreen, m);
    CHECK(!n[0].capacity && !n[1].capacity && n[2].used == 13 && n[kNpcs].used == 14 && !n[kSeen].capacity);

    // No world's UI data yet, or none any more.
    for (const uintptr_t gone : {kGlobal, kApp + 0xd0, kData}) {
        m = map_screen();
        m.put<uint64_t>(gone, 0);
        CHECK(!read_lists(l, kScreen, m)[kSeen].capacity);
    }
    for (const uintptr_t freed : {kScreen, kApp, kData}) {
        m = map_screen();
        m.blocks.erase(freed);
        n = read_lists(l, kScreen, m);
        CHECK(n[0].capacity == (freed == kScreen ? 0 : 1024) && n[kSeen].capacity == (freed == kScreen ? 1024 : 0));
    }

    // The engine takes all five under the client's world.
    watchtest::Host h;
    n = read_lists(l, kScreen, m = map_screen());
    const char* keys[kLists] = {"map.menu.altars", "map.menu.towers", "map.menu.water", "map.menu.npcs", "map.menu.seen"};
    for (size_t i = 0; i < kLists; ++i)
        CHECK(kiln::limits::Watch(keys[i], KILN_LIMIT_SCOPE_INSTANCE, KILN_WORLD_CLIENT).note(h, 1, n[i], 1000));
    CHECK(h.refused == 0 && h.has("\"map.menu.seen\"") && h.has("\"peakUsed\":750"));
    return watchtest::done("map_menu_watch_test");
}
