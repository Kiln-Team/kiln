// SPDX-License-Identifier: MIT
// gate: binder localUi (client creator/barber option-list growth and selection validation; never reaches another player)
// Portable core of creator.options (LIMITS.md row 4, DESIGN.md "Creator and barber choices", PLAN-1.md §1d).
// Standard C++20 only: no Windows headers, no direct game addresses, runnable in host tests under ASan/UBSan.
//
// BuildCustomizationTabs builds ten stack CustomizationTab entries, each embedding BaseDynamicArray<Option56, 64>
// with inline capacity 64, grow callback ui/OptionArrayGrow, and allocator == NULL. At the 65th option, all seven
// producers call OptionArrayGrow -> OptionArrayResize(list, 128, allowFail=0), which hits failfast 0x2a
// ("No allocator set in BaseDynamicArray"). CustomizationTabCopy later copies src.alloc (preserving grow bit 0),
// resets dst.cap = 0, calls OptionArrayResize(dst, src.cap, allowFail=0) without checking its return, and memcpys
// src.count * 0x38 bytes.
//
// This core overrides ui/OptionArrayResize:
//  - Clean games (new_cap <= 64, including dtor new_cap == 0): direct passthrough, zero allocations, zero IPC.
//  - Growing past 64 on an inline null-allocator list (or a list already backed by Kiln's pooled allocator):
//      1. Checks new_cap <= 65536 and checked_mul(new_cap, stride).
//      2. Admits expansion through kiln.internal.limits ("creator.options", Peak, Menu), caching admitted cap per
//         menu session so steady frames make zero core IPC. Missing or refusing limits returns false cleanly
//         before mutating the list (avoiding the 0x2a trap while keeping the stock 64-option cap).
//      3. Pre-warms TWO pooled blocks (temp + CustomizationTabCopy destination) BEFORE mutating or delegating,
//         so CustomizationTabCopy never encounters a null allocation and steady frames do zero OS allocations.
//      4. Installs Kiln's tagged allocator (TaggedArray::tag_allocator) and delegates to original OptionArrayResize.
//  - Foreign allocators and foreign heap-backed null-allocator lists are left strictly untouched.
//  - Also provides validated selection lookup and shrink reconciliation helpers (removing the 64-option clamp in
//    sync_vanilla_selections_from_draft and keeping CommitSelections Tab 0 indices always in bounds).
#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <new>
#include <type_traits>

#include "../../core/src/limits_internal.h"
#include "services/kiln_limits_util.hpp"

namespace kiln::creatoropts {

inline constexpr uint64_t kMaxOptionsCapacity = 65536;  // kiln-game-value: not a game value: matches limits.def row 4 max_representable
inline constexpr size_t kVtableSlots = 8;               // kiln-game-value: not a game value: engine allocator interface has 5 slots + safety tail
inline constexpr size_t kPoolSlots = 32;                // kiln-game-value: not a game value: covers 10 tabs + temp + copies + margin without OS churn
inline constexpr size_t kOptionAlign = 16;              // kiln-game-value: not a game value: OptionArrayResize alignment argument (r8d = 0x10)

struct Layout {
    int64_t cap = -1;         // ui/optarr.cap (0x10)
    int64_t alloc = -1;       // ui/optarr.alloc (0x20)
    int64_t room = -1;        // ui/optarr.room (64)
    int64_t buf = -1;         // ui/optarr.buf (0x28)
    int64_t stride = -1;      // ui/optarr.stride (0x38)
    int64_t alloc_slot = -1;  // ui/optarr.alloc_slot (8)
    int64_t free_slot = -1;   // ui/optarr.free_slot (0x10)

