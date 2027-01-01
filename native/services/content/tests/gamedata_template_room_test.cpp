// SPDX-License-Identifier: MIT
// Host unit test (ASan/UBSan + TSan) for the template room (gamedata_template_room.h): the real Manager over a made-up world
// that keeps the game's layout and code path (read in server 27410843 and client 27410447, docs/re/gamedata.md "Templates"): the
// storage constructor, the GUID map's slot finder that cannot grow, the map's own grow (which frees the arrays it replaces),
// RegisterTemplateInfo, the table's SetCapacity with the allocator that is not there, the teardown of a world (the map's arrays,
// then DestroyTemplateStorage) and the savegame's number-to-GUID read. A game fault (reading address 0, freeing through the null
// allocator, growing an empty map) throws here. Covers: 13,000 to 65,535 templates in one world, each also as two halves, the
// second of which comes while the world runs; no write while the game's table is enough; every write and every allocation of
// both steps failing; tables and maps that are not as the game made them; teardown with and without the put-back, and one that
// cannot be written; two worlds at once, torn down in both orders; a next world with fewer templates in a reused block; two
// threads building worlds. Then the real gamedata_template_room.cpp over that world: mods that fit (no line, no write), mods
// that define late, a game build without the map's grow or without the layout, the player's switch, a growth that failed and
// ends with its world, and what kiln.log and the capability row say.
#include <windows.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include "../gamedata.h"
#define __except(x) catch (...)
#include "../gamedata_template_room.cpp"

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <utility>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

namespace tr = kc::gd::template_room;
using kc::gd::span_arena::MemoryOps;
using kc::gd::span_arena::SlabAllocator;

int g_failed = 0;
#define check(cond, what)                                                        \
    do {                                                                         \
        if (!(cond)) ++g_failed, std::printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, what); \
    } while (0)

// The values sigdb gives on every supported build.
constexpr int64_t kInlineCap = 13000, kRecord = 0xa8, kTmplArray = 0x280, kMapAt = 0x745810, kBitsAlloc = 0x18;
constexpr uint64_t kSlots = 32768, kHalf = kSlots / 2, kMost = tr::kMostPlaces;
static_assert(kMost == 65534);

tr::Layout layout() {
    tr::Layout l;
    l.tmpl_array = kTmplArray, l.map = kMapAt, l.count = 8, l.cap = 16, l.grow = 24, l.alloc = 32, l.inline_buf = 40;
    l.slots = 0x10, l.limit = 0x50, l.map_count = 0x54, l.slots_abs = kMapAt + 0x10, l.count_abs = kMapAt + 0x54;
    l.inline_cap = kInlineCap, l.record = kRecord, l.bits_alloc = kBitsAlloc;
    return l;
}

struct GameFault : std::runtime_error {
    using std::runtime_error::runtime_error;
};

tr::Guid guid(uint32_t n) {
    tr::Guid g{};
    const uint32_t h = n * 2654435761u;  // spread over the slots as random GUIDs are
    std::memcpy(g.data(), &h, 4);
    std::memcpy(g.data() + 4, &n, 4);
    return g;
}

// ---- the made-up game ------------------------------------------------------------------------------------------------------
std::atomic<bool> g_no_map_memory{false};  // the game's allocator has nothing for a bigger map
std::atomic<int> g_map_grows{0};

struct World {
    struct Table {
        uint8_t* data;
        uint64_t count, cap;
        uintptr_t grow;
        uint64_t alloc;
    };
    struct Map {
        uint64_t alloc;
        uint64_t* bits;
        uint64_t slots;
        uint64_t bits_alloc, keys_alloc;  // +0x18, +0x20
        tr::Guid* keys;                   // +0x28
        uint64_t pad0, values_alloc;      // +0x38
        uint8_t** values;                 // +0x40
        uint64_t pad1;
        uint32_t limit, count;  // +0x50, +0x54
    };
    static_assert(offsetof(Map, slots) == 0x10 && offsetof(Map, bits_alloc) == kBitsAlloc && offsetof(Map, keys) == 0x28);
    static_assert(offsetof(Map, values_alloc) == 0x38 && offsetof(Map, values) == 0x40 && offsetof(Map, limit) == 0x50);
    static_assert(offsetof(Map, count) == 0x54 && offsetof(Table, alloc) == 0x20);
    static constexpr uint64_t kAllocator = 0x7ff6deadbee0;

    std::vector<uint64_t> raw;  // the storage, 8-byte aligned

    World() : raw((kMapAt + sizeof(Map)) / 8 + 1) { create(); }
    ~World() { free_map(*map()); }
    World(const World&) = delete;
    World& operator=(const World&) = delete;

    uintptr_t storage() { return reinterpret_cast<uintptr_t>(raw.data()); }
    uintptr_t table_at() { return storage() + kTmplArray; }
    Table* table() { return reinterpret_cast<Table*>(table_at()); }
    Map* map() { return reinterpret_cast<Map*>(storage() + kMapAt); }
    uint8_t* inline_block() { return reinterpret_cast<uint8_t*>(table_at() + 40); }

    // The map's create with `slots` slots: its arrays, every one with the allocator it came from; the header's first word stays 0
    // when it is not to grow (halfLimit 0).
    static void make_map(Map* m, uint64_t slots, uint32_t limit, bool grows) {
        *m = {};
        m->alloc = grows ? kAllocator : 0;
        m->bits = new uint64_t[slots / 64](), m->keys = new tr::Guid[slots](), m->values = new uint8_t*[slots]();
        m->bits_alloc = m->keys_alloc = m->values_alloc = kAllocator;
        m->slots = slots, m->limit = limit;
    }
    static void free_map(Map& m) {
        delete[] m.bits, delete[] m.keys, delete[] m.values;
        m = {};
    }

    // The storage constructor and world create: the table over its inline block, the map with 13,000 as its limit.
    void create() {
        free_map(*map());
        std::fill(raw.begin(), raw.end(), 0);
        *table() = {inline_block(), 0, kInlineCap, 0x140060b020ull, 0};
        make_map(map(), kSlots, kInlineCap, false);
    }

