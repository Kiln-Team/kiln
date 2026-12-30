// SPDX-License-Identifier: MIT
// gate: exempt kiln record (pure checked arithmetic, sizing, hash load, tagged array and patch-group helpers; no direct game memory access)
// Shared header-only helpers for limit owners (since 0.2.0-dev.33.45). Standard C++20 only: no Windows headers, no game
// addresses, runnable directly in host tests under ASan/UBSan.
#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <type_traits>

#include "../kiln_api.h"

namespace kiln::limits_util {

// ---- 1. Checked unsigned 64-bit arithmetic and narrowing ----

inline constexpr bool checked_add(uint64_t a, uint64_t b, uint64_t* out) noexcept {
    if (!out || a > UINT64_MAX - b) return false;
    *out = a + b;
    return true;
}

inline constexpr bool checked_add3(uint64_t a, uint64_t b, uint64_t c, uint64_t* out) noexcept {
    uint64_t ab = 0;
    return checked_add(a, b, &ab) && checked_add(ab, c, out);
}

inline constexpr bool checked_sub(uint64_t a, uint64_t b, uint64_t* out) noexcept {
    if (!out || b > a) return false;
    *out = a - b;
    return true;
}

inline constexpr bool checked_mul(uint64_t a, uint64_t b, uint64_t* out) noexcept {
    if (!out) return false;
    if (a != 0 && b > UINT64_MAX / a) return false;
    *out = a * b;
    return true;
}

inline constexpr bool checked_ceil_div(uint64_t n, uint64_t d, uint64_t* out) noexcept {
    if (!out || d == 0) return false;
    *out = n == 0 ? 0 : 1 + (n - 1) / d;
    return true;
}

inline constexpr bool is_power_of_two(uint64_t x) noexcept { return x != 0 && (x & (x - 1)) == 0; }

inline constexpr bool checked_align_up(uint64_t value, uint64_t quantum, uint64_t* out) noexcept {
    if (!out) return false;
    if (quantum <= 1) {
        *out = value;
        return true;
    }
    const uint64_t rem = value % quantum;
    if (rem == 0) {
        *out = value;
        return true;
    }
    return checked_add(value, quantum - rem, out);
}

inline constexpr uint64_t checked_align_down(uint64_t value, uint64_t quantum) noexcept {
    if (quantum <= 1) return value;
    return value - (value % quantum);
}

inline constexpr bool checked_next_pow2(uint64_t value, uint64_t* out) noexcept {
    if (!out) return false;
    if (value <= 1) {
        *out = 1;
        return true;
    }
    if (value > (uint64_t{1} << 63)) return false;
    uint64_t p = 1;
    while (p < value) p <<= 1;
    *out = p;
    return true;
}

inline constexpr uint64_t prev_pow2(uint64_t value) noexcept {
    if (value == 0) return 0;
    uint64_t p = 1;
    while (p <= (value >> 1)) p <<= 1;
    return p;
}

template <typename T>
inline constexpr bool checked_narrow(uint64_t value, T* out) noexcept {
    static_assert(std::is_integral_v<T> && !std::is_same_v<T, bool>, "integral target required");
    if (!out) return false;
    const uint64_t hi = static_cast<uint64_t>(std::numeric_limits<T>::max());
    if (value > hi) return false;
    *out = static_cast<T>(value);
    return true;
}

// room = capacity - game_used - kiln_used - reserved; false on overflow or negative balance (never clamps/wraps).
inline constexpr bool checked_room(uint64_t capacity, uint64_t game_used, uint64_t kiln_used, uint64_t reserved,
                                   uint64_t* out_room) noexcept {
    uint64_t total = 0;
    if (!checked_add3(game_used, kiln_used, reserved, &total)) return false;
    return checked_sub(capacity, total, out_room);
}

// ---- 2. Checked capacity sizing & growth policy (DESIGN.md section 3) ----

struct SizePolicy {
    uint64_t stock = 0;                   // unmodified game's measured capacity on this build
    uint64_t current = 0;                 // live capacity (0 = stock at construction)
    uint64_t floor = 0;                   // minimum capacity floor (0 = stock)
    uint64_t max_representable = UINT64_MAX; // hard type/device ceiling
    uint64_t quantum = 1;                 // rounding quantum (0 or 1 = exact)
    uint64_t added_bytes = 0;             // newly added bytes when byte_heap_margin == true
    bool changed = false;                 // false: clean/unchanged input keeps baseline allocation
    bool live_table = false;              // true: already-live table keeps current if demand fits
    bool double_on_grow = false;          // true: relocatable map/vector grows to >= 2x current (never GPU heaps)
    bool pow2_result = false;             // true: round goal up to power of two
    bool byte_heap_margin = false;        // true: +ceil(added_bytes/8) on added bytes only, never auto-double
};

enum class SizeStatus : uint8_t {
    Ok = 0,
    Overflow = 1,
    ExceedsMax = 2,
    InvalidPolicy = 3,
};

struct SizeResult {
    SizeStatus status = SizeStatus::Ok;
    uint64_t demand = 0;           // N = U + R
    uint64_t capacity = 0;         // chosen capacity
    bool expanded = false;         // capacity > baseline
    bool trimmed_headroom = false; // max_representable trimmed headroom while still fitting N
};

inline constexpr SizeResult compute_size(uint64_t occupancy, uint64_t reserved, const SizePolicy& p) noexcept {
    SizeResult r{};
    if (p.byte_heap_margin && p.double_on_grow) {
        r.status = SizeStatus::InvalidPolicy;  // never auto-double a GPU/device byte heap
        return r;
    }
    if (!checked_add(occupancy, reserved, &r.demand)) {
        r.status = SizeStatus::Overflow;
        return r;
    }
    const uint64_t quantum = p.quantum == 0 ? 1 : p.quantum;
    const uint64_t base = p.current != 0 ? p.current : p.stock;
    const uint64_t eff_floor = std::max(p.floor != 0 ? p.floor : p.stock, base);

    // Hard bound check on N itself: headroom can trim, N cannot.
    if (r.demand > p.max_representable || eff_floor > p.max_representable) {
        r.status = SizeStatus::ExceedsMax;
        return r;
    }

    // Already-live table (or stock allocation at construction) with enough room keeps existing size without patching.
    if (r.demand <= eff_floor) {
        r.capacity = eff_floor;
        r.expanded = false;
        return r;
    }

    // Changed demand exceeding baseline: compute N + margin.
    uint64_t margin = 0;
    const uint64_t margin_basis = p.byte_heap_margin ? p.added_bytes : r.demand;
    if (!checked_ceil_div(margin_basis, 8, &margin)) {
        r.status = SizeStatus::Overflow;
        return r;
    }
    uint64_t raw_goal = 0;
    if (!checked_add(r.demand, margin, &raw_goal)) {
        // N itself fits max_representable; cap raw_goal so trimming below can attempt headroom trim.
        raw_goal = UINT64_MAX;
    }

    if (p.double_on_grow && base > 0) {
        uint64_t doubled = 0;
        if (checked_mul(base, 2, &doubled)) raw_goal = std::max(raw_goal, doubled);
        else raw_goal = UINT64_MAX;
    }
    raw_goal = std::max(raw_goal, eff_floor);

    uint64_t goal = 0;
    bool goal_ok = false;
    if (p.pow2_result) {
        uint64_t aligned = 0;
        goal_ok = checked_align_up(raw_goal, quantum, &aligned) && checked_next_pow2(aligned, &goal);
        if (goal_ok && quantum > 1 && (goal % quantum) != 0) goal_ok = checked_align_up(goal, quantum, &goal);
    } else {
        goal_ok = checked_align_up(raw_goal, quantum, &goal);
    }

    if (goal_ok && goal <= p.max_representable) {
        r.capacity = goal;
        r.expanded = goal > base;
        return r;
    }

    // Tight type or device bound: trim headroom ONLY and only to a valid quantum / pow2.
    uint64_t trimmed = checked_align_down(p.max_representable, quantum);
    if (p.pow2_result) {
        trimmed = prev_pow2(trimmed);
        if (quantum > 1 && (trimmed % quantum) != 0) trimmed = 0;
    }
    if (trimmed >= r.demand && trimmed >= base) {
        r.capacity = trimmed;
        r.expanded = trimmed > base;
        r.trimmed_headroom = true;
        return r;
    }
    r.status = SizeStatus::ExceedsMax;
    return r;
}

// ---- 3. Hash map load-factor inversion & rounding ----

struct HashMapRule {
    uint32_t load_num = 1;            // e.g. 1 for half load, 3 for three-quarter load
    uint32_t load_den = 2;            // e.g. 2 for half load, 4 for three-quarter load
    uint32_t unavailable_slots = 0;   // e.g. 1 if slot 0 is a null/sentinel handle excluded from admissible count
    bool leave_one_empty = false;     // true if map caps at buckets - 1 instead of ratio
    bool request_is_half_buckets = true; // engine constructor allocates 2 * next_pow2(request) buckets (gradients/items/recipes)
};

// Admissible element count for a given physical bucket count (power of two).
inline constexpr bool admissible_from_buckets(uint64_t buckets, const HashMapRule& rule, uint64_t* out) noexcept {
    if (!out || buckets == 0) return false;
    uint64_t usable = 0;
    if (rule.leave_one_empty) {
        usable = buckets - 1;
    } else {
        if (rule.load_num == 0 || rule.load_den == 0 || rule.load_num > rule.load_den) return false;
        // Overflow-safe floor(buckets * load_num / load_den)
        const uint64_t q = buckets / rule.load_den;
        const uint64_t rem = buckets % rule.load_den;
        uint64_t part1 = 0, part2 = 0;
        if (!checked_mul(q, rule.load_num, &part1) || !checked_mul(rem, rule.load_num, &part2)) return false;
        if (!checked_add(part1, part2 / rule.load_den, &usable)) return false;
    }
    if (usable < rule.unavailable_slots) {
        *out = 0;
        return true;
    }
    *out = usable - rule.unavailable_slots;
    return true;
}

// Invert the load rule: smallest power-of-two physical bucket count whose admissible_from_buckets >= admissible_need.
inline constexpr bool buckets_for_admissible(uint64_t admissible_need, const HashMapRule& rule, uint64_t* out_buckets,
                                             uint64_t* out_request = nullptr) noexcept {
    if (!out_buckets) return false;
    uint64_t gross = 0;
    if (!checked_add(admissible_need, rule.unavailable_slots, &gross)) return false;
    uint64_t min_buckets = 0;
    if (rule.leave_one_empty) {
        if (!checked_add(gross, 1, &min_buckets)) return false;
    } else {
        if (rule.load_num == 0 || rule.load_den == 0 || rule.load_num > rule.load_den) return false;
        // Overflow-safe ceil(gross * load_den / load_num)
        const uint64_t q = gross / rule.load_num;
        const uint64_t rem = gross % rule.load_num;
        uint64_t p1 = 0, p2 = 0, ceil_rem = 0;
        if (!checked_mul(q, rule.load_den, &p1) || !checked_mul(rem, rule.load_den, &p2) ||
            !checked_ceil_div(p2, rule.load_num, &ceil_rem) || !checked_add(p1, ceil_rem, &min_buckets))
            return false;
    }
    if (min_buckets < 2) min_buckets = 2;
    uint64_t buckets = 0;
    if (!checked_next_pow2(min_buckets, &buckets)) return false;
    // Double-check round-trip invariant (guards rounding edge cases for small buckets).
    uint64_t check_adm = 0;
    while (!admissible_from_buckets(buckets, rule, &check_adm) || check_adm < admissible_need) {
        if (buckets > (uint64_t{1} << 62)) return false;
        buckets <<= 1;
    }
    *out_buckets = buckets;
    if (out_request) *out_request = rule.request_is_half_buckets ? (buckets / 2) : buckets;
    return true;
}

struct HashSizeResult {
    SizeStatus status = SizeStatus::Ok;
    uint64_t demand = 0;
    uint64_t admissible = 0;
    uint64_t buckets = 0;
    uint64_t request = 0;
    bool expanded = false;
    bool trimmed_headroom = false;
};

inline constexpr HashSizeResult compute_hash_size(uint64_t occupancy, uint64_t reserved, const SizePolicy& base_policy,
                                                  const HashMapRule& rule, uint64_t max_buckets = UINT64_MAX) noexcept {
    HashSizeResult out{};
    SizePolicy p = base_policy;
    p.pow2_result = false;  // hash bucket rounding handles power-of-two sizing
    // Cap admissible ceiling by max_buckets if tighter than max_representable.
    uint64_t max_from_buckets = UINT64_MAX;
    if (max_buckets < UINT64_MAX) {
        const uint64_t bcap = prev_pow2(max_buckets);
        if (bcap == 0 || !admissible_from_buckets(bcap, rule, &max_from_buckets)) {
            out.status = SizeStatus::ExceedsMax;
            return out;
        }
    }
    p.max_representable = std::min(p.max_representable, max_from_buckets);
    const SizeResult sr = compute_size(occupancy, reserved, p);
    out.status = sr.status;
    out.demand = sr.demand;
    out.trimmed_headroom = sr.trimmed_headroom;
    if (sr.status != SizeStatus::Ok || sr.capacity == 0) return out;

    uint64_t buckets = 0, request = 0, adm = 0;
    // The constructor rounds buckets after the load inversion. Its actual threshold must
    // respect the caller's ceiling too, even when the unrounded request fits.
    auto fits = [&](uint64_t need) {
        return buckets_for_admissible(need, rule, &buckets, &request) && buckets <= max_buckets &&
               admissible_from_buckets(buckets, rule, &adm) && adm <= p.max_representable;
    };
    if (!fits(sr.capacity)) {
        const uint64_t floor = std::max(p.current ? p.current : p.stock, p.floor ? p.floor : p.stock);
        if (!fits(std::max(sr.demand, floor))) {
            out.status = SizeStatus::ExceedsMax;
            return out;
        }
        out.trimmed_headroom = true;
    }
    const uint64_t baseline = p.current != 0 ? p.current : p.stock;
    out.admissible = adm;
    out.buckets = buckets;
    out.request = request;
    out.expanded = adm > baseline;
    return out;
}

// ---- 4. Ordered preflight + atomic rollback patch-group helper (modeled on vfx/expand.h) ----

struct PatchSite {
    const char* name = nullptr;
    uintptr_t address = 0;
    uint8_t width = 0;  // 1..16 bytes
    std::array<uint8_t, 16> original{};
    std::array<uint8_t, 16> replacement{};

