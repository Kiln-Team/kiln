// SPDX-License-Identifier: MIT
// gate: binder definitions (portable core for Row 39 ui.difficulty.steps: pre-reserved 4-block slab, verified 27-site Copy entry seeding, kiln.internal.limits coordination)
// Standard C++20 only: no Windows headers, no direct game addresses, runnable directly in host tests under ASan/UBSan.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "../../../core/src/limits_internal.h"
#include "services/kiln_limits_util.hpp"

namespace kc::registry::difficulty_steps {

inline constexpr uint64_t kStockSteps = 32;
inline constexpr uint64_t kMaxSteps = 4096;  // matches ir.h kMaxListValues and limits.def row 39 max_value
inline constexpr uint64_t kStepStride = 4;   // kiln-game-value: not a game value: sizeof(float), C++ IEEE-754 float element width
inline constexpr size_t kBlockCount = 4;     // 4 concurrent allocations during 59 -> 217 focus replacement
inline constexpr size_t kBlockAlign = 16;    // native Resize alignment argument (r8d = 0x10)
inline constexpr size_t kVtableSlots = 8;
inline constexpr size_t kVerifiedSiteCount = 27;
inline constexpr uintptr_t kMinUserAddr = 0x10000;  // kiln-game-value: not a game value: Win64 null-guard floor

// Verified BaseDynamicArray<float, 32> layout constants from sigdb/symbols/client.d/limits-menu.json.
struct Layout {
    int64_t cfg_steps = -1;   // ui/diffarr.cfg_steps (+0x78 on 27054636+, +0x88 on 26404966..26430625)
    int64_t cap = -1;         // ui/diffarr.cap (+0x10)
    int64_t alloc = -1;       // ui/diffarr.alloc (+0x20)
    int64_t room = -1;        // ui/diffarr.room (32)
    int64_t room8 = -1;       // ui/diffarr.room8 (32)
    int64_t buf = -1;         // ui/diffarr.buf (+0x28)
    int64_t alloc_slot = -1;  // ui/diffarr.alloc_slot (+0x08)
    int64_t free_slot = -1;   // ui/diffarr.free_slot (+0x10)