    // The map's grow (server 0x6b9820): nothing without an allocator; the arrays it replaces are freed at once. The branch for an
    // empty map throws the old arrays away first: nobody may ever get there.
    static bool grow_map(uintptr_t at, uint64_t slots) {
        Map* m = reinterpret_cast<Map*>(at);
        if (!m->alloc) return false;
        if (!m->count) throw GameFault("grew an empty map");
        if (g_no_map_memory) return false;
        Map n;
        make_map(&n, slots, static_cast<uint32_t>(slots / 2), true);
        for (uint64_t i = 0; i < m->slots; ++i)
            if ((m->bits[i >> 6] >> (i & 63)) & 1) {
                uint32_t h;
                std::memcpy(&h, m->keys[i].data(), 4);
                uint64_t to = h & (slots - 1);
                while ((n.bits[to >> 6] >> (to & 63)) & 1) to = (to + 1) & (slots - 1);
                n.bits[to >> 6] |= 1ull << (to & 63), n.keys[to] = m->keys[i], n.values[to] = m->values[i], ++n.count;
            }
        free_map(*m);
        *m = n;
        ++g_map_grows;
        return true;
    }

    // The GUID map's slot finder: the existing slot, or a free one while count < limit; else grow, which fails without an
    // allocator: the slot count, "no place".
    uint64_t slot_of(const tr::Guid& g) {
        Map* m = map();
        uint32_t h;
        std::memcpy(&h, g.data(), 4);
        uint64_t i = h & (m->slots - 1);
        while ((m->bits[i >> 6] >> (i & 63)) & 1) {
            if (m->keys[i] == g) return i;
            i = (i + 1) & (m->slots - 1);
        }
        return m->count < m->limit ? i : m->slots;
    }
    // What createEntity, the save loader and the replication find. nullptr: not there.
    uint8_t* find(const tr::Guid& g) {
        const uint64_t i = slot_of(g);
        return i < map()->slots && ((map()->bits[i >> 6] >> (i & 63)) & 1) ? map()->values[i] : nullptr;
    }

    // SetCapacity(table, n), as the game's: the inline fast path, else move and free through the allocator that is not there.
    bool set_capacity(uint64_t n) {
        Table* t = table();
        const uint64_t old = t->cap;
        if (n == old) return true;
        const uint64_t bound = old && !(t->alloc & 1) ? old : uint64_t{kInlineCap};
        if (old <= uint64_t{kInlineCap} && n <= bound) {
            t->count = std::min(t->count, n), t->cap = n, t->data = n ? inline_block() : nullptr;
            return true;
        }
        if (n) return false;  // needs an allocator to grow: none
        if (t->data && old > uint64_t{kInlineCap}) throw GameFault("freed the table through a null allocator");
        t->data = nullptr, t->count = 0, t->cap = 0;
        return true;
    }

    // RegisterTemplateInfo(holder, data, &guid, false): the entry, or the existing one.
    uint8_t* register_template(const tr::Guid& g) {
        const uint64_t s = slot_of(g);
        Map* m = map();
        if (s >= m->slots) throw GameFault("read address 0: the GUID map has no place");
        if ((m->bits[s >> 6] >> (s & 63)) & 1) return m->values[s];
        m->bits[s >> 6] |= 1ull << (s & 63);
        ++m->count;
        m->keys[s] = g;
        Table* t = table();
        if (t->count + 1 > t->cap && !set_capacity(t->count + 1)) {
            m->values[s] = nullptr;
            throw GameFault("read address 0: the table cannot grow");
        }
        uint8_t* e = t->data + t->count * kRecord;
        for (size_t i = 16; i < static_cast<size_t>(kRecord); ++i)
            if (e[i]) throw GameFault("an entry that is not zeroed");  // the game's constructor zeroes the block, Register counts on it
        std::memcpy(e, g.data(), 16);
        const uint16_t place = static_cast<uint16_t>(t->count);
        std::memcpy(e + 0x98, &place, 2);
        ++t->count;
        m->values[s] = e;
        return e;
    }

    // What a save writes for a thing of this template (place + 1 in 16 bits), and the save's way back.
    static uint16_t number_of(const uint8_t* entry) {
        uint16_t place = 0;
        std::memcpy(&place, entry + 0x98, 2);
        return static_cast<uint16_t>(place + 1);
    }
    tr::Guid guid_of_number(uint16_t n) {
        tr::Guid g{};
        std::memcpy(g.data(), table()->data + static_cast<size_t>(n - 1) * kRecord, 16);
        return g;
    }

    // The world's end: the map's arrays through their own allocators, then DestroyTemplateStorage(table): SetCapacity(table, 0),
    // then grow and allocator zeroed.
    void destroy() {
        free_map(*map());
        set_capacity(0);
        table()->grow = 0, table()->alloc = 0;
    }
};

// ---- the two hooks, as gamedata_template_room.cpp answers them --------------------------------------------------------------
struct Rig {
    struct Fail {
        uintptr_t at = 0;     // a write to this address fails ..
        int skip = 0;         // .. after this many that succeed
        bool lands = false;   // .. but its word lands all the same
        int times = 1 << 30;  // how often
    } fail;
    size_t writes = 0, allocs = 0;
    bool no_memory = false;
    std::vector<void*> blocks;
    std::unique_ptr<tr::Manager> m;

    static bool read(uintptr_t at, void* out, size_t n, void*) {
        std::memcpy(out, reinterpret_cast<const void*>(at), n);
        return true;
    }
    static bool write(uintptr_t at, const void* src, size_t n, void* user) {
        Rig& r = *static_cast<Rig*>(user);
        if (n != 8 || at % 8) return false;
        if (at == r.fail.at && r.fail.skip-- <= 0 && r.fail.times > 0) {
            --r.fail.times;
            if (r.fail.lands) std::memcpy(reinterpret_cast<void*>(at), src, n);
            return false;
        }
        ++r.writes;
        std::memcpy(reinterpret_cast<void*>(at), src, n);
        return true;
    }
    static void* alloc(size_t bytes, size_t, void* user) {
        Rig& r = *static_cast<Rig*>(user);
        if (r.no_memory) return nullptr;
        ++r.allocs;
        void* p = std::calloc(bytes, 1);  // zeroed, as Windows gives it
        r.blocks.push_back(p);
        return p;
    }
    static void no_free(void*, size_t, size_t, void*) {}

    explicit Rig(const tr::Layout& l = layout(), tr::GrowMap grow_map = &World::grow_map) {
        m = std::make_unique<tr::Manager>(l, grow_map, MemoryOps{&read, &write, this}, SlabAllocator{&alloc, &no_free, this});
    }
    ~Rig() {
        for (void* p : blocks) std::free(p);
    }

