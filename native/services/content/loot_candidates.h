// SPDX-License-Identifier: MIT
// gate: binder definitions (a random-loot roll's own list and bit sets may grow: no mod value, D7)
// Random-loot rolls with more than 1,024 candidates, for newcontent.cpp's loot_sync (the list's allocator is
// quests/summon_room_core.h's, as the journal's NPC lists have it; host test tests/loot_candidates_test.cpp; signatures
// sigdb/symbols/*.d/limits-ids.json; the game's code docs/re/content.md 8.4).
//
// A roll (one item, or the fill of a container) asks for every item that can be random loot and collects those whose labels
// match in a list on its stack: 1,024 entries inline and no allocator. The game's own items always fit. Mods' items with
// "loot" can push the list past that, and the game then stops with "No allocator set in BaseDynamicArray". An item that
// comes from a shuffle bag is drawn again by another function, whose scratch has four bit sets with one bit per candidate:
// three have the world's allocator, the fourth has none and 1,024 bits ("Allocator not set in BitArray").
//
// Before the game's one function that changes such a list's capacity runs, a list about to leave its inline room gets
// Kiln's allocator; before the shuffle draw runs, the fourth bit set gets the allocator the other three have. The game then
// grows, copies and frees them itself. Nothing is written for a roll with up to 1,024 candidates, and no count is limited.
// Nothing is hooked while no mod's item is random loot.
#pragma once
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

#include "../quests/summon_room_core.h"
#include "content.h"
#include "game_functions/content.g.h"
#include "id_map_room.h"  // KC_IDMAP_NOINLINE

