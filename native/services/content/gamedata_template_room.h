// SPDX-License-Identifier: MIT
// gate: binder definitions (makes a world's template table and its GUID map bigger when a template does not fit, and puts the game's own table back before the world is torn down)
// kiln.content: the template room (0.2.0-dev.33.29, without a fixed size since 1.1.2; docs/kiln/services/gamedata.md "Template
// room"). A world's template table holds 13,000 places, the game uses about 12,450 of them, and the GUID map beside it has the
// same limit and cannot grow (docs/re/gamedata.md "Templates"). When a template does not fit, and only then:
//   - the first time the table moves to a block of Kiln's own, made for as many templates as a save can number: it never moves
//     again. Templates that are in the game's block stay there too: the map and the world's entities go on pointing at them,
//     and only number-to-GUID reads the copy. The map's limit goes up to half its slots (16,384).
//   - when that is full as well, the game's own grow gives the map four times the slots, once: that is enough for the rest.
// Before the world is torn down the game's own table goes back: with more than 13,000 places the game would free the block
// through an allocator that is not there. The map's arrays are always the game's own, so the game frees them as ever.
// Saves hold GUIDs, never a place in this table, so a world made with a larger table loads without Kiln.
// This file is the whole mechanism over a guarded reader and writer (portable, host-tested); gamedata_template_room.cpp is its
// use and gamedata_span_arena.cpp's two hooks call it (RegisterTemplateInfo and DestroyTemplateStorage; no hook of its own).
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "gamedata_span_arena.h"  // MemoryOps, SlabAllocator and their guarded defaults

namespace kc::gd::template_room {

using Guid = std::array<uint8_t, 16>;

// The most templates a world can have. A thing in a save names its template by the template's place + 1 in 16 bits, 0 is none
// (docs/re/gamedata.md "Templates"): past it a thing would silently become another one.
// kiln-game-value: sigdb @gamedata/RegisterTemplateInfo.place (16 bits; Kiln stops one place before the last they could name)
inline constexpr uint64_t kMostPlaces = 65534;
// kiln-game-value: not a game value: Kiln's own bound on the blocks it keeps (two worlds live at once when hosting)
inline constexpr size_t kMaxBlocks = 8;
// kiln-game-value: not a game value: the slots the map's own insert asks its grow for, in times of those it has
inline constexpr uint64_t kMapStep = 4;

// Offsets and sizes of the running build, all from sigdb (feature gamedata.template_table_layout; the last one
// gamedata.template_map_grow). `storage` below is the world's template storage (what the holder RegisterTemplateInfo is given
// points to); the table header is at storage + tmpl_array: {data, count, capacity, grow, allocator} then the game's own inline
// block. The GUID map is at storage + map: {allocator, bits, slots, ..., keys, values, limit u32, count u32}.
struct Layout {
    int64_t tmpl_array = -1;  // gamedata/tmpl.array
    int64_t map = -1;         // gamedata/tmap.map
    int64_t count = -1;       // gamedata/tarr.count
    int64_t cap = -1;         // gamedata/tarr.cap
    int64_t grow = -1;        // gamedata/tarr.grow
    int64_t alloc = -1;       // gamedata/tarr.alloc
    int64_t inline_buf = -1;  // gamedata/tarr.inline_buf
    int64_t slots = -1;       // gamedata/tmap.slots
    int64_t limit = -1;       // gamedata/tmap.limit
    int64_t map_count = -1;   // gamedata/tmap.count
    int64_t slots_abs = -1;   // gamedata/tmap.slots_abs: map + slots, as RegisterTemplateInfo reads it
    int64_t count_abs = -1;   // gamedata/tmap.count_abs: map + count, as RegisterTemplateInfo counts it
    int64_t inline_cap = -1;  // gamedata/tmpl.inline_cap: the game's own places
    int64_t record = -1;      // gamedata/tinfo.size: bytes of one TemplateInfo, its GUID first
    int64_t bits_alloc = -1;  // gamedata/tmap.bits_alloc: the allocator the map's arrays came from; -1: the map's grow is not verified