    // The hook before RegisterTemplateInfo. nullptr: the template was left out. `quiet`: nothing else of the world runs.
    uint8_t* add(World& w, const tr::Guid& g, bool quiet = true, tr::Outcome* seen = nullptr) {
        if (w.table()->count >= w.table()->cap && m->full_for(w.storage(), g)) {
            tr::Outcome o = m->grow(w.storage(), quiet);
            const bool grown = o.growth == tr::Growth::Grown;
            if (seen) *seen = std::move(o);
            if (!grown) return nullptr;
        }
        return w.register_template(g);
    }
    // The wrapper around DestroyTemplateStorage.
    void destroy(World& w) {
        if (m->before_destroy(w.table_at())) w.destroy();
    }
};

// Templates from..to into `w`; returns how many were left out.
size_t fill(Rig& r, World& w, uint32_t from, uint32_t to, bool quiet = true) {
    size_t left = 0;
    for (uint32_t i = from; i <= to; ++i) left += r.add(w, guid(i), quiet) ? 0 : 1;
    return left;
}
size_t fill(Rig& r, World& w, uint32_t n) { return fill(r, w, 1, n); }

bool faults(const std::function<void()>& f) {
    try {
        f();
    } catch (const GameFault&) {
        return true;
    }
    return false;
}

// What the game's own memory looks like: the table header and the map header.
std::vector<uint8_t> snapshot(World& w) {
    std::vector<uint8_t> out(sizeof(World::Table) + sizeof(World::Map));
    std::memcpy(out.data(), w.table(), sizeof(World::Table));
    std::memcpy(out.data() + sizeof(World::Table), w.map(), sizeof(World::Map));
    return out;
}

// Whether templates 1..n are all there: found by GUID, numbered for a save, and the number leads back.
bool all_there(World& w, uint32_t n) {
    if (w.table()->count != n || w.map()->count != n) return false;
    for (uint32_t i = 1; i <= n; ++i) {
        const uint8_t* e = w.find(guid(i));
        if (!e || World::number_of(e) != i || w.guid_of_number(World::number_of(e)) != guid(i)) return false;
    }
    return true;
}

// ---- the tests ---------------------------------------------------------------------------------------------------------------
void layouts() {
    check(layout().valid() && layout().map_grows(), "the values of every supported build");
    const auto bad = [](auto change) {
        tr::Layout l = layout();
        change(l);
        return !l.valid();
    };
    check(bad([](tr::Layout& l) { l.count = 16; }), "a header that is not five words");
    check(bad([](tr::Layout& l) { l.inline_buf = 48; }), "an inline block somewhere else");
    check(bad([](tr::Layout& l) { l.inline_cap = tr::kMostPlaces; }), "a game table as large as Kiln's");
    check(bad([](tr::Layout& l) { l.map_count = 0x58; }), "limit and count that are not one word");
    check(bad([](tr::Layout& l) { l.slots_abs += 8; }), "RegisterTemplateInfo reads another map");
    check(bad([](tr::Layout& l) { l.count_abs += 4; }), "RegisterTemplateInfo counts another map");
    check(bad([](tr::Layout& l) { l.map = 0x1000, l.slots_abs = 0x1010, l.count_abs = 0x1054; }), "a map inside the table");
    check(bad([](tr::Layout& l) { l.record = 8; }), "a record smaller than a GUID");
    check(bad([](tr::Layout& l) { l.inline_cap = -1; }), "a value sigdb did not give");
    tr::Layout no_grow = layout();
    for (const int64_t v : {int64_t{-1}, int64_t{0}, int64_t{0x1c}, int64_t{0x58}}) {
        no_grow.bits_alloc = v;
        check(no_grow.valid() && !no_grow.map_grows(), "without the map's allocator the map does not grow, the rest does");
    }

    World w;
    tr::Layout odd = layout();
    odd.map_count = 0x58;
    Rig r(odd);
    const auto before = snapshot(w);
    check(r.m->grow(w.storage(), true).growth == tr::Growth::Refused && !r.m->grows(w.storage()), "an unknown layout does not grow");
    check(snapshot(w) == before && !r.writes && !r.allocs, "... without a write");
}

void nothing_while_it_fits() {
    Rig r;
    World w;
    const auto before = snapshot(w);
    check(fill(r, w, kInlineCap) == 0 && all_there(w, kInlineCap), "13,000 templates into the game's own table");
    check(r.add(w, guid(77)) == w.find(guid(77)), "one of them again, with the table full");
    check(!r.writes && !r.allocs && r.m->blocks() == 0 && !r.m->larger(w.storage()), "not one byte written, no block");
    w.table()->count = 0, w.map()->count = 0;
    check(snapshot(w) == before, "both headers as the game made them");
    uintptr_t at = 0;
    check(r.m->left_in_game_block(w.storage(), &at) == 0, "no entry has a copy");
    w.map()->count = kInlineCap, w.table()->count = kInlineCap;
    r.destroy(w);
    check(!r.writes && w.table()->data == nullptr, "nor at its end");
}

void sizes() {
    for (const uint32_t n : {13001u, 16384u, 16385u, 24000u, 65534u, 65535u}) {
        Rig r;
        World w;
        const int grown = g_map_grows;
        const size_t left = fill(r, w, n);
        const uint32_t in = std::min<uint32_t>(n, kMost);
        check(left == n - in && all_there(w, in), "every template up to 65,534 is in, each under its own number");
        check(r.m->larger(w.storage()) && w.table()->data != w.inline_block() && r.allocs == 1, "in Kiln's one block");
        const bool two = n > kHalf;
        check(w.table()->cap == (two ? kMost : kHalf) && w.map()->slots == (two ? 4 * kSlots : kSlots), "no more steps than it takes");
        check(w.map()->limit == w.map()->slots / 2 && w.map()->alloc == 0 && g_map_grows == grown + (two ? 1 : 0), "the map's limit, and it grows by itself as little as before");
        // the entries that were there when the table moved stay where the game's map points, in the game's own block
        uintptr_t at = 0;
        const uint64_t stayed = r.m->left_in_game_block(w.storage(), &at);
        check(stayed == kInlineCap && at == reinterpret_cast<uintptr_t>(w.inline_block()), "the first 13,000");
        check(w.find(guid(1)) == w.inline_block() && w.find(guid(13000)) == w.inline_block() + 12999 * kRecord, "are found there");
        check(w.find(guid(13001)) == w.table()->data + 13000 * kRecord, "the next in Kiln's");
        check(r.m->holds(w.storage(), guid(13001)) && !r.m->holds(w.storage(), guid(70000)), "what is in the table");
        check(r.m->grows(w.storage()) == (w.table()->cap < kMost), "whether it takes more");
        if (n > kMost) {
            tr::Outcome o;
            const size_t writes = r.writes;
            check(r.add(w, guid(70000), true, &o) == nullptr && o.bound && o.why.find("16 bits") != std::string::npos, "one past a save's numbers is refused, and why");
            check(r.add(w, guid(13001)) != nullptr && r.add(w, guid(5)) == w.inline_block() + 4 * kRecord, "those that are in it are found again");
            check(r.writes == writes && all_there(w, kMost), "nothing moved");
        }
        r.destroy(w);
        check(w.table()->count == 0 && w.table()->cap == 0 && !r.m->blocks_busy(), "the game destroys it as its own");
    }
    Rig r;
    World w;
    fill(r, w, 13100);
    check(faults([&] { w.destroy(); }), "RED: without the put-back the game frees Kiln's block through the null allocator");
    World v;
    fill(r, v, 13100);
    v.table()->data = v.inline_block(), v.table()->cap = kInlineCap;  // what a put-back without the map's limit would leave
    check(!faults([&] { v.destroy(); }), "the map needs no put-back: its arrays are the game's");
}

