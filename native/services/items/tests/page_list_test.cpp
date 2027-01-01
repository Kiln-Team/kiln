// SPDX-License-Identifier: MIT
// Host test (no Wine, no game) of kiln.items' backpack page-list growth (page_list.h, kiln#533), under ASan/UBSan and
// TSan:
//   - layout resolution from sigdb captures and every rejection rule;
//   - exact recognition of the fresh 16-entry inline list (data == &inline_room, count == 0, cap == 16, known grow fn,
//     allocator == 0); non-fresh lists, already-allocated lists, other grow functions, and MoveAll's 32-entry list stay
//     untouched;
//   - model of the game's collector push, PageListGrow, PageListResize, and both caller cleanup shapes (resize(0) and
//     inlined cap > 16 free): 16 pages never allocate; 17, 19, 21, and 31 pages keep every page in order and free at
//     every exit (including error exits); allocator refusal stays at 16 pages with no crash or leak;
//   - concurrent collectors across several worker threads sharing one bounded allocator (TSan).
//   g++ -std=c++20 -O1 -g -Wall -Wextra -pthread -fsanitize=address,undefined native/services/items/tests/page_list_test.cpp
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <thread>
#include <vector>

#include "../page_list.h"

namespace pl = kitems::page_list;
namespace ba = kiln::bounded_allocator;

static int g_pass = 0, g_fail = 0;
#define CHECK(c)                                                             \
    do {                                                                     \
        if (c) {                                                             \
            ++g_pass;                                                        \
        } else {                                                             \
            ++g_fail;                                                        \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
        }                                                                    \
    } while (0)

static constexpr uintptr_t kGrowFn = 0x1401b28d0ull;
static constexpr uintptr_t kOtherGrowFn = 0x1401b2914ull;  // e.g. MoveAll's 32-entry list grow thunk

static std::map<std::string, int64_t> measured() {
    return {
        {"items/page_list.vec_count", 8},
        {"items/page_list.vec_cap", 0x10},
        {"items/page_list.vec_grow", 0x18},
        {"items/page_list.vec_alloc", 0x20},
        {"items/page_list.inline_off", 0x28},
        {"items/page_list.inline_cap", 0x10},
        {"items/page_list.entry_shift", 4},
        {"items/sort_ws.alloc_tag", 1},
        {"items/sort_ws.alloc_align", 0x10},
        {"items/sort_ws.alloc_slot", 8},
        {"items/sort_ws.free_slot", 0x10},
    };
}

static const char* resolve(const std::map<std::string, int64_t>& m, uintptr_t grow_fn, pl::Layout* out) {
    return pl::resolve_layout(
        [&](const char* name, int64_t* v) {
            auto it = m.find(name);
            if (it == m.end()) return false;
            *v = it->second;
            return true;
        },
        grow_fn, out);
}

// ---- Kiln's bounded allocator in the game's table interface ----
using AllocFn = void* (*)(void*, size_t, size_t, uintptr_t, uint8_t);
using FreeFn = void (*)(void*, void*, uintptr_t);
static ba::AllocatorStats g_stats{};
static size_t g_min_align = 0;

static void* alloc_fn(void*, size_t bytes, size_t align, uintptr_t, uint8_t) {
    return ba::bounded_alloc(bytes, align, pl::kMaxBufferBytes, g_min_align, &g_stats,
                             [](size_t n, size_t a) { return std::aligned_alloc(a, (n + a - 1) / a * a); });
}
static void free_fn(void*, void* p, uintptr_t) {
    ba::bounded_free(p, &g_stats, [](void* q) { std::free(q); });
}
static void* none_fn(void*) { return nullptr; }

struct alignas(16) Obj {
    void** table;
};
static void* g_table[pl::kTableSlots];
static Obj g_obj{g_table};

struct PageEntry {
    uint64_t page_ptr;
    uint32_t entity_id;
    uint32_t pad;
};
static_assert(sizeof(PageEntry) == 16);

// ---- Fake stack-allocated small vector (16 or 32 inline entries) ----
template <size_t InlineCap>
struct StackList {
    alignas(16) uint8_t bytes[0x28 + InlineCap * 16]{};

