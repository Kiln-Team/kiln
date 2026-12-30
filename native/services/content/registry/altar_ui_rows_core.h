// SPDX-License-Identifier: MIT
// gate: binder definitions (portable core for LIMITS.md row 96: ui.altar.rows inner list and ui.altar.borders diagnostic)
// Standard C++20 only: no Windows headers, no direct game addresses, runnable on Linux host under ASan/UBSan.
//
// Row 96a (ui.altar.rows):
//   UiCollection.bases holds 1..16 UiBaseEntry records (stride 0xBC8). Each entry embeds
//   BaseDynamicArray<UiAltarInfo, 32> (72-byte elements, inline capacity 32, grow = ui/AltarRowsGrow, alloc = 0).
//   At altar #33 the stock writer calls Grow -> Resize(64, allowFail=0) -> failfast 0x2a.
//   This core runs exclusively from the existing limits/AltarUiFill guard tap (no shared Resize hook):
//   - Clean / <= 32 altars per group: zero allocations, zero header edits, zero limits IPC.
//   - First pressure (used == cap == 32 on a verified stock inline row):
//       1. Verifies all B constructed rows (1 <= B <= 16): checked outer bounds, inline pointers, count <= 32,
//          cap == 32, expected Grow, and null allocator on EVERY row (no extension if any sibling is foreign).
//       2. Admits expansion through kiln.internal.limits ("ui.altar.rows", Instance/Client, stock 32, demand 33,
//          max 255, no Pow2 on logical capacity) and caches the successful reservation for the active world/owner.
//       3. Acquires or reuses a pre-reserved BatchSlab of (2 * B + 3) independent 16-aligned blocks of
//          256 * 72 = 18,432 bytes (90 KiB at B=1, 630 KiB at B=16). Zero fallback OS allocations from copies.
//       4. Leases 1 private block, copies the 32 existing 72-byte records (2,304 bytes) in order, commits 255
//          against the verified reserve & ticket max, then publishes together:
//            - target row: data = leased block, cap = 255, alloc = batch | 1 (count=32 and grow unchanged)
//            - all B-1 sibling rows: alloc = batch | 1 ONLY (inline data, count and cap=32 unchanged)
//          Rolls back every written word in reverse on any write failure.
//   - Later sibling spill (owned tagged row with used == cap == 32): verifies ownership & inline header, leases 1
//     guaranteed block from the same batch, copies 32 records, publishes data = block & cap = 255.
//   - Owned full row at 255 (or any failed expansion of a tagged full row): EXPLICITLY redirects to outer count
//     (32.14 skip), never falling through to Grow. Foreign allocators retain their original path.
//   - Lifetime: BatchSlab metadata/vtable outlives every release; live snapshots keep old batches alive across
//     rebuilds and world changes; idle batches are reused across frames and their buffers retired on world end.
//
// Row 96b (ui.altar.borders):
//   Pure read-only diagnostic helper over the fixed 32-entry (0x400 B) CPU border upload contract. No render hook,
//   no reordering, no wider upload, and no coupling to ui.altar.rows qualification.
#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <new>
#include <string>
#include <type_traits>

#include "../../../core/src/limits_internal.h"
#include "altar_ui_guard.h"
#include "services/kiln_limits_util.hpp"

namespace kc::registry::altar_ui {

inline constexpr uint64_t kStockRows = 32;
inline constexpr uint64_t kLogicalMaxRows = 255;       // logical source capacity (256th record is copy rounding room)
inline constexpr uint64_t kPhysicalBlockRows = 256;    // physical block capacity for copies rounding 64 -> 128 -> 256
inline constexpr size_t kRowStride = 72;               // kiln-game-value: sigdb ui/AltarRowsResize (sizeof(UiAltarInfo) == 0x48 on all 7 clients)
inline constexpr size_t kCopyBytes = static_cast<size_t>(kStockRows) * kRowStride;              // 2,304 B
inline constexpr size_t kBlockBytes = static_cast<size_t>(kPhysicalBlockRows) * kRowStride;     // 18,432 B
inline constexpr uint64_t kMaxGroups = 16;             // Row 94 caps retained merged-base groups at 16
inline constexpr uint32_t kMaxBatchSlots = static_cast<uint32_t>(2 * kMaxGroups + 3);           // 35 (fits in uint64_t)
inline constexpr size_t kBlockAlign = 16;
inline constexpr size_t kVtableSlots = 8;
inline constexpr size_t kMaxRetainedBatches = 16;
inline constexpr uintptr_t kMinUserAddr = 0x10000;

struct RowLayout {
    int64_t cap = -1;         // ui/altararr.cap (0x10)
    int64_t alloc = -1;       // ui/altararr.alloc (0x20)
    int64_t room = -1;        // ui/altararr.room (32)
    int64_t room8 = -1;       // ui/altararr.room8 (32)
    int64_t buf = -1;         // ui/altararr.buf (0x28)
    int64_t alloc_slot = -1;  // ui/altararr.alloc_slot (8)
    int64_t free_slot = -1;   // ui/altararr.free_slot (0x10)