    static PatchSite u32(const char* n, uintptr_t addr, uint32_t orig, uint32_t repl) noexcept {
        PatchSite s{};
        s.name = n;
        s.address = addr;
        s.width = 4;
        std::memcpy(s.original.data(), &orig, 4);
        std::memcpy(s.replacement.data(), &repl, 4);
        return s;
    }
    static PatchSite u64(const char* n, uintptr_t addr, uint64_t orig, uint64_t repl) noexcept {
        PatchSite s{};
        s.name = n;
        s.address = addr;
        s.width = 8;
        std::memcpy(s.original.data(), &orig, 8);
        std::memcpy(s.replacement.data(), &repl, 8);
        return s;
    }
    static PatchSite u8(const char* n, uintptr_t addr, uint8_t orig, uint8_t repl) noexcept {
        PatchSite s{};
        s.name = n;
        s.address = addr;
        s.width = 1;
        s.original[0] = orig;
        s.replacement[0] = repl;
        return s;
    }
    static PatchSite bytes(const char* n, uintptr_t addr, const void* orig, const void* repl, uint8_t w) noexcept {
        PatchSite s{};
        s.name = n;
        s.address = addr;
        s.width = orig && repl && w <= 16 ? w : 0;
        if (s.width && orig && repl) {
            std::memcpy(s.original.data(), orig, s.width);
            std::memcpy(s.replacement.data(), repl, s.width);
        }
        return s;
    }
};

// Abstract target for PatchGroup: implemented over kiln.internal.hooks patch_code/unpatch_code in services, or over
// an in-memory buffer in host tests. Every method returns false on failure.
class PatchTarget {
public:
    virtual bool read_bytes(uintptr_t address, void* out, size_t n) = 0;
    virtual bool apply_patch(uintptr_t address, const void* bytes, size_t n, KilnHandle* out_handle) = 0;
    virtual bool revert_patch(KilnHandle handle) = 0;
    // Last-resort direct restore if revert_patch failed; called ONLY when live bytes still equal our replacement.
    virtual bool fallback_restore(uintptr_t address, const void* bytes, size_t n) = 0;

protected:
    ~PatchTarget() = default;
};

enum class PatchStatus : uint8_t {
    Installed = 0,       // every site written and verified by read-back
    Late = 1,            // construction already started: nothing written
    InvalidSite = 2,     // null/empty sites, zero address, bad width, or overlapping ranges: nothing written
    ReadFailed = 3,      // preflight could not read a site: nothing written
    ForeignOrDiffers = 4,// preflight found bytes != original (another loader or drifted build): nothing written
    WriteFailed = 5,     // a write failed and every prior site was cleanly rolled back in reverse order
    RollbackFailed = 6,  // a write failed and rollback could not restore every site (do NOT resume constructor)
};

struct PatchResult {
    PatchStatus status = PatchStatus::Installed;
    size_t site_index = 0;
    const char* site_name = nullptr;
};

namespace detail {
inline bool site_holds(PatchTarget& target, const PatchSite& site, const std::array<uint8_t, 16>& want) noexcept {
    std::array<uint8_t, 16> live{};
    if (!site.address || !site.width || site.width > live.size()) return false;
    try {
        return target.read_bytes(site.address, live.data(), site.width) &&
               std::memcmp(live.data(), want.data(), site.width) == 0;
    } catch (...) {
        return false;
    }
}

// Restores one site ONLY if it still holds our bytes (original or replacement). Foreign concurrent bytes stay untouched.
inline bool undo_one_site(PatchTarget& target, const PatchSite& site, KilnHandle& handle) {
    // The target may restore its saved bytes unconditionally. Check before calling it.
    if (site_holds(target, site, site.original)) return true;
    if (!site_holds(target, site, site.replacement)) return false;
    if (handle != 0) {
        try {
            if (target.revert_patch(handle)) handle = 0;
        } catch (...) {
        }
    }
    if (site_holds(target, site, site.original)) return true;
    if (!site_holds(target, site, site.replacement)) return false;  // foreign edit: never overwrite
    try {
        target.fallback_restore(site.address, site.original.data(), site.width);
    } catch (...) {
    }
    return site_holds(target, site, site.original);
}

inline bool undo_sites_reverse(PatchTarget& target, const PatchSite* sites, size_t count, KilnHandle* handles) {
    for (size_t i = count; i-- > 0;)
        if (!undo_one_site(target, sites[i], handles[i])) return false;
    return true;
}

inline bool sites_overlap(const PatchSite& a, const PatchSite& b) noexcept {
    if (a.address > UINTPTR_MAX - a.width || b.address > UINTPTR_MAX - b.width) return true;
    const uintptr_t a_end = a.address + a.width;
    const uintptr_t b_end = b.address + b.width;
    return a.address < b_end && b.address < a_end;
}
}  // namespace detail

class PatchGroup {
public:
    // Preflights all sites before writing a single byte; writes in caller order (backing & readers before admitting
    // bound); verifies read-back; rolls back in reverse order on any error or exception.
    static PatchResult apply(PatchTarget& target, const PatchSite* sites, size_t count, KilnHandle* handles,
                             bool already_started) {
        if (already_started) return {PatchStatus::Late, 0, nullptr};
        if (!sites || !handles || count == 0) return {PatchStatus::InvalidSite, 0, nullptr};
        for (size_t i = 0; i < count; ++i) {
            if (!sites[i].address || sites[i].width == 0 || sites[i].width > 16 ||
                sites[i].address > UINTPTR_MAX - sites[i].width)
                return {PatchStatus::InvalidSite, i, sites[i].name};
            for (size_t j = 0; j < i; ++j)
                if (detail::sites_overlap(sites[i], sites[j])) return {PatchStatus::InvalidSite, i, sites[i].name};
        }
        // Phase 1: preflight every site before mutating anything.
        for (size_t i = 0; i < count; ++i) {
            std::array<uint8_t, 16> live{};
            try {
                if (!target.read_bytes(sites[i].address, live.data(), sites[i].width))
                    return {PatchStatus::ReadFailed, i, sites[i].name};
            } catch (...) {
                return {PatchStatus::ReadFailed, i, sites[i].name};
            }
            if (std::memcmp(live.data(), sites[i].original.data(), sites[i].width) != 0)
                return {PatchStatus::ForeignOrDiffers, i, sites[i].name};
        }
        // Phase 2: write in exact caller order; undo in reverse on any failure.
        for (size_t i = 0; i < count; ++i) {
            // The previous write may have changed a later site since the group preflight.
            if (!detail::site_holds(target, sites[i], sites[i].original)) {
                const bool undone = detail::undo_sites_reverse(target, sites, i, handles);
                return {undone ? PatchStatus::ForeignOrDiffers : PatchStatus::RollbackFailed, i, sites[i].name};
            }
            handles[i] = 0;
            bool ok = false;
            try {
                ok = target.apply_patch(sites[i].address, sites[i].replacement.data(), sites[i].width, &handles[i]) &&
                     detail::site_holds(target, sites[i], sites[i].replacement);
            } catch (...) {
                ok = false;
            }
            if (ok) continue;
            const bool undone = detail::undo_sites_reverse(target, sites, i + 1, handles);
            return {undone ? PatchStatus::WriteFailed : PatchStatus::RollbackFailed, i, sites[i].name};
        }
        for (size_t i = 0; i < count; ++i) {
            if (detail::site_holds(target, sites[i], sites[i].replacement)) continue;
            const bool undone = detail::undo_sites_reverse(target, sites, count, handles);
            return {undone ? PatchStatus::WriteFailed : PatchStatus::RollbackFailed, i, sites[i].name};
        }
        return {PatchStatus::Installed, count, nullptr};
    }