    void init(uintptr_t grow_fn, uintptr_t alloc = 0) {
        std::memset(bytes, 0xCC, sizeof bytes);
        pl::write_u64(bytes + 0x00, reinterpret_cast<uintptr_t>(bytes + 0x28));
        pl::write_u64(bytes + 0x08, 0);
        pl::write_u64(bytes + 0x10, InlineCap);
        pl::write_u64(bytes + 0x18, grow_fn);
        pl::write_u64(bytes + 0x20, alloc);
    }

    uint64_t data_addr() const { return pl::read_u64(bytes + 0x00); }
    uint64_t count() const { return pl::read_u64(bytes + 0x08); }
    uint64_t cap() const { return pl::read_u64(bytes + 0x10); }
    uint64_t grow() const { return pl::read_u64(bytes + 0x18); }
    uint64_t alloc() const { return pl::read_u64(bytes + 0x20); }
    const PageEntry* entries() const { return reinterpret_cast<const PageEntry*>(data_addr()); }
};

// ---- Model of the game's PageListResize (server 27410843 0x1bc010 / client 27410447 0x41e010) ----
static bool game_resize(uint8_t* vec, const pl::Layout& l, uint64_t inline_cap, uint64_t want, bool fallible) {
    const uint64_t cap = pl::read_u64(vec + l.vec_cap);
    const uint64_t count = pl::read_u64(vec + l.vec_count);
    uint8_t* const old = reinterpret_cast<uint8_t*>(pl::read_u64(vec));
    if (want == cap) return true;
    const uintptr_t word = pl::read_u64(vec + l.vec_alloc);
    const uint64_t room = (cap == 0 || (word & l.alloc_tag)) ? inline_cap : cap;
    const uint64_t keep = count < want ? count : want;
    uint8_t* data = nullptr;
    if (cap <= inline_cap && want <= room) {
        data = want ? vec + l.inline_off : nullptr;
        pl::write_u64(vec + l.vec_count, keep);
        pl::write_u64(vec + l.vec_cap, want);
        pl::write_u64(vec, reinterpret_cast<uintptr_t>(data));
        return true;
    }
    if (want == 0) {
        data = nullptr;
    } else if (want <= room) {
        data = vec + l.inline_off;
    } else {
        const uintptr_t obj = word & ~static_cast<uintptr_t>(1);
        if (!obj || !(word & l.alloc_tag)) {
            if (fallible) return false;
            std::abort();
        }
        void** table = reinterpret_cast<Obj*>(obj)->table;
        data = static_cast<uint8_t*>(reinterpret_cast<AllocFn>(table[l.alloc_slot / 8])(
            reinterpret_cast<void*>(obj), want * l.entry_bytes, l.alloc_align, 4, 0));
        if (!data) {
            if (fallible) return false;
            std::abort();
        }
    }
    if (keep && data != old) std::memmove(data, old, keep * l.entry_bytes);
    if (old && cap > inline_cap) {
        const uintptr_t obj = word & ~static_cast<uintptr_t>(1);
        void** table = reinterpret_cast<Obj*>(obj)->table;
        reinterpret_cast<FreeFn>(table[l.free_slot / 8])(reinterpret_cast<void*>(obj), old, 0);
    }
    pl::write_u64(vec, reinterpret_cast<uintptr_t>(data));
    pl::write_u64(vec + l.vec_count, keep);
    pl::write_u64(vec + l.vec_cap, want);
    return true;
}

// Model of PageListGrow (doubling capacity from current cap, tail-jumping into PageListResize).
static bool game_grow(uint8_t* vec, const pl::Layout& l, uint64_t inline_cap, int64_t neg_needed, bool fallible) {
    if (neg_needed >= 0) return game_resize(vec, l, inline_cap, static_cast<uint64_t>(neg_needed), fallible);
    const uint64_t cap = pl::read_u64(vec + l.vec_cap);
    const uint64_t need = static_cast<uint64_t>(-neg_needed);
    uint64_t n = cap < 1 ? 1 : cap;
    while (n < need) n += n;
    if (n <= cap) return true;
    return game_resize(vec, l, inline_cap, n, fallible);
}