    bool valid() const noexcept {
        // Header shape: {data +0, count +8, cap +0x10, grow +0x18, alloc +0x20, inline buf +0x28}
        // kiln-game-value: sigdb ui/optarr.cap, ui/optarr.alloc, ui/optarr.buf (verified against per-build captures)
        if (cap != 0x10 || alloc != cap + 0x10 || buf != alloc + 8) return false;
        if (room < 1 || room > static_cast<int64_t>(kMaxOptionsCapacity)) return false;
        if (stride < 8 || stride > 4096) return false;
        const auto word = static_cast<int64_t>(sizeof(void*));
        const auto end = static_cast<int64_t>(kVtableSlots) * word;
        const auto ok_slot = [&](int64_t s) { return s >= word && s < end && (s % word) == 0; };
        return ok_slot(alloc_slot) && ok_slot(free_slot) && alloc_slot != free_slot;
    }
};

struct Backing {
    void* (*get)(size_t size, size_t align, void* user) = nullptr;
    void (*put)(void* ptr, size_t align, void* user) = nullptr;
    void* user = nullptr;
};

struct PoolSlot {
    void* ptr;
    size_t cap_bytes;
    bool in_use;
};

// Trivially-destructible pooled engine-interface allocator: retains warmed blocks across frames and menu
// open/close cycles so steady frames and repeated opens perform zero OS allocations. Foreign pointers and
// double-frees are ignored safely even during shutdown.
struct alignas(16) PooledAllocator {
    const void* const* vtable;  // MUST remain first member: game loads [alloc] as vtable pointer
    Backing backing;
    size_t max_block_bytes;
    std::atomic_flag lock;
    PoolSlot pool[kPoolSlots];
    kiln::limits_util::LiveBlockTracker<64, 128> overflow_live;
    std::atomic<uint64_t> os_allocs;
    std::atomic<uint64_t> os_frees;
    std::atomic<uint64_t> pool_hits;
    std::atomic<uint64_t> pool_returns;
    std::atomic<uint64_t> refused_allocs;
    std::atomic<uint64_t> ignored_frees;
    const void* table[kVtableSlots];
};
static_assert(std::is_trivially_destructible_v<PooledAllocator>);

namespace detail {

inline void* default_get(size_t size, size_t align, void*) noexcept {
    return ::operator new(size, std::align_val_t{align}, std::nothrow);
}

inline void default_put(void* ptr, size_t align, void*) noexcept {
    ::operator delete(ptr, std::align_val_t{align});
}

inline void lock_pool(PooledAllocator* a) noexcept {
    while (a->lock.test_and_set(std::memory_order_acquire)) {
    }
}

inline void unlock_pool(PooledAllocator* a) noexcept { a->lock.clear(std::memory_order_release); }

inline void* raw_get(PooledAllocator* a, size_t bytes) noexcept {
    void* p = a->backing.get ? a->backing.get(bytes, kOptionAlign, a->backing.user)
                             : default_get(bytes, kOptionAlign, nullptr);
    if (p) a->os_allocs.fetch_add(1, std::memory_order_relaxed);
    return p;
}

inline void raw_put(PooledAllocator* a, void* ptr) noexcept {
    if (!ptr) return;
    if (a->backing.put) a->backing.put(ptr, kOptionAlign, a->backing.user);
    else default_put(ptr, kOptionAlign, nullptr);
    a->os_frees.fetch_add(1, std::memory_order_relaxed);
}

inline void destroy_slot(PooledAllocator*, uint32_t) noexcept {}

inline void* query_slot(PooledAllocator*, void* out) noexcept {
    if (out) *static_cast<uint8_t*>(out) = 0;
    return out;
}

inline void* allocate_slot(PooledAllocator* self, size_t size, size_t align, uint8_t, uint8_t) noexcept {
    if (!self || size == 0 || size > self->max_block_bytes || align > kOptionAlign || (align & (align - 1)) != 0) {
        if (self) self->refused_allocs.fetch_add(1, std::memory_order_relaxed);
        return nullptr;
    }

    // 1. Fast path: reuse smallest free pool block with cap_bytes >= size (zero OS allocation).
    lock_pool(self);
    size_t best = kPoolSlots;
    for (size_t i = 0; i < kPoolSlots; ++i) {
        if (self->pool[i].ptr && !self->pool[i].in_use && self->pool[i].cap_bytes >= size) {
            if (best == kPoolSlots || self->pool[i].cap_bytes < self->pool[best].cap_bytes) best = i;
        }
    }
    if (best < kPoolSlots) {
        self->pool[best].in_use = true;
        void* p = self->pool[best].ptr;
        unlock_pool(self);
        self->pool_hits.fetch_add(1, std::memory_order_relaxed);
        return p;
    }
    unlock_pool(self);

    // 2. Slow path (fallback if called directly without prewarm): allocate and place in an empty/upgradeable slot or overflow.
    void* fresh = raw_get(self, size);
    if (!fresh) {
        self->refused_allocs.fetch_add(1, std::memory_order_relaxed);
        return nullptr;
    }

    void* evicted = nullptr;
    bool placed_in_pool = false;
    lock_pool(self);
    size_t empty_idx = kPoolSlots;
    size_t replace_idx = kPoolSlots;
    for (size_t i = 0; i < kPoolSlots; ++i) {
        if (!self->pool[i].ptr) {
            empty_idx = i;
            break;
        }
        if (!self->pool[i].in_use &&
            (replace_idx == kPoolSlots || self->pool[i].cap_bytes < self->pool[replace_idx].cap_bytes)) {
            replace_idx = i;
        }
    }
    if (empty_idx < kPoolSlots) {
        self->pool[empty_idx] = PoolSlot{fresh, size, true};
        placed_in_pool = true;
    } else if (replace_idx < kPoolSlots) {
        evicted = self->pool[replace_idx].ptr;
        self->pool[replace_idx] = PoolSlot{fresh, size, true};
        placed_in_pool = true;
    }
    unlock_pool(self);

    if (evicted) raw_put(self, evicted);
    if (placed_in_pool) return fresh;

    if (self->overflow_live.try_reserve() && self->overflow_live.commit_insert(fresh)) return fresh;
    raw_put(self, fresh);
    self->refused_allocs.fetch_add(1, std::memory_order_relaxed);
    return nullptr;
}

inline void release_slot(PooledAllocator* self, void* ptr, uint8_t) noexcept {
    if (!self || !ptr) return;
    lock_pool(self);
    for (size_t i = 0; i < kPoolSlots; ++i) {
        if (self->pool[i].ptr == ptr) {
            if (self->pool[i].in_use) {
                self->pool[i].in_use = false;
                unlock_pool(self);
                self->pool_returns.fetch_add(1, std::memory_order_relaxed);
                return;
            }
            unlock_pool(self);
            self->ignored_frees.fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }
    unlock_pool(self);

    if (self->overflow_live.erase(ptr)) {
        raw_put(self, ptr);
        return;
    }
    self->ignored_frees.fetch_add(1, std::memory_order_relaxed);
}

inline KilnStr kstr(const char* s) noexcept { return KilnStr{s, s ? std::strlen(s) : 0}; }

}  // namespace detail

inline bool init_allocator(PooledAllocator& a, const Layout& L, Backing b = {}) noexcept {
    a.vtable = nullptr;
    a.backing = b;
    a.lock.clear(std::memory_order_relaxed);
    std::memset(a.pool, 0, sizeof(a.pool));
    a.overflow_live.reset();
    a.os_allocs.store(0, std::memory_order_relaxed);
    a.os_frees.store(0, std::memory_order_relaxed);
    a.pool_hits.store(0, std::memory_order_relaxed);
    a.pool_returns.store(0, std::memory_order_relaxed);
    a.refused_allocs.store(0, std::memory_order_relaxed);
    a.ignored_frees.store(0, std::memory_order_relaxed);
    for (const void*& f : a.table) f = reinterpret_cast<const void*>(&detail::query_slot);
    a.table[0] = reinterpret_cast<const void*>(&detail::destroy_slot);
    if (!L.valid()) return false;
    uint64_t max_bytes = 0;
    if (!kiln::limits_util::checked_mul(kMaxOptionsCapacity, static_cast<uint64_t>(L.stride), &max_bytes)) return false;
    a.max_block_bytes = static_cast<size_t>(max_bytes);
    const auto word = static_cast<int64_t>(sizeof(void*));
    a.table[L.alloc_slot / word] = reinterpret_cast<const void*>(&detail::allocate_slot);
    a.table[L.free_slot / word] = reinterpret_cast<const void*>(&detail::release_slot);
    a.vtable = a.table;
    return true;
}

// Ensures at least `needed_free` idle blocks of >= `bytes` are sitting ready in the pool (for paired temp + copy).
// Never frees in-use blocks; returns false cleanly on OOM without mutating any live list.
inline bool prewarm_blocks(PooledAllocator& a, size_t bytes, size_t needed_free) noexcept {
    if (!a.vtable || bytes == 0 || bytes > a.max_block_bytes || needed_free == 0 || needed_free > kPoolSlots)
        return false;

    for (;;) {
        size_t ready = 0;
        size_t empty_idx = kPoolSlots;
        size_t upgrade_idx = kPoolSlots;
        detail::lock_pool(&a);
        for (size_t i = 0; i < kPoolSlots; ++i) {
            if (!a.pool[i].ptr) {
                if (empty_idx == kPoolSlots) empty_idx = i;
            } else if (!a.pool[i].in_use) {
                if (a.pool[i].cap_bytes >= bytes) {
                    ++ready;
                } else if (upgrade_idx == kPoolSlots || a.pool[i].cap_bytes < a.pool[upgrade_idx].cap_bytes) {
                    upgrade_idx = i;
                }
            }
        }
        detail::unlock_pool(&a);
        if (ready >= needed_free) return true;
        if (empty_idx == kPoolSlots && upgrade_idx == kPoolSlots) return false;

        void* fresh = detail::raw_get(&a, bytes);
        if (!fresh) {
            a.refused_allocs.fetch_add(1, std::memory_order_relaxed);
            return false;
        }

        void* evicted = nullptr;
        bool stored = false;
        detail::lock_pool(&a);
        size_t dst = kPoolSlots;
        for (size_t i = 0; i < kPoolSlots; ++i) {
            if (!a.pool[i].ptr) {
                dst = i;
                break;
            }
        }
        if (dst == kPoolSlots) {
            for (size_t i = 0; i < kPoolSlots; ++i) {
                if (a.pool[i].ptr && !a.pool[i].in_use && a.pool[i].cap_bytes < bytes) {
                    if (dst == kPoolSlots || a.pool[i].cap_bytes < a.pool[dst].cap_bytes) dst = i;
                }
            }
        }
        if (dst < kPoolSlots) {
            evicted = a.pool[dst].ptr;
            a.pool[dst] = PoolSlot{fresh, bytes, false};
            stored = true;
        }
        detail::unlock_pool(&a);

        if (evicted) detail::raw_put(&a, evicted);
        if (!stored) {
            detail::raw_put(&a, fresh);
            return false;
        }
    }
}

// Frees all idle (!in_use) pool buffers. Safe to call at service shutdown or host-test teardown.
inline size_t drain_idle(PooledAllocator& a) noexcept {
    void* to_free[kPoolSlots]{};
    size_t n = 0;
    detail::lock_pool(&a);
    for (size_t i = 0; i < kPoolSlots; ++i) {
        if (a.pool[i].ptr && !a.pool[i].in_use) {
            to_free[n++] = a.pool[i].ptr;
            a.pool[i] = PoolSlot{nullptr, 0, false};
        }
    }
    detail::unlock_pool(&a);
    for (size_t i = 0; i < n; ++i) detail::raw_put(&a, to_free[i]);
    return n;
}

inline size_t live_pool_blocks(PooledAllocator& a) noexcept {
    size_t n = 0;
    detail::lock_pool(&a);
    for (size_t i = 0; i < kPoolSlots; ++i)
        if (a.pool[i].ptr && a.pool[i].in_use) ++n;
    detail::unlock_pool(&a);
    return n;
}

struct MemoryOps {
    bool (*read_mem)(uintptr_t addr, void* dst, size_t n, void* user) = nullptr;
    bool (*write_mem)(uintptr_t addr, const void* src, size_t n, void* user) = nullptr;
    uint8_t (*call_original)(void* user) = nullptr;
    void* user = nullptr;
};

enum class ResizeOutcome : uint8_t {
    PassthroughStock = 0,     // new_cap <= 64 (or dtor): original ran untouched
    PassthroughForeign = 1,   // foreign allocator or foreign heap: original ran untouched
    InstalledAndGrew = 2,     // installed Kiln pooled allocator on inline list and grew
    GrewExistingKiln = 3,     // already Kiln-backed list grew to a higher tier
    CopiedKiln = 4,           // CustomizationTabCopy allocated copy destination from warm pool
    RefusedByLimits = 5,      // kiln.internal.limits refused: returned false before mutation (no 0x2a trap)
    RefusedNoLimits = 6,      // kiln.internal.limits unavailable: returned false before mutation (keeps stock 64)
    RefusedOom = 7,           // pre-warm allocation failed: returned false before mutation (no 0x2a trap)
    RefusedMax = 8,           // new_cap > 65536 or overflow: returned false before mutation
    Unreadable = 9,           // header unreadable: left to original
};

struct ResizeStats {
    ResizeOutcome outcome = ResizeOutcome::PassthroughStock;
    uint8_t result = 0;
    uint64_t new_cap = 0;
    uint32_t refusal_code = KILN_LIMIT_REFUSAL_NONE;
};

class OptionsController {
public:
    static constexpr const char* kLimitKey = "creator.options";