    bool valid() const {
        constexpr int64_t kWord = 8, kFar = int64_t{1} << 28;
        if (tmpl_array <= 0 || tmpl_array > kFar || tmpl_array % kWord) return false;
        // the header's five words, then the inline block
        if (count != kWord || cap != 2 * kWord || grow != 3 * kWord || alloc != 4 * kWord || inline_buf != 5 * kWord) return false;
        if (inline_cap < 16 || static_cast<uint64_t>(inline_cap) >= kMostPlaces) return false;
        if (record < static_cast<int64_t>(sizeof(Guid)) || record > 0x1000 || record % kWord) return false;
        // the map behind the table's own block, its limit and count one aligned word
        if (map % kWord || map < tmpl_array + inline_buf + inline_cap * record || map > kFar) return false;
        if (slots <= 0 || slots > 0x100 || slots % kWord || limit <= 0 || limit > 0x100 || limit % kWord || map_count != limit + 4)
            return false;
        return slots_abs == map + slots && count_abs == map + map_count;
    }
    bool map_grows() const { return bits_alloc > 0 && bits_alloc < limit && bits_alloc % 8 == 0; }
};

// The game's own grow on a template map that holds entries; false: it did not, and the map is as it was.
using GrowMap = bool (*)(uintptr_t map, uint64_t slots);

enum class Growth : uint8_t {
    Grown,    // the table takes more now
    Later,    // it can, but the map's arrays move for it: only when nothing else of the world runs
    Refused,  // it cannot: `why`
};
struct Outcome {
    Growth growth = Growth::Refused;
    uint64_t places = 0;  // Grown: how many it takes now
    std::string why;      // Refused only
    bool bound = false;   // Refused: it holds as many as it can on this game build, nothing went wrong
};

// One per process. Worlds are on their own threads (two when hosting): the blocks are kept under a lock, a world's own words
// are only written on the thread that builds, steps or destroys it. A block is kept for the next world instead of being freed,
// so a late read of a destroyed world's table never hits freed memory.
class Manager {
   public:
    // `alloc` gives zeroed memory, as the default does: Windows backs a page only when it is used, so a block's 11 MB cost a
    // world what its templates take.
    Manager(const Layout& layout, GrowMap grow_map, span_arena::MemoryOps mem = span_arena::default_memory_ops(),
            span_arena::SlabAllocator alloc = span_arena::default_slab_allocator())
        : l_(layout), grow_map_(grow_map), mem_(mem), alloc_(alloc) {}
    Manager(const Manager&) = delete;
    Manager& operator=(const Manager&) = delete;

    const Layout& layout() const { return l_; }