// The templates come while the world runs: a mod that defines late, a joining player. The table moves at once, the map's arrays
// only when nothing else of the world runs.
void while_it_runs() {
    Rig r;
    World w;
    fill(r, w, 12454);
    check(fill(r, w, 12455, 16384, false) == 0, "up to 16,384 at any time");
    tr::Outcome o;
    const size_t writes = r.writes;
    const auto before = snapshot(w);
    for (int i = 0; i < 3; ++i) check(r.add(w, guid(16385), false, &o) == nullptr && o.growth == tr::Growth::Later, "the next waits");
    check(r.writes == writes && snapshot(w) == before && r.m->grows(w.storage()), "without a write");
    check(r.add(w, guid(16385), true, &o) != nullptr && o.growth == tr::Growth::Grown && o.places == kMost, "until the world stands still");
    check(fill(r, w, 16386, 24000, false) == 0 && all_there(w, 24000), "then there is room at any time");
    r.destroy(w);
    // asked for before the table is full (nobody does today): the same table, with what was in it
    World v;
    fill(r, v, 500);
    check(r.m->grow(v.storage(), false).places == kHalf && fill(r, v, 501, 20000) == 0 && all_there(v, 20000), "a table that is not full grows too");
    uintptr_t at = 0;
    check(r.m->left_in_game_block(v.storage(), &at) == 500, "500 of it in the game's block");
    r.destroy(v);
    World e;
    check(r.m->grow(e.storage(), true).growth == tr::Growth::Grown && fill(r, e, 13500) == 0 && all_there(e, 13500), "and an empty one");
    r.destroy(e);
}

void the_game_alone() {
    World plain;
    for (uint32_t i = 1; i <= kInlineCap; ++i) plain.register_template(guid(i));
    check(faults([&] { plain.register_template(guid(kInlineCap + 1)); }), "RED: the game reads address 0 at one more than full");
    Rig mine;
    World x;
    x.table()->data = nullptr, x.table()->cap = 7, x.table()->count = 7;
    check(!mine.m->full_for(x.storage(), guid(1)), "a table that is neither the game's nor Kiln's is not judged");
}

// Each write of each step fails, with and without its word landing. What the world has stays, and it goes on.
void failed_writes() {
    for (int which = 0; which < 3; ++which)  // the table's data, the map's limit, the table's capacity
        for (const bool lands : {false, true}) {
            Rig r;
            World w;
            fill(r, w, kInlineCap);
            const auto before = snapshot(w);
            const uintptr_t at[3] = {w.table_at(), w.storage() + kMapAt + 0x50, w.table_at() + 16};
            r.fail = {at[which], 0, lands, 1};
            tr::Outcome o;
            check(r.add(w, guid(13001), true, &o) == nullptr && !o.bound, "the first step: a failed write refuses");
            check(o.why == "the game's table could not be written", "and says so");
            check(snapshot(w) == before && r.m->blocks_busy() == 0, "and is undone");
            check(all_there(w, kInlineCap), "the game's table is as good as before");
            r.destroy(w);
        }
    for (int which = 0; which < 2; ++which)  // the map's allocator for the call, the table's capacity
        for (const bool lands : {false, true}) {
            Rig r;
            World w;
            fill(r, w, kHalf);
            const auto before = snapshot(w);
            const uintptr_t at[2] = {w.storage() + kMapAt, w.table_at() + 16};
            r.fail = {at[which], 0, lands, 1};
            tr::Outcome o;
            check(r.add(w, guid(16385), true, &o) == nullptr && !o.bound && !o.why.empty(), "the second step: a failed write refuses");
            check(w.map()->alloc == 0 && w.table()->cap == kHalf && all_there(w, kHalf), "16,384 stay");
            if (which == 0) check(snapshot(w) == before, "the map was not touched");
            check(r.m->blocks_busy() == 1, "the block stays the world's");
            // (nobody asks again in that world: gamedata_template_room.cpp) a second try finds a good table and a good map
            check(r.add(w, guid(16385), true, &o) != nullptr && all_there(w, kHalf + 1), "and could grow another time");
            r.destroy(w);
            check(!r.m->blocks_busy(), "the world ends as any other");
        }
    // the capacity cannot be written and then the data cannot be put back: the block stays with that world, which destroys cleanly
    struct Stuck {
        uintptr_t data_at, cap_at;
        int data_writes = 0;
        std::vector<void*> made{};
        static bool write(uintptr_t at, const void* src, size_t n, void* user) {
            Stuck& s = *static_cast<Stuck*>(user);
            if (at == s.cap_at || (at == s.data_at && s.data_writes++)) return false;  // the capacity never, the data only once
            std::memcpy(reinterpret_cast<void*>(at), src, n);
            return true;
        }
        static bool read(uintptr_t at, void* out, size_t n, void*) { return Rig::read(at, out, n, nullptr); }
        static void* alloc(size_t bytes, size_t, void* user) {
            void* p = std::calloc(bytes, 1);
            static_cast<Stuck*>(user)->made.push_back(p);
            return p;
        }
    };
    World w;
    for (uint32_t i = 1; i <= 100; ++i) w.register_template(guid(i));
    Stuck stuck{w.table_at(), w.table_at() + 16};
    tr::Manager m(layout(), &World::grow_map, MemoryOps{&Stuck::read, &Stuck::write, &stuck}, SlabAllocator{&Stuck::alloc, &Rig::no_free, &stuck});
    const tr::Outcome o = m.grow(w.storage(), true);
    check(o.growth == tr::Growth::Refused && o.why.find("not all of it undone") != std::string::npos, "said");
    check(m.blocks_busy() == 1, "the block the world still points at stays its");
    check(w.table()->cap == kInlineCap, "the capacity never rose");
    for (uint32_t i = 101; i <= 200; ++i) w.register_template(guid(i));
    check(all_there(w, 200), "the world works with it");
    check(!faults([&] { w.destroy(); }), "at the game's capacity it destroys without a free");
    for (void* p : stuck.made) std::free(p);
}

