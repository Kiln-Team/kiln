// SPDX-License-Identifier: MIT
// gate: binder definitions (a bigger table for an id map of a registry: the game's own create and destroy through the gate, the header swap after every entry checked out)
// More room in one of the game's id maps (docs/re/gamedata.md "Perk room", "Item room"). A registry's loader makes its map
// once per world with the engine's HashMap create: 2 x next_pow2(n) slots for the n entries of the game's list, half of them
// usable (linear probing must always meet a free slot). The game never grows it. When an entry of a mod's needs a slot past
// that, grow() calls the same create on a zeroed header of Kiln's with the registry's own allocator, copies every entry in by
// the game's probe, checks that each one is found with its value, and swaps the header into the registry. The game's allocator
// owns the new arrays, so the game frees them with the world as it would its own. The arrays the map had before are freed by
// the game's own destroy, called on a copy of the old header (release()), at a later moment the caller picks.
//
// Only at a quiet point: no program of the world runs, and the caller is on the one thread that reads the map otherwise.
// Every map here is the same HashMap<u32, T*>: one create, one destroy (sigdb gamedata.perk_map_layout, perk_map_free; each
// registry's own copy of them is checked by its own feature).
#pragma once
#include <atomic>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "content.h"
#include "game_functions/gamedata.g.h"

#if defined(_MSC_VER) || (defined(__clang__) && defined(_WIN32))
#define KC_IDMAP_NOINLINE __declspec(noinline)
#else
#define KC_IDMAP_NOINLINE
#endif