    bool valid(const Layout& guard_layout) const noexcept {
        if (cap != 0x10 || alloc != cap + 0x10 || buf != alloc + 8) return false;  // kiln-game-value: sigdb ui/altararr.{cap,alloc,buf} cross-check
        if (alloc != guard_layout.allocator) return false;
        if (room != static_cast<int64_t>(kStockRows) || room8 != room) return false;
        const auto word = static_cast<int64_t>(sizeof(void*));
        const auto end = static_cast<int64_t>(kVtableSlots) * word;
        const auto ok_slot = [&](int64_t s) { return s >= word && s < end && (s % word) == 0; };
        if (!ok_slot(alloc_slot) || !ok_slot(free_slot) || alloc_slot == free_slot) return false;
        uint64_t inline_end = 0;
        if (!kiln::limits_util::checked_add(static_cast<uint64_t>(guard_layout.list + buf),
                                            static_cast<uint64_t>(kCopyBytes), &inline_end))
            return false;
        return inline_end <= static_cast<uint64_t>(guard_layout.stride);
    }
};

struct Backing {
    void* (*get)(size_t size, size_t align, void* user) = nullptr;
    void (*put)(void* ptr, size_t align, void* user) = nullptr;
    void* user = nullptr;
};

struct MemoryOps {
    bool (*read_mem)(uintptr_t addr, void* dst, size_t n, void* user) = nullptr;
    bool (*write_mem)(uintptr_t addr, const void* src, size_t n, void* user) = nullptr;
    void* user = nullptr;
};

// Trivially-destructible pre-reserved batch allocator implementing the game's engine allocator vtable ABI.
// Zero fallback OS allocations inside allocate_slot: every unchecked copy/sort/lookup pulls from the
// pre-reserved (2 * B + 3) blocks of 18,432 bytes. Vtable and metadata outlive every release, including shutdown.
struct alignas(16) BatchSlab {
    const void* const* vtable;  // MUST remain first member: game loads [alloc & ~1] as vtable pointer
    Backing backing;
    std::atomic_flag lock;
    uint64_t occupied_mask;
    uint32_t slot_count;
    uint32_t block_bytes;
    uintptr_t owner_ui;
    uint32_t world_gen;
    bool retired_pending;
    void* blocks[kMaxBatchSlots];
    std::atomic<uint64_t> active_leases;
    std::atomic<uint64_t> total_allocs;
    std::atomic<uint64_t> total_frees;
    std::atomic<uint64_t> refused_allocs;
    std::atomic<uint64_t> ignored_frees;
    std::atomic<uint64_t> os_allocs;
    std::atomic<uint64_t> os_frees;
    const void* table[kVtableSlots];
};
static_assert(std::is_trivially_destructible_v<BatchSlab>);
static_assert(offsetof(BatchSlab, vtable) == 0);  // kiln-game-value: not a game value: Kiln's own BatchSlab ABI layout assertion
static_assert(kMaxBatchSlots <= 64);

namespace detail {

inline void* default_get(size_t size, size_t align, void*) noexcept {
    return ::operator new(size, std::align_val_t{align}, std::nothrow);
}

inline void default_put(void* ptr, size_t align, void*) noexcept {
    ::operator delete(ptr, std::align_val_t{align});
}

inline void lock_batch(BatchSlab* b) noexcept {
    while (b->lock.test_and_set(std::memory_order_acquire)) {
    }
}

inline void unlock_batch(BatchSlab* b) noexcept { b->lock.clear(std::memory_order_release); }

inline void* raw_get(BatchSlab* b, size_t bytes) noexcept {
    void* p = b->backing.get ? b->backing.get(bytes, kBlockAlign, b->backing.user)
                             : default_get(bytes, kBlockAlign, nullptr);
    if (p) {
        if ((reinterpret_cast<uintptr_t>(p) & (kBlockAlign - 1)) != 0) {
            if (b->backing.put) b->backing.put(p, kBlockAlign, b->backing.user);
            else default_put(p, kBlockAlign, nullptr);
            return nullptr;
        }
        b->os_allocs.fetch_add(1, std::memory_order_relaxed);
    }
    return p;
}

inline void raw_put(BatchSlab* b, void* ptr) noexcept {
    if (!ptr) return;
    if (b->backing.put) b->backing.put(ptr, kBlockAlign, b->backing.user);
    else default_put(ptr, kBlockAlign, nullptr);
    b->os_frees.fetch_add(1, std::memory_order_relaxed);
}

inline void destroy_slot(BatchSlab*, uint32_t) noexcept {}

inline void* query_slot(BatchSlab*, void* out) noexcept {
    if (out) *static_cast<uint8_t*>(out) = 0;
    return out;
}

// Engine allocator vtable +0x08: (self, byte_size, align=16, mode=4 fallible | 0 mandatory, opts_byte).
// Strictly pre-reserved: NEVER performs fallback OS allocation from unchecked copies.
inline void* allocate_slot(BatchSlab* self, size_t size, size_t align, uint8_t, uint8_t) noexcept {
    if (!self || !self->vtable || size == 0 || size > self->block_bytes || align == 0 || align > kBlockAlign ||
        (align & (align - 1)) != 0) {
        if (self) self->refused_allocs.fetch_add(1, std::memory_order_relaxed);
        return nullptr;
    }
    lock_batch(self);
    for (uint32_t i = 0; i < self->slot_count; ++i) {
        const uint64_t bit = uint64_t{1} << i;
        if (self->blocks[i] && (self->occupied_mask & bit) == 0) {
            self->occupied_mask |= bit;
            void* p = self->blocks[i];
            self->active_leases.fetch_add(1, std::memory_order_acq_rel);
            self->total_allocs.fetch_add(1, std::memory_order_relaxed);
            unlock_batch(self);
            return p;
        }
    }
    self->refused_allocs.fetch_add(1, std::memory_order_relaxed);
    unlock_batch(self);
    return nullptr;
}

// Engine allocator vtable +0x10: (self, ptr, flags=0).
// Returns only exact live pointers belonging to this batch; ignores inline, foreign, and duplicate frees safely.
inline void release_slot(BatchSlab* self, void* ptr, uint8_t) noexcept {
    if (!self || !ptr) return;
    lock_batch(self);
    for (uint32_t i = 0; i < self->slot_count; ++i) {
        if (self->blocks[i] == ptr) {
            const uint64_t bit = uint64_t{1} << i;
            if ((self->occupied_mask & bit) != 0) {
                self->occupied_mask &= ~bit;
                self->active_leases.fetch_sub(1, std::memory_order_acq_rel);
                self->total_frees.fetch_add(1, std::memory_order_relaxed);
                unlock_batch(self);
                return;
            }
            self->ignored_frees.fetch_add(1, std::memory_order_relaxed);
            unlock_batch(self);
            return;
        }
    }
    self->ignored_frees.fetch_add(1, std::memory_order_relaxed);
    unlock_batch(self);
}

inline KilnStr kstr(const char* s) noexcept { return KilnStr{s, s ? std::strlen(s) : 0}; }

}  // namespace detail

inline bool init_batch(BatchSlab& b, const RowLayout& rl, const Layout& gl, Backing bk = {}) noexcept {
    b.vtable = nullptr;
    b.backing = bk;
    b.lock.clear(std::memory_order_relaxed);
    b.occupied_mask = 0;
    b.slot_count = 0;
    b.block_bytes = static_cast<uint32_t>(kBlockBytes);
    b.owner_ui = 0;
    b.world_gen = 0;
    b.retired_pending = false;
    std::memset(b.blocks, 0, sizeof b.blocks);
    b.active_leases.store(0, std::memory_order_relaxed);
    b.total_allocs.store(0, std::memory_order_relaxed);
    b.total_frees.store(0, std::memory_order_relaxed);
    b.refused_allocs.store(0, std::memory_order_relaxed);
    b.ignored_frees.store(0, std::memory_order_relaxed);
    b.os_allocs.store(0, std::memory_order_relaxed);
    b.os_frees.store(0, std::memory_order_relaxed);
    for (const void*& f : b.table) f = reinterpret_cast<const void*>(&detail::query_slot);
    b.table[0] = reinterpret_cast<const void*>(&detail::destroy_slot);
    if (!rl.valid(gl)) return false;
    const auto word = static_cast<int64_t>(sizeof(void*));
    b.table[rl.alloc_slot / word] = reinterpret_cast<const void*>(&detail::allocate_slot);
    b.table[rl.free_slot / word] = reinterpret_cast<const void*>(&detail::release_slot);
    b.vtable = b.table;
    return (reinterpret_cast<uintptr_t>(&b) & (kBlockAlign - 1)) == 0;
}

// Ensures an idle batch holds at least `needed` pre-reserved blocks of kBlockBytes.
// Never mutates a batch with live leases. Rolls back newly allocated blocks on OOM.
inline bool reserve_idle_batch_slots(BatchSlab& b, uint32_t needed) noexcept {
    if (!b.vtable || needed == 0 || needed > kMaxBatchSlots) return false;
    detail::lock_batch(&b);
    if (b.occupied_mask != 0 || b.active_leases.load(std::memory_order_acquire) != 0) {
        detail::unlock_batch(&b);
        return false;
    }
    const uint32_t have = b.slot_count;
    detail::unlock_batch(&b);
    if (have >= needed) return true;

    void* fresh[kMaxBatchSlots]{};
    const uint32_t add = needed - have;
    for (uint32_t i = 0; i < add; ++i) {
        fresh[i] = detail::raw_get(&b, kBlockBytes);
        if (!fresh[i]) {
            for (uint32_t j = i; j > 0; --j) detail::raw_put(&b, fresh[j - 1]);
            return false;
        }
    }

    detail::lock_batch(&b);
    if (b.occupied_mask != 0 || b.active_leases.load(std::memory_order_acquire) != 0 || b.slot_count != have) {
        detail::unlock_batch(&b);
        for (uint32_t j = add; j > 0; --j) detail::raw_put(&b, fresh[j - 1]);
        return false;
    }
    for (uint32_t i = 0; i < add; ++i) b.blocks[have + i] = fresh[i];
    b.slot_count = needed;
    detail::unlock_batch(&b);
    return true;
}

// Releases OS buffers of a fully idle batch on world end/teardown while leaving BatchSlab metadata & vtable intact.
inline uint32_t release_idle_batch_buffers(BatchSlab& b) noexcept {
    void* to_free[kMaxBatchSlots]{};
    uint32_t n = 0;
    detail::lock_batch(&b);
    if (b.occupied_mask != 0 || b.active_leases.load(std::memory_order_acquire) != 0) {
        detail::unlock_batch(&b);
        return 0;
    }
    for (uint32_t i = 0; i < b.slot_count; ++i) {
        if (b.blocks[i]) {
            to_free[n++] = b.blocks[i];
            b.blocks[i] = nullptr;
        }
    }
    b.slot_count = 0;
    b.owner_ui = 0;
    b.world_gen = 0;
    b.retired_pending = false;
    detail::unlock_batch(&b);
    for (uint32_t i = 0; i < n; ++i) detail::raw_put(&b, to_free[i]);
    return n;
}

inline uint32_t required_batch_slots(uint64_t group_count) noexcept {
    if (group_count == 0 || group_count > kMaxGroups) return 0;
    return static_cast<uint32_t>(2 * group_count + 3);
}

enum class FillAction : uint8_t {
    PassthroughBelowCap = 0,
    PassthroughOutOfBounds = 1,
    PassthroughForeign = 2,
    ExpandedFirstPressure = 3,
    ExpandedSibling = 4,
    SkippedStockUnqualified = 5,
    SkippedRefusedLimits = 6,
    SkippedRefusedBacking = 7,
    SkippedWriteFailed = 8,
    SkippedOwnedFull = 9,
};

struct FillResult {
    uintptr_t index = 0;
    FillAction action = FillAction::PassthroughBelowCap;
};

class AltarRowsController {
public:
    static constexpr const char* kLimitKey = "ui.altar.rows";
    static constexpr uint32_t kInstanceId = 1;