    // The world's table gets more places. On the world's own thread, with the table full or not. `quiet`: nothing else of this
    // world runs (it is being filled before its first step, or this is Kiln's Pre of it), so its map's arrays may move.
    // Every check comes before the first write; a failed write is undone.
    Outcome grow(uintptr_t storage, bool quiet) {
        if (!l_.valid() || !storage) return refused("the template table layout is not verified");
        const uintptr_t table = storage + static_cast<uintptr_t>(l_.tmpl_array), map = storage + static_cast<uintptr_t>(l_.map);
        const uintptr_t game_data = table + static_cast<uintptr_t>(l_.inline_buf);
        const uint64_t own = static_cast<uint64_t>(l_.inline_cap);
        Header h;
        Map m;
        if (!read_header(table, &h) || !read_map(map, &m)) return refused("the world's template table cannot be read");
        const bool moved = ours(h.data);
        if (moved && h.cap >= kMostPlaces) return refused("a save numbers a world's templates with 16 bits, so no world takes more", true);
        const char* odd = h.alloc != 0                                    ? "it has an allocator"
                          : !moved && h.data != game_data                 ? "its data is not the game's own block"
                          : !moved && h.cap != own                        ? "its capacity is not the game's"
                          : h.count > h.cap                               ? "it holds more than its capacity"
                          : m.alloc != 0                                  ? "its GUID map has an allocator"
                          : !m.slots || (m.slots & (m.slots - 1))         ? "its GUID map's slots are no power of two"
                          : m.slots / 2 <= own                            ? "its GUID map has fewer slots than the game makes it with"
                          : m.limit != m.slots / 2 && (moved || m.limit != own) ? "its GUID map's limit is not the game's"
                          : m.count != h.count                            ? "its GUID map does not hold what the table holds"
                                                                          : nullptr;
        if (odd) return refused(std::string("the game's table is not as Kiln expects it (another loader?): ") + odd);

        // half the map's slots may be used, the game's own rule: with that used up the map itself has to grow
        const bool grow_map = h.cap >= m.slots / 2;
        if (grow_map && (!l_.map_grows() || !grow_map_))
            return refused("Kiln did not find on this game build how the game makes its template map bigger", true);
        if (grow_map && !quiet) return {Growth::Later, 0, {}, false};

        // one of the two, never both: an unmoved table is under half its map's slots
        void* block = nullptr;
        if (!moved) {
            block = acquire(storage, h.count);
            if (!block) return refused("no memory for the larger table");
            if (h.count && !mem_.read(h.data, block, static_cast<size_t>(h.count) * static_cast<size_t>(l_.record), mem_.user)) {
                release(block, kMostPlaces);
                return refused("the world's template table cannot be read");
            }
        } else if (grow_map) {
            if (std::string why = bigger_map(map, &m); !why.empty()) return refused(std::move(why));
        }
        // data, then the map's limit, then the capacity: the table never says it holds more than its block or its map do
        const uintptr_t data_at = table, limit_at = map + static_cast<uintptr_t>(l_.limit), cap_at = table + static_cast<uintptr_t>(l_.cap);
        const uint64_t half = m.slots / 2, places = std::min(half, kMostPlaces);
        const uint64_t old_word = limit_word(m.limit, m.count), new_word = limit_word(half, m.count);
        if ((!moved && !write_word(data_at, reinterpret_cast<uint64_t>(block))) || (new_word != old_word && !write_word(limit_at, new_word)) ||
            !write_word(cap_at, places)) {
            const bool cap_back = restore(cap_at, h.cap);
            const bool limit_back = restore(limit_at, old_word);
            const bool data_back = restore(data_at, h.data);
            if (block && data_back && cap_back) release(block, kMostPlaces);  // else the world may still point at it: it stays busy
            return refused(std::string("the game's table could not be written") +
                           (cap_back && limit_back && data_back ? "" : ", and not all of it undone"));
        }
        return {Growth::Grown, places, {}, false};
    }

    // Whether the world's table can still get more places (as far as its numbers say: a growth can still fail).
    bool grows(uintptr_t storage) {
        Header h;
        Map m;
        if (!l_.valid() || !storage || !read_header(storage + static_cast<uintptr_t>(l_.tmpl_array), &h) ||
            !read_map(storage + static_cast<uintptr_t>(l_.map), &m))
            return false;
        return h.cap < kMostPlaces && (h.cap < m.slots / 2 || (l_.map_grows() && grow_map_));
    }

    // Before a template is registered. true: the table is full and `guid` is not in it yet, so the game's function must not run:
    // it would read address 0 (the GUID map has no place left).
    bool full_for(uintptr_t storage, const Guid& guid) {
        const uintptr_t table = storage + static_cast<uintptr_t>(l_.tmpl_array);
        Header h;
        if (!l_.valid() || !storage || !read_header(table, &h) || h.count < h.cap) return false;
        const bool game_table = h.data == table + static_cast<uintptr_t>(l_.inline_buf) && h.cap == static_cast<uint64_t>(l_.inline_cap);
        if (!game_table && !ours(h.data)) return false;  // somebody else's table: not Kiln's to judge
        return !in_table(storage, h, guid);
    }