void no_memory() {
    Rig r;
    World w;
    fill(r, w, kInlineCap);
    r.no_memory = true;
    const auto before = snapshot(w);
    tr::Outcome o;
    check(r.add(w, guid(13001), true, &o) == nullptr && o.why == "no memory for the larger table", "no memory for the block");
    check(snapshot(w) == before && !r.writes, "... without a write");
    r.no_memory = false;
    fill(r, w, kHalf);
    g_no_map_memory = true;
    const auto at_half = snapshot(w);
    check(r.add(w, guid(16385), true, &o) == nullptr && o.why.find("no memory?") != std::string::npos, "no memory for the bigger map");
    check(snapshot(w) == at_half && all_there(w, kHalf), "16,384 stay, the map is the old one");
    g_no_map_memory = false;
    r.destroy(w);
    // a build on which the map's grow was not found
    for (const bool symbol : {false, true}) {
        tr::Layout l = layout();
        if (symbol) l.bits_alloc = -1;
        Rig b(l, symbol ? &World::grow_map : nullptr);
        World v;
        check(fill(b, v, 16400) == 16 && all_there(v, kHalf), "without the map's grow: 16,384");
        check(b.add(v, guid(20000), true, &o) == nullptr && o.bound && o.why.find("not find on this game build") != std::string::npos, "and why");
        check(!b.m->grows(v.storage()), "and it takes no more");
        b.destroy(v);
    }
}

void not_as_the_game_made_it() {
    const auto refused = [](uint32_t n, const char* what, const std::function<void(World&)>& change, const std::function<void(World&)>& back) {
        Rig r;
        World w;
        fill(r, w, n);
        const size_t writes = r.writes, allocs = r.allocs;
        change(w);
        const auto before = snapshot(w);
        const tr::Outcome o = r.m->grow(w.storage(), true);
        check(o.growth == tr::Growth::Refused && !o.bound && o.why.find("another loader?") != std::string::npos, what);
        check(snapshot(w) == before && r.writes == writes && r.allocs == allocs, what);
        back(w);
        r.destroy(w);
    };
    const auto none = [](World&) {};
    refused(20, "data that is not the inline block", [](World& w) { w.table()->data += kRecord; }, none);
    refused(20, "another capacity", [](World& w) { w.table()->cap = 12000; }, none);
    refused(20, "an allocator", [](World& w) { w.table()->alloc = 1; }, none);
    refused(20, "another map limit", [](World& w) { w.map()->limit = 12999; }, none);
    refused(20, "a map that counts other than the table", [](World& w) { w.map()->count = 19; }, none);
    refused(20, "slots that are no power of two", [](World& w) { w.map()->slots = 40000; }, none);
    refused(20, "a map that is too small", [](World& w) { w.map()->slots = 16384; }, none);
    refused(20, "a map that grows by itself", [](World& w) { w.map()->alloc = World::kAllocator; }, none);
    refused(kHalf, "a larger table with another map limit", [](World& w) { w.map()->limit = 16000; }, [](World& w) { w.map()->limit = kHalf; });
    Rig r;
    World w;
    fill(r, w, kHalf);
    w.map()->bits_alloc = 0;
    check(r.m->grow(w.storage(), true).growth == tr::Growth::Refused && all_there(w, kHalf), "a map without the allocator of its arrays");
    r.destroy(w);
}

void put_back_fails() {
    Rig r;
    World w;
    fill(r, w, 24000);
    r.fail = {w.table_at() + 16, 0, false, 1 << 30};
    check(!r.m->before_destroy(w.table_at()), "a capacity that cannot go back: the destructor must not run");
    r.fail = {};
    check(r.m->before_destroy(w.table_at()), "and runs once it can");
    check(!faults([&] { w.destroy(); }), "... cleanly");
    // a write that reports failure although it landed is no failure
    World v;
    fill(r, v, 13100);
    r.fail = {v.table_at() + 16, 0, true, 1};
    check(r.m->before_destroy(v.table_at()) && !faults([&] { v.destroy(); }), "read back: it is there");
}

void two_worlds_and_reuse() {
    for (const bool server_first : {true, false}) {
        Rig r;
        auto server = std::make_unique<World>(), client = std::make_unique<World>();
        fill(r, *server, 24000);
        fill(r, *client, 30000);
        check(r.allocs == 2 && server->table()->data != client->table()->data, "hosting: a block each");
        World &gone = server_first ? *server : *client, &stays = server_first ? *client : *server;
        uint8_t* const old_block = gone.table()->data;
        r.destroy(gone);
        check(all_there(stays, server_first ? 30000 : 24000) && r.m->larger(stays.storage()), "the other world is untouched");
        check(r.m->blocks_busy() == 1, "one block is free again");
        // the next world with fewer mods: as many as need more room, in the block that is free; then none
        gone.create();
        check(fill(r, gone, 13050) == 0 && r.allocs == 2 && gone.table()->data == old_block, "the next world reuses the free block");
        check(all_there(gone, 13050) && gone.table()->cap == kHalf && gone.map()->slots == kSlots, "with its own templates, in the first step");
        bool clean = true;
        for (size_t i = 13050 * kRecord; i < kMost * kRecord; ++i) clean = clean && gone.table()->data[i] == 0;
        check(clean, "a reused block holds nothing of the world before");
        r.destroy(gone);
        gone.create();
        const size_t writes = r.writes;
        check(fill(r, gone, 12454) == 0 && r.writes == writes && gone.table()->data == gone.inline_block(), "without mods: the game's own table");
        r.destroy(gone);
        r.destroy(stays);
        check(r.m->blocks_busy() == 0 && r.m->blocks() == 2, "both kept for the next world, none freed");
        // a world that went without its destructor: a new one at its address takes its block over
        World w;
        fill(r, w, 13100);
        w.create();
        check(fill(r, w, 17000) == 0 && all_there(w, 17000) && r.m->blocks() == 2 && r.m->blocks_busy() == 1, "the same address again");
        r.destroy(w);
    }
    // never more blocks than kMaxBlocks
    Rig many;
    std::vector<std::unique_ptr<World>> worlds;
    for (size_t i = 0; i < tr::kMaxBlocks + 1; ++i) {
        worlds.push_back(std::make_unique<World>());
        const tr::Outcome o = many.m->grow(worlds.back()->storage(), true);
        check((o.growth == tr::Growth::Grown) == (i < tr::kMaxBlocks), "blocks are bounded");
    }
    for (auto& w : worlds) many.destroy(*w);
}