    void attach_limits(const KilnLimitsInternalApi* limits, KilnOwner owner) noexcept {
        std::lock_guard lk(mu_);
        limits_ = limits;
        owner_ = owner;
    }

    ResizeStats on_resize(uintptr_t list_addr, uint64_t new_cap, uint8_t /*can_fail*/, const Layout& L,
                          PooledAllocator& alloc, const MemoryOps& ops) noexcept {
        ResizeStats st{};
        st.new_cap = new_cap;
        const auto passthrough = [&](ResizeOutcome why) noexcept {
            st.outcome = why;
            st.result = ops.call_original ? ops.call_original(ops.user) : 0u;
            return st;
        };

        if (!L.valid() || !alloc.vtable || !list_addr || (list_addr & 7u) != 0 || !ops.read_mem || !ops.write_mem)
            return passthrough(ResizeOutcome::Unreadable);

        const uint64_t stock = static_cast<uint64_t>(L.room);
        if (new_cap <= stock) return passthrough(ResizeOutcome::PassthroughStock);

        uintptr_t data_ptr = 0;
        uint64_t count = 0, cur_cap = 0, alloc_word = 0;
        const uintptr_t count_off = static_cast<uintptr_t>(L.cap) - sizeof(uint64_t);
        if (!ops.read_mem(list_addr, &data_ptr, sizeof(data_ptr), ops.user) ||
            !ops.read_mem(list_addr + count_off, &count, sizeof(count), ops.user) ||
            !ops.read_mem(list_addr + static_cast<uintptr_t>(L.cap), &cur_cap, sizeof(cur_cap), ops.user) ||
            !ops.read_mem(list_addr + static_cast<uintptr_t>(L.alloc), &alloc_word, sizeof(alloc_word), ops.user))
            return passthrough(ResizeOutcome::Unreadable);

        const uintptr_t alloc_addr = reinterpret_cast<uintptr_t>(&alloc);
        const auto decision = kiln::limits_util::TaggedArray::classify_grow(
            list_addr, data_ptr, static_cast<size_t>(L.buf), cur_cap, stock, alloc_word, alloc_addr);

        if (decision == kiln::limits_util::ArrayGrowDecision::ForeignHeap ||
            decision == kiln::limits_util::ArrayGrowDecision::Invalid) {
            return passthrough(ResizeOutcome::PassthroughForeign);
        }

        const bool is_ours = (decision == kiln::limits_util::ArrayGrowDecision::KeepExisting) &&
                             (kiln::limits_util::TaggedArray::untag_allocator(alloc_word) == alloc_addr);
        if (decision == kiln::limits_util::ArrayGrowDecision::KeepExisting && !is_ours)
            return passthrough(ResizeOutcome::PassthroughForeign);

        uint64_t bytes_u64 = 0;
        if (new_cap > kMaxOptionsCapacity ||
            !kiln::limits_util::checked_mul(new_cap, static_cast<uint64_t>(L.stride), &bytes_u64) ||
            bytes_u64 == 0 || bytes_u64 > alloc.max_block_bytes) {
            st.outcome = ResizeOutcome::RefusedMax;
            st.refusal_code = KILN_LIMIT_REFUSAL_EXCEEDS_MAX;
            st.result = 0;
            return st;
        }
        const size_t bytes = static_cast<size_t>(bytes_u64);

        // Case 1: CustomizationTabCopy constructing a destination copy of an already-admitted Kiln-backed tab
        // (src.alloc was copied into dst.alloc and dst.cap was cleared to 0).
        if (is_ours && cur_cap == 0) {
            if (!prewarm_blocks(alloc, bytes, 1)) {
                st.outcome = ResizeOutcome::RefusedOom;
                st.refusal_code = KILN_LIMIT_REFUSAL_BACKING_FAILED;
                st.result = 0;
                return st;
            }
            st.outcome = ResizeOutcome::CopiedKiln;
            st.result = ops.call_original ? ops.call_original(ops.user) : 0u;
            return st;
        }

        // Case 2: Growing an inline null-allocator list past 64, or growing an already-Kiln-backed temp list further.
        // Admit through kiln.internal.limits when exceeding this menu session's already-admitted ceiling.
        const KilnLimitsInternalApi* limits = nullptr;
        KilnOwner owner = 0;
        uint64_t admitted_cap = 0;
        uint32_t session_id = 0;
        {
            std::lock_guard lk(mu_);
            limits = limits_;
            owner = owner_;
            admitted_cap = admitted_cap_;
            if (session_id_ == 0) session_id_ = ++next_session_id_;
            session_id = session_id_;
        }

        uint64_t ticket = 0;
        uint64_t demand_for_commit = 0;
        uint64_t game_used_for_commit = 0;
        const bool need_prepare = (new_cap > admitted_cap);
        if (need_prepare) {
            if (!limits || !limits->prepare || !owner) {
                // Missing limits service: stock 64 stays, refuse cleanly without hitting 0x2a trap!
                st.outcome = ResizeOutcome::RefusedNoLimits;
                st.refusal_code = KILN_LIMIT_REFUSAL_NOT_EXTENDABLE;
                st.result = 0;
                return st;
            }
            const uint64_t baseline = cur_cap > stock ? cur_cap : stock;
            const uint64_t min_demand = std::max<uint64_t>(count + 1, baseline + 1);
            const uint64_t demand = std::min<uint64_t>(new_cap, min_demand);
            const uint64_t game_used = std::min<uint64_t>(demand, stock);
            const uint64_t req_add = demand > game_used ? (demand - game_used) : 0;

            KilnLimitPrepareRequest req{};
            req.size = sizeof(req);
            req.flags = KILN_LIMIT_PREPARE_GROW_DOUBLE;
            req.owner = owner;
            req.key = detail::kstr(kLimitKey);
            req.scope = KilnLimitScope{KILN_LIMIT_SCOPE_INSTANCE, KILN_CAPACITY_NO_WORLD_KIND, 1u, session_id};
            req.stock_capacity = stock;
            req.current_capacity = baseline;
            req.floor_capacity = stock;
            req.max_capacity = kMaxOptionsCapacity;
            req.game_used = game_used;
            req.kiln_used = 0;
            req.reserved = 0;
            req.requested_add = req_add;
            req.phase = detail::kstr("grow");

            KilnLimitPrepareReply rep{};
            rep.size = sizeof(rep);
            const KilnResult rc = limits->prepare(&req, &rep);
            if (rc != KILN_OK || rep.admitted == 0 || rep.ticket == 0) {
                st.outcome = ResizeOutcome::RefusedByLimits;
                st.refusal_code =
                    rep.refusal_code ? rep.refusal_code : static_cast<uint32_t>(KILN_LIMIT_REFUSAL_NOT_EXTENDABLE);
                st.result = 0;
                return st;
            }
            ticket = rep.ticket;
            demand_for_commit = demand;
            game_used_for_commit = game_used;
        }

        const auto cancel_ticket = [&](uint32_t code, const char* why) noexcept {
            st.refusal_code = code;
            if (ticket && limits && limits->cancel && owner) {
                limits->cancel(owner, ticket, code, detail::kstr(why));
                ticket = 0;
            }
        };

        // Pre-warm TWO free pool blocks (one for this temp tab + one for CustomizationTabCopy's destination) BEFORE
        // touching the list header or calling original OptionArrayResize (which would 0x2a-trap on OOM if allowFail=0).
        if (!prewarm_blocks(alloc, bytes, 2)) {
            cancel_ticket(KILN_LIMIT_REFUSAL_BACKING_FAILED, "creator option pool allocation failed");
            st.outcome = ResizeOutcome::RefusedOom;
            st.result = 0;
            return st;
        }

        if (decision == kiln::limits_util::ArrayGrowDecision::Install) {
            const uint64_t tagged = kiln::limits_util::TaggedArray::tag_allocator(alloc_addr);
            if (!ops.write_mem(list_addr + static_cast<uintptr_t>(L.alloc), &tagged, sizeof(tagged), ops.user)) {
                cancel_ticket(KILN_LIMIT_REFUSAL_BACKING_FAILED, "could not write creator option allocator word");
                st.outcome = ResizeOutcome::Unreadable;
                st.result = 0;
                return st;
            }
        }

        const uint8_t orig_ok = ops.call_original ? ops.call_original(ops.user) : 0u;
        if (!orig_ok) {
            cancel_ticket(KILN_LIMIT_REFUSAL_BACKING_FAILED, "OptionArrayResize returned false");
            st.outcome = ResizeOutcome::RefusedOom;
            st.result = 0;
            return st;
        }

        if (ticket && limits && limits->commit && owner) {
            KilnLimitCommit cm{};
            cm.size = sizeof(cm);
            cm.flags = KILN_LIMIT_COMMIT_EXPANDED;
            cm.owner = owner;
            cm.ticket = ticket;
            cm.actual_capacity = new_cap;
            cm.actual_game_used = game_used_for_commit;
            cm.actual_kiln_used = demand_for_commit > game_used_for_commit ? (demand_for_commit - game_used_for_commit) : 0;
            cm.actual_reserved = 0;
            cm.phase = detail::kstr("grow");
            limits->commit(&cm, nullptr);
            ticket = 0;
        }
        {
            std::lock_guard lk(mu_);
            if (new_cap > admitted_cap_) admitted_cap_ = new_cap;
            if (new_cap > high_water_cap_) high_water_cap_ = new_cap;
        }

        st.outcome = (decision == kiln::limits_util::ArrayGrowDecision::Install) ? ResizeOutcome::InstalledAndGrew
                                                                                 : ResizeOutcome::GrewExistingKiln;
        st.result = 1;
        return st;
    }

