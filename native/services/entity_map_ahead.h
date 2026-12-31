// SPDX-License-Identifier: MIT
// gate: binder frame (the entity-map walks of kiln.world and kiln.spawn: the occupancy words and record pointers they read anyway)
// A walk over the game's entity map reads one record per entity, and the records lie all over the game's memory: with
// some 22,000 entities the walk is mostly waiting for them. ask_for_records names the records of one 64-slot word of
// the map to the processor, so they are on their way while the walk still works on the word before. It reads only the
// map's own arrays, changes nothing, and a record that is null or gone is no fault: a prefetch cannot raise one.
//
// Measured on a rented server (22,500 entities, 900 archetypes in 4 KB blocks, cold caches as in a running game): a
// find took 438 to 727 us without and 191 to 349 us with it; with everything already in the caches both are the same
// within 25 us. Two words ahead, or a fixed number of slots, gained no more.
#pragma once

#include <bit>
#include <cstdint>
#include <cstring>
#include <xmmintrin.h>

namespace kiln::entity_map {

// `bits`: the map's occupancy words; `records`: its array of record pointers; `slots`: how many slots both have;
// `field`: the offset in a record the walk reads. A word beyond the map asks for nothing.
inline void ask_for_records(uintptr_t bits, uintptr_t records, uint64_t slots, uint64_t word, int64_t field) {
    if (word >= (slots + 63) / 64) return;
    uint64_t occupied;
    std::memcpy(&occupied, reinterpret_cast<const void*>(bits + word * sizeof occupied), sizeof occupied);
    for (; occupied; occupied &= occupied - 1) {
        const uint64_t slot = word * 64 + static_cast<uint64_t>(std::countr_zero(occupied));
        if (slot >= slots) return;
        uintptr_t record;
        std::memcpy(&record, reinterpret_cast<const void*>(records + slot * sizeof record), sizeof record);
        _mm_prefetch(reinterpret_cast<const char*>(record + static_cast<uintptr_t>(field)), _MM_HINT_T0);
    }
}

}  // namespace kiln::entity_map
