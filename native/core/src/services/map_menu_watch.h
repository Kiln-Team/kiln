// SPDX-License-Identifier: MIT
// gate: exempt kiln record (reads through the caller's guarded copy, offsets from sigdb; writes no game memory)
// How full the map's four filter lists and its set of seen markers get (LIMITS.md row 129). Read as the map rebuilds its
// markers, before the game's own function runs. `read(dst, address, bytes)` is a guarded copy; a failed or odd read is no
// count.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

#include "../limits_watch.h"

namespace kiln::uivalues::mapmenu {

inline constexpr size_t kLists = 5;  // altars, towers, water, NPCs, seen
inline constexpr size_t kNpcs = 3, kSeen = 4;

struct Layout {
    bool ok = false;           // false on a build without these offsets; then nothing is ever read
    uintptr_t app = 0;         // the global that holds the UI app
    int64_t app_data = 0;      // app: its UI data
    int64_t dirty = 0;         // map screen: not 0 while its lists wait for a rebuild
    std::array<int64_t, 4> list{};  // map screen: header {data, count, capacity}
    int64_t capacity = 0;      // the game's own size of all five
    int64_t seen = 0;          // UI data: the set of seen markers
    int64_t seen_buckets = 0, seen_buckets_at = 0, seen_count_at = 0;
};

template <typename Feature, typename Symbol, typename Constant>
Layout layout(Feature&& feature, Symbol&& symbol, Constant&& constant) {
    Layout l;
    l.ok = feature("markers.map_submenus") && symbol("ui/MapUiApp", &l.app) && constant("map/uiapp.data_off", &l.app_data) &&
           constant("map/cache.dirty", &l.dirty) && constant("mapmenu/stock.cap", &l.capacity) &&
           constant("mapmenu/altars.hdr", &l.list[0]) && constant("mapmenu/towers.hdr", &l.list[1]) &&
           constant("mapmenu/water.hdr", &l.list[2]) && constant("mapmenu/npcs.hdr", &l.list[3]) &&
           constant("mapmenu/seen.uidata_off", &l.seen) && constant("mapmenu/seen.buckets", &l.seen_buckets) &&
           constant("mapmenu/seen.buckets_off", &l.seen_buckets_at) && constant("mapmenu/seen.count_off", &l.seen_count_at);
    return l;
}

// One count per list; capacity 0 where it did not read as its own. `screen` is the map screen the game is rebuilding.
template <typename Read>
std::array<limits::WatchSample, kLists> read_lists(const Layout& l, uintptr_t screen, Read&& read) {
    std::array<limits::WatchSample, kLists> out{};
    const auto capacity = static_cast<uint64_t>(l.capacity);
    uint8_t dirty = 1;
    if (!read(&dirty, screen + static_cast<uintptr_t>(l.dirty), sizeof dirty)) dirty = 1;
    for (size_t i = 0; i < l.list.size(); ++i) {
        // The first three hold what the last rebuild found, so they count only once one ran. The NPCs come on their own.
        if (dirty && i != kNpcs) continue;
        uint64_t header[2]{};  // count, capacity
        if (read(header, screen + static_cast<uintptr_t>(l.list[i]) + 8, sizeof header) && header[1] == capacity &&
            header[0] <= capacity) {
            out[i].capacity = capacity;
            out[i].used = header[0];
        }
    }
    uintptr_t app = 0, data = 0, live = 0;
    if (!read(&app, l.app, sizeof app) || !app || !read(&data, app + static_cast<uintptr_t>(l.app_data), sizeof data) ||
        !data || !read(&live, data, sizeof live) || !live)
        return out;
    const uintptr_t set = data + static_cast<uintptr_t>(l.seen);
    uint64_t buckets = 0;
    uint32_t count = 0;
    if (read(&buckets, set + static_cast<uintptr_t>(l.seen_buckets_at), sizeof buckets) &&
        buckets == static_cast<uint64_t>(l.seen_buckets) &&
        read(&count, set + static_cast<uintptr_t>(l.seen_count_at), sizeof count) && count <= capacity) {
        out[kSeen].capacity = capacity;
        out[kSeen].used = count;
    }
    return out;
}

}  // namespace kiln::uivalues::mapmenu