    struct Qualification {
        Layout guard_layout{};
        RowLayout row_layout{};
        uintptr_t expected_grow = 0;
        uintptr_t expected_resize = 0;
        bool serialized_ui_owner = false;
    };

    bool qualify(const Qualification& q, const KilnLimitsInternalApi* limits, KilnOwner owner,
                 Backing backing = {}, std::string* why = nullptr) noexcept {
        if (!q.serialized_ui_owner) {
            if (why) *why = "UI owner serialization is not confirmed";
            return false;
        }
        if (!q.row_layout.valid(q.guard_layout)) {
            if (why) *why = "altar row layout constants failed cross-check";
            return false;
        }
        if (!q.expected_grow || !q.expected_resize) {
            if (why) *why = "altar grow/resize addresses missing";
            return false;
        }
        if (!limits || limits->header.size < sizeof(KilnLimitsInternalApi) ||
            limits->header.version != KILN_LIMITS_INTERNAL_VERSION || !limits->prepare || !limits->commit ||
            !limits->cancel || !limits->observe || !limits->end || !owner) {
            if (why) *why = "kiln.internal.limits v1 is unavailable";
            return false;
        }
        std::lock_guard lk(mu_);
        qual_ = q;
        limits_ = limits;
        owner_ = owner;
        backing_ = backing;
        if (world_gen_ == 0) world_gen_ = 1;
        admitted_world_gen_ = 0;
        reported_peak_.store(0, std::memory_order_relaxed);
        reported_refusal_ = false;
        qualified_.store(true, std::memory_order_release);
        return true;
    }

    bool is_qualified() const noexcept { return qualified_.load(std::memory_order_acquire); }

