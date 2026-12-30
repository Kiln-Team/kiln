// SPDX-License-Identifier: MIT
// gate: exempt kiln record (reads through the caller's guarded copy, offsets from sigdb; writes no game memory)
// How full the map's four icon lists get (LIMITS.md row 128): the game's and Kiln's icons, the player's own pins, the
// names and the special ones. `read(dst, address, bytes)` is a guarded copy; a failed or odd read is no count.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

#include "../../core/src/limits_watch.h"

namespace kmk::displaywatch {

inline constexpr size_t kLists = 4;  // normal, custom, labels, special

struct Layout {
    bool ok = false;  // false on a build without these offsets; then nothing is ever read
    std::array<int64_t, kLists> count{};  // UI play data: each list's count; its data pointer lies 8 before
    int64_t capacity = 0, header = 0;     // the game's own size of all four; the header's size (the icons follow it)
};

template <typename Feature, typename Constant>
Layout layout(Feature&& feature, Constant&& constant) {
    Layout l;
    int64_t cap_at = 0;
    l.ok = feature("qualified/markers.map_lists") && constant("maplist/stock.cap", &l.capacity) &&
           constant("maplist/hdr.buf", &l.header) && constant("maplist/hdr.cap", &cap_at) && cap_at == 16 &&
           constant("maplist/normal.count", &l.count[0]) && constant("maplist/custom.count", &l.count[1]) &&
           constant("maplist/labels.count", &l.count[2]) && constant("maplist/special.count", &l.count[3]);
    return l;
}

// One count per list; capacity 0 where it did not read as the game's own list with its icons right behind the header.
template <typename Read>
std::array<kiln::limits::WatchSample, kLists> read_lists(const Layout& l, uintptr_t ui, Read&& read) {
    std::array<kiln::limits::WatchSample, kLists> out{};
    const auto capacity = static_cast<uint64_t>(l.capacity);
    for (size_t i = 0; i < kLists; ++i) {
        const uintptr_t at = ui + static_cast<uintptr_t>(l.count[i]) - 8;
        uint64_t header[3]{};  // data, count, capacity
        if (!read(header, at, sizeof header) || header[0] != at + static_cast<uintptr_t>(l.header) || header[2] != capacity ||
            header[1] > capacity)
            continue;
        out[i].capacity = capacity;
        out[i].used = header[1];
    }
    return out;
}

}  // namespace kmk::displaywatch
