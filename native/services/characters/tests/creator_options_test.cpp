// SPDX-License-Identifier: MIT
// Host unit tests for creator.options (creator_options_core.h) under ASan/UBSan.
// Exercises a real kiln::limits::LimitsEngine against a faithful simulation of BaseDynamicArray<Option56, 64>,
// OptionArrayGrow, OptionArrayResize (including the 0x2a null-allocator trap), CustomizationTabCopy (ignoring
// resize return), and selection shrink reconciliation past 64 options.
#include "../creator_options_core.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "../../../core/src/services/limits.h"

using namespace kiln::creatoropts;

#define CHECK(x)                                                                  \
    do {                                                                          \
        if (!(x)) {                                                               \
            std::fprintf(stderr, "%s:%d: CHECK FAILED: %s\n", __FILE__, __LINE__, \
                         #x);                                                     \
            std::exit(1);                                                         \
        }                                                                         \
    } while (0)

namespace {

Layout make_layout() {
    Layout L{};
    L.cap = 0x10;
    L.alloc = 0x20;
    L.room = 64;
    L.buf = 0x28;
    L.stride = 0x38;
    L.alloc_slot = 0x08;
    L.free_slot = 0x10;
    CHECK(L.valid());
    return L;
}

struct LimitsBridge {
    kiln::limits::LimitsEngine engine{
        [](KilnOwner o) { return o != 0; },
        [](KilnOwner) { return std::string("characters"); },
    };
    bool force_refuse = false;
    static inline LimitsBridge* active = nullptr;

    static KilnResult KILN_CALL fn_lookup(KilnStr k, KilnLimitDescriptor* out) { return active->engine.lookup(k, out); }
    static KilnResult KILN_CALL fn_prepare(const KilnLimitPrepareRequest* r, KilnLimitPrepareReply* out) {
        if (active->force_refuse) {
            const uint32_t sz = out->size;
            std::memset(out, 0, sizeof(*out));
            out->size = sz;
            out->admitted = 0;
            out->refusal_code = KILN_LIMIT_REFUSAL_EXCEEDS_MAX;
            std::snprintf(out->reason, sizeof(out->reason), "forced test refusal");
            return KILN_OK;
        }
        return active->engine.prepare(r, out);
    }
    static KilnResult KILN_CALL fn_commit(const KilnLimitCommit* r, uint64_t* rev) { return active->engine.commit(r, rev); }
    static KilnResult KILN_CALL fn_cancel(KilnOwner o, uint64_t t, uint32_t c, KilnStr why) {
        return active->engine.cancel(o, t, c, why);
    }
    static KilnResult KILN_CALL fn_observe(const KilnLimitObserve* r, uint64_t* rev) {
        return active->engine.observe(r, rev);
    }
    static KilnResult KILN_CALL fn_end(KilnOwner o, KilnStr k, const KilnLimitScope* s) {
        return active->engine.end(o, k, s);
    }

    KilnLimitsInternalApi table{
        {sizeof(KilnLimitsInternalApi), KILN_LIMITS_INTERNAL_VERSION},
        &fn_lookup, &fn_prepare, &fn_commit, &fn_cancel, &fn_observe, &fn_end,
    };

    LimitsBridge() { active = this; }
    ~LimitsBridge() { active = nullptr; }
};

struct Option56 {
    uint8_t label[0x18]{};
    uint32_t id = 0;
    uint8_t rest[0x1c]{};
};
static_assert(sizeof(Option56) == 0x38);

// Exact binary layout of BaseDynamicArray<Option56, 64>.
struct alignas(16) SimOptionArray {
    Option56* data = nullptr;    // +0x00
    uint64_t count = 0;          // +0x08
    uint64_t cap = 64;           // +0x10
    void* grow = nullptr;        // +0x18
    uint64_t alloc = 0;          // +0x20
    Option56 inline_buf[64]{};   // +0x28

    void init_stock() {
        data = inline_buf;
        count = 0;
        cap = 64;
        grow = reinterpret_cast<void*>(uintptr_t{0x1234});
        alloc = 0;
        for (auto& o : inline_buf) o = Option56{};
    }
};
static_assert(offsetof(SimOptionArray, cap) == 0x10);
static_assert(offsetof(SimOptionArray, alloc) == 0x20);
static_assert(offsetof(SimOptionArray, inline_buf) == 0x28);

struct AllocCounter {
    uint64_t gets = 0;
    uint64_t puts = 0;
    bool fail_next = false;

    static void* get(size_t sz, size_t align, void* u) {
        auto* c = static_cast<AllocCounter*>(u);
        if (c->fail_next) return nullptr;
        ++c->gets;
        return ::operator new(sz, std::align_val_t{align}, std::nothrow);
    }
    static void put(void* p, size_t align, void* u) {
        auto* c = static_cast<AllocCounter*>(u);
        ++c->puts;
        ::operator delete(p, std::align_val_t{align});
    }
};

// Faithful simulation of the game's OptionArrayResize, OptionArrayGrow, CustomizationTabCopy, and filler push loop.
struct GameSim {
    Layout L = make_layout();
    PooledAllocator* alloc = nullptr;
    OptionsController* ctrl = nullptr;
    bool hook_enabled = false;
    bool trap_0x2a_triggered = false;
    bool copy_null_deref_triggered = false;

    using AllocSlotFn = void* (*)(void*, size_t, size_t, uint8_t, uint8_t);
    using FreeSlotFn = void (*)(void*, void*, uint8_t);

    void* call_alloc(uint64_t alloc_word, size_t bytes, uint8_t can_fail) {
        void* obj = reinterpret_cast<void*>(alloc_word & ~uint64_t{1});
        auto** vtbl = *reinterpret_cast<void***>(obj);
        auto fn = reinterpret_cast<AllocSlotFn>(vtbl[L.alloc_slot / static_cast<int64_t>(sizeof(void*))]);
        void* p = fn(obj, bytes, kOptionAlign, can_fail ? 4u : 0u, 0u);
        if (!p && !can_fail) trap_0x2a_triggered = true;
        return p;
    }

    void call_free(uint64_t alloc_word, void* ptr) {
        void* obj = reinterpret_cast<void*>(alloc_word & ~uint64_t{1});
        auto** vtbl = *reinterpret_cast<void***>(obj);
        auto fn = reinterpret_cast<FreeSlotFn>(vtbl[L.free_slot / static_cast<int64_t>(sizeof(void*))]);
        fn(obj, ptr, 0u);
    }

    // Native OptionArrayResize (exact match to client 27410447 0xd9e4d0).
    uint8_t native_resize(SimOptionArray* arr, uint64_t new_cap, uint8_t can_fail) {
        const uint64_t old_cap = arr->cap;
        if (new_cap == old_cap) return 1;
        const uint64_t threshold = (old_cap == 0 || (arr->alloc & 1)) ? 64 : old_cap;
        const uint64_t keep = std::min(arr->count, new_cap);
        Option56* old_data = arr->data;

        if (old_cap <= 64 && new_cap <= threshold) {
            arr->count = keep;
            arr->cap = new_cap;
            arr->data = new_cap ? arr->inline_buf : nullptr;
            return 1;
        }
        Option56* next_data = nullptr;
        if (new_cap == 0) {
            next_data = nullptr;
        } else if (new_cap <= threshold) {
            next_data = arr->inline_buf;
        } else {
            if ((arr->alloc & ~uint64_t{1}) == 0) {
                if (!can_fail) {
                    trap_0x2a_triggered = true;  // 0xd9e652: "No allocator set in BaseDynamicArray"
                }
                return 0;
            }
            if ((arr->alloc & 1) == 0) {
                if (!can_fail) trap_0x2a_triggered = true;  // 0xd9e673
                return 0;
            }
            next_data = static_cast<Option56*>(call_alloc(arr->alloc, static_cast<size_t>(new_cap * sizeof(Option56)), can_fail));
            if (!next_data) return 0;
        }
        if (keep > 0 && next_data && old_data)
            std::memmove(static_cast<void*>(next_data), static_cast<const void*>(old_data),
                         static_cast<size_t>(keep * sizeof(Option56)));
        if (old_data && old_cap > 64) call_free(arr->alloc, old_data);
        arr->data = next_data;
        arr->count = keep;
        arr->cap = new_cap;
        return 1;
    }

    uint8_t resize(SimOptionArray* arr, uint64_t new_cap, uint8_t can_fail) {
        if (!hook_enabled) return native_resize(arr, new_cap, can_fail);
        struct Ctx {
            GameSim* sim;
            SimOptionArray* arr;
            uint64_t cap;
            uint8_t cf;
        } ctx{this, arr, new_cap, can_fail};
        MemoryOps ops{};
        ops.read_mem = [](uintptr_t a, void* d, size_t n, void*) {
            std::memcpy(d, reinterpret_cast<const void*>(a), n);
            return true;
        };
        ops.write_mem = [](uintptr_t a, const void* s, size_t n, void*) {
            std::memcpy(reinterpret_cast<void*>(a), s, n);
            return true;
        };
        ops.call_original = [](void* u) -> uint8_t {
            auto* c = static_cast<Ctx*>(u);
            return c->sim->native_resize(c->arr, c->cap, c->cf);
        };
        ops.user = &ctx;
        return ctrl->on_resize(reinterpret_cast<uintptr_t>(arr), new_cap, can_fail, L, *alloc, ops).result;
    }

    // Faithful OptionArrayGrow + filler push loop (allowFail = 0, stops on false return).
    bool push_option(SimOptionArray* arr, uint32_t id) {
        const uint64_t need = arr->count + 1;
        if (need > arr->cap) {
            uint64_t next = arr->cap < 1 ? 1 : arr->cap;
            while (next < need) next *= 2;
            if (!resize(arr, next, 0)) return false;
        }
        Option56 opt{};
        opt.id = id;
        opt.rest[0] = static_cast<uint8_t>(id & 0xffu);
        arr->data[arr->count++] = opt;
        return true;
    }

    // Faithful CustomizationTabCopy (client 27410447 0xb1e100): ignores OptionArrayResize return!
    void copy_tab_options(SimOptionArray* dst, const SimOptionArray* src) {
        dst->init_stock();
        const uint64_t grow_bit = src->alloc & 1;
        const uint64_t clean_alloc = src->alloc & ~uint64_t{1};
        dst->data = nullptr;
        dst->cap = 0;
        dst->grow = nullptr;
        dst->alloc = clean_alloc ? (clean_alloc | 1) : 0;
        (void)resize(dst, src->cap, 0);  // return deliberately unchecked, matching game binary!
        if (dst->alloc && !grow_bit) dst->alloc -= 1;
        dst->grow = src->grow;
        dst->count = 0;
        if (src->count > 0) {
            if (!dst->data || dst->cap < src->count) {
                copy_null_deref_triggered = true;
                return;
            }
            std::memcpy(static_cast<void*>(dst->data), static_cast<const void*>(src->data),
                        static_cast<size_t>(src->count * sizeof(Option56)));
            dst->count = src->count;
        }
    }

    void destroy_options(SimOptionArray* arr) { (void)resize(arr, 0, 1); }
};

void test_native_0x2a_trap_at_65() {
    GameSim sim;
    sim.hook_enabled = false;
    SimOptionArray tab;
    tab.init_stock();
    for (uint32_t i = 1; i <= 64; ++i) CHECK(sim.push_option(&tab, 100 + i));
    CHECK(!sim.trap_0x2a_triggered && tab.count == 64 && tab.cap == 64);
    // 65th option hits 0x2a failfast trap in unmodified game!
    CHECK(!sim.push_option(&tab, 165));
    CHECK(sim.trap_0x2a_triggered);
}

void test_boundaries_and_copy_after_source_destruction() {
    LimitsBridge lb;
    AllocCounter ac;
    PooledAllocator alloc{};
    CHECK(init_allocator(alloc, make_layout(), Backing{&AllocCounter::get, &AllocCounter::put, &ac}));
    OptionsController ctrl;
    ctrl.attach_limits(&lb.table, 77);

    GameSim sim;
    sim.alloc = &alloc;
    sim.ctrl = &ctrl;
    sim.hook_enabled = true;

    for (uint32_t target : {0u, 63u, 64u, 65u, 128u, 129u, 300u}) {
        SimOptionArray temp, copied;
        temp.init_stock();
        for (uint32_t i = 1; i <= target; ++i) CHECK(sim.push_option(&temp, 1000 + i));
        CHECK(!sim.trap_0x2a_triggered && !sim.copy_null_deref_triggered);
        CHECK(temp.count == target);
        if (target <= 64) {
            CHECK(temp.cap == 64 && temp.alloc == 0 && temp.data == temp.inline_buf);
        } else {
            CHECK(temp.cap >= target && temp.data != temp.inline_buf);
        }

        // Copy into tab list (CustomizationTabCopy) and immediately destroy stack temp!
        sim.copy_tab_options(&copied, &temp);
        CHECK(!sim.trap_0x2a_triggered && !sim.copy_null_deref_triggered);
        sim.destroy_options(&temp);

        // Verify copied tab retains every option intact after temp destruction (independent buffer!).
        CHECK(copied.count == target);
        for (uint32_t i = 0; i < target; ++i) CHECK(copied.data[i].id == 1001 + i);

        sim.destroy_options(&copied);
        CHECK(live_pool_blocks(alloc) == 0);
    }

    // Two long tabs simultaneously in the same menu frame!
    SimOptionArray temp_a, temp_b, copy_a, copy_b;
    temp_a.init_stock();
    temp_b.init_stock();
    for (uint32_t i = 1; i <= 150; ++i) CHECK(sim.push_option(&temp_a, 2000 + i));
    sim.copy_tab_options(&copy_a, &temp_a);
    sim.destroy_options(&temp_a);
    for (uint32_t i = 1; i <= 200; ++i) CHECK(sim.push_option(&temp_b, 3000 + i));
    sim.copy_tab_options(&copy_b, &temp_b);
    sim.destroy_options(&temp_b);
    CHECK(copy_a.data != copy_b.data && copy_a.count == 150 && copy_b.count == 200);
    for (uint32_t i = 0; i < 150; ++i) CHECK(copy_a.data[i].id == 2001 + i);
    for (uint32_t i = 0; i < 200; ++i) CHECK(copy_b.data[i].id == 3001 + i);
    sim.destroy_options(&copy_a);
    sim.destroy_options(&copy_b);

    // Peak reporting: PeakOnly row returns NOT_READY in get_room (never fabricates live free room), while snapshot tracks peak.
    ctrl.observe_peak(200, 256, 64);
    KilnCapacityInfo room{};
    room.size = sizeof(room);
    CHECK(lb.engine.get_room(KilnStr{"creator.options", 15}, KILN_CAPACITY_NO_WORLD_KIND, &room) == KILN_OK);
    CHECK(room.readiness == KILN_CAPACITY_NOT_READY);

    // Repeated open/close cycles: ZERO OS allocations after warmup!
    ctrl.on_menu_ended();
    const uint64_t gets_after_warmup = ac.gets;
    for (int open_cycle = 0; open_cycle < 10; ++open_cycle) {
        for (int frame = 0; frame < 20; ++frame) {
            SimOptionArray t1, t2, c1, c2;
            t1.init_stock();
            t2.init_stock();
            for (uint32_t i = 1; i <= 150; ++i) CHECK(sim.push_option(&t1, 4000 + i));
            sim.copy_tab_options(&c1, &t1);
            sim.destroy_options(&t1);
            for (uint32_t i = 1; i <= 200; ++i) CHECK(sim.push_option(&t2, 5000 + i));
            sim.copy_tab_options(&c2, &t2);
            sim.destroy_options(&t2);
            sim.destroy_options(&c1);
            sim.destroy_options(&c2);
        }
        ctrl.on_menu_ended();
    }
    CHECK(ac.gets == gets_after_warmup);  // ZERO OS allocations across 10 open/close cycles * 20 frames!

    // Foreign & double-free safety
    int dummy_foreign = 0;
    sim.call_free(reinterpret_cast<uint64_t>(&alloc), &dummy_foreign);
    CHECK(alloc.ignored_frees.load() == 1);

    // Drain idle pool at teardown: every OS allocation freed exactly once (ASan leak-clean!)
    drain_idle(alloc);
    CHECK(ac.gets == ac.puts && live_pool_blocks(alloc) == 0);
}

void test_refusals_oom_and_missing_limits() {
    // 1. Missing kiln.internal.limits: stock 64 works, 65th cleanly refused without 0x2a trap!
    {
        AllocCounter ac;
        PooledAllocator alloc{};
        CHECK(init_allocator(alloc, make_layout(), Backing{&AllocCounter::get, &AllocCounter::put, &ac}));
        OptionsController ctrl;  // no limits attached
        GameSim sim;
        sim.alloc = &alloc;
        sim.ctrl = &ctrl;
        sim.hook_enabled = true;

        SimOptionArray tab;
        tab.init_stock();
        for (uint32_t i = 1; i <= 64; ++i) CHECK(sim.push_option(&tab, i));
        CHECK(!sim.push_option(&tab, 65));
        CHECK(!sim.trap_0x2a_triggered && tab.count == 64 && tab.cap == 64 && tab.alloc == 0 && ac.gets == 0);
    }

    // 2. Refusing limits and OOM before mutation: no trap, list stays intact and usable!
    {
        LimitsBridge lb;
        AllocCounter ac;
        PooledAllocator alloc{};
        CHECK(init_allocator(alloc, make_layout(), Backing{&AllocCounter::get, &AllocCounter::put, &ac}));
        OptionsController ctrl;
        ctrl.attach_limits(&lb.table, 77);
        GameSim sim;
        sim.alloc = &alloc;
        sim.ctrl = &ctrl;
        sim.hook_enabled = true;

        SimOptionArray tab;
        tab.init_stock();
        for (uint32_t i = 1; i <= 64; ++i) CHECK(sim.push_option(&tab, 500 + i));

        lb.force_refuse = true;
        CHECK(!sim.push_option(&tab, 565));
        CHECK(!sim.trap_0x2a_triggered && tab.count == 64 && tab.cap == 64 && tab.alloc == 0 && ac.gets == 0);

        lb.force_refuse = false;
        ac.fail_next = true;
        CHECK(!sim.push_option(&tab, 565));
        CHECK(!sim.trap_0x2a_triggered && tab.count == 64 && tab.cap == 64 && tab.alloc == 0);

        // Recover once OOM clears
        ac.fail_next = false;
        CHECK(sim.push_option(&tab, 565));
        CHECK(!sim.trap_0x2a_triggered && tab.count == 65 && tab.cap == 128);
        sim.destroy_options(&tab);
        ctrl.on_menu_ended();
        drain_idle(alloc);
        CHECK(ac.gets == ac.puts);
    }
}

void test_selection_sync_and_shrink_past_64() {
    std::vector<Option56> opts(100);
    for (uint32_t i = 0; i < 100; ++i) opts[i].id = 7000 + i;
    const auto rd_u32 = [](uintptr_t addr, uint32_t* out) {
        std::memcpy(out, reinterpret_cast<const void*>(addr), 4);
        return true;
    };

    // Option past index 64 is found cleanly (old code clamped at 64 and missed index 85!).
    OptionSpan big{reinterpret_cast<uintptr_t>(opts.data()), 100, 128};
    CHECK(find_option_by_id(big, sizeof(Option56), offsetof(Option56, id), 7085, rd_u32) == 85);

    // Shrink while selection was at index 85:
    // Case A: ID 7085 moved to index 20 in the smaller 40-option list -> rebound to 20!
    std::vector<Option56> shrunk(40);
    for (uint32_t i = 0; i < 40; ++i) shrunk[i].id = 7000 + i;
    shrunk[20].id = 7085;
    OptionSpan small{reinterpret_cast<uintptr_t>(shrunk.data()), 40, 64};
    uint64_t next_sel = 999;
    CHECK(reconcile_selection_on_shrink(small, sizeof(Option56), offsetof(Option56, id), 85, 7085, false, rd_u32, &next_sel));
    CHECK(next_sel == 20);

    // Case B: ID 7085 was removed completely -> 0 in the preset tab, whose record CommitSelections reads unchecked. In any
    // other tab the index stays past the end: the game then leaves the character's own colour, hair or voice alone.
    shrunk[20].id = 7020;
    CHECK(reconcile_selection_on_shrink(small, sizeof(Option56), offsetof(Option56, id), 85, 7085, true, rd_u32, &next_sel));
    CHECK(next_sel == 0);
    CHECK(!reconcile_selection_on_shrink(small, sizeof(Option56), offsetof(Option56, id), 85, 7085, false, rd_u32, &next_sel));
    CHECK(next_sel == 85);

    // Case C: Selection still in bounds -> untouched.
    CHECK(!reconcile_selection_on_shrink(small, sizeof(Option56), offsetof(Option56, id), 12, 7012, true, rd_u32, &next_sel));
    CHECK(next_sel == 12);
}

}  // namespace

int main() {
    test_native_0x2a_trap_at_65();
    test_boundaries_and_copy_after_source_destruction();
    test_refusals_oom_and_missing_limits();
    test_selection_sync_and_shrink_past_64();
    std::printf("creator_options_test ok\n");
    return 0;
}