// Model of CollectAddPages / CollectAllPages push loop: on grow failure, silently skips appending.
static uint64_t game_collect(uint8_t* vec, const pl::Layout& l, uint64_t inline_cap, uint64_t n_pages) {
    uint64_t seen = 0;
    for (uint64_t i = 0; i < n_pages; ++i) {
        const uint64_t next = pl::read_u64(vec + l.vec_count) + 1;
        bool room = true;
        if (next > pl::read_u64(vec + l.vec_cap)) {
            if (pl::read_u64(vec + l.vec_grow) == 0) {
                room = false;
            } else {
                room = game_grow(vec, l, inline_cap, -static_cast<int64_t>(next), true);
            }
        }
        if (room) {
            const uint64_t idx = pl::read_u64(vec + l.vec_count);
            uint8_t* base = reinterpret_cast<uint8_t*>(pl::read_u64(vec));
            pl::write_u64(vec + l.vec_count, idx + 1);
            if (base) {
                PageEntry e{0x70000000ull + i * 0x100ull, static_cast<uint32_t>(1000 + i), 0};
                std::memcpy(base + idx * l.entry_bytes, &e, sizeof e);
            }
        }
        ++seen;
    }
    return seen;
}

// Model of the inlined caller destructor (used by 1b29c0, 1b4550, 1b4750, 1b51e0, 1b80f0, 1ba560).
static void caller_inlined_cleanup(uint8_t* vec, const pl::Layout& l, uint64_t inline_cap) {
    const uint64_t cap = pl::read_u64(vec + l.vec_cap);
    if (cap <= inline_cap) return;
    void* data = reinterpret_cast<void*>(pl::read_u64(vec));
    if (!data) return;
    const uintptr_t obj = pl::read_u64(vec + l.vec_alloc) & ~static_cast<uintptr_t>(1);
    void** table = reinterpret_cast<Obj*>(obj)->table;
    reinterpret_cast<FreeFn>(table[l.free_slot / 8])(reinterpret_cast<void*>(obj), data, 0);
}

// Model of the resize(0) caller destructor (used by 1b4750, 1b51e0, 1b6670, 1b6ab0, 1ba560).
static void caller_resize0_cleanup(uint8_t* vec, const pl::Layout& l, uint64_t inline_cap) {
    game_resize(vec, l, inline_cap, 0, false);
}

static bool verify_order(const PageEntry* e, uint64_t n) {
    for (uint64_t i = 0; i < n; ++i)
        if (e[i].page_ptr != 0x70000000ull + i * 0x100ull || e[i].entity_id != static_cast<uint32_t>(1000 + i))
            return false;
    return true;
}

