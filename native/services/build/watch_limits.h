// SPDX-License-Identifier: MIT
// gate: exempt kiln record (reads through the caller's guarded copy, offsets from sigdb; writes no game memory)
// The two counts of kiln.build (LIMITS.md rows 75 and 89): how full the game's animation heaps are, and how many water
// messages wait for the player's own game. `read(dst, address, bytes)` is a guarded copy; a failed or odd read is no count.
#pragma once
#include <cstdint>
#include <string_view>

#include "../../core/src/limits_watch.h"
#include "voxel_store_dynamic.h"

namespace kb::watch {

// Offsets from the TlsfAllocator (server.d/build.json).
struct HeapLayout {
    int64_t name_ptr = -1;
    int64_t name_len = -1;
    int64_t stats = -1;
};

// The heap's own numbers, without its lock: two equal copies in a row, else no count this second. The name and the size
// say it is the heap meant.
template <typename Read>
bool read_heap(Read&& read, uintptr_t alloc, const HeapLayout& l, std::string_view name, uint64_t size,
               kiln::limits::WatchSample* out) {
    uintptr_t text = 0;
    uint64_t len = 0;
    char buf[64];
    if (!alloc || name.size() > sizeof buf || !read(&text, alloc + static_cast<uintptr_t>(l.name_ptr), sizeof text) ||
        !read(&len, alloc + static_cast<uintptr_t>(l.name_len), sizeof len) || !text || len != name.size() ||
        !read(buf, text, name.size()) || std::string_view(buf, name.size()) != name)
        return false;
    vstore_dyn::AllocatorStatsSnapshot a{}, b{};
    const uintptr_t stats = alloc + static_cast<uintptr_t>(l.stats);
    if (!read(&a, stats, sizeof a) || !read(&b, stats, sizeof b)) return false;
    if (a.used_bytes != b.used_bytes || a.peak_used_bytes != b.peak_used_bytes ||
        a.fallback_used_bytes != b.fallback_used_bytes || a.total_capacity_bytes != b.total_capacity_bytes)
        return false;
    if (a.total_capacity_bytes < size || a.used_bytes > a.total_capacity_bytes || a.peak_used_bytes > a.total_capacity_bytes)
        return false;
    // What the game had to take from its shared fallback heap instead is what this heap refused.
    // stock_capacity stays the game's own size while capacity carries the real size (which 1.0's body_store can grow).
    *out = {a.total_capacity_bytes, a.used_bytes, 0, a.peak_used_bytes, a.fallback_used_bytes, size};
    return true;
}

// Offsets from the WaterDisplay (client.d/watch-limits.json).
struct QueueLayout {
    int64_t capacity = -1;
    int64_t write = -1;
    int64_t read = -1;
    uint64_t stock = 0;
};

// One writer, one reader: the read index is taken before and after the write index and must not have moved.
template <typename Read>
bool read_water_queue(Read&& read, uintptr_t display, const QueueLayout& l, kiln::limits::WatchSample* out) {
    uint64_t capacity = 0, before = 0, written = 0, after = 0;
    if (!display || !read(&capacity, display + static_cast<uintptr_t>(l.capacity), sizeof capacity) ||
        !read(&before, display + static_cast<uintptr_t>(l.read), sizeof before) ||
        !read(&written, display + static_cast<uintptr_t>(l.write), sizeof written) ||
        !read(&after, display + static_cast<uintptr_t>(l.read), sizeof after))
        return false;
    if (capacity != l.stock || before != after || written < before || written - before > capacity) return false;
    *out = {capacity, written - before, 0, 0, 0};
    return true;
}

}  // namespace kb::watch