    // Records peak emitted option count across tabs; only emits core IPC when peak rises (zero IPC on steady frames).
    void observe_peak(uint64_t peak_emitted, uint64_t effective_cap, uint64_t stock_cap) noexcept {
        const KilnLimitsInternalApi* limits = nullptr;
        KilnOwner owner = 0;
        uint32_t session_id = 0;
        {
            std::lock_guard lk(mu_);
            if (peak_emitted <= reported_peak_ && effective_cap <= reported_cap_) return;
            reported_peak_ = std::max(reported_peak_, peak_emitted);
            reported_cap_ = std::max(reported_cap_, effective_cap);
            if (session_id_ == 0) session_id_ = ++next_session_id_;
            session_id = session_id_;
            limits = limits_;
            owner = owner_;
        }
        if (!limits || !limits->observe || !owner) return;
        const uint64_t cap = std::max(effective_cap, stock_cap);
        const uint64_t game_used = std::min(peak_emitted, stock_cap);
        const uint64_t kiln_used = peak_emitted > stock_cap ? (peak_emitted - stock_cap) : 0;
        KilnLimitObserve obs{};
        obs.size = sizeof(obs);
        obs.flags = KILN_LIMIT_OBSERVE_NONE;
        obs.owner = owner;
        obs.key = detail::kstr(kLimitKey);
        obs.scope = KilnLimitScope{KILN_LIMIT_SCOPE_INSTANCE, KILN_CAPACITY_NO_WORLD_KIND, 1u, session_id};
        obs.readiness = KILN_CAPACITY_VALID;
        obs.stock_capacity = stock_cap;
        obs.effective_capacity = cap;
        obs.game_used = game_used;
        obs.kiln_used = kiln_used;
        obs.reserved = 0;
        obs.phase = detail::kstr("menu_peak");
        limits->observe(&obs, nullptr);
    }