    // Restores all sites in reverse order, stopping at the first site that cannot be verified back to original
    // (never shrinks backing while a later reader/bound remains raised).
    static bool restore(PatchTarget& target, const PatchSite* sites, size_t count, KilnHandle* handles) {
        if (!sites || !handles || count == 0) return false;
        return detail::undo_sites_reverse(target, sites, count, handles);
    }

    // True if any site reads bytes different from its expected original (foreign loader or drifted image).
    static bool any_foreign(PatchTarget& target, const PatchSite* sites, size_t count) {
        if (!sites || count == 0) return false;
        for (size_t i = 0; i < count; ++i) {
            std::array<uint8_t, 16> live{};
            if (sites[i].address && sites[i].width > 0 && sites[i].width <= 16 &&
                target.read_bytes(sites[i].address, live.data(), sites[i].width) &&
                std::memcmp(live.data(), sites[i].original.data(), sites[i].width) != 0)
                return true;
        }
        return false;
    }
};

// ---- 5. Tagged small-array allocator conventions (summon_room_core.h & bounded_allocator.h) ----

enum class ArrayGrowDecision : uint8_t {
    Install = 0,      // inline buffer with no allocator: safe to install Kiln's tagged allocator
    KeepExisting = 1, // array already carries an allocator word: leave untouched
    ForeignHeap = 2,  // heap buffer without an allocator word: refuse (never free foreign storage)
    Invalid = 3,      // null or misaligned list/allocator
};

struct TaggedArray {
    // Bit 0 of the engine's allocator word indicates grow-enabled ownership.
    static constexpr uint64_t kGrowTag = 1u;