    // Called from the existing limits/AltarUiFill tap only.
    // Returns the index to store in ev.index (either original `base` or outer `count` to skip).
    FillResult handle_fill(uintptr_t ui, uintptr_t base, const MemoryOps& mem) noexcept {
        if (!ui || ui < kMinUserAddr || (ui & 7u) != 0 || !mem.read_mem || !mem.write_mem)
            return {base, FillAction::PassthroughOutOfBounds};

        const Layout gl = guard_layout_snapshot();
        uint64_t count = 0;
        if (!mem.read_mem(ui + static_cast<uintptr_t>(gl.count), &count, sizeof count, mem.user) || base >= count)
            return {base, FillAction::PassthroughOutOfBounds};

        uintptr_t bases = 0;
        if (!mem.read_mem(ui + static_cast<uintptr_t>(gl.array), &bases, sizeof bases, mem.user) ||
            bases < kMinUserAddr || (bases & 7u) != 0)
            return {base, FillAction::PassthroughOutOfBounds};

        uint64_t row_off = 0, list_off = 0;
        if (!kiln::limits_util::checked_mul(static_cast<uint64_t>(base), static_cast<uint64_t>(gl.stride), &row_off) ||
            !kiln::limits_util::checked_add(row_off, static_cast<uint64_t>(gl.list), &list_off) ||
            static_cast<uint64_t>(bases) > UINT64_MAX - list_off)
            return {base, FillAction::PassthroughOutOfBounds};

        const uintptr_t list_addr = bases + static_cast<uintptr_t>(list_off);
        uint64_t used = 0, capacity = 0;
        if (!mem.read_mem(list_addr + 8, &used, sizeof used, mem.user) ||  // kiln-game-value: sigdb limits/ui.used (BaseDynamicArray::count)
            !mem.read_mem(list_addr + 16, &capacity, sizeof capacity, mem.user))  // kiln-game-value: sigdb limits/ui.capacity & ui/altararr.cap (BaseDynamicArray::capacity)
            return {base, FillAction::PassthroughOutOfBounds};

        // Fast clean path: <= 32 altars in every group executes zero locks, zero allocations, and zero IPC.
        if (used < capacity) {
            if (capacity > kStockRows && qualified_.load(std::memory_order_acquire)) {
                const uint64_t next_used = used + 1;
                if (next_used <= kLogicalMaxRows && next_used > reported_peak_.load(std::memory_order_relaxed)) {
                    uintptr_t alloc_word = 0;
                    if (mem.read_mem(list_addr + static_cast<uintptr_t>(gl.allocator), &alloc_word, sizeof alloc_word,
                                     mem.user)) {
                        const uintptr_t untagged = kiln::limits_util::TaggedArray::untag_allocator(alloc_word);
                        if (untagged && find_owned_batch(untagged)) observe_new_peak(next_used);
                    }
                }
            }
            return {base, FillAction::PassthroughBelowCap};
        }

        // Full row (used >= capacity): read allocator word.
        uintptr_t alloc_word = 0;
        if (!mem.read_mem(list_addr + static_cast<uintptr_t>(gl.allocator), &alloc_word, sizeof alloc_word, mem.user))
            return {base, FillAction::PassthroughOutOfBounds};

        const uintptr_t untagged = kiln::limits_util::TaggedArray::untag_allocator(alloc_word);
        const uintptr_t reject_index = static_cast<uintptr_t>(count);

        // Fail fast on unexpected concurrent re-entry: never corrupt live batches or fall through to Grow.
        if (in_fill_.exchange(true, std::memory_order_acq_rel)) {
            if (untagged == 0 || find_owned_batch(untagged) != nullptr) {
                skipped_attempts_.fetch_add(1, std::memory_order_relaxed);
                return {reject_index, FillAction::SkippedOwnedFull};
            }
            return {base, FillAction::PassthroughForeign};
        }
        struct ReleaseFill {
            std::atomic<bool>& flag;
            ~ReleaseFill() { flag.store(false, std::memory_order_release); }
        } release_fill{in_fill_};

        // Branch 1: non-null allocator word (either Kiln-owned batch or foreign allocator).
        if (untagged != 0) {
            BatchSlab* batch = find_owned_batch(untagged);
            if (!batch) return {base, FillAction::PassthroughForeign};
            return handle_owned_full_row(ui, count, base, list_addr, used, capacity, batch, mem);
        }

        // Branch 2: null allocator word (stock inline row at full capacity).
        return handle_stock_full_row(ui, count, bases, base, list_addr, used, capacity, mem);
    }

    // World lifecycle hook: retires idle buffers on world stop/change while retaining any live snapshot batches.
    // Advances world_gen so the next world resets per-world peak and limits admission cleanly.
    void on_world_event(uint32_t event, uint32_t session) noexcept {
        if (event != KILN_WORLD_STOPPING && event != KILN_WORLD_STARTED) return;
        const KilnLimitsInternalApi* limits = nullptr;
        KilnOwner owner = 0;
        uint32_t end_gen = 0;
        BatchSlab* to_drain[kMaxRetainedBatches]{};
        size_t drain_n = 0;
        {
            std::lock_guard lk(mu_);
            if (event == KILN_WORLD_STARTED && session > 0 && session <= world_gen_) return;
            if (admitted_world_gen_ != 0) {
                limits = limits_;
                owner = owner_;
                end_gen = admitted_world_gen_;
                admitted_world_gen_ = 0;
            }
            reported_peak_.store(0, std::memory_order_relaxed);
            reported_refusal_ = false;
            if (event == KILN_WORLD_STARTED && session > world_gen_) {
                world_gen_ = session;
            } else {
                ++world_gen_;
                if (world_gen_ == 0) world_gen_ = 1;
            }
            for (size_t i = 0; i < batch_count_; ++i) {
                BatchSlab* b = batches_[i];
                if (!b) continue;
                if (b->active_leases.load(std::memory_order_acquire) == 0) {
                    to_drain[drain_n++] = b;
                } else {
                    b->retired_pending = true;
                }
            }
        }
        // Perform OS frees and kiln.internal.limits IPC strictly outside mu_.
        for (size_t i = 0; i < drain_n; ++i) (void)release_idle_batch_buffers(*to_drain[i]);
        if (limits && limits->end && owner && end_gen != 0) {
            const KilnLimitScope sc{KILN_LIMIT_SCOPE_INSTANCE, KILN_WORLD_CLIENT, end_gen, kInstanceId};
            limits->end(owner, detail::kstr(kLimitKey), &sc);
        }
    }

    // Diagnostic/test queries (read-only).
    size_t batch_count() const noexcept {
        std::lock_guard lk(mu_);
        return batch_count_;
    }

    uint64_t total_active_leases() const noexcept {
        std::lock_guard lk(mu_);
        uint64_t sum = 0;
        for (size_t i = 0; i < batch_count_; ++i)
            if (batches_[i]) sum += batches_[i]->active_leases.load(std::memory_order_acquire);
        return sum;
    }

    uint64_t total_os_allocs() const noexcept {
        std::lock_guard lk(mu_);
        uint64_t sum = 0;
        for (size_t i = 0; i < batch_count_; ++i)
            if (batches_[i]) sum += batches_[i]->os_allocs.load(std::memory_order_relaxed);
        return sum;
    }

    uint64_t total_os_frees() const noexcept {
        std::lock_guard lk(mu_);
        uint64_t sum = 0;
        for (size_t i = 0; i < batch_count_; ++i)
            if (batches_[i]) sum += batches_[i]->os_frees.load(std::memory_order_relaxed);
        return sum;
    }

    uint64_t total_live_blocks_reserved() const noexcept {
        std::lock_guard lk(mu_);
        uint64_t sum = 0;
        for (size_t i = 0; i < batch_count_; ++i)
            if (batches_[i]) sum += batches_[i]->slot_count;
        return sum;
    }

    uint64_t total_allocs() const noexcept {
        std::lock_guard lk(mu_);
        uint64_t sum = 0;
        for (size_t i = 0; i < batch_count_; ++i)
            if (batches_[i]) sum += batches_[i]->total_allocs.load(std::memory_order_relaxed);
        return sum;
    }

    uint64_t total_frees() const noexcept {
        std::lock_guard lk(mu_);
        uint64_t sum = 0;
        for (size_t i = 0; i < batch_count_; ++i)
            if (batches_[i]) sum += batches_[i]->total_frees.load(std::memory_order_relaxed);
        return sum;
    }

    uint64_t total_refused_allocs() const noexcept {
        std::lock_guard lk(mu_);
        uint64_t sum = 0;
        for (size_t i = 0; i < batch_count_; ++i)
            if (batches_[i]) sum += batches_[i]->refused_allocs.load(std::memory_order_relaxed);
        return sum;
    }

    uint64_t total_ignored_frees() const noexcept {
        std::lock_guard lk(mu_);
        uint64_t sum = 0;
        for (size_t i = 0; i < batch_count_; ++i)
            if (batches_[i]) sum += batches_[i]->ignored_frees.load(std::memory_order_relaxed);
        return sum;
    }