namespace kc::idmap {

struct Table {
    uint64_t cap = 0;
    uint32_t count = 0;
    uint64_t* bits = nullptr;
    uint32_t* keys = nullptr;
    uint64_t* values = nullptr;
};

constexpr uint64_t kMaxSlots = 1ull << 24;  // the bound every reader of Kiln's has on a map's slots
// The header's three array allocators (the create sets each to its allocator argument; the destroy frees the bits through
// the one at +0x18 and the keys and values through +0x20 and +0x38: literal bytes of sigdb's @gamedata/PerkMapDestroy.body).
constexpr uintptr_t kAllocBits = 0x18, kAllocKeys = 0x20, kAllocValues = 0x38;  // kiln-game-value: sigdb @gamedata/PerkMapDestroy.body

// The map whose header is at `map`; false: not readable, or no map.
inline bool table_at(uintptr_t map, Table* m) {
    uintptr_t b = 0, k = 0, v = 0;
    if (!rdv(map + E.hm_cap, m->cap) || !rdv(map + E.hm_count, m->count) || !rdv(map + E.hm_bits, b) ||
        !rdv(map + E.hm_keys, k) || !rdv(map + E.hm_values, v))
        return false;
    m->bits = reinterpret_cast<uint64_t*>(b), m->keys = reinterpret_cast<uint32_t*>(k), m->values = reinterpret_cast<uint64_t*>(v);
    return m->cap && (m->cap & (m->cap - 1)) == 0 && m->cap <= kMaxSlots && m->count <= m->cap && b && k && v;
}
inline uint64_t table_bytes(uint64_t cap) { return cap * 12 + cap / 8; }

// The game's create and destroy on a header of Kiln's. A test puts its own here (no game there).
inline bool call_create(uintptr_t header, uintptr_t allocator, uint64_t count) {
    const auto r = kiln::gate::functions::gamedata::perkMapCreate::call(g_owner, reinterpret_cast<void*>(header), reinterpret_cast<void*>(allocator), count, 1);
    return r.ok() && r.value != 0;
}
inline bool call_destroy(uintptr_t header) {
    return kiln::gate::functions::gamedata::perkMapDestroy::call(g_owner, reinterpret_cast<void*>(header)).ok();
}
struct Game {
    bool (*create)(uintptr_t header, uintptr_t allocator, uint64_t count) = &call_create;  // true: it made the arrays
    bool (*destroy)(uintptr_t header) = &call_destroy;                                     // frees the arrays, zeroes the header
};
inline Game g_game;

// Every entry of `old` into `n` (an empty table the game's create made) by the game's probe: key & (cap - 1), then the
// next slot while it is taken. false: a read or write faulted, or `n` ran out of free slots.
KC_IDMAP_NOINLINE inline bool copy(const Table& old, const Table& n, uint32_t* copied) {
    __try {
        uint32_t c = 0;
        for (uint64_t i = 0; i < old.cap; ++i) {
            if (!((old.bits[i >> 6] >> (i & 63)) & 1)) continue;
            const uint32_t key = old.keys[i];
            uint64_t j = key & (n.cap - 1);
            for (uint64_t probes = 0; (n.bits[j >> 6] >> (j & 63)) & 1; j = j + 1 < n.cap ? j + 1 : 0)
                if (++probes >= n.cap) return false;
            n.values[j] = old.values[i];
            n.keys[j] = key;
            n.bits[j >> 6] |= 1ull << (j & 63);
            ++c;
        }
        *copied = c;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Every entry of `old` is found in `n` with its value by the game's own find (it stops at the first free slot).
KC_IDMAP_NOINLINE inline bool same(const Table& old, const Table& n) {
    __try {
        for (uint64_t i = 0; i < old.cap; ++i) {
            if (!((old.bits[i >> 6] >> (i & 63)) & 1)) continue;
            const uint32_t key = old.keys[i];
            bool found = false;
            uint64_t j = key & (n.cap - 1);
            for (uint64_t probes = 0; probes < n.cap && ((n.bits[j >> 6] >> (j & 63)) & 1); ++probes, j = j + 1 < n.cap ? j + 1 : 0)
                if (n.keys[j] == key) {
                    found = n.values[j] == old.values[i];
                    break;
                }
            if (!found) return false;
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The new header into the registry: the count to 0 first (a reader that starts now finds nothing, the find's first test),
// then every field before the limit as qwords but the capacity, the capacity, the limit, and the count last. The capacity
// after the arrays: a reader that mixes the two headers indexes the bigger arrays with the smaller mask, never the smaller
// arrays with the bigger one (the quiet point is what keeps readers out; this only bounds a stray one).
KC_IDMAP_NOINLINE inline bool swap_in(uintptr_t map, const uint8_t* header, uint32_t count) {
    __try {
        auto* live_count = reinterpret_cast<volatile uint32_t*>(map + E.hm_count);
        *live_count = 0;
        std::atomic_thread_fence(std::memory_order_seq_cst);
        const uintptr_t limit_at = static_cast<uintptr_t>(E.hm_count - 4), cap_at = static_cast<uintptr_t>(E.hm_cap);
        auto put = [&](uintptr_t o) {
            uint64_t v = 0;
            std::memcpy(&v, header + o, 8);
            *reinterpret_cast<volatile uint64_t*>(map + o) = v;
        };
        for (uintptr_t o = 0; o < limit_at; o += 8)
            if (o != cap_at) put(o);
        std::atomic_thread_fence(std::memory_order_seq_cst);
        put(cap_at);
        uint32_t limit = 0;
        std::memcpy(&limit, header + limit_at, 4);
        *reinterpret_cast<volatile uint32_t*>(map + limit_at) = limit;
        std::atomic_thread_fence(std::memory_order_seq_cst);
        *live_count = count;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Whether the three array allocators of the header at `at` are `allocator`.
inline bool allocated_by(uintptr_t at, uintptr_t allocator) {
    uintptr_t bits = 0, keys = 0, values = 0;
    return allocator && rdv(at + kAllocBits, bits) && rdv(at + kAllocKeys, keys) && rdv(at + kAllocValues, values) && bits == allocator &&
           keys == allocator && values == allocator;
}

// Whether the map at `map` is as the game's create leaves it with its registry's allocator; another mod loader's is left alone.
// `growable`: its first field is the allocator too, and its limit half its slots (the game made it so that its own insert could
// enlarge it). Otherwise that field is 0 and the limit is the number of entries the game asked for, which those slots are for.
inline bool as_the_game_made(uintptr_t map, uintptr_t allocator, bool growable = true) {
    Table m;
    uint32_t limit = 0;
    uintptr_t grows = 0;
    return table_at(map, &m) && rdv(map + static_cast<uintptr_t>(E.hm_count) - 4, limit) && limit <= m.cap / 2 &&
           limit > (growable ? m.cap / 2 - 1 : m.cap / 4) && rdv(map, grows) && grows == (growable ? allocator : 0) && allocated_by(map, allocator);
}

// The entries a map must be made for to hold `want`, at least twice as many as it holds now; 0: more than any map of Kiln's.
inline uint64_t next_limit(uint64_t want, uint64_t cap) {
    uint64_t limit = 16;
    want = want > cap ? want : cap;
    while (limit < want && limit * 2 <= kMaxSlots) limit <<= 1;
    return limit >= want && limit * 2 <= kMaxSlots ? limit : 0;
}

// A table a growth replaced: a copy of the old header (Kiln's memory, taken before the swap) that the game's own destroy frees
// the arrays through; it zeroes the copy.
struct Old {
    uintptr_t map = 0;
    uint64_t bytes = 0;            // of its arrays
    std::vector<uint64_t> header;  // empty: it cannot be freed, its arrays stay allocated
};

// The map at `map` gets a table for `limit` entries (a power of two). Empty: done, *now is the new table and *old the one it
// replaced. Otherwise why not, in plain words, and the map is as it was. `extent`: the bytes of its header.
inline std::string grow(uintptr_t map, uintptr_t allocator, uint64_t limit, Table* now, Old* old) {
    const size_t extent = static_cast<size_t>(E.hm_count + 4);
    Table m, n;
    if (!table_at(map, &m)) return "its map is not readable";
    std::vector<uint64_t> fresh((extent + 7) / 8, 0);  // the new header, Kiln's memory; the arrays it gets are the game's
    const uintptr_t header = reinterpret_cast<uintptr_t>(fresh.data());
    if (!g_game.create(header, allocator, limit)) return "the game could not allocate a bigger one (" + std::to_string(limit * 2) + " slots)";
    uint32_t copied = 0;
    uintptr_t grows = 0;
    if (!table_at(header, &n) || n.cap != limit * 2 || n.count != 0 || !copy(m, n, &copied) || copied != m.count || !same(m, n) || !rdv(map, grows))
        // the new arrays are the game's: left to its allocator unfreed (never swapped in, never read)
        return "the bigger copy did not check out (" + std::to_string(copied) + " of " + std::to_string(m.count) + " entries)";
    fresh[0] = grows;  // a map the game made for one size stays one
    std::memcpy(reinterpret_cast<uint8_t*>(header) + E.hm_count, &copied, 4);
    // only when the copy is that table's, whole, and its allocators are the registry's
    Old was{map, table_bytes(m.cap), std::vector<uint64_t>((extent + 7) / 8, 0)};
    const uintptr_t at = reinterpret_cast<uintptr_t>(was.header.data());
    Table c;
    if (!rd(map, was.header.data(), extent) || !table_at(at, &c) || c.cap != m.cap || c.bits != m.bits || c.keys != m.keys ||
        c.values != m.values || !allocated_by(at, allocator))
        was.header.clear();
    if (!swap_in(map, reinterpret_cast<const uint8_t*>(header), copied)) return "writing the bigger one faulted";
    n.count = copied;
    *now = n;
    *old = std::move(was);
    return {};
}

// The arrays of a replaced table, freed by the game's own destroy on the copy of their header: when nothing can read them any
// more, and only while the map of that registry is a bigger one. Empty: freed; otherwise why they stay allocated. *left: the
// destroy did not clear the header (it frees the arrays and clears it).
inline std::string release(Old& old, uintptr_t allocator, bool* left = nullptr) {
    if (old.header.empty()) return "its header could not be copied";
    const uintptr_t at = reinterpret_cast<uintptr_t>(old.header.data());
    Table live, was;
    if (!table_at(old.map, &live) || !table_at(at, &was)) return "a map is not readable";
    if (live.bits == was.bits || live.keys == was.keys || live.values == was.values || live.cap <= was.cap)
        return "the registry's map still reads the table";
    if (!allocated_by(at, allocator)) return "the table's allocators are not the registry's";
    if (!g_game.destroy(at)) return "the game's destroy failed";
    uintptr_t bits = 0, keys = 0, values = 0;
    if (left) *left = rdv(at + E.hm_bits, bits) && rdv(at + E.hm_keys, keys) && rdv(at + E.hm_values, values) && (bits || keys || values);
    return {};
}

}  // namespace kc::idmap