    // Whether the world's table already holds the template `guid`.
    bool holds(uintptr_t storage, const Guid& guid) {
        const uintptr_t table = storage + static_cast<uintptr_t>(l_.tmpl_array);
        Header h;
        return l_.valid() && storage && read_header(table, &h) && h.count <= h.cap && h.cap <= kMostPlaces && in_table(storage, h, guid);
    }

    // The templates that were in the game's own block when the table moved: how many, and in *at where that block begins. The
    // game goes on using those entries, not Kiln's copies. 0: the table did not move, or it was empty.
    uint64_t left_in_game_block(uintptr_t storage, uintptr_t* at) const {
        *at = storage + static_cast<uintptr_t>(l_.tmpl_array + l_.inline_buf);
        std::lock_guard lock(mu_);
        for (const Block& b : blocks_)
            if (b.busy && b.storage == storage) return b.copied;
        return 0;
    }

    // Before DestroyTemplateStorage(table) runs: the game's own table back. false: the capacity could not be written back, so
    // the destructor must not run (the game would free Kiln's block through a null allocator); what it would free is leaked.
    bool before_destroy(uintptr_t table) {
        if (!l_.valid() || table < static_cast<uintptr_t>(l_.tmpl_array)) return true;
        forget(table - static_cast<uintptr_t>(l_.tmpl_array));
        uint64_t data = 0, count = kMostPlaces;
        if (!read_word(table, &data) || !ours(data)) return true;
        read_word(table + static_cast<uintptr_t>(l_.count), &count);
        const uint64_t own = static_cast<uint64_t>(l_.inline_cap);
        // the capacity first: at or under the game's own the destructor frees nothing
        if (!restore(table + static_cast<uintptr_t>(l_.cap), own)) return false;
        restore(table + static_cast<uintptr_t>(l_.count), 0);
        restore(table, table + static_cast<uintptr_t>(l_.inline_buf));
        release(reinterpret_cast<void*>(data), count);
        return true;
    }

    // Whether the world's table is Kiln's larger one.
    bool larger(uintptr_t storage) {
        Header h;
        return l_.valid() && storage && read_header(storage + static_cast<uintptr_t>(l_.tmpl_array), &h) && ours(h.data) &&
               h.cap > static_cast<uint64_t>(l_.inline_cap);
    }

    size_t blocks() const {
        std::lock_guard lock(mu_);
        return blocks_.size();
    }
    size_t blocks_busy() const {
        std::lock_guard lock(mu_);
        size_t n = 0;
        for (const Block& b : blocks_) n += b.busy ? 1 : 0;
        return n;
    }

   private:
    struct Header {
        uint64_t data = 0, count = 0, cap = 0, grow = 0, alloc = 0;
    };
    struct Map {
        uint64_t alloc = 0, slots = 0;
        uint32_t limit = 0, count = 0;
    };
    struct Block {
        void* ptr = nullptr;
        uintptr_t storage = 0;
        bool busy = false;
        uint64_t copied = 0;  // entries taken over from the game's block
        uint64_t used = 0;    // entries that may hold something of a world that is gone
    };

    static Outcome refused(std::string why, bool bound = false) { return {Growth::Refused, 0, std::move(why), bound}; }
    // limit in the low half, count in the high half: one aligned word
    static uint64_t limit_word(uint64_t limit, uint64_t count) { return limit | count << 32; }