    uint64_t reported_peak() const noexcept { return reported_peak_.load(std::memory_order_relaxed); }
    uint64_t skipped_attempts() const noexcept { return skipped_attempts_.load(std::memory_order_relaxed); }
    uint32_t world_gen() const noexcept {
        std::lock_guard lk(mu_);
        return world_gen_;
    }

    // Frees all idle batch buffers and deletes idle BatchSlab structs (used ONLY by host tests at teardown
    // so LeakSanitizer reports zero leaks; production code never deletes a BatchSlab).
    void drain_all_idle_for_test() noexcept {
        BatchSlab* list[kMaxRetainedBatches]{};
        size_t n = 0;
        {
            std::lock_guard lk(mu_);
            size_t kept = 0;
            for (size_t i = 0; i < batch_count_; ++i) {
                BatchSlab* b = batches_[i];
                if (!b) continue;
                if (b->active_leases.load(std::memory_order_acquire) == 0) {
                    list[n++] = b;
                } else {
                    batches_[kept++] = b;
                }
            }
            for (size_t i = kept; i < batch_count_; ++i) batches_[i] = nullptr;
            batch_count_ = kept;
        }
        for (size_t i = 0; i < n; ++i) {
            (void)release_idle_batch_buffers(*list[i]);
            delete list[i];
        }
    }

private:
    struct UndoEntry {
        uintptr_t addr = 0;
        uint64_t old_val = 0;
    };

    Layout guard_layout_snapshot() const noexcept {
        std::lock_guard lk(mu_);
        return qual_.guard_layout;
    }

    BatchSlab* find_owned_batch(uintptr_t untagged) const noexcept {
        std::lock_guard lk(mu_);
        for (size_t i = 0; i < batch_count_; ++i)
            if (reinterpret_cast<uintptr_t>(batches_[i]) == untagged) return batches_[i];
        return nullptr;
    }

    BatchSlab* acquire_batch(uintptr_t ui, uint32_t wgen, uint32_t needed) noexcept {
        // 1. Prefer an idle batch already sized >= needed (zero OS allocation).
        BatchSlab* candidate = nullptr;
        {
            std::lock_guard lk(mu_);
            for (size_t i = 0; i < batch_count_; ++i) {
                BatchSlab* b = batches_[i];
                if (b && b->active_leases.load(std::memory_order_acquire) == 0 && b->slot_count >= needed) {
                    b->owner_ui = ui;
                    b->world_gen = wgen;
                    b->retired_pending = false;
                    return b;
                }
            }
            for (size_t i = 0; i < batch_count_; ++i) {
                BatchSlab* b = batches_[i];
                if (b && b->active_leases.load(std::memory_order_acquire) == 0) {
                    candidate = b;
                    break;
                }
            }
        }
        if (candidate) {
            if (!reserve_idle_batch_slots(*candidate, needed)) return nullptr;
            std::lock_guard lk(mu_);
            candidate->owner_ui = ui;
            candidate->world_gen = wgen;
            candidate->retired_pending = false;
            return candidate;
        }

        // 2. All existing batches have live snapshot leases: allocate a distinct BatchSlab up to kMaxRetainedBatches.
        RowLayout rl{};
        Layout gl{};
        Backing bk{};
        {
            std::lock_guard lk(mu_);
            if (batch_count_ >= kMaxRetainedBatches) return nullptr;
            rl = qual_.row_layout;
            gl = qual_.guard_layout;
            bk = backing_;
        }
        // Intentionally leaked process-lifetime BatchSlab so its vtable pointer stays valid through shutdown.
        auto* fresh = new (std::nothrow) BatchSlab{};
        if (!fresh) return nullptr;
        if (!init_batch(*fresh, rl, gl, bk) || !reserve_idle_batch_slots(*fresh, needed)) {
            (void)release_idle_batch_buffers(*fresh);
            delete fresh;
            return nullptr;
        }
        {
            std::lock_guard lk(mu_);
            if (batch_count_ >= kMaxRetainedBatches) {
                (void)release_idle_batch_buffers(*fresh);
                delete fresh;
                return nullptr;
            }
            fresh->owner_ui = ui;
            fresh->world_gen = wgen;
            fresh->retired_pending = false;
            batches_[batch_count_++] = fresh;
        }
        return fresh;
    }

    void observe_new_peak(uint64_t peak) noexcept {
        const KilnLimitsInternalApi* limits = nullptr;
        KilnOwner owner = 0;
        uint32_t wgen = 0;
        {
            std::lock_guard lk(mu_);
            if (!limits_ || !limits_->observe || !owner_ || admitted_world_gen_ != world_gen_) return;
            const uint64_t cur = reported_peak_.load(std::memory_order_relaxed);
            if (peak <= cur) return;
            reported_peak_.store(peak, std::memory_order_relaxed);
            limits = limits_;
            owner = owner_;
            wgen = world_gen_;
        }
        KilnLimitObserve obs{};
        obs.size = sizeof obs;
        obs.flags = KILN_LIMIT_OBSERVE_PEAK_ONLY | KILN_LIMIT_OBSERVE_EXPANDED;
        obs.owner = owner;
        obs.key = detail::kstr(kLimitKey);
        obs.scope = KilnLimitScope{KILN_LIMIT_SCOPE_INSTANCE, KILN_WORLD_CLIENT, wgen, kInstanceId};
        obs.readiness = KILN_CAPACITY_NOT_READY;
        obs.stock_capacity = kStockRows;
        obs.effective_capacity = kLogicalMaxRows;
        obs.game_used = kStockRows;
        obs.kiln_used = peak > kStockRows ? (peak - kStockRows) : 0;
        obs.reserved = 0;
        obs.peak_used = peak;
        obs.phase = detail::kstr("fill_peak");
        limits->observe(&obs, nullptr);
    }

    void observe_first_refusal(uint32_t code, const char* why, bool reset_to_stock) noexcept {
        const KilnLimitsInternalApi* limits = nullptr;
        KilnOwner owner = 0;
        uint32_t wgen = 0;
        bool should_send = false;
        {
            std::lock_guard lk(mu_);
            limits = limits_;
            owner = owner_;
            wgen = world_gen_;
            if (reset_to_stock || !reported_refusal_) {
                reported_refusal_ = true;
                should_send = true;
            }
        }
        if (!should_send || !limits || !limits->observe || !owner) return;
        KilnLimitObserve obs{};
        obs.size = sizeof obs;
        obs.owner = owner;
        obs.key = detail::kstr(kLimitKey);
        obs.scope = KilnLimitScope{KILN_LIMIT_SCOPE_INSTANCE, KILN_WORLD_CLIENT, wgen, kInstanceId};
        obs.refusal_code = code;
        obs.requested_add = 1;
        obs.reason = detail::kstr(why);
        if (reset_to_stock) {
            obs.flags = KILN_LIMIT_OBSERVE_PEAK_ONLY | KILN_LIMIT_OBSERVE_REFUSAL;
            obs.readiness = KILN_CAPACITY_NOT_READY;
            obs.stock_capacity = kStockRows;
            obs.effective_capacity = kStockRows;
            obs.game_used = kStockRows;
            obs.kiln_used = 0;
            obs.peak_used = kStockRows;
            obs.phase = detail::kstr("rollback");
        } else {
            obs.flags = KILN_LIMIT_OBSERVE_KEEP_COUNTS | KILN_LIMIT_OBSERVE_REFUSAL;
            obs.readiness = KILN_CAPACITY_NOT_READY;
            obs.phase = detail::kstr("fill_refused");
        }
        limits->observe(&obs, nullptr);
    }