    // Ends the active menu instance in kiln.internal.limits while leaving the pooled buffers warmed for re-open.
    void on_menu_ended() noexcept {
        const KilnLimitsInternalApi* limits = nullptr;
        KilnOwner owner = 0;
        uint32_t session_id = 0;
        {
            std::lock_guard lk(mu_);
            if (session_id_ == 0) return;
            session_id = session_id_;
            session_id_ = 0;
            admitted_cap_ = 0;
            reported_peak_ = 0;
            reported_cap_ = 0;
            limits = limits_;
            owner = owner_;
        }
        if (limits && limits->end && owner) {
            const KilnLimitScope scope{KILN_LIMIT_SCOPE_INSTANCE, KILN_CAPACITY_NO_WORLD_KIND, 1u, session_id};
            limits->end(owner, detail::kstr(kLimitKey), &scope);
        }
    }

    uint64_t high_water_capacity() const noexcept {
        std::lock_guard lk(mu_);
        return high_water_cap_;
    }

private:
    mutable std::mutex mu_;
    const KilnLimitsInternalApi* limits_ = nullptr;
    KilnOwner owner_ = 0;
    uint32_t next_session_id_ = 0;
    uint32_t session_id_ = 0;
    uint64_t admitted_cap_ = 0;
    uint64_t reported_peak_ = 0;
    uint64_t reported_cap_ = 0;
    uint64_t high_water_cap_ = 0;
};

// ---- Validated option span search & shrink reconciliation (removes the 64-option clamp safely) ----

struct OptionSpan {
    uintptr_t data = 0;
    uint64_t count = 0;
    uint64_t cap = 0;
};

inline bool validate_option_span(const OptionSpan& s, size_t stride) noexcept {
    if (!s.data || s.count > s.cap || s.cap > kMaxOptionsCapacity || stride == 0) return false;
    uint64_t total_bytes = 0;
    return kiln::limits_util::checked_mul(s.count, static_cast<uint64_t>(stride), &total_bytes);
}

// Searches all validated options (past 64) for matching u32 option ID at +id_off. Returns UINT64_MAX if not found.
template <typename ReadFn>
inline uint64_t find_option_by_id(const OptionSpan& span, size_t stride, size_t id_off, uint32_t want_id,
                                  ReadFn&& read_u32) noexcept {
    if (!validate_option_span(span, stride) || id_off + 4 > stride) return UINT64_MAX;
    for (uint64_t oi = 0; oi < span.count; ++oi) {
        uint32_t id = 0;
        if (read_u32(span.data + static_cast<uintptr_t>(oi) * stride + id_off, &id) && id == want_id) return oi;
    }
    return UINT64_MAX;
}

// Validates a tab's selected index against the current frame's option count. If the list shrank so
// `cur_selected >= span.count`, rebinds by `want_id` (from draft B). When that id is gone too, only the preset tab
// (`must_be_in_range`) goes to 0: CommitSelections reads its record without a bounds check. In every other tab it skips an
// index past the end and leaves the character's field alone, where 0 would write the first choice into it.
// Returns true if *out_new_selected differs from cur_selected.
template <typename ReadFn>
inline bool reconcile_selection_on_shrink(const OptionSpan& span, size_t stride, size_t id_off, uint64_t cur_selected,
                                          uint32_t want_id, bool must_be_in_range, ReadFn&& read_u32,
                                          uint64_t* out_new_selected) noexcept {
    if (!out_new_selected) return false;
    *out_new_selected = cur_selected;
    if (!validate_option_span(span, stride) || span.count == 0) return false;
    if (cur_selected < span.count) return false;
    const uint64_t rebound = find_option_by_id(span, stride, id_off, want_id, read_u32);
    if (rebound < span.count) *out_new_selected = rebound;
    else if (must_be_in_range) *out_new_selected = 0u;
    return *out_new_selected != cur_selected;
}

}  // namespace kiln::creatoropts