void two_threads() {
    struct Shared {
        static void* alloc(size_t bytes, size_t, void* user) {
            auto* p = std::calloc(bytes, 1);
            auto& s = *static_cast<std::pair<std::mutex, std::vector<void*>>*>(user);
            std::lock_guard lock(s.first);
            s.second.push_back(p);
            return p;
        }
        static bool write(uintptr_t at, const void* src, size_t n, void*) {
            std::memcpy(reinterpret_cast<void*>(at), src, n);
            return true;
        }
    };
    std::pair<std::mutex, std::vector<void*>> made;
    tr::Manager m(layout(), &World::grow_map, MemoryOps{&Rig::read, &Shared::write, nullptr}, SlabAllocator{&Shared::alloc, &Rig::no_free, &made});
    std::atomic<int> bad{0};
    const auto run = [&](uint32_t base) {
        World w;
        for (int round = 0; round < 3; ++round) {
            w.create();
            for (uint32_t i = 1; i <= 17000; ++i) {
                const tr::Guid g = guid(base + i);
                if (w.table()->count >= w.table()->cap && m.full_for(w.storage(), g) && m.grow(w.storage(), true).growth != tr::Growth::Grown) ++bad;
                w.register_template(g);
            }
            uintptr_t at = 0;
            if (!m.holds(w.storage(), guid(base + 7)) || m.full_for(w.storage(), guid(base + 99999))) ++bad;
            if (m.left_in_game_block(w.storage(), &at) != kInlineCap || w.guid_of_number(17000) != guid(base + 17000)) ++bad;
            if (!m.before_destroy(w.table_at())) ++bad;
            w.destroy();
        }
    };
    std::thread a(run, 0u), b(run, 100000u);
    a.join();
    b.join();
    check(bad == 0, "two worlds built and torn down side by side");
    check(m.blocks_busy() == 0 && m.blocks() <= 2, "at most a block for each");
    for (void* p : made.second) std::free(p);
}

// ---- gamedata_template_room.cpp over the made-up world -----------------------------------------------------------------------
constexpr size_t kGame = 12454;  // the game's own templates

struct Kiln {
    std::filesystem::path root;
    size_t served = 0;  // templates of mods that are in kiln.assets' list: the game's own loop registers them
    bool verified = true, map_verified = true;
    std::vector<std::string> log;
    uint32_t row_state = 0, row_reason = 0;
    std::string row_text;
    KilnCapsApi caps{};
    KilnGateFunctionsApi gate{};
    KilnApi api{};
    std::vector<tr::Manager*> old;  // of the starts before: their blocks live as long as a process
} * g_kiln = nullptr;

bool logged(const char* part) {
    for (const std::string& line : g_kiln->log)
        if (line.find(part) != std::string::npos) return true;
    return false;
}

KilnResult KILN_CALL fake_find(KilnStr, KilnCapRow*) { return KILN_ERR_NOT_FOUND; }
KilnResult KILN_CALL fake_report(KilnOwner, KilnStr, uint32_t state, uint32_t reason, KilnStr text) {
    g_kiln->row_state = state, g_kiln->row_reason = reason, g_kiln->row_text.assign(text.ptr, text.len);
    return KILN_OK;
}
bool KILN_CALL fake_feature(KilnStr name) {
    return std::string(name.ptr, name.len) == "gamedata.template_map_grow" ? g_kiln->map_verified : g_kiln->verified;
}
KilnResult KILN_CALL fake_constant(KilnStr name, int64_t* out) {
    const tr::Layout l = layout();
    const std::pair<const char*, int64_t> all[] = {
        {"gamedata/tmpl.array", l.tmpl_array}, {"gamedata/tmap.map", l.map}, {"gamedata/tarr.count", l.count}, {"gamedata/tarr.cap", l.cap},
        {"gamedata/tarr.grow", l.grow}, {"gamedata/tarr.alloc", l.alloc}, {"gamedata/tarr.inline_buf", l.inline_buf},
        {"gamedata/tmap.slots", l.slots}, {"gamedata/tmap.limit", l.limit}, {"gamedata/tmap.count", l.map_count},
        {"gamedata/tmap.slots_abs", l.slots_abs}, {"gamedata/tmap.count_abs", l.count_abs}, {"gamedata/tmpl.inline_cap", l.inline_cap},
        {"gamedata/tinfo.size", l.record}, {"gamedata/tmap.bits_alloc", l.bits_alloc}};
    for (const auto& [n, v] : all)
        if (std::string(name.ptr, name.len) == n) return *out = v, KILN_OK;
    return KILN_ERR_NOT_FOUND;
}
const void* KILN_CALL fake_service(KilnStr name, uint32_t) {
    return std::string(name.ptr, name.len) == KILN_CAPS_SERVICE ? &g_kiln->caps : nullptr;
}
KilnResult KILN_CALL fake_path(int32_t, char* out, size_t capacity, size_t* n) {
    const std::string dir = g_kiln->root.string();
    if (dir.size() >= capacity) return KILN_ERR_BUFFER_TOO_SMALL;
    std::memcpy(out, dir.data(), dir.size());
    *n = dir.size();
    return KILN_OK;
}
uint32_t KILN_CALL gate_state(uint32_t id) {
    return id == kiln::gate::functions::gamedata::templateMapGrow::kStableId ? KILN_GF_STATE_RESOLVED : uint32_t{0};
}
KilnResult KILN_CALL gate_call(KilnOwner, uint32_t id, KilnCallFrame* f) {
    if (id != kiln::gate::functions::gamedata::templateMapGrow::kStableId) return KILN_ERR_NOT_FOUND;
    f->rax = World::grow_map(static_cast<uintptr_t>(f->gpr[0]), f->gpr[1]) ? 1 : 0;
    return KILN_OK;
}