    static constexpr uint64_t tag_allocator(uintptr_t allocator_addr) noexcept {
        return (allocator_addr == 0 || (allocator_addr & kGrowTag) != 0) ? 0 : (static_cast<uint64_t>(allocator_addr) | kGrowTag);
    }

    static constexpr uintptr_t untag_allocator(uint64_t allocator_word) noexcept {
        return static_cast<uintptr_t>(allocator_word & ~kGrowTag);
    }

    // Conservative inline test: true if data is null, points at the object's inline storage, or capacity <= inline_room.
    // Never free storage for which this returns true.
    static constexpr bool is_inline_data(uintptr_t list_addr, uintptr_t data_ptr, size_t inline_offset,
                                         uint64_t capacity, uint64_t inline_room) noexcept {
        if (data_ptr == 0 || capacity <= inline_room) return true;
        if (list_addr != 0 && inline_offset <= UINTPTR_MAX - list_addr && data_ptr == list_addr + inline_offset)
            return true;
        return false;
    }

    static constexpr ArrayGrowDecision classify_grow(uintptr_t list_addr, uintptr_t data_ptr, size_t inline_offset,
                                                     uint64_t current_capacity, uint64_t inline_room,
                                                     uint64_t existing_alloc_word, uintptr_t new_allocator) noexcept {
        if (list_addr == 0 || (list_addr & 7u) != 0 || new_allocator == 0 || (new_allocator & 7u) != 0 ||
            inline_room == 0)
            return ArrayGrowDecision::Invalid;
        if (untag_allocator(existing_alloc_word) != 0) return ArrayGrowDecision::KeepExisting;
        const bool is_inline = is_inline_data(list_addr, data_ptr, inline_offset, current_capacity, inline_room);
        if (!is_inline) return ArrayGrowDecision::ForeignHeap;
        // Also reject non-null data_ptr that does not match inline_base when inline_offset is known (>0).
        if (data_ptr != 0 && inline_offset != 0 &&
            (inline_offset > UINTPTR_MAX - list_addr || data_ptr != list_addr + inline_offset))
            return ArrayGrowDecision::ForeignHeap;
        return ArrayGrowDecision::Install;
    }