namespace kc::lootroom {

namespace gf = kiln::gate::functions;
namespace sr = kiln::summonroom;

// The shuffle draw's request {scratch, candidates, count} and its scratch: the world's allocator, then four bit sets
// {bits, count, allocator, inline bits}, the fourth at set4.
struct Shuffle {
    int64_t count = -1, set4 = -1;             // content/lootpick.*
    int64_t alloc = -1, room = -1, buf = -1;  // content/lootbits.*
};
// kiln-game-value: sigdb @content/LootShuffleCreate.allocator, @content/LootShuffleCreate.set4 (literal bytes there: the first bit
// set's place, and the three sets with the scratch's allocator are 0xa0 apart; each word is checked before the write below)
constexpr uintptr_t kSet1 = 0x20, kSetStride = 0xa0;
constexpr uintptr_t kBitCount = 8;  // kiln-game-value: sigdb @content/LootShuffleCreate.set4 (the count at +0x200, 8 after the bits' address)

inline sr::Layout g_list;
inline Shuffle g_bits;
inline sr::Allocator g_alloc;  // lives as long as the module: a roll's list holds it until the roll ends
inline std::mutex g_mu;
inline bool g_tried = false, g_on = false;
inline std::string g_why;
inline std::atomic<bool> g_said_list{false}, g_said_bits{false}, g_said_odd{false};

KC_IDMAP_NOINLINE inline bool write_guarded(uintptr_t at, const void* src, size_t n) {
    __try {
        std::memcpy(reinterpret_cast<void*>(at), src, n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
inline bool guarded_read(uintptr_t at, void* dst, size_t n, void*) { return rd(at, dst, n); }
inline bool guarded_write(uintptr_t at, const void* src, size_t n, void*) { return write_guarded(at, src, n); }

inline void odd(const char* what) {
    if (!g_said_odd.exchange(true)) LOGW("random loot: %s: left to the game, which stops when a roll has more than 1,024 candidates", what);
}

// On the thread that rolls, before the game's own code.
inline void on_grow_before(gf::content::lootCandidatesGrow::BeforeEvent& ev) {
    const sr::MemoryOps ops{&guarded_read, &guarded_write, nullptr};
    switch (sr::before_grow(ops, g_list, reinterpret_cast<uintptr_t>(ev.list), ev.newCapacity, &g_alloc)) {
        case sr::Grow::Gave:
            if (!g_said_list.exchange(true))
                LOGI("random loot: a roll has more than %lld items to choose from (the game's own room): its list grows, no count is limited",
                     static_cast<long long>(g_list.room));
            break;
        case sr::Grow::Foreign: odd("a roll's list of candidates is not as the game makes it"); break;
        case sr::Grow::Unreadable: odd("a roll's list of candidates could not be read or written"); break;
        case sr::Grow::Refused:
        case sr::Grow::Untouched: break;
    }
}

inline void on_pick_before(gf::content::lootShufflePick::BeforeEvent& ev) {
    const auto request = reinterpret_cast<uintptr_t>(ev.request);
    uint64_t count = 0;
    uintptr_t scratch = 0, allocator = 0, bits = 0, mine = 0;
    if (!request || !rdv(request + static_cast<uintptr_t>(g_bits.count), count) || count <= static_cast<uint64_t>(g_bits.room)) return;
    const auto field = [](uintptr_t set, int64_t at) { return set + static_cast<uintptr_t>(at); };
    if (!rdv(request, scratch) || !scratch || !rdv(scratch, allocator) || !allocator) return odd("the shuffle bags' scratch could not be read");
    const uintptr_t set4 = scratch + static_cast<uintptr_t>(g_bits.set4);
    if (!rdv(field(set4, g_bits.alloc), mine) || !rdv(set4, bits)) return odd("the shuffle bags' scratch could not be read");
    if (mine) return;  // it has one: Kiln's write for an earlier roll, or the game's
    uint64_t used = 0;  // as many bits as the draw before it had candidates
    bool as_made = bits == field(set4, g_bits.buf) && rdv(set4 + kBitCount, used) && used <= static_cast<uint64_t>(g_bits.room);
    for (uintptr_t set = scratch + kSet1; set < set4 && as_made; set += kSetStride) {
        uintptr_t its = 0;
        as_made = rdv(field(set, g_bits.alloc), its) && its == allocator;
    }
    if (!as_made) return odd("the shuffle bags' scratch is not as the game makes it");
    if (!write_guarded(field(set4, g_bits.alloc), &allocator, sizeof allocator)) return odd("the shuffle bags' scratch could not be written");
    if (!g_said_bits.exchange(true))
        LOGI("random loot: a shuffle bag draws from more than %lld items (the game's own room): its bits grow with the others",
             static_cast<long long>(g_bits.room));
}

inline bool install(std::string* why) {
    const auto missing = [&](const char* what) { return *why = what, false; };
    const auto cst = [](const char* name, int64_t* out) { return g_api->constant(KilnStr{name, std::strlen(name)}, out) == KILN_OK; };
    constexpr char kFeature[] = "content.loot_candidates";
    int64_t cap = -1, alloc = -1, room = -1, buf = -1, alloc_slot = -1, free_slot = -1;
    if (!g_api->feature(KilnStr{kFeature, sizeof kFeature - 1}) || !gf::content::lootCandidatesGrow::is_resolved() ||
        !gf::content::lootShufflePick::is_resolved() || !cst("content/lootcand.cap", &cap) || !cst("content/lootcand.alloc", &alloc) ||
        !cst("content/lootcand.room", &room) || !cst("content/lootcand.buf", &buf) || !cst("content/lootcand.alloc_slot", &alloc_slot) ||
        !cst("content/lootcand.free_slot", &free_slot) || !cst("content/lootpick.count", &g_bits.count) || !cst("content/lootpick.set4", &g_bits.set4) ||
        !cst("content/lootbits.alloc", &g_bits.alloc) || !cst("content/lootbits.room", &g_bits.room) || !cst("content/lootbits.buf", &g_bits.buf))
        return missing("Kiln has not checked how this game build rolls random loot (sigdb feature content.loot_candidates)");
    g_list = sr::Layout{cap, alloc, room};
    const auto set4 = static_cast<uintptr_t>(g_bits.set4);
    if (!g_list.valid() || buf != alloc + 8 || g_bits.room != room || g_bits.count != 0x10 || g_bits.alloc != 0x10 || g_bits.buf != 0x18 ||
        set4 <= kSet1 + 2 * kSetStride || set4 >= kSet1 + 3 * kSetStride || !sr::init(g_alloc, sr::Slots{alloc_slot, free_slot}))
        return missing("this game build rolls random loot differently from what Kiln knows");
    // Both or neither: a list that grows leads straight to a shuffle draw that does not.
    gf::Subscription pick, grow;
    for (int attempt = 0; attempt < 3 && !grow.ok(); ++attempt) {
        if (attempt) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        if (!pick.ok()) pick = gf::content::lootShufflePick::before(g_owner, &on_pick_before, 0, KILN_GF_SUB_CHECKED | KILN_GF_SUB_NO_CALLER, "content/LootShufflePick");
        if (pick.ok()) grow = gf::content::lootCandidatesGrow::before(g_owner, &on_grow_before, 0, KILN_GF_SUB_CHECKED | KILN_GF_SUB_NO_CALLER, "content/LootCandidatesGrow");
    }
    if (!grow.ok()) return missing("the game's rolls could not be hooked safely (kiln.hooks says why)");
    (void)pick.detach();
    (void)grow.detach();
    return true;
}

// The game's rolls can hold as many candidates as there are. Called before a mod's item becomes one; installs at the first
// call and answers the same from then on. false: *why, and the game stops at a roll with more than 1,024 (as without Kiln's part).
inline bool ready(std::string* why) {
    std::lock_guard lock(g_mu);
    if (!g_tried) g_tried = true, g_on = install(&g_why);
    if (!g_on) *why = g_why;
    return g_on;
}

}  // namespace kc::lootroom
