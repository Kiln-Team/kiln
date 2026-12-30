// SPDX-License-Identifier: MIT
// The map's icon lists (map_display_watch.h, LIMITS.md row 128) read from laid-out UI play data.
#include "../map_display_watch.h"
#include "limits_watch_check.h"

using namespace kmk::displaywatch;
using watchtest::Constants;
using watchtest::Memory;

namespace {

constexpr uintptr_t kUi = 0x1000000;
constexpr int64_t kPitch = 0x28028, kHeader = 0x28;
const Constants kConstants{{"maplist/stock.cap", 1024},
                           {"maplist/hdr.buf", kHeader},
                           {"maplist/hdr.cap", 16},
                           {"maplist/normal.count", 0x108},
                           {"maplist/custom.count", 0x108 + kPitch},
                           {"maplist/labels.count", 0x108 + 2 * kPitch},
                           {"maplist/special.count", 0x108 + 3 * kPitch}};

Layout resolve(const Constants& all, bool open = true) {
    return layout([&](const char* f) { return open && std::string(f) == "qualified/markers.map_lists"; }, watchtest::lookup(all));
}

uintptr_t header(size_t i) { return kUi + 0x100 + i * kPitch; }

Memory play_data() {
    Memory m;
    m.block(kUi, 0x100 + 4 * kPitch);
    for (size_t i = 0; i < kLists; ++i) {
        m.put<uint64_t>(header(i), header(i) + kHeader);
        m.put<uint64_t>(header(i) + 8, 100 + i);
        m.put<uint64_t>(header(i) + 16, 1024);
    }
    return m;
}

}  // namespace

int main() {
    watchtest::every_constant_is_needed(kConstants, [](const Constants& c) { return resolve(c).ok; });
    CHECK(!resolve(kConstants, false).ok);
    Constants moved = kConstants;
    moved["maplist/hdr.cap"] = 24;
    CHECK(!resolve(moved).ok);
    const Layout l = resolve(kConstants);

    Memory m = play_data();
    auto n = read_lists(l, kUi, m);
    for (size_t i = 0; i < kLists; ++i) CHECK(n[i].capacity == 1024 && n[i].used == 100 + i);

    // A list whose icons lie elsewhere, that has another size or more icons than places is not the game's list as measured.
    m.put<uint64_t>(header(0), kUi);
    m.put<uint64_t>(header(1) + 16, 2048);
    m.put<uint64_t>(header(2) + 8, 1025);
    n = read_lists(l, kUi, m);
    CHECK(!n[0].capacity && !n[1].capacity && !n[2].capacity && n[3].used == 103);

    m.blocks.clear();  // the world is gone
    for (const auto& s : read_lists(l, kUi, m)) CHECK(!s.capacity);

    watchtest::Host h;
    m = play_data();
    n = read_lists(l, kUi, m);
    n[0].kiln_used = 40;
    const char* keys[kLists] = {"map.display.normal", "map.display.custom", "map.display.labels", "map.display.special"};
    for (size_t i = 0; i < kLists; ++i)
        CHECK(kiln::limits::Watch(keys[i], KILN_LIMIT_SCOPE_INSTANCE, KILN_WORLD_CLIENT).note(h, 1, n[i], 1000));
    CHECK(h.refused == 0 && h.has("\"map.display.special\""));
    return watchtest::done("map_display_watch_test");
}