    static constexpr bool should_free_heap(uintptr_t list_addr, uintptr_t data_ptr, size_t inline_offset,
                                           uint64_t capacity, uint64_t inline_room) noexcept {
        return !is_inline_data(list_addr, data_ptr, inline_offset, capacity, inline_room);
    }
};

// Trivially-destructible live-pointer tracker matching ui/bounded_allocator.h: prevents freeing inline, foreign, or
// already-freed buffers even across shutdown static teardown.
template <size_t MaxLive = 512, size_t TableSlots = 1024>
struct LiveBlockTracker {
    static_assert(MaxLive > 0 && is_power_of_two(TableSlots) && TableSlots >= MaxLive * 2,
                  "TableSlots must be a power of two >= 2 * MaxLive");
    std::atomic_flag lock{};
    size_t count = 0;
    size_t reserved = 0;
    uintptr_t slots[TableSlots]{};

    static size_t hash_key(uintptr_t key) noexcept {
        // Fibonacci multiplicative hash (not a game value).
        return static_cast<size_t>((key * 0x9e3779b97f4a7c15ull) >> 54) & (TableSlots - 1);
    }
    void acquire() noexcept {
        while (lock.test_and_set(std::memory_order_acquire)) {
        }
    }
    void release() noexcept { lock.clear(std::memory_order_release); }