    FillResult handle_owned_full_row(uintptr_t ui, uint64_t count, uintptr_t base, uintptr_t list_addr, uint64_t used,
                                     uint64_t capacity, BatchSlab* batch, const MemoryOps& mem) noexcept {
        const uintptr_t reject_index = static_cast<uintptr_t>(count);

        // Already at logical 255 ceiling (e.g., attempted 256th altar): explicitly skip via ev.index = count.
        if (capacity != kStockRows || used != kStockRows) {
            skipped_attempts_.fetch_add(1, std::memory_order_relaxed);
            const uint32_t code =
                capacity >= kLogicalMaxRows ? KILN_LIMIT_REFUSAL_EXCEEDS_MAX : KILN_LIMIT_REFUSAL_BACKING_FAILED;
            const char* msg = capacity >= kLogicalMaxRows
                                  ? "merged base altar list reached 255-entry menu ceiling"
                                  : "tagged base altar list had unexpected full header";
            observe_first_refusal(code, msg, false);
            return {reject_index, FillAction::SkippedOwnedFull};
        }

        // Pre-tagged inline sibling hitting 33 for the first time: verify ownership, batch & header, then lease.
        Qualification q{};
        uint32_t wgen = 0;
        uint32_t admitted = 0;
        {
            std::lock_guard lk(mu_);
            q = qual_;
            wgen = world_gen_;
            admitted = admitted_world_gen_;
        }
        if (!qualified_.load(std::memory_order_acquire) || !q.serialized_ui_owner || admitted != wgen ||
            count == 0 || count > kMaxGroups || batch->retired_pending || batch->owner_ui != ui ||
            batch->world_gen != wgen) {
            skipped_attempts_.fetch_add(1, std::memory_order_relaxed);
            observe_first_refusal(KILN_LIMIT_REFUSAL_BACKING_FAILED,
                                  "tagged sibling altar row failed ownership check", false);
            return {reject_index, FillAction::SkippedOwnedFull};
        }

        uintptr_t data_ptr = 0, grow_ptr = 0;
        const uintptr_t expected_inline = list_addr + static_cast<uintptr_t>(q.row_layout.buf);
        if (!mem.read_mem(list_addr, &data_ptr, sizeof data_ptr, mem.user) ||
            !mem.read_mem(list_addr + 24, &grow_ptr, sizeof grow_ptr, mem.user) ||  // kiln-game-value: sigdb limits/ui.grow (BaseDynamicArray::grow)
            data_ptr != expected_inline || grow_ptr != q.expected_grow) {
            skipped_attempts_.fetch_add(1, std::memory_order_relaxed);
            observe_first_refusal(KILN_LIMIT_REFUSAL_BACKING_FAILED,
                                  "tagged sibling altar row failed inline/grow header check", false);
            return {reject_index, FillAction::SkippedOwnedFull};
        }

        void* blk = detail::allocate_slot(batch, kBlockBytes, kBlockAlign, 0, 0);
        if (!blk) {
            skipped_attempts_.fetch_add(1, std::memory_order_relaxed);
            observe_first_refusal(KILN_LIMIT_REFUSAL_BACKING_FAILED,
                                  "altar batch slab exhausted on sibling expansion", false);
            return {reject_index, FillAction::SkippedOwnedFull};
        }
        if (!mem.read_mem(data_ptr, blk, kCopyBytes, mem.user)) {
            detail::release_slot(batch, blk, 0);
            skipped_attempts_.fetch_add(1, std::memory_order_relaxed);
            observe_first_refusal(KILN_LIMIT_REFUSAL_BACKING_FAILED,
                                  "could not copy 32 inline altar records for sibling expansion", false);
            return {reject_index, FillAction::SkippedOwnedFull};
        }

        // Publish sibling expansion (cap = 255, data = blk) with reverse rollback on write failure.
        const uint64_t new_cap = kLogicalMaxRows;
        const uint64_t new_data = reinterpret_cast<uint64_t>(blk);
        const uint64_t old_cap = capacity;
        if (!mem.write_mem(list_addr + 16, &new_cap, sizeof new_cap, mem.user)) {  // kiln-game-value: sigdb ui/altararr.cap (BaseDynamicArray::capacity)
            detail::release_slot(batch, blk, 0);
            skipped_attempts_.fetch_add(1, std::memory_order_relaxed);
            observe_first_refusal(KILN_LIMIT_REFUSAL_BACKING_FAILED,
                                  "could not publish sibling altar capacity", false);
            return {reject_index, FillAction::SkippedOwnedFull};
        }
        if (!mem.write_mem(list_addr, &new_data, sizeof new_data, mem.user)) {
            (void)mem.write_mem(list_addr + 16, &old_cap, sizeof old_cap, mem.user);  // kiln-game-value: sigdb ui/altararr.cap (BaseDynamicArray::capacity)
            detail::release_slot(batch, blk, 0);
            skipped_attempts_.fetch_add(1, std::memory_order_relaxed);
            observe_first_refusal(KILN_LIMIT_REFUSAL_BACKING_FAILED,
                                  "could not publish sibling altar buffer pointer", false);
            return {reject_index, FillAction::SkippedOwnedFull};
        }
        if (33 > reported_peak_.load(std::memory_order_relaxed)) observe_new_peak(33);
        return {base, FillAction::ExpandedSibling};
    }