// The game starts again: what a process keeps is gone.
void new_start(size_t served = 0) {
    tr::State& s = tr::state();
    if (s.manager) g_kiln->old.push_back(s.manager);
    s.~State();
    new (&s) tr::State;
    tr::Bridge& b = tr::bridge();
    b.before_register = nullptr, b.before_destroy = nullptr, b.holds = nullptr, b.grow = nullptr;
    b.held_back = nullptr, b.world_registered = nullptr, b.larger = nullptr, b.grows = nullptr;
    kc::gd::template_flags::left_in_game_block = nullptr;
    g_kiln->log.clear();
    g_kiln->served = served;
    g_kiln->row_state = 99, g_kiln->row_text.clear();
    tr::arm(&g_kiln->api, 1);
}

// The game's loop over kiln.assets' list; returns how many the hook left out.
size_t load(World& w) {
    uintptr_t storage = w.storage();
    size_t left = 0;
    for (size_t i = 1; i <= kGame + g_kiln->served; ++i) {
        const tr::Guid g = guid(static_cast<uint32_t>(i));
        const auto before = tr::bridge().before_register.load();
        if (before && before(reinterpret_cast<uintptr_t>(&storage), reinterpret_cast<uintptr_t>(g.data()))) ++left;
        else w.register_template(g);
    }
    return left;
}
// `n` definitions as gamedata_clones.cpp registers them in a world that is there; returns how many did not get a place, and the
// answer to the last that did not.
size_t define(World& w, size_t n, bool quiet, tr::Growth* last = nullptr, std::string* why = nullptr) {
    size_t held = 0;
    for (size_t i = 0; i < n; ++i) {
        std::string reason;
        const tr::Growth g = w.table()->count < w.table()->cap ? tr::Growth::Grown : tr::bridge().grow.load()(w.storage(), quiet, &reason);
        if (g == tr::Growth::Grown) {
            w.register_template(guid(static_cast<uint32_t>(w.table()->count + 1)));
            continue;
        }
        ++held;
        if (last) *last = g;
        if (why) *why = reason;
        if (g == tr::Growth::Refused) tr::bridge().held_back.load()("a creature mod");
    }
    tr::bridge().world_registered.load()();
    return held;
}
void end(World& w) {
    const auto before = tr::bridge().before_destroy.load();
    if (!before || before(w.table_at())) w.destroy();
}

struct Use {
    Kiln k;
    Use() {
        g_kiln = &k;
        std::string dir = (std::filesystem::temp_directory_path() / "template-room-XXXXXX").string();
        if (!mkdtemp(dir.data())) throw std::runtime_error("no temporary folder");
        k.root = dir;
        k.caps.header = {sizeof(KilnCapsApi), KILN_CAPS_VERSION};
        k.caps.find = &fake_find, k.caps.report = &fake_report;
        k.gate.header = {sizeof(KilnGateFunctionsApi), KILN_GATE_FUNCTIONS_VERSION};
        k.gate.state = &gate_state, k.gate.call = &gate_call;
        kiln::gate::functions::bind(&k.gate);
        k.api.size = sizeof(KilnApi);
        k.api.feature = &fake_feature, k.api.constant = &fake_constant, k.api.service = &fake_service, k.api.path = &fake_path;
        kc::g_api = &k.api;
        kc::gd::span_arena::runtime_bridge().active = true;
    }
    ~Use() {
        new_start();
        for (tr::Manager* m : k.old) kept_managers().push_back(m);
        std::error_code ec;
        std::filesystem::remove_all(k.root, ec);
        kiln::gate::functions::bind(nullptr);
    }
    static std::vector<tr::Manager*>& kept_managers() {
        static auto* all = new std::vector<tr::Manager*>;  // reachable to the end: a process never frees its blocks
        return *all;
    }
};

void mods_that_fit() {
    Use u;
    for (const bool verified : {true, false}) {
        u.k.verified = verified;
        new_start(300);
        World w;
        const auto before = snapshot(w);
        uintptr_t storage = w.storage();
        const tr::Guid first = guid(1);
        const auto hook = tr::bridge().before_register.load();
        check(!hook || !hook(reinterpret_cast<uintptr_t>(&storage), reinterpret_cast<uintptr_t>(first.data())), "registered");
        check(snapshot(w) == before, "mods that fit: the game's table is not written");
        check(load(w) == 0 && define(w, kInlineCap - kGame - 300, false) == 0 && all_there(w, kInlineCap), "13,000: every template is in");
        check(w.table()->data == w.inline_block() && w.map()->limit == kInlineCap, "the game's own");
        end(w);
        check(u.k.log.empty(), "mods that fit: no line");
        check(std::filesystem::is_empty(u.k.root), "mods that fit: no file");
        if (verified) check(tr::state().manager->blocks() == 0, "mods that fit: no block");
        check(u.k.row_state == (verified ? KILN_CAP_AVAILABLE : KILN_CAP_UNAVAILABLE), "the row says whether it works");
    }
    check(u.k.row_reason == KILN_CAP_REASON_SYMBOL_MISSING, "and why it does not");
}

void mods_that_define_late() {
    Use u;
    new_start(0);  // the first world of a start: no mod template is in the list yet
    check(u.k.row_text.find("up to 65534") != std::string::npos, "the row says how far it goes");
    World w;
    check(load(w) == 0 && u.k.log.empty(), "the game's own templates");
    check(define(w, kHalf - kGame, false) == 0 && w.table()->cap == kHalf, "a world that runs takes 16,384 at once");
    check(u.k.log.size() == 1 && logged("it takes 16384 now (13000 without Kiln)"), "one line");
    tr::Growth last = tr::Growth::Refused;
    check(define(w, 5, false, &last) == 5 && last == tr::Growth::Later && u.k.log.size() == 1, "more wait for the world's next step, without a line");
    check(define(w, 24000 - kHalf, true) == 0 && all_there(w, 24000), "and are in then");
    check(u.k.log.size() == 2 && logged("it takes 65534 now"), "one more line");
    uintptr_t at = 0;
    check(kc::gd::template_flags::left_in_game_block.load()(w.storage(), &at) == kInlineCap && tr::bridge().larger.load()(w.storage()) &&
              tr::bridge().grows.load()(w.storage()) == false, "what the other parts ask");
    end(w);
    // the next world of this process, or the next start: they are all in the list its loop walks
    u.k.served = 24000 - kGame;
    World v;
    check(load(v) == 0 && all_there(v, 24000), "the game's own loop brings them in");
    end(v);
    // fewer mods
    u.k.served = 1000;
    World f;
    check(load(f) == 0 && f.table()->cap == kHalf && all_there(f, kGame + 1000), "fewer: the first step");
    end(f);
    u.k.log.clear();
    u.k.served = 10;
    World g;
    check(load(g) == 0 && g.table()->data == g.inline_block() && u.k.log.empty(), "fewer still: the game's own table, and no line");
    end(g);
}