    bool valid() const noexcept {
        // Header: {data +0, count +8, cap +0x10, grow +0x18, alloc +0x20, inline float[32] +0x28}
        // kiln-game-value: sigdb ui/diffarr.* (verified per build against all 7 clients)
        if (cfg_steps < 0x40 || cfg_steps > 0x200 || (cfg_steps % 8) != 0) return false;
        if (cap != 0x10 || alloc != cap + 0x10 || buf != alloc + 8) return false;  // kiln-game-value: sigdb ui/diffarr.{cap,alloc,buf} cross-check
        if (room != static_cast<int64_t>(kStockSteps) || room8 != room) return false;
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

// Pre-reserved 4-block trivially-destructible slab allocator implementing the engine's tagged allocator
// interface. Zero fallback OS allocations from unchecked copies: allocate_slot leases strictly from the
// four pre-reserved 16-aligned blocks using an occupancy bitmap, and release_slot returns only exact
// live block pointers belonging to this interface.
struct alignas(16) SlabAllocator {
    const void* const* vtable;  // MUST remain first member: engine loads [alloc & ~1] as vtable pointer
    Backing backing;
    size_t block_bytes;
    uint64_t capacity;
    std::atomic_flag lock;
    uint32_t occupied_mask;  // bits 0..3
    void* blocks[kBlockCount];
    std::atomic<uint64_t> leases;
    std::atomic<uint64_t> returns;
    std::atomic<uint64_t> peak_leases;
    std::atomic<uint64_t> refused_allocs;
    std::atomic<uint64_t> ignored_frees;
    std::atomic<uint64_t> os_allocs;
    std::atomic<uint64_t> os_frees;
    const void* table[kVtableSlots];
};
static_assert(std::is_trivially_destructible_v<SlabAllocator>);

namespace detail {

inline void* default_get(size_t size, size_t align, void*) noexcept {
    return ::operator new(size, std::align_val_t{align}, std::nothrow);
}

inline void default_put(void* ptr, size_t align, void*) noexcept {
    ::operator delete(ptr, std::align_val_t{align});
}

inline void lock_slab(SlabAllocator* a) noexcept {
    while (a->lock.test_and_set(std::memory_order_acquire)) {
    }
}

inline void unlock_slab(SlabAllocator* a) noexcept { a->lock.clear(std::memory_order_release); }

inline uint32_t popcount4(uint32_t m) noexcept {
    uint32_t c = 0;
    for (size_t i = 0; i < kBlockCount; ++i)
        if ((m & (uint32_t{1} << i)) != 0) ++c;
    return c;
}

inline void* raw_get(SlabAllocator* a, size_t bytes) noexcept {
    void* p = a->backing.get ? a->backing.get(bytes, kBlockAlign, a->backing.user)
                             : default_get(bytes, kBlockAlign, nullptr);
    if (p) a->os_allocs.fetch_add(1, std::memory_order_relaxed);
    return p;
}

inline void raw_put(SlabAllocator* a, void* ptr) noexcept {
    if (!ptr) return;
    if (a->backing.put) a->backing.put(ptr, kBlockAlign, a->backing.user);
    else default_put(ptr, kBlockAlign, nullptr);
    a->os_frees.fetch_add(1, std::memory_order_relaxed);
}

inline void destroy_slot(SlabAllocator*, uint32_t) noexcept {}

inline void* query_slot(SlabAllocator*, void* out) noexcept {
    if (out) *static_cast<uint8_t*>(out) = 0;
    return out;
}

// Engine allocate vtable slot (+0x08): (self, byte_size, alignment=16, mode=4|0, options) -> void*.
// Never allocates from OS on demand: leases strictly from the 4 pre-reserved blocks.
inline void* allocate_slot(SlabAllocator* self, size_t size, size_t align, uint8_t, uint8_t) noexcept {
    if (!self || size == 0 || size > self->block_bytes ||
        (align != 0 && (align > kBlockAlign || (align & (align - 1)) != 0))) {
        if (self) self->refused_allocs.fetch_add(1, std::memory_order_relaxed);
        return nullptr;
    }
    lock_slab(self);
    for (size_t i = 0; i < kBlockCount; ++i) {
        const uint32_t bit = uint32_t{1} << i;
        if (self->blocks[i] && (self->occupied_mask & bit) == 0) {
            self->occupied_mask |= bit;
            const uint64_t live = popcount4(self->occupied_mask);
            void* p = self->blocks[i];
            unlock_slab(self);
            self->leases.fetch_add(1, std::memory_order_relaxed);
            uint64_t prev = self->peak_leases.load(std::memory_order_relaxed);
            while (live > prev && !self->peak_leases.compare_exchange_weak(prev, live, std::memory_order_relaxed)) {
            }
            return p;
        }
    }
    unlock_slab(self);
    self->refused_allocs.fetch_add(1, std::memory_order_relaxed);
    return nullptr;
}

// Engine free vtable slot (+0x10): (self, ptr, options=0).
// Returns only exact currently-leased block pointers belonging to this slab; ignores inline/foreign/duplicate frees.
inline void release_slot(SlabAllocator* self, void* ptr, uint8_t) noexcept {
    if (!self || !ptr) return;
    lock_slab(self);
    for (size_t i = 0; i < kBlockCount; ++i) {
        const uint32_t bit = uint32_t{1} << i;
        if (self->blocks[i] == ptr) {
            if ((self->occupied_mask & bit) != 0) {
                self->occupied_mask &= ~bit;
                unlock_slab(self);
                self->returns.fetch_add(1, std::memory_order_relaxed);
                return;
            }
            unlock_slab(self);
            self->ignored_frees.fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }
    unlock_slab(self);
    self->ignored_frees.fetch_add(1, std::memory_order_relaxed);
}

inline KilnStr kstr(const char* s) noexcept { return KilnStr{s, s ? std::strlen(s) : 0}; }
inline KilnStr kstr(std::string_view s) noexcept { return KilnStr{s.data(), s.size()}; }

}  // namespace detail

inline bool init_slab(SlabAllocator& a, const Layout& L, Backing b = {}) noexcept {
    a.vtable = nullptr;
    a.backing = b;
    a.block_bytes = 0;
    a.capacity = 0;
    a.lock.clear(std::memory_order_relaxed);
    a.occupied_mask = 0;
    std::memset(a.blocks, 0, sizeof(a.blocks));
    a.leases.store(0, std::memory_order_relaxed);
    a.returns.store(0, std::memory_order_relaxed);
    a.peak_leases.store(0, std::memory_order_relaxed);
    a.refused_allocs.store(0, std::memory_order_relaxed);
    a.ignored_frees.store(0, std::memory_order_relaxed);
    a.os_allocs.store(0, std::memory_order_relaxed);
    a.os_frees.store(0, std::memory_order_relaxed);
    for (const void*& f : a.table) f = reinterpret_cast<const void*>(&detail::query_slot);
    a.table[0] = reinterpret_cast<const void*>(&detail::destroy_slot);
    if (!L.valid()) return false;
    const auto word = static_cast<int64_t>(sizeof(void*));
    a.table[L.alloc_slot / word] = reinterpret_cast<const void*>(&detail::allocate_slot);
    a.table[L.free_slot / word] = reinterpret_cast<const void*>(&detail::release_slot);
    a.vtable = a.table;
    return true;
}

inline uint32_t active_leases(SlabAllocator& a) noexcept {
    detail::lock_slab(&a);
    const uint32_t live = detail::popcount4(a.occupied_mask);
    detail::unlock_slab(&a);
    return live;
}

inline uint64_t tagged_allocator_word(SlabAllocator& a) noexcept {
    return kiln::limits_util::TaggedArray::tag_allocator(reinterpret_cast<uintptr_t>(&a));
}

// Pre-reserves 4 independent 16-aligned blocks of 4 * cap bytes. Atomic on OOM: if any block fails,
// frees all staged blocks and leaves the slab untouched. Refuses if any lease is currently active.
inline bool reserve_slab(SlabAllocator& a, uint64_t cap) noexcept {
    if (!a.vtable || cap <= kStockSteps || cap > kMaxSteps || !kiln::limits_util::is_power_of_two(cap)) return false;
    uint64_t bytes64 = 0;
    if (!kiln::limits_util::checked_mul(cap, kStepStride, &bytes64) || bytes64 == 0) return false;
    const size_t bytes = static_cast<size_t>(bytes64);

    void* staged[kBlockCount]{};
    for (size_t i = 0; i < kBlockCount; ++i) {
        staged[i] = detail::raw_get(&a, bytes);
        if (!staged[i] || (reinterpret_cast<uintptr_t>(staged[i]) & (kBlockAlign - 1)) != 0) {
            for (size_t j = 0; j <= i; ++j)
                if (staged[j]) detail::raw_put(&a, staged[j]);
            return false;
        }
    }

    void* old_blocks[kBlockCount]{};
    detail::lock_slab(&a);
    if (a.occupied_mask != 0) {
        detail::unlock_slab(&a);
        for (void* p : staged) detail::raw_put(&a, p);
        return false;
    }
    for (size_t i = 0; i < kBlockCount; ++i) {
        old_blocks[i] = a.blocks[i];
        a.blocks[i] = staged[i];
    }
    a.block_bytes = bytes;
    a.capacity = cap;
    a.occupied_mask = 0;
    detail::unlock_slab(&a);

    for (void* p : old_blocks)
        if (p) detail::raw_put(&a, p);
    return true;
}

// Frees all 4 blocks ONLY when zero leases are active. Never destroys storage under a live user.
inline bool release_idle_slab(SlabAllocator& a) noexcept {
    void* old_blocks[kBlockCount]{};
    detail::lock_slab(&a);
    if (a.occupied_mask != 0) {
        detail::unlock_slab(&a);
        return false;
    }
    for (size_t i = 0; i < kBlockCount; ++i) {
        old_blocks[i] = a.blocks[i];
        a.blocks[i] = nullptr;
    }
    a.block_bytes = 0;
    a.capacity = 0;
    detail::unlock_slab(&a);
    for (void* p : old_blocks)
        if (p) detail::raw_put(&a, p);
    return true;
}

// Checks whether the 5 bytes at `site` encode a direct `E8 <rel32>` call whose target is `target`.
inline bool is_e8_call_to(const uint8_t bytes[5], uintptr_t site, uintptr_t target) noexcept {
    if (!bytes || !site || !target || bytes[0] != 0xE8u) return false;
    int32_t disp = 0;
    std::memcpy(&disp, bytes + 1, sizeof disp);
    const uintptr_t next = site + 5u;
    if (next < site) return false;
    const uintptr_t resolved = static_cast<uintptr_t>(static_cast<intptr_t>(next) + static_cast<intptr_t>(disp));
    return resolved == target;
}

// Builds a sorted, strictly-unique 27-entry return-PC table (each = call_site + 5).
inline bool build_return_pcs(const uintptr_t call_sites[kVerifiedSiteCount],
                             uintptr_t out_sorted_pcs[kVerifiedSiteCount]) noexcept {
    if (!call_sites || !out_sorted_pcs) return false;
    for (size_t i = 0; i < kVerifiedSiteCount; ++i) {
        if (!call_sites[i] || call_sites[i] > UINTPTR_MAX - 5u) return false;
        out_sorted_pcs[i] = call_sites[i] + 5u;
    }
    std::sort(out_sorted_pcs, out_sorted_pcs + kVerifiedSiteCount);
    for (size_t i = 1; i < kVerifiedSiteCount; ++i)
        if (out_sorted_pcs[i] == out_sorted_pcs[i - 1]) return false;
    return true;
}

struct MemoryOps {
    bool (*read_mem)(uintptr_t addr, void* dst, size_t n, void* user) = nullptr;
    bool (*write_mem)(uintptr_t addr, const void* src, size_t n, void* user) = nullptr;
    void* user = nullptr;
};

enum class EntryDecision : uint8_t {
    Seeded = 0,           // verified caller & fresh header: seeded tagged allocator word (even for short sliders)
    ForeignCaller = 1,    // caller PC not in the 27 verified E8+5 sites: untouched passthrough
    InvalidPointer = 2,   // null/misaligned SliderConfig*
    UnreadableHeader = 3, // header could not be read under SEH
    UnexpectedHeader = 4, // header did not match fresh inline {inline_buf, 0, 32, grow_addr, 0}
    WriteFailed = 5,      // SEH write to alloc word failed
};

// Entry hook logic for ui/DifficultyStepsCopy(SliderConfig* rcx, const Span<float>* rdx).
// Preserves all arguments and return value untouched. Seeds `alloc = tagged_alloc` ONLY for the 27 verified
// call sites when the header is fresh inline {arr + buf, 0, 32, grow_addr, 0}.
inline EntryDecision on_copy_entry(uintptr_t caller_pc, uintptr_t cfg_addr, uintptr_t grow_addr, const Layout& L,
                                   uint64_t tagged_alloc, const uintptr_t* sorted_pcs, size_t pc_count,
                                   const MemoryOps& mem) noexcept {
    if (!caller_pc || !sorted_pcs || pc_count == 0) return EntryDecision::ForeignCaller;
    if (!std::binary_search(sorted_pcs, sorted_pcs + pc_count, caller_pc)) return EntryDecision::ForeignCaller;
    if (cfg_addr < kMinUserAddr || (cfg_addr & 7u) != 0 || !grow_addr || !tagged_alloc || !L.valid() ||
        !mem.read_mem || !mem.write_mem)
        return EntryDecision::InvalidPointer;
    const uintptr_t steps_off = static_cast<uintptr_t>(L.cfg_steps);
    const uintptr_t buf_off = static_cast<uintptr_t>(L.buf);
    if (cfg_addr > UINTPTR_MAX - steps_off) return EntryDecision::InvalidPointer;
    const uintptr_t arr = cfg_addr + steps_off;
    if (arr > UINTPTR_MAX - buf_off) return EntryDecision::InvalidPointer;
    const uintptr_t expected_inline = arr + buf_off;

    // Fresh header: [0]=data, [1]=count, [2]=cap (+0x10), [3]=grow (+0x18), [4]=alloc (+0x20).
    uint64_t hdr[5]{};
    if (!mem.read_mem(arr, hdr, sizeof hdr, mem.user)) return EntryDecision::UnreadableHeader;
    if (hdr[0] != static_cast<uint64_t>(expected_inline) || hdr[1] != 0 ||
        hdr[2] != static_cast<uint64_t>(L.room) || hdr[3] != static_cast<uint64_t>(grow_addr) || hdr[4] != 0)
        return EntryDecision::UnexpectedHeader;

    const uintptr_t alloc_addr = arr + static_cast<uintptr_t>(L.alloc);
    if (!mem.write_mem(alloc_addr, &tagged_alloc, sizeof tagged_alloc, mem.user)) return EntryDecision::WriteFailed;
    return EntryDecision::Seeded;
}

// Abstract hook & code verification interface so Controller works identically over kiln.hooks v2 on Windows
// and over synthetic code buffers in Linux host tests.
struct HookOps {
    bool (*read_original)(uintptr_t addr, void* dst, size_t n, void* user) = nullptr;
    bool (*code_state_is)(uintptr_t addr, size_t n, uint32_t expected_state, void* user) = nullptr;
    bool (*install_copy_hook)(uintptr_t target, void* user) = nullptr;
    void (*revoke_copy_hook)(void* user) = nullptr;
    bool (*owner_alive)(KilnOwner owner, void* user) = nullptr;
    void* user = nullptr;
};

struct ExpandContributor {
    std::string name;
    uint64_t quantity = 0;
};

struct StageRequest {
    uint64_t max_steps = 0;
    std::vector<ExpandContributor> contributors;
    bool external_unknown = false;
};

struct StageResult {
    bool ok = false;
    uint64_t capacity = kStockSteps;
    uint32_t refusal_code = KILN_LIMIT_REFUSAL_NONE;
    std::string reason;
};

// Portable coordinator for Row 39 (ui.difficulty.steps). Holds NO local lock across external calls
// (kiln.internal.limits, kiln.hooks, or OS allocation).
class Controller {
public:
    static constexpr size_t kCopyEntrySpan = 20;  // covers 5- or 14-byte detour on entry prologue
    static constexpr uint32_t kCodeOriginal = 0u;  // KILN_CODE_ORIGINAL
    static constexpr uint32_t kCodeManaged = 1u;   // KILN_CODE_MANAGED

    struct Qualification {
        Layout layout{};
        uintptr_t copy_addr = 0;
        uintptr_t grow_addr = 0;
        std::array<uintptr_t, kVerifiedSiteCount> call_sites{};
        bool serialized_ui_owner = true;
    };

    bool qualify(const Qualification& q, const HookOps& hooks, const KilnLimitsInternalApi* limits, KilnOwner owner,
                 Backing backing = {}, std::string* why = nullptr) {
        qualified_ = false;
        if (!q.layout.valid() || !q.copy_addr || !q.grow_addr || !q.serialized_ui_owner) {
            if (why) *why = "difficulty slider layout, symbols or UI serialization could not be verified";
            return false;
        }
        if (!hooks.read_original || !hooks.code_state_is || !hooks.install_copy_hook || !hooks.revoke_copy_hook) {
            if (why) *why = "checked hook operations are unavailable";
            return false;
        }
        if (!limits || limits->header.size < sizeof(KilnLimitsInternalApi) || !limits->lookup || !limits->prepare ||
            !limits->commit || !limits->cancel || !limits->observe || owner == 0) {
            if (why) *why = "kiln.internal.limits v1 is unavailable";
            return false;
        }
        KilnLimitDescriptor desc{};
        desc.size = sizeof desc;
        if (limits->lookup(detail::kstr("ui.difficulty.steps"), &desc) != KILN_OK ||
            (desc.flags & KILN_LIMIT_DESC_ACTIVE_WRITER) == 0 || desc.max_representable < kMaxSteps) {
            if (why) *why = "ui.difficulty.steps is not active in kiln.internal.limits";
            return false;
        }
        std::array<uintptr_t, kVerifiedSiteCount> pcs{};
        if (!build_return_pcs(q.call_sites.data(), pcs.data())) {
            if (why) *why = "difficulty slider call sites are incomplete or duplicated";
            return false;
        }
        // Verify original E8 -> Copy bytes and unmodified code state at every one of the 27 sites and Copy entry.
        for (size_t i = 0; i < kVerifiedSiteCount; ++i) {
            uint8_t insn[5]{};
            if (!hooks.read_original(q.call_sites[i], insn, sizeof insn, hooks.user) ||
                !is_e8_call_to(insn, q.call_sites[i], q.copy_addr) ||
                !hooks.code_state_is(q.call_sites[i], sizeof insn, kCodeOriginal, hooks.user)) {
                if (why) *why = "a difficulty slider call site did not match original Copy call bytes";
                return false;
            }
        }
        if (!hooks.code_state_is(q.copy_addr, kCopyEntrySpan, kCodeOriginal, hooks.user)) {
            if (why) *why = "ui/DifficultyStepsCopy entry code is already modified";
            return false;
        }
        if (!init_slab(slab_, q.layout, backing)) {
            if (why) *why = "slab allocator initialization failed";
            return false;
        }
        layout_ = q.layout;
        copy_addr_ = q.copy_addr;
        grow_addr_ = q.grow_addr;
        call_sites_ = q.call_sites;
        sorted_pcs_ = pcs;
        hooks_ = hooks;
        limits_ = limits;
        owner_ = owner;
        qualified_ = true;
        return true;
    }

    // Marks that the published resource has been exposed to game readers (blocks late reconfiguration).
    void mark_readers_started() noexcept { readers_started_.store(true, std::memory_order_release); }
    bool readers_started() const noexcept { return readers_started_.load(std::memory_order_acquire); }

    bool qualified() const noexcept { return qualified_; }
    bool active() const noexcept { return active_.load(std::memory_order_acquire); }
    bool hook_installed() const noexcept { return hook_installed_; }
    uint64_t active_capacity() const noexcept { return active_capacity_.load(std::memory_order_acquire); }
    uint64_t active_peak() const noexcept { return active_peak_.load(std::memory_order_acquire); }
    const Layout& layout() const noexcept { return layout_; }
    uintptr_t copy_addr() const noexcept { return copy_addr_; }
    uintptr_t grow_addr() const noexcept { return grow_addr_; }
    const std::array<uintptr_t, kVerifiedSiteCount>& sorted_return_pcs() const noexcept { return sorted_pcs_; }
    SlabAllocator& slab() noexcept { return slab_; }
    const SlabAllocator& slab() const noexcept { return slab_; }

    // Runs on every ui/DifficultyStepsCopy entry once the checked mid-hook is installed.
    EntryDecision handle_copy_entry(uintptr_t caller_pc, uintptr_t cfg_addr, const MemoryOps& mem) noexcept {
        if (!active_.load(std::memory_order_acquire)) return EntryDecision::ForeignCaller;
        return on_copy_entry(caller_pc, cfg_addr, grow_addr_, layout_, tagged_allocator_word(slab_),
                             sorted_pcs_.data(), sorted_pcs_.size(), mem);
    }

    // Stages backing, checked Copy hook and kiln.internal.limits transaction before publication.
    // Clean game (max_steps <= 32): zero hooks, zero reserves, zero limits calls.
    StageResult stage_and_commit(const StageRequest& req) {
        if (req.max_steps <= kStockSteps) return {true, kStockSteps, KILN_LIMIT_REFUSAL_NONE, {}};
        if (req.external_unknown) {
            return {false, kStockSteps, KILN_LIMIT_REFUSAL_EXTERNAL_UNKNOWN,
                    "an external override on difficultyUi could not be counted; keeping stock 32 steps"};
        }
        if (req.max_steps > kMaxSteps) {
            return {false, kStockSteps, KILN_LIMIT_REFUSAL_EXCEEDS_MAX,
                    "requested difficulty slider steps exceed the 4,096 ceiling"};
        }
        uint64_t cap = 0;
        if (!kiln::limits_util::checked_next_pow2(req.max_steps, &cap) || cap <= kStockSteps || cap > kMaxSteps) {
            return {false, kStockSteps, KILN_LIMIT_REFUSAL_EXCEEDS_MAX,
                    "checked power-of-two capacity exceeds 4,096"};
        }
        if (!qualified_ || !limits_ || owner_ == 0) {
            return {false, kStockSteps, KILN_LIMIT_REFUSAL_UNQUALIFIED,
                    "difficulty slider expansion is not qualified on this build"};
        }
        if (hooks_.owner_alive && !hooks_.owner_alive(owner_, hooks_.user)) {
            return {false, kStockSteps, KILN_LIMIT_REFUSAL_OWNER_REVOKED, "service owner is no longer alive"};
        }

        const bool already_active = active_.load(std::memory_order_acquire);
        const uint64_t cur_cap = active_capacity_.load(std::memory_order_acquire);
        if (already_active) {
            if (cur_cap >= cap) {
                if (req.max_steps > active_peak_.load(std::memory_order_relaxed)) {
                    observe_state(cur_cap, req.max_steps, true, KILN_LIMIT_REFUSAL_NONE, "boot", {});
                    active_peak_.store(req.max_steps, std::memory_order_release);
                }
                return {true, cur_cap, KILN_LIMIT_REFUSAL_NONE, {}};
            }
            if (readers_started_.load(std::memory_order_acquire) || active_leases(slab_) != 0) {
                return {false, cur_cap, KILN_LIMIT_REFUSAL_BUSY,
                        "cannot grow slider slab after resource exposure or while leases are live"};
            }
        } else {
            if (readers_started_.load(std::memory_order_acquire)) {
                return {false, kStockSteps, KILN_LIMIT_REFUSAL_BUSY,
                        "late slider expansion refused after resource exposure"};
            }
            // Re-verify code state immediately before taking a ticket or installing the hook.
            if (!verify_sites_original() || !hooks_.code_state_is(copy_addr_, kCopyEntrySpan, kCodeOriginal, hooks_.user)) {
                return {false, kStockSteps, KILN_LIMIT_REFUSAL_UNQUALIFIED,
                        "ui/DifficultyStepsCopy or call sites changed before installation"};
            }
        }

        // Build contributor list (each winning contributor counted once).
        std::vector<KilnLimitContribution> contribs;
        contribs.reserve(req.contributors.size());
        for (const auto& c : req.contributors) {
            if (c.name.empty() || c.quantity == 0) continue;
            KilnLimitContribution row{};
            row.contributor = detail::kstr(c.name);
            row.quantity = c.quantity;
            row.flags = KILN_LIMIT_CONTRIB_CANDIDATE;
            contribs.push_back(row);
        }

        const KilnLimitScope scope{KILN_LIMIT_SCOPE_PROCESS, KILN_CAPACITY_NO_WORLD_KIND, 0u, 0u};
        KilnLimitPrepareRequest prep{};
        prep.size = sizeof prep;
        prep.flags = KILN_LIMIT_PREPARE_PEAK_OBSERVATION;
        prep.owner = owner_;
        prep.key = detail::kstr("ui.difficulty.steps");
        prep.scope = scope;
        prep.stock_capacity = kStockSteps;
        prep.current_capacity = already_active ? cur_cap : kStockSteps;
        prep.floor_capacity = already_active ? cur_cap : kStockSteps;
        prep.max_capacity = cap;  // cap proposal at C = next_pow2(N) so only spare +1/8 headroom trims
        prep.game_used = 0;
        prep.kiln_used = 0;
        prep.reserved = 0;
        prep.requested_add = req.max_steps;
        prep.contributions = contribs.empty() ? nullptr : contribs.data();
        prep.contribution_count = contribs.size();
        prep.phase = detail::kstr("boot");

        KilnLimitPrepareReply reply{};
        reply.size = sizeof reply;
        const KilnResult prc = limits_->prepare(&prep, &reply);
        if (prc != KILN_OK || !reply.admitted || reply.ticket == 0 || reply.proposed_capacity < req.max_steps ||
            reply.proposed_capacity != cap) {
            const uint32_t code = reply.refusal_code ? reply.refusal_code
                                                     : static_cast<uint32_t>(KILN_LIMIT_REFUSAL_BACKING_FAILED);
            std::string why = reply.reason[0] ? std::string(reply.reason)
                                              : "kiln.internal.limits refused ui.difficulty.steps expansion";
            if (reply.ticket != 0) limits_->cancel(owner_, reply.ticket, code, detail::kstr(why));
            return {false, already_active ? cur_cap : kStockSteps, code, std::move(why)};
        }
        const uint64_t ticket = reply.ticket;

        // Reserve 4 independent 16-aligned blocks of 4 * C bytes (no fallback OS allocation on copies).
        if (!reserve_slab(slab_, cap)) {
            const std::string why = "could not pre-reserve four 16-aligned difficulty slider slab blocks";
            limits_->cancel(owner_, ticket, KILN_LIMIT_REFUSAL_BACKING_FAILED, detail::kstr(why));
            return {false, already_active ? cur_cap : kStockSteps, KILN_LIMIT_REFUSAL_BACKING_FAILED, why};
        }

        // Install the single checked entry hook on ui/DifficultyStepsCopy (only on first activation).
        bool installed_now = false;
        if (!hook_installed_) {
            if (!hooks_.install_copy_hook(copy_addr_, hooks_.user)) {
                (void)release_idle_slab(slab_);
                const std::string why = "checked entry hook on ui/DifficultyStepsCopy could not be installed";
                limits_->cancel(owner_, ticket, KILN_LIMIT_REFUSAL_BACKING_FAILED, detail::kstr(why));
                return {false, kStockSteps, KILN_LIMIT_REFUSAL_BACKING_FAILED, why};
            }
            installed_now = true;
            hook_installed_ = true;
            // Post-install verification: entry must read MANAGED and all 27 E8 sites must still read ORIGINAL.
            if (!hooks_.code_state_is(copy_addr_, kCopyEntrySpan, kCodeManaged, hooks_.user) ||
                !verify_sites_original()) {
                unwind_staging(installed_now, already_active, ticket, KILN_LIMIT_REFUSAL_UNQUALIFIED,
                               "ui/DifficultyStepsCopy or call sites changed during hook installation");
                return {false, kStockSteps, KILN_LIMIT_REFUSAL_UNQUALIFIED,
                        "ui/DifficultyStepsCopy or call sites changed during hook installation"};
            }
        }

        // Recheck ownership and pre-exposure state right before commit.
        if (readers_started_.load(std::memory_order_acquire) ||
            (hooks_.owner_alive && !hooks_.owner_alive(owner_, hooks_.user))) {
            const std::string why = "owner revoked or readers started before ui.difficulty.steps commit";
            unwind_staging(installed_now, already_active, ticket, KILN_LIMIT_REFUSAL_STALE_GENERATION, why);
            return {false, already_active ? cur_cap : kStockSteps, KILN_LIMIT_REFUSAL_STALE_GENERATION, why};
        }

        KilnLimitCommit cm{};
        cm.size = sizeof cm;
        cm.flags = KILN_LIMIT_COMMIT_EXPANDED | KILN_LIMIT_COMMIT_PEAK;
        cm.owner = owner_;
        cm.ticket = ticket;
        cm.actual_capacity = cap;
        cm.actual_game_used = 0;
        cm.actual_kiln_used = req.max_steps;
        cm.actual_reserved = 0;
        cm.peak_used = req.max_steps;
        cm.phase = detail::kstr("boot");

        uint64_t rev = 0;
        if (limits_->commit(&cm, &rev) != KILN_OK) {
            const std::string why = "kiln.internal.limits commit failed for ui.difficulty.steps";
            unwind_staging(installed_now, already_active, ticket, KILN_LIMIT_REFUSAL_STALE_GENERATION, why);
            if (!already_active) observe_state(kStockSteps, req.max_steps, false, KILN_LIMIT_REFUSAL_STALE_GENERATION, "boot", why);
            return {false, already_active ? cur_cap : kStockSteps, KILN_LIMIT_REFUSAL_STALE_GENERATION, why};
        }

        active_capacity_.store(cap, std::memory_order_release);
        active_peak_.store(req.max_steps, std::memory_order_release);
        active_.store(true, std::memory_order_release);
        return {true, cap, KILN_LIMIT_REFUSAL_NONE, {}};
    }

private:
    bool verify_sites_original() const noexcept {
        for (size_t i = 0; i < kVerifiedSiteCount; ++i) {
            uint8_t insn[5]{};
            if (!hooks_.read_original(call_sites_[i], insn, sizeof insn, hooks_.user) ||
                !is_e8_call_to(insn, call_sites_[i], copy_addr_) ||
                !hooks_.code_state_is(call_sites_[i], sizeof insn, kCodeOriginal, hooks_.user))
                return false;
        }
        return true;
    }

    void unwind_staging(bool installed_now, bool already_active, uint64_t ticket, uint32_t code,
                        std::string_view why) noexcept {
        // Unwind in strict reverse order: deactivate -> revoke hook -> release idle slab -> cancel ticket.
        if (!already_active) active_.store(false, std::memory_order_release);
        if (installed_now) {
            hooks_.revoke_copy_hook(hooks_.user);
            hook_installed_ = false;
        }
        if (!already_active) (void)release_idle_slab(slab_);
        if (ticket != 0 && limits_ && limits_->cancel) {
            (void)limits_->cancel(owner_, ticket, code, detail::kstr(why));
        }
    }

    void observe_state(uint64_t eff_cap, uint64_t peak, bool expanded, uint32_t refusal_code, const char* phase,
                       std::string_view reason) noexcept {
        if (!limits_ || !limits_->observe || owner_ == 0) return;
        KilnLimitObserve obs{};
        obs.size = sizeof obs;
        obs.flags = static_cast<uint32_t>(KILN_LIMIT_OBSERVE_PEAK_ONLY) |
                    (expanded ? static_cast<uint32_t>(KILN_LIMIT_OBSERVE_EXPANDED) : 0u) |
                    (refusal_code ? static_cast<uint32_t>(KILN_LIMIT_OBSERVE_REFUSAL) : 0u);
        obs.owner = owner_;
        obs.key = detail::kstr("ui.difficulty.steps");
        obs.scope = KilnLimitScope{KILN_LIMIT_SCOPE_PROCESS, KILN_CAPACITY_NO_WORLD_KIND, 0u, 0u};
        obs.readiness = KILN_CAPACITY_NOT_READY;
        obs.refusal_code = refusal_code;
        obs.stock_capacity = kStockSteps;
        obs.effective_capacity = eff_cap;
        obs.game_used = 0;
        obs.kiln_used = expanded ? peak : 0;
        obs.peak_used = expanded ? peak : 0;
        obs.requested_add = refusal_code ? peak : 0;
        obs.phase = detail::kstr(phase);
        obs.reason = detail::kstr(reason);
        uint64_t rev = 0;
        (void)limits_->observe(&obs, &rev);
    }

    Layout layout_{};
    uintptr_t copy_addr_ = 0;
    uintptr_t grow_addr_ = 0;
    std::array<uintptr_t, kVerifiedSiteCount> call_sites_{};
    std::array<uintptr_t, kVerifiedSiteCount> sorted_pcs_{};
    HookOps hooks_{};
    const KilnLimitsInternalApi* limits_ = nullptr;
    KilnOwner owner_ = 0;
    bool qualified_ = false;
    bool hook_installed_ = false;
    std::atomic<bool> active_{false};
    std::atomic<bool> readers_started_{false};
    std::atomic<uint64_t> active_capacity_{kStockSteps};
    std::atomic<uint64_t> active_peak_{0};
    SlabAllocator slab_{};
};

}  // namespace kc::registry::difficulty_steps