    bool try_reserve() noexcept {
        acquire();
        const bool ok = (count + reserved) < MaxLive;
        if (ok) ++reserved;
        release();
        return ok;
    }
    void cancel_reserve() noexcept {
        acquire();
        if (reserved > 0) --reserved;
        release();
    }
    bool commit_insert(void* p) noexcept {
        const uintptr_t key = reinterpret_cast<uintptr_t>(p);
        acquire();
        if (reserved > 0) --reserved;
        if (!key || count >= MaxLive) {
            release();
            return false;
        }
        size_t idx = hash_key(key);
        for (;;) {
            const uintptr_t cur = slots[idx];
            if (cur == key) {
                release();
                return false;
            }
            if (cur == 0) {
                slots[idx] = key;
                ++count;
                release();
                return true;
            }
            idx = (idx + 1) & (TableSlots - 1);
        }
    }
    bool erase(void* p) noexcept {
        const uintptr_t key = reinterpret_cast<uintptr_t>(p);
        if (!key) return false;
        acquire();
        if (count == 0) {
            release();
            return false;
        }
        size_t idx = hash_key(key);
        for (;;) {
            const uintptr_t cur = slots[idx];
            if (cur == 0) {
                release();
                return false;
            }
            if (cur == key) {
                size_t hole = idx;
                size_t scan = hole;
                for (;;) {
                    scan = (scan + 1) & (TableSlots - 1);
                    const uintptr_t k = slots[scan];
                    if (k == 0) {
                        slots[hole] = 0;
                        break;
                    }
                    const size_t home = hash_key(k);
                    const size_t dist_hole = (hole - home) & (TableSlots - 1);
                    const size_t dist_scan = (scan - home) & (TableSlots - 1);
                    if (dist_hole < dist_scan) {
                        slots[hole] = k;
                        hole = scan;
                    }
                }
                --count;
                release();
                return true;
            }
            idx = (idx + 1) & (TableSlots - 1);
        }
    }
    bool contains(const void* p) noexcept {
        const uintptr_t key = reinterpret_cast<uintptr_t>(p);
        if (!key) return false;
        acquire();
        size_t idx = hash_key(key);
        bool found = false;
        for (;;) {
            const uintptr_t cur = slots[idx];
            if (cur == 0) break;
            if (cur == key) {
                found = true;
                break;
            }
            idx = (idx + 1) & (TableSlots - 1);
        }
        release();
        return found;
    }
    void reset() noexcept {
        acquire();
        count = 0;
        reserved = 0;
        std::memset(slots, 0, sizeof slots);
        release();
    }
};
static_assert(std::is_trivially_destructible_v<LiveBlockTracker<>>);

}  // namespace kiln::limits_util