    FillResult handle_stock_full_row(uintptr_t ui, uint64_t count, uintptr_t bases, uintptr_t base,
                                     uintptr_t list_addr, uint64_t used, uint64_t capacity,
                                     const MemoryOps& mem) noexcept {
        const uintptr_t reject_index = static_cast<uintptr_t>(count);

        Qualification q{};
        const KilnLimitsInternalApi* limits = nullptr;
        KilnOwner owner = 0;
        uint32_t wgen = 0;
        uint32_t admitted_gen = 0;
        {
            std::lock_guard lk(mu_);
            q = qual_;
            limits = limits_;
            owner = owner_;
            wgen = world_gen_;
            admitted_gen = admitted_world_gen_;
        }

        if (!qualified_.load(std::memory_order_acquire) || !q.serialized_ui_owner || !limits || !owner) {
            skipped_attempts_.fetch_add(1, std::memory_order_relaxed);
            return {reject_index, FillAction::SkippedStockUnqualified};
        }

        // Require 1 <= B <= 16 and exact first pressure (used == cap == 32).
        if (count == 0 || count > kMaxGroups || used != kStockRows || capacity != kStockRows) {
            skipped_attempts_.fetch_add(1, std::memory_order_relaxed);
            if (count > kMaxGroups)
                observe_first_refusal(KILN_LIMIT_REFUSAL_EXCEEDS_MAX,
                                      "base group count exceeded verified 16-group insertion-sort bound", false);
            return {reject_index, FillAction::SkippedStockUnqualified};
        }

        // Check outer array span without overflow.
        uint64_t total_outer = 0;
        if (!kiln::limits_util::checked_mul(count, static_cast<uint64_t>(q.guard_layout.stride), &total_outer) ||
            static_cast<uint64_t>(bases) > UINT64_MAX - total_outer) {
            skipped_attempts_.fetch_add(1, std::memory_order_relaxed);
            return {reject_index, FillAction::SkippedStockUnqualified};
        }

        // Verify ALL B constructed rows before touching limits, memory, or any header.
        struct RowSnapshot {
            uintptr_t list_addr = 0;
            uintptr_t data = 0;
            uint64_t used = 0;
            uint64_t cap = 0;
            uintptr_t grow = 0;
            uint64_t alloc = 0;
        };
        RowSnapshot rows[kMaxGroups]{};
        for (uint64_t i = 0; i < count; ++i) {
            const uintptr_t r_list =
                bases + static_cast<uintptr_t>(i * static_cast<uint64_t>(q.guard_layout.stride) +
                                               static_cast<uint64_t>(q.guard_layout.list));
            RowSnapshot& s = rows[i];
            s.list_addr = r_list;
            if (!mem.read_mem(r_list + 0, &s.data, sizeof s.data, mem.user) ||  // kiln-game-value: sigdb limits/ui.list (BaseDynamicArray::data)
                !mem.read_mem(r_list + 8, &s.used, sizeof s.used, mem.user) ||  // kiln-game-value: sigdb limits/ui.used (BaseDynamicArray::count)
                !mem.read_mem(r_list + 16, &s.cap, sizeof s.cap, mem.user) ||  // kiln-game-value: sigdb limits/ui.capacity (BaseDynamicArray::capacity)
                !mem.read_mem(r_list + 24, &s.grow, sizeof s.grow, mem.user) ||  // kiln-game-value: sigdb limits/ui.grow (BaseDynamicArray::grow)
                !mem.read_mem(r_list + static_cast<uintptr_t>(q.guard_layout.allocator), &s.alloc, sizeof s.alloc,
                              mem.user)) {
                skipped_attempts_.fetch_add(1, std::memory_order_relaxed);
                return {reject_index, FillAction::SkippedStockUnqualified};
            }
            const uintptr_t expected_inline = r_list + static_cast<uintptr_t>(q.row_layout.buf);
            if (s.data != expected_inline || s.used > kStockRows || s.cap != kStockRows ||
                s.grow != q.expected_grow || (s.alloc & ~uint64_t{1}) != 0) {
                skipped_attempts_.fetch_add(1, std::memory_order_relaxed);
                return {reject_index, FillAction::SkippedStockUnqualified};
            }
            if (i == base && (r_list != list_addr || s.used != kStockRows)) {
                skipped_attempts_.fetch_add(1, std::memory_order_relaxed);
                return {reject_index, FillAction::SkippedStockUnqualified};
            }
        }

        // Admit with real kiln.internal.limits on first pressure in this world generation (cached thereafter).
        uint64_t ticket = 0;
        const bool need_admit = (admitted_gen != wgen);
        const KilnLimitScope scope{KILN_LIMIT_SCOPE_INSTANCE, KILN_WORLD_CLIENT, wgen, kInstanceId};
        if (need_admit) {
            KilnLimitPrepareRequest req{};
            req.size = sizeof req;
            req.flags = KILN_LIMIT_PREPARE_PEAK_OBSERVATION;
            req.owner = owner;
            req.key = detail::kstr(kLimitKey);
            req.scope = scope;
            req.stock_capacity = kStockRows;
            req.current_capacity = kStockRows;
            req.floor_capacity = kStockRows;
            req.max_capacity = kLogicalMaxRows;
            req.game_used = kStockRows;
            req.kiln_used = 0;
            req.reserved = 0;
            req.requested_add = 1;  // actual demand = 33
            req.phase = detail::kstr("first_pressure");

            KilnLimitPrepareReply rep{};
            rep.size = sizeof rep;
            const KilnResult prc = limits->prepare(&req, &rep);
            if (prc != KILN_OK || rep.admitted == 0 || rep.ticket == 0 ||
                rep.proposed_capacity < kStockRows + 1) {
                if (rep.ticket != 0)
                    limits->cancel(owner, rep.ticket, KILN_LIMIT_REFUSAL_NOT_EXTENDABLE,
                                   detail::kstr("altar row proposal did not cover demand 33"));
                skipped_attempts_.fetch_add(1, std::memory_order_relaxed);
                return {reject_index, FillAction::SkippedRefusedLimits};
            }
            ticket = rep.ticket;
        }

        const auto cancel_open_ticket = [&](uint32_t code, const char* msg) noexcept {
            if (ticket != 0) {
                limits->cancel(owner, ticket, code, detail::kstr(msg));
                ticket = 0;
            }
        };

        // Reserve (2 * B + 3) blocks of 256 * 72 = 18,432 bytes for all sources, snapshots, pivot, replacement & lookup.
        const uint32_t needed_slots = required_batch_slots(count);
        BatchSlab* batch = acquire_batch(ui, wgen, needed_slots);
        if (!batch) {
            cancel_open_ticket(KILN_LIMIT_REFUSAL_BACKING_FAILED, "altar batch slab reservation failed");
            skipped_attempts_.fetch_add(1, std::memory_order_relaxed);
            if (!need_admit)
                observe_first_refusal(KILN_LIMIT_REFUSAL_BACKING_FAILED, "altar batch slab reservation failed", false);
            return {reject_index, FillAction::SkippedRefusedBacking};
        }

        void* blk = detail::allocate_slot(batch, kBlockBytes, kBlockAlign, 0, 0);
        if (!blk || (reinterpret_cast<uintptr_t>(blk) & (kBlockAlign - 1)) != 0) {
            if (blk) detail::release_slot(batch, blk, 0);
            cancel_open_ticket(KILN_LIMIT_REFUSAL_BACKING_FAILED, "altar initial block lease failed");
            skipped_attempts_.fetch_add(1, std::memory_order_relaxed);
            return {reject_index, FillAction::SkippedRefusedBacking};
        }

        // Privately stage the 32 existing 72-byte altar records in order before touching any live header.
        if (!mem.read_mem(rows[base].data, blk, kCopyBytes, mem.user)) {
            detail::release_slot(batch, blk, 0);
            cancel_open_ticket(KILN_LIMIT_REFUSAL_BACKING_FAILED, "could not read 32 inline altar records");
            skipped_attempts_.fetch_add(1, std::memory_order_relaxed);
            return {reject_index, FillAction::SkippedRefusedBacking};
        }

        // Verify reserve & ticket maximum before committing actual backed 255.
        if (batch->slot_count < needed_slots || kLogicalMaxRows > 255) {
            detail::release_slot(batch, blk, 0);
            cancel_open_ticket(KILN_LIMIT_REFUSAL_BACKING_FAILED, "altar batch reserve verification failed");
            skipped_attempts_.fetch_add(1, std::memory_order_relaxed);
            return {reject_index, FillAction::SkippedRefusedBacking};
        }

        if (ticket != 0) {
            KilnLimitCommit cm{};
            cm.size = sizeof cm;
            cm.flags = KILN_LIMIT_COMMIT_EXPANDED | KILN_LIMIT_COMMIT_PEAK;
            cm.owner = owner;
            cm.ticket = ticket;
            cm.actual_capacity = kLogicalMaxRows;
            cm.actual_game_used = kStockRows;
            cm.actual_kiln_used = 1;
            cm.actual_reserved = 0;
            cm.peak_used = kStockRows + 1;  // 33
            cm.phase = detail::kstr("first_pressure");
            const KilnResult crc = limits->commit(&cm, nullptr);
            if (crc != KILN_OK) {
                cancel_open_ticket(KILN_LIMIT_REFUSAL_STALE_GENERATION, "altar rows commit failed");
                detail::release_slot(batch, blk, 0);
                skipped_attempts_.fetch_add(1, std::memory_order_relaxed);
                return {reject_index, FillAction::SkippedRefusedLimits};
            }
            ticket = 0;
        }

        // Publish all B headers together with exact reverse rollback if any write fails:
        //  - Every other sibling row i != base receives alloc = batch | 1 ONLY (inline data/count/cap=32 unchanged).
        //  - Target row base receives alloc = batch | 1, cap = 255, data = blk (count=32 and grow unchanged).
        const uint64_t tagged = kiln::limits_util::TaggedArray::tag_allocator(reinterpret_cast<uintptr_t>(batch));
        UndoEntry undo[kMaxGroups + 3]{};
        size_t undo_n = 0;
        const auto write_word = [&](uintptr_t addr, uint64_t new_val, uint64_t old_val) noexcept -> bool {
            if (!mem.write_mem(addr, &new_val, sizeof new_val, mem.user)) return false;
            undo[undo_n++] = {addr, old_val};
            return true;
        };

        bool ok = true;
        for (uint64_t i = 0; i < count && ok; ++i) {
            if (i == base) continue;
            ok = write_word(rows[i].list_addr + static_cast<uintptr_t>(q.guard_layout.allocator), tagged,
                            rows[i].alloc);
        }
        if (ok) ok = write_word(rows[base].list_addr + static_cast<uintptr_t>(q.guard_layout.allocator), tagged,
                                rows[base].alloc);
        if (ok) ok = write_word(rows[base].list_addr + 16, kLogicalMaxRows, rows[base].cap);
        if (ok) ok = write_word(rows[base].list_addr + 0, reinterpret_cast<uint64_t>(blk), rows[base].data);

        if (!ok) {
            for (size_t k = undo_n; k > 0; --k)
                (void)mem.write_mem(undo[k - 1].addr, &undo[k - 1].old_val, sizeof(uint64_t), mem.user);
            detail::release_slot(batch, blk, 0);
            skipped_attempts_.fetch_add(1, std::memory_order_relaxed);
            if (need_admit)
                observe_first_refusal(KILN_LIMIT_REFUSAL_BACKING_FAILED,
                                      "altar header publish failed; restored stock headers", true);
            else
                observe_first_refusal(KILN_LIMIT_REFUSAL_BACKING_FAILED,
                                      "altar header publish failed; restored stock headers", false);
            return {reject_index, FillAction::SkippedWriteFailed};
        }

        {
            std::lock_guard lk(mu_);
            admitted_world_gen_ = wgen;
            if (reported_peak_.load(std::memory_order_relaxed) < kStockRows + 1)
                reported_peak_.store(kStockRows + 1, std::memory_order_relaxed);
        }
        return {base, FillAction::ExpandedFirstPressure};
    }