    bool read_word(uintptr_t at, uint64_t* out) { return mem_.read(at, out, sizeof *out, mem_.user); }
    bool write_word(uintptr_t at, uint64_t v) { return mem_.write(at, &v, sizeof v, mem_.user); }
    bool read_header(uintptr_t table, Header* h) {
        return read_word(table, &h->data) && read_word(table + static_cast<uintptr_t>(l_.count), &h->count) &&
               read_word(table + static_cast<uintptr_t>(l_.cap), &h->cap) && read_word(table + static_cast<uintptr_t>(l_.grow), &h->grow) &&
               read_word(table + static_cast<uintptr_t>(l_.alloc), &h->alloc);
    }
    bool read_map(uintptr_t map, Map* m) {
        uint64_t word = 0;
        if (!read_word(map, &m->alloc) || !read_word(map + static_cast<uintptr_t>(l_.slots), &m->slots) ||
            !read_word(map + static_cast<uintptr_t>(l_.limit), &word))
            return false;
        m->limit = static_cast<uint32_t>(word), m->count = static_cast<uint32_t>(word >> 32);
        return true;
    }
    // A guarded write can report failure although its word landed: what is there afterwards is what counts.
    bool restore(uintptr_t at, uint64_t value) {
        uint64_t seen = 0;
        if (read_word(at, &seen) && seen == value) return true;
        write_word(at, value);
        return read_word(at, &seen) && seen == value;
    }

    // The game's own grow of the map, *m then what it is now. The map has no allocator, which is what keeps its insert from
    // growing it: the one its arrays came from stands there for the time of this call only, so it never grows unasked.
    std::string bigger_map(uintptr_t map, Map* m) {
        uint64_t allocator = 0;
        if (!read_word(map + static_cast<uintptr_t>(l_.bits_alloc), &allocator) || !allocator)
            return "the allocator of the game's template map cannot be read";
        const uint64_t slots = m->slots * kMapStep;
        const bool grown = write_word(map, allocator) && grow_map_(map, slots);
        restore(map, 0);
        Map now;
        if (!read_map(map, &now)) return "the game's template map cannot be read";
        if (!grown && now.slots == m->slots && now.count == m->count) return "the game could not make its template map bigger (no memory?)";
        if (now.slots != slots || now.limit != slots / 2 || now.count != m->count)
            return "the game's template map is not as its grow should leave it";
        *m = now;
        return {};
    }

    bool ours(uint64_t data) const {
        std::lock_guard lock(mu_);
        for (const Block& b : blocks_)
            if (reinterpret_cast<uint64_t>(b.ptr) == data) return true;
        return false;
    }
    // A free block, or a new one; zeroed either way. A block still booked to this storage address is that of a world that is
    // gone: a new one is built there now. `copied`: the entries the caller puts into it.
    void* acquire(uintptr_t storage, uint64_t copied) {
        const size_t record = static_cast<size_t>(l_.record), bytes = static_cast<size_t>(kMostPlaces) * record;
        std::lock_guard lock(mu_);
        Block* pick = nullptr;
        for (Block& b : blocks_)
            if (b.busy && b.storage == storage) pick = &b;
        for (Block& b : blocks_)
            if (!pick && !b.busy) pick = &b;
        if (pick) {
            std::memset(pick->ptr, 0, static_cast<size_t>(std::min(pick->used, kMostPlaces)) * record);
        } else {
            if (blocks_.size() >= kMaxBlocks) return nullptr;
            blocks_.reserve(blocks_.size() + 1);
            void* p = alloc_.alloc(bytes, alignof(std::max_align_t), alloc_.user);
            if (!p) return nullptr;
            blocks_.push_back({});
            pick = &blocks_.back();
            pick->ptr = p;
        }
        pick->busy = true, pick->storage = storage, pick->copied = copied;
        pick->used = kMostPlaces;  // until release() knows better
        return pick->ptr;
    }
    void release(void* ptr, uint64_t used) {
        std::lock_guard lock(mu_);
        for (Block& b : blocks_)
            if (b.ptr == ptr) b.busy = false, b.storage = 0, b.copied = 0, b.used = used;
    }