void bounds_of_a_build() {
    Use u;
    std::string why;
    {
        new_start(65600 - kGame);  // more than a save can number
        World w;
        check(load(w) == 66 && all_there(w, kMost), "65,534 and no more");
        check(logged("is full (65534 of 65534): the mod templates past it are left out, the first") && logged("16 bits, so no world takes more"), "the line");
        const size_t lines = u.k.log.size();
        check(define(w, 3, true, nullptr, &why) == 3 && why.find("16 bits") != std::string::npos, "definitions past it are refused with the reason");
        check(u.k.log.size() == lines + 1 && logged("3 mod templates are held back") && logged("a creature mod 3; a save numbers"), "and named by mod");
        check(u.k.row_state == KILN_CAP_AVAILABLE, "nothing is broken");
        end(w);
    }
    {
        u.k.map_verified = false;
        new_start(16400 - kGame);
        check(u.k.row_state == KILN_CAP_AVAILABLE && u.k.row_text.find("not found on this game build") != std::string::npos, "the row: as far as it goes");
        World w;
        check(load(w) == 16 && all_there(w, kHalf) && logged("is full (16384 of 16384)") && logged("did not find on this game build"), "16,384 and why");
        check(!tr::bridge().grows.load()(w.storage()), "the table takes no more");
        end(w);
        u.k.map_verified = true;
    }
    {
        u.k.verified = false;
        new_start(0);
        World w;
        load(w);
        check(define(w, 600, true, nullptr, &why) == 54 && all_there(w, kInlineCap), "an unverified build: the game's 13,000");
        check(why.find("the larger table is off: the game's template table was not found on this game build") != std::string::npos, "and why");
        check(u.k.log.size() == 1 && logged("54 mod templates are held back") && logged("a creature mod 54"), "one line: how many and whose");
        w.destroy();
        u.k.verified = true;
    }
}

void a_growth_that_failed() {
    Use u;
    new_start(700);
    std::string why;
    World odd;
    odd.map()->bits_alloc = 0;
    odd.map()->limit = 13000;
    odd.table()->alloc = 2;  // another loader wrote it
    check(load(odd) == 154 && all_there(odd, kInlineCap), "what the world has, it keeps");
    check(logged("it did not grow: the game's table is not as Kiln expects it (another loader?)"), "the line says why");
    check(u.k.row_state == KILN_CAP_UNAVAILABLE && u.k.row_reason == KILN_CAP_REASON_FAULTED, "so does the row");
    const size_t lines = u.k.log.size();
    odd.table()->alloc = 0;  // not tried again in this world
    check(define(odd, 2, true, nullptr, &why) == 2 && why.find("another loader?") != std::string::npos, "once per world");
    check(!tr::bridge().grows.load()(odd.storage()) && u.k.log.size() == lines + 1, "it takes no more");
    end(odd);
    World good;
    check(load(good) == 0 && tr::bridge().larger.load()(good.storage()), "the next world grows");
    check(u.k.row_state == KILN_CAP_AVAILABLE && u.k.row_text.find("grows when mods need") != std::string::npos, "and the row works again");
    g_no_map_memory = true;
    check(define(good, 4000, true, nullptr, &why) == kGame + 700 + 4000 - kHalf && why.find("no memory?") != std::string::npos, "no memory for the map: 16,384");
    g_no_map_memory = false;
    check(all_there(good, kHalf) && u.k.row_state == KILN_CAP_UNAVAILABLE, "said");
    end(good);
}

void the_switch() {
    Use u;
    std::ofstream(u.k.root.string() + "\\content.json") << "{\"expandedRoom\": false}";
    new_start(600);
    check(u.k.log.empty() && u.k.row_reason == KILN_CAP_REASON_POLICY && !tr::expanded_room(), "the switch off: no line at the start");
    World w;
    const auto before = snapshot(w);
    check(load(w) == 54 && w.table()->count == kInlineCap && !tr::bridge().grows.load()(w.storage()), "the game's table holds what it holds");
    check(logged("the mod templates past it are left out") && logged("\"expandedRoom\" is false in kiln/config/content.json"), "and the line says what to change");
    check(w.table()->data == w.inline_block() && w.map()->limit == kInlineCap, "nothing is written");
    (void)before;
    end(w);
}

}  // namespace

namespace kc {
const KilnApi* g_api = nullptr;
KilnOwner g_owner = 1;
void logf(int, const char* fmt, ...) {
    char b[2048];
    va_list a;
    va_start(a, fmt);
    std::vsnprintf(b, sizeof b, fmt, a);
    va_end(a);
    g_kiln->log.push_back(b);
}
uint32_t fnv1a(const void* p, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; ++i) h = (h ^ static_cast<const uint8_t*>(p)[i]) * 16777619u;
    return h;
}
std::string guid_text(const uint8_t g[16]) {
    char b[40];
    std::snprintf(b, sizeof b, "%02x%02x%02x%02x-...", g[3], g[2], g[1], g[0]);
    return b;
}
std::string lower(std::string s) {
    for (char& c : s) c = c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c;
    return s;
}
bool rd(uintptr_t at, void* out, size_t n) {
    if (!at) return false;
    std::memcpy(out, reinterpret_cast<const void*>(at), n);
    return true;
}
}  // namespace kc

int main() {
    layouts();
    nothing_while_it_fits();
    sizes();
    while_it_runs();
    the_game_alone();
    failed_writes();
    no_memory();
    not_as_the_game_made_it();
    put_back_fails();
    two_worlds_and_reuse();
    two_threads();
    mods_that_fit();
    mods_that_define_late();
    bounds_of_a_build();
    a_growth_that_failed();
    the_switch();
    if (g_failed) {
        std::printf("gamedata-template-room-test: %d FAILED\n", g_failed);
        return 1;
    }
    std::printf("gamedata-template-room-test: ok\n");
    return 0;
}