    mutable std::mutex mu_;
    Qualification qual_{};
    const KilnLimitsInternalApi* limits_ = nullptr;
    KilnOwner owner_ = 0;
    Backing backing_{};
    BatchSlab* batches_[kMaxRetainedBatches]{};
    size_t batch_count_ = 0;
    uint32_t world_gen_ = 1;
    uint32_t admitted_world_gen_ = 0;
    bool reported_refusal_ = false;
    std::atomic<bool> qualified_{false};
    std::atomic<bool> in_fill_{false};
    std::atomic<uint64_t> reported_peak_{0};
    std::atomic<uint64_t> skipped_attempts_{0};
};

// ---- Row 96b (ui.altar.borders): read-only diagnostic calculation over fixed 32-slot CPU upload ----
namespace borders {

inline constexpr uint64_t kBorderUploadCap = 32;
inline constexpr size_t kBorderUploadBytes = 0x400;     // kiln-game-value: sigdb ui.altar_borders (read-only diagnostic constant: 32 x 2 float4 fixed border upload)
inline constexpr size_t kBorderExtentsOffset = 0x200;   // kiln-game-value: sigdb ui.altar_borders (read-only diagnostic constant: second 32-float4 slice offset)
inline constexpr size_t kBorderPreviewBytes = 0x90;     // kiln-game-value: not a game value: host diagnostic fixture constant for separate 144 B placement preview

struct BorderViewInput {
    bool readable = false;
    bool config_enabled = false;
    uint64_t active_count = 0;
    uint64_t viz_count = 0;
};

struct BorderBudget {
    bool known = false;
    bool enabled = false;
    bool overflow = false;
    uint64_t demand = 0;
    uint64_t active_accepted = 0;
    uint64_t viz_accepted = 0;
    uint64_t accepted = 0;
    uint64_t skipped = 0;
};

// Computes border demand at the input spans without inferring from the capped 32-slot upload output.
// Disabled views consume 0; unreadable or overflowing inputs remain unknown.
inline BorderBudget compute_border_budget(const BorderViewInput& in) noexcept {
    BorderBudget out{};
    if (!in.readable) return out;
    if (!in.config_enabled) {
        out.known = true;
        out.enabled = false;
        return out;
    }
    uint64_t total = 0;
    if (!kiln::limits_util::checked_add(in.active_count, in.viz_count, &total)) {
        out.known = false;
        out.enabled = true;
        out.overflow = true;
        return out;
    }
    out.known = true;
    out.enabled = true;
    out.demand = total;
    out.active_accepted = std::min(in.active_count, kBorderUploadCap);
    out.viz_accepted = std::min(in.viz_count, kBorderUploadCap - out.active_accepted);
    out.accepted = out.active_accepted + out.viz_accepted;
    out.skipped = out.demand - out.accepted;
    return out;
}

}  // namespace borders

}  // namespace kc::registry::altar_ui