    // The GUIDs of a table, read once while its count stands (only looked at when the table is full).
    bool in_table(uintptr_t storage, const Header& h, const Guid& guid) {
        std::lock_guard lock(seen_mu_);
        Seen& s = seen_[storage];
        if (s.count != h.count || s.data != h.data) {
            s.guids.clear();
            const size_t step = static_cast<size_t>(l_.record);
            std::vector<uint8_t> chunk;
            for (uint64_t i = 0; i < h.count;) {
                const uint64_t n = std::min<uint64_t>(h.count - i, 256);
                chunk.resize(static_cast<size_t>(n - 1) * step + sizeof(Guid));
                if (!mem_.read(static_cast<uintptr_t>(h.data) + static_cast<size_t>(i) * step, chunk.data(), chunk.size(), mem_.user)) {
                    s = {};
                    return true;  // unreadable: nothing is held back over a guess
                }
                for (uint64_t k = 0; k < n; ++k) {
                    Guid g;
                    std::memcpy(g.data(), chunk.data() + static_cast<size_t>(k) * step, g.size());
                    s.guids.insert(g);
                }
                i += n;
            }
            s.count = h.count, s.data = h.data;
        }
        return s.guids.count(guid) != 0;
    }
    void forget(uintptr_t storage) {
        std::lock_guard lock(seen_mu_);
        seen_.erase(storage);
    }

    struct Seen {
        uint64_t count = UINT64_MAX, data = 0;
        std::set<Guid> guids;
    };

    Layout l_;
    GrowMap grow_map_;
    span_arena::MemoryOps mem_;
    span_arena::SlabAllocator alloc_;
    mutable std::mutex mu_;  // blocks_
    std::vector<Block> blocks_;
    std::mutex seen_mu_;  // seen_
    std::map<uintptr_t, Seen> seen_;
};

// ---- what the rest of kiln.content asks (null-safe: host tests that compile one file link nothing of this) -----------------
struct Bridge {
    // gamedata_span_arena.cpp's hooks. before_register: true = the game's function must not run (the table is full).
    // before_destroy: false = the destructor must not run.
    std::atomic<bool (*)(uintptr_t holder, uintptr_t guid)> before_register{nullptr};
    std::atomic<bool (*)(uintptr_t table)> before_destroy{nullptr};
    // gamedata_clones.cpp. grow: more places for the world's table (Manager::grow); *why: what a refusal adds
    std::atomic<Growth (*)(uintptr_t storage, bool quiet, std::string* why)> grow{nullptr};
    std::atomic<bool (*)(uintptr_t storage, const uint8_t* guid)> holds{nullptr};
    std::atomic<void (*)(const std::string& mod)> held_back{nullptr};  // a clone that was not served: the table is full
    std::atomic<void (*)()> world_registered{nullptr};                 // the definitions were all tried (and every full pass)
    // gamedata_creature_room.cpp: whether the world's table is Kiln's larger one, and whether it takes more when needed
    std::atomic<bool (*)(uintptr_t storage)> larger{nullptr};
    std::atomic<bool (*)(uintptr_t storage)> grows{nullptr};
};
inline Bridge& bridge() noexcept {
    static Bridge b;
    return b;
}
// Whether the world's table takes more places when a template needs one.
inline bool grows(uintptr_t storage) {
    const auto f = bridge().grows.load(std::memory_order_acquire);
    return f && f(storage);
}

// The player's switch, "expandedRoom" in kiln/config/content.json: false keeps the game's own table (and is what other
// parts of the creature room read to keep theirs).
inline std::atomic<bool> g_expanded_room{true};
inline bool expanded_room() noexcept { return g_expanded_room.load(std::memory_order_acquire); }

// Arms the template room over gamedata_span_arena.cpp's hooks (content.cpp's registry_ready, after span_arena::arm and before
// any world loads). Defined in gamedata_template_room.cpp.
void arm(const KilnApi* api, KilnOwner owner);

}  // namespace kc::gd::template_room