int main() {
    // ---- 1. Layout resolution and negative checks ----
    pl::Layout l{};
    CHECK(resolve(measured(), kGrowFn, &l) == nullptr);
    CHECK(l.vec_count == 8 && l.vec_cap == 0x10 && l.vec_grow == 0x18 && l.vec_alloc == 0x20);
    CHECK(l.inline_off == 0x28 && l.inline_cap == 16 && l.entry_bytes == 16 && l.grow_fn == kGrowFn);
    CHECK(l.alloc_tag == 1 && l.alloc_align == 16 && l.alloc_slot == 8 && l.free_slot == 0x10);
    {
        pl::Layout x{};
        x.inline_cap = 99;
        CHECK(resolve(measured(), 0, &x) != nullptr && x.inline_cap == 99);
        CHECK(resolve(measured(), kGrowFn, nullptr) != nullptr);

        struct Bad {
            const char* name;
            int64_t value;
        } bad[] = {
            {"items/page_list.vec_count", 0},
            {"items/page_list.vec_count", 4},
            {"items/page_list.vec_cap", 8},
            {"items/page_list.vec_grow", 0x10},
            {"items/page_list.vec_alloc", 0x18},
            {"items/page_list.inline_off", 0x20},
            {"items/page_list.inline_cap", 0},
            {"items/page_list.inline_cap", 64},  // 64 * 2 * 16 = 2048 > kMaxBufferBytes (1024)
            {"items/page_list.entry_shift", 2},
            {"items/page_list.entry_shift", 9},
            {"items/sort_ws.alloc_tag", 3},
            {"items/sort_ws.alloc_align", 0x80},
            {"items/sort_ws.alloc_slot", 0x10},
            {"items/sort_ws.free_slot", 0x100},
        };
        for (const Bad& b : bad) {
            auto m = measured();
            m[b.name] = b.value;
            pl::Layout y{};
            y.inline_cap = 77;
            CHECK(resolve(m, kGrowFn, &y) != nullptr);
            CHECK(y.inline_cap == 77);
        }
        auto m = measured();
        m.erase("items/page_list.inline_off");
        pl::Layout y{};
        CHECK(resolve(m, kGrowFn, &y) != nullptr);
    }

    g_min_align = l.alloc_align;
    for (void*& s : g_table) s = reinterpret_cast<void*>(&none_fn);
    g_table[l.alloc_slot / 8] = reinterpret_cast<void*>(&alloc_fn);
    g_table[l.free_slot / 8] = reinterpret_cast<void*>(&free_fn);
    const uintptr_t tagged = reinterpret_cast<uintptr_t>(&g_obj) | l.alloc_tag;

    // ---- 2. Exact recognition: fresh 16-entry list armed, everything else untouched ----
    {
        StackList<16> list;
        list.init(kGrowFn);
        const uint64_t data_before = list.data_addr();
        CHECK(pl::arm(list.bytes, l, tagged) == pl::Arm::armed);
        CHECK(list.alloc() == tagged);
        CHECK(list.data_addr() == data_before && list.count() == 0 && list.cap() == 16 && list.grow() == kGrowFn);

        // Already armed -> untouched.
        CHECK(pl::arm(list.bytes, l, tagged) == pl::Arm::untouched);

        // MoveAll's 32-entry list (both with its own grow fn and even if grow fn matched) -> untouched.
        StackList<32> move_all;
        move_all.init(kOtherGrowFn);
        CHECK(pl::arm(move_all.bytes, l, tagged) == pl::Arm::untouched);
        CHECK(move_all.alloc() == 0 && move_all.cap() == 32);
        move_all.init(kGrowFn);
        CHECK(pl::arm(move_all.bytes, l, tagged) == pl::Arm::untouched);
        CHECK(move_all.alloc() == 0 && move_all.cap() == 32);

        // Non-empty list -> untouched.
        list.init(kGrowFn);
        pl::write_u64(list.bytes + l.vec_count, 1);
        CHECK(pl::arm(list.bytes, l, tagged) == pl::Arm::untouched && list.alloc() == 0);

        // Foreign allocator already present -> untouched and preserved.
        list.init(kGrowFn, 0x12345679ull);
        CHECK(pl::arm(list.bytes, l, tagged) == pl::Arm::untouched && list.alloc() == 0x12345679ull);

        // Different grow function or null grow function -> untouched.
        list.init(kOtherGrowFn);
        CHECK(pl::arm(list.bytes, l, tagged) == pl::Arm::untouched && list.alloc() == 0);
        list.init(0);
        CHECK(pl::arm(list.bytes, l, tagged) == pl::Arm::untouched && list.alloc() == 0);

        // Data not pointing at own inline room -> untouched.
        list.init(kGrowFn);
        pl::write_u64(list.bytes + 0x00, list.data_addr() + 16);
        CHECK(pl::arm(list.bytes, l, tagged) == pl::Arm::untouched && list.alloc() == 0);
        pl::write_u64(list.bytes + 0x00, 0);
        CHECK(pl::arm(list.bytes, l, tagged) == pl::Arm::untouched && list.alloc() == 0);

        // Null pointer or null allocator -> untouched.
        list.init(kGrowFn);
        CHECK(pl::arm(nullptr, l, tagged) == pl::Arm::untouched);
        CHECK(pl::arm(list.bytes, l, 0) == pl::Arm::untouched && list.alloc() == 0);
    }

    // ---- 3. Baseline bug (no allocator): 17th page silently dropped ----
    {
        StackList<16> list;
        list.init(kGrowFn);
        const uint64_t seen = game_collect(list.bytes, l, 16, 21);
        CHECK(seen == 21 && list.count() == 16 && list.cap() == 16);
        CHECK(verify_order(list.entries(), 16));
        CHECK(g_stats.total_allocs.load() == 0 && g_stats.live_blocks.load() == 0);
    }

    // ---- 4. 16 pages: armed but zero allocations; 17, 19, 21, 31 pages grow and free at every exit ----
    {
        // 16 pages: zero allocations on both cleanup shapes.
        for (int cleanup = 0; cleanup < 2; ++cleanup) {
            StackList<16> list;
            list.init(kGrowFn);
            CHECK(pl::arm(list.bytes, l, tagged) == pl::Arm::armed);
            const uint64_t seen = game_collect(list.bytes, l, 16, 16);
            CHECK(seen == 16 && list.count() == 16 && list.cap() == 16);
            CHECK(verify_order(list.entries(), 16));
            if (cleanup == 0) caller_resize0_cleanup(list.bytes, l, 16);
            else caller_inlined_cleanup(list.bytes, l, 16);
            CHECK(g_stats.total_allocs.load() == 0 && g_stats.total_frees.load() == 0 && g_stats.live_blocks.load() == 0);
        }

        // 17, 19, 21, 31 pages (136, 152, 168, 248 slots) with both resize(0) and inlined-free exits.
        uint64_t expected_allocs = 0;
        for (uint64_t n : {17ull, 19ull, 21ull, 31ull}) {
            for (int cleanup = 0; cleanup < 2; ++cleanup) {
                StackList<16> list;
                list.init(kGrowFn);
                CHECK(pl::arm(list.bytes, l, tagged) == pl::Arm::armed);
                const uint64_t seen = game_collect(list.bytes, l, 16, n);
                CHECK(seen == n && list.count() == n && list.cap() == 32);
                CHECK(list.data_addr() != reinterpret_cast<uintptr_t>(list.bytes + 0x28));
                CHECK(verify_order(list.entries(), n));
                CHECK(g_stats.live_blocks.load() == 1);
                ++expected_allocs;
                if (cleanup == 0) caller_resize0_cleanup(list.bytes, l, 16);
                else caller_inlined_cleanup(list.bytes, l, 16);
                CHECK(g_stats.total_allocs.load() == expected_allocs);
                CHECK(g_stats.total_frees.load() == expected_allocs);
                CHECK(g_stats.live_blocks.load() == 0);
            }
        }

        // QuickStack shape: two 16-entry lists alive simultaneously (both grown, both freed on normal and error exits).
        {
            StackList<16> src, dst;
            src.init(kGrowFn);
            dst.init(kGrowFn);
            CHECK(pl::arm(src.bytes, l, tagged) == pl::Arm::armed);
            CHECK(pl::arm(dst.bytes, l, tagged) == pl::Arm::armed);
            CHECK(game_collect(src.bytes, l, 16, 21) == 21 && src.count() == 21);
            CHECK(game_collect(dst.bytes, l, 16, 19) == 19 && dst.count() == 19);
            CHECK(verify_order(src.entries(), 21) && verify_order(dst.entries(), 19));
            CHECK(g_stats.live_blocks.load() == 2);
            caller_resize0_cleanup(dst.bytes, l, 16);
            caller_resize0_cleanup(src.bytes, l, 16);
            CHECK(g_stats.live_blocks.load() == 0);
        }

        // 33..64 pages fit the 1 KiB ceiling (16 -> 32 -> 64, old 32-entry block freed during second grow).
        {
            const uint64_t allocs0 = g_stats.total_allocs.load();
            StackList<16> list;
            list.init(kGrowFn);
            CHECK(pl::arm(list.bytes, l, tagged) == pl::Arm::armed);
            CHECK(game_collect(list.bytes, l, 16, 64) == 64 && list.count() == 64 && list.cap() == 64);
            CHECK(verify_order(list.entries(), 64));
            CHECK(g_stats.total_allocs.load() == allocs0 + 2 && g_stats.live_blocks.load() == 1);
            caller_inlined_cleanup(list.bytes, l, 16);
            CHECK(g_stats.live_blocks.load() == 0);
        }
    }

    // ---- 5. Allocator refusal: ceiling exceeded, live-block limit, foreign/double free ----
    {
        // Exceeding 1 KiB ceiling (65th page asks for 128 * 16 = 2048 B > 1024 B): refused cleanly, stays at 64.
        const uint64_t ref0 = g_stats.refused_allocs.load();
        StackList<16> list;
        list.init(kGrowFn);
        CHECK(pl::arm(list.bytes, l, tagged) == pl::Arm::armed);
        CHECK(game_collect(list.bytes, l, 16, 65) == 65 && list.count() == 64 && list.cap() == 64);
        CHECK(g_stats.refused_allocs.load() == ref0 + 1);
        caller_resize0_cleanup(list.bytes, l, 16);
        CHECK(g_stats.live_blocks.load() == 0);

        // Live-block bound saturated: 17th page allocation refused -> stays at 16 pages, no crash, no leak.
        std::vector<void*> held;
        for (size_t i = 0; i < ba::kMaxLiveBlocks; ++i)
            if (void* q = alloc_fn(&g_obj, 64, 16, 4, 0)) held.push_back(q);
        CHECK(held.size() == ba::kMaxLiveBlocks);
        list.init(kGrowFn);
        CHECK(pl::arm(list.bytes, l, tagged) == pl::Arm::armed);
        const uint64_t ref1 = g_stats.refused_allocs.load();
        CHECK(game_collect(list.bytes, l, 16, 21) == 21 && list.count() == 16 && list.cap() == 16);
        CHECK(verify_order(list.entries(), 16));
        CHECK(g_stats.refused_allocs.load() > ref1);
        caller_resize0_cleanup(list.bytes, l, 16);
        CHECK(g_stats.live_blocks.load() == ba::kMaxLiveBlocks);
        for (void* q : held) free_fn(&g_obj, q, 0);
        CHECK(g_stats.live_blocks.load() == 0);

        // Foreign and double frees refused.
        CHECK(alloc_fn(&g_obj, pl::kMaxBufferBytes + 1, 16, 4, 0) == nullptr);
        CHECK(alloc_fn(&g_obj, 0, 16, 4, 0) == nullptr);
        CHECK(alloc_fn(&g_obj, 512, 3, 4, 0) == nullptr);
        void* p = alloc_fn(&g_obj, 512, 16, 4, 0);
        CHECK(p != nullptr && reinterpret_cast<uintptr_t>(p) % 16 == 0);
        free_fn(&g_obj, p, 0);
        free_fn(&g_obj, p, 0);
        int foreign = 0;
        free_fn(&g_obj, &foreign, 0);
        CHECK(g_stats.refused_frees.load() == 2 && g_stats.live_blocks.load() == 0);
    }

    // ---- 6. Concurrent collectors on several threads sharing one bounded allocator (TSan) ----
    {
        constexpr int kThreads = 4, kIters = 300;
        const uint64_t allocs_before = g_stats.total_allocs.load();
        const uint64_t refused_before = g_stats.refused_allocs.load();
        const uint64_t sizes[] = {16, 17, 19, 21, 31};
        int failed[kThreads] = {};
        std::vector<std::thread> threads;
        for (int t = 0; t < kThreads; ++t) {
            threads.emplace_back([&, t] {
                for (int i = 0; i < kIters; ++i) {
                    const uint64_t n = sizes[(i + t) % 5];
                    StackList<16> list;
                    list.init(kGrowFn);
                    if (pl::arm(list.bytes, l, tagged) != pl::Arm::armed) {
                        ++failed[t];
                        continue;
                    }
                    if (game_collect(list.bytes, l, 16, n) != n || list.count() != n || !verify_order(list.entries(), n)) {
                        ++failed[t];
                    }
                    if ((i + t) & 1) caller_resize0_cleanup(list.bytes, l, 16);
                    else caller_inlined_cleanup(list.bytes, l, 16);

                    // MoveAll's 32-entry list in parallel stays untouched.
                    StackList<32> ma;
                    ma.init(kOtherGrowFn);
                    if (pl::arm(ma.bytes, l, tagged) != pl::Arm::untouched || ma.alloc() != 0) ++failed[t];
                }
            });
        }
        for (auto& th : threads) th.join();
        for (int t = 0; t < kThreads; ++t) CHECK(failed[t] == 0);
        CHECK(g_stats.live_blocks.load() == 0);
        CHECK(g_stats.refused_allocs.load() == refused_before);
        CHECK(g_stats.refused_frees.load() == 2);
        CHECK(g_stats.total_allocs.load() > allocs_before);
        CHECK(g_stats.total_allocs.load() == g_stats.total_frees.load());
    }

    std::printf("page_list_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
