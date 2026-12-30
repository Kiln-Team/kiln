// SPDX-License-Identifier: MIT
// gate: binder vfx (checked sizing and ordered patch groups for VFX sound and curve tables and curve byte buffer; writes via kiln::limits_util::PatchGroup)
// gate: raw-function VFX sound and curve constructor sites in VfxCreateSystem (instruction immediates, not functions to call)
#include "effect_room.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <limits>
#include <map>
#include <set>

namespace kvx::effect_room {
namespace {

using namespace kiln::limits_util;

constexpr uint32_t kOaMantissaBits = 3u;
constexpr uint32_t kOaMantissaValue = 1u << kOaMantissaBits;  // 8
constexpr uint32_t kOaMantissaMask = kOaMantissaValue - 1u;   // 7

bool matches_bytes(Code& code, uintptr_t at, std::initializer_list<uint8_t> expected) {
    uint8_t buf[32]{};
    return expected.size() <= sizeof buf && code.read_bytes(at, buf, expected.size()) &&
           std::equal(expected.begin(), expected.end(), buf);
}

// A matching opcode alone says nothing about the target of a rel32 call.
// The two shared guards also depend on the exact return address.
bool calls_target(Code& code, uintptr_t ret, const char* target, const char* return_symbol = nullptr) {
    uintptr_t addr = 0, expected_ret = 0;
    int32_t displacement = 0;
    return (!return_symbol || (code.symbol(return_symbol, &expected_ret) && ret == expected_ret)) &&
           code.symbol(target, &addr) && addr && matches_bytes(code, ret - 5, {0xe8}) &&
           // kiln-game-value: not a game value: the 4-byte distance in front of a call's return address (x86-64)
           code.read_bytes(ret - 4, &displacement, sizeof displacement) && ret + displacement == addr;
}

PatchStatus map_patch_status(kiln::limits_util::PatchStatus st) noexcept {
    switch (st) {
        case kiln::limits_util::PatchStatus::Installed: return PatchStatus::Installed;
        case kiln::limits_util::PatchStatus::Late: return PatchStatus::Late;
        case kiln::limits_util::PatchStatus::ForeignOrDiffers: return PatchStatus::Foreign;
        case kiln::limits_util::PatchStatus::WriteFailed: return PatchStatus::WriteFailed;
        case kiln::limits_util::PatchStatus::RollbackFailed: return PatchStatus::RollbackFailed;
        default: return PatchStatus::Differs;
    }
}

bool resolve_sound_sites(Code& code, uint32_t target_sounds, std::array<PatchSite, 3>* out, const char** missing) {
    uintptr_t map_site = 0, rec_site = 0;
    if (!code.symbol("vfx/SoundMapRequestSite", &map_site) || !map_site) {
        if (missing) *missing = "vfx/SoundMapRequestSite";
        return false;
    }
    if (!code.symbol("vfx/SoundRecordsSite", &rec_site) || !rec_site) {
        if (missing) *missing = "vfx/SoundRecordsSite";
        return false;
    }
    // Check instruction opcodes and struct offsets before touching any immediate.
    // kiln-game-value: kept: constructor encodings checked on all 7 clients in effect_room_sigdb_test.py
    if (!matches_bytes(code, map_site - 10, {0x48, 0x8d, 0x8b, 0xd0, 0x10, 0x00, 0x00, 0x45, 0x33, 0xc9, 0x41, 0xb8}) ||
        !matches_bytes(code, map_site + 6, {0x48, 0x8b, 0xd6}) ||
        !calls_target(code, map_site + 14, "vfx/SoundMapCreate") ||
        !matches_bytes(code, rec_site, {0xba}) ||
        !matches_bytes(code, rec_site + 5, {0x4c, 0x89, 0xab, 0x38, 0x11, 0x00, 0x00, 0x41, 0xb8, 0x04, 0x00, 0x00, 0x00}) ||
        !matches_bytes(code, rec_site + 0x28, {0x48, 0x89, 0x83, 0x30, 0x11, 0x00, 0x00, 0x48, 0xc7, 0x83, 0x38, 0x11, 0x00, 0x00})) {
        if (missing) *missing = "sound constructor instructions";
        return false;
    }
    uint64_t rec_bytes64 = 0;
    uint32_t rec_bytes = 0;
    if (!checked_mul(uint64_t{target_sounds}, kSoundRecordStride, &rec_bytes64) ||
        !checked_narrow(rec_bytes64, &rec_bytes) || rec_bytes > static_cast<uint32_t>(INT32_MAX)) {
        if (missing) *missing = "sound record byte count";
        return false;
    }
    // Safe order: backing bytes -> record capacity -> map limit request LAST.
    (*out)[0] = PatchSite::u32("sound record alloc bytes", rec_site + kMovEdxImmOff, kStockSoundRecordBytes, rec_bytes);
    (*out)[1] = PatchSite::u32("sound record capacity", rec_site + kSoundRecCountImmOff, kStockSounds, target_sounds);
    (*out)[2] = PatchSite::u32("sound map limit request", map_site + kMovR8dImmOff, kStockSounds, target_sounds);
    return true;
}

// Resolves all 10 curve constructor sites in safe write order and checks instruction prefixes + unrolled 16-record witness.
// `all_sites` receives all 10 sites (for full preflight / foreign checks); `active_sites` receives only those where
// replacement != original so unchanged dimensions (e.g. bytes-only or count-only) do not write unchanged sites.
bool resolve_curve_sites(Code& code, uint32_t target_curves, uint32_t target_bytes,
                         std::array<PatchSite, kMaxCurvePatchSites>* all_sites, size_t* active_count,
                         std::array<PatchSite, kMaxCurvePatchSites>* active_sites, const char** missing) {
    uintptr_t map_site = 0, rec_site = 0, pend_fast = 0, pend_alloc = 0, gpu_site = 0, alloc_site = 0;
    if (!code.symbol("vfx/CurveMapRequestSite", &map_site) || !map_site) {
        if (missing) *missing = "vfx/CurveMapRequestSite";
        return false;
    }
    if (!code.symbol("vfx/CurveRecordsSite", &rec_site) || !rec_site) {
        if (missing) *missing = "vfx/CurveRecordsSite";
        return false;
    }
    if (!code.symbol("vfx/CurvePendingFastSite", &pend_fast) || !pend_fast) {
        if (missing) *missing = "vfx/CurvePendingFastSite";
        return false;
    }
    if (!code.symbol("vfx/CurvePendingAllocSite", &pend_alloc) || !pend_alloc) {
        if (missing) *missing = "vfx/CurvePendingAllocSite";
        return false;
    }
    if (!code.symbol("vfx/CurveGpuBytesSite", &gpu_site) || !gpu_site) {
        if (missing) *missing = "vfx/CurveGpuBytesSite";
        return false;
    }
    if (!code.symbol("vfx/CurveAllocSite", &alloc_site) || !alloc_site) {
        if (missing) *missing = "vfx/CurveAllocSite";
        return false;
    }
    // Check every instruction opcode, struct offset, and the unrolled 16-record init witness (record 0 and record 15).
    // kiln-game-value: kept: constructor encodings checked on all 7 clients in effect_room_sigdb_test.py
    if (!matches_bytes(code, map_site - 10, {0x48, 0x8d, 0x8b, 0x90, 0x0b, 0x00, 0x00, 0x45, 0x33, 0xc9, 0x41, 0xb8}) ||
        !matches_bytes(code, map_site + 6, {0x48, 0x8b, 0xd6}) ||
        !calls_target(code, map_site + 14, "vfx/CurveMapCreate") ||
        !matches_bytes(code, rec_site, {0xba}) ||
        !matches_bytes(code, rec_site + 5, {0x4c, 0x89, 0xab, 0xf8, 0x0b, 0x00, 0x00, 0x41, 0xb8, 0x08, 0x00, 0x00, 0x00}) ||
        !matches_bytes(code, rec_site + 0x28, {0x48, 0x89, 0x83, 0xf0, 0x0b, 0x00, 0x00, 0x33, 0xc9, 0x48, 0xc7, 0x83, 0xf8, 0x0b, 0x00, 0x00}) ||
        !matches_bytes(code, rec_site + 0x3c, {0x4c, 0x89, 0x68, 0x08, 0x48, 0x89, 0x48, 0x10, 0x4c, 0x89, 0x68, 0x18, 0x89, 0x48, 0x20}) ||
        !matches_bytes(code, rec_site + 0x1ad, {0x4c, 0x89, 0xa8, 0x60, 0x02, 0x00, 0x00, 0x48, 0x89, 0x88, 0x68, 0x02, 0x00, 0x00, 0x4c, 0x89, 0xa8, 0x70, 0x02, 0x00, 0x00}) ||
        !matches_bytes(code, rec_site + 0x1c2, {0x89, 0x88, 0x78, 0x02, 0x00, 0x00}) ||
        !matches_bytes(code, pend_fast, {0x48, 0x83, 0xf8}) ||
        !matches_bytes(code, pend_fast + 4, {0x75, 0x1b}) ||
        !matches_bytes(code, pend_alloc, {0xba}) ||
        !matches_bytes(code, pend_alloc + 0x46, {0x48, 0xc7, 0x83, 0x08, 0x0c, 0x00, 0x00}) ||
        !matches_bytes(code, pend_alloc + 0x51, {0x48, 0x81, 0x27}) ||
        !matches_bytes(code, gpu_site, {0x48, 0xc7, 0x44, 0x24, 0x78}) ||
        !matches_bytes(code, alloc_site - 7, {0x48, 0x8d, 0x8b, 0x38, 0x0c, 0x00, 0x00, 0x41, 0xb9}) ||
        !matches_bytes(code, alloc_site + 6, {0x41, 0xb8}) ||
        !calls_target(code, gpu_site + 0x43, "vfx/GpuBufferCreate", "vfx/CurveBufferReturn") ||
        !calls_target(code, alloc_site + 0x1e, "vfx/OffsetAllocatorInit", "vfx/CurveAllocatorReturn")) {
        if (missing) *missing = "curve constructor instructions";
        return false;
    }

    uint64_t rec_bytes64 = 0;
    uint32_t rec_bytes = 0;
    if (!checked_mul(uint64_t{target_curves}, kCurveRecordStride, &rec_bytes64) ||
        !checked_narrow(rec_bytes64, &rec_bytes) || rec_bytes > static_cast<uint32_t>(INT32_MAX)) {
        if (missing) *missing = "curve record byte count";
        return false;
    }
    const uint64_t pend_bytes64 = pending_bitset_bytes(target_curves);
    uint32_t pend_bytes = 0;
    if (!checked_narrow(pend_bytes64, &pend_bytes) || pend_bytes > static_cast<uint32_t>(INT32_MAX)) {
        if (missing) *missing = "curve pending byte count";
        return false;
    }
    const uint8_t fast_cmp_repl = target_curves > kStockCurves ? kForceCurvePendingSlowCmp : kStockCurvePendingFastCmp;
    const uint32_t pend_mask_repl = target_curves > kStockCurves ? 0xffffffffu : kStockCurvePendingMask;

    // Safe order: backing arrays -> fast-path guard -> counts & mask -> GPU buffer -> OffsetAllocator -> map request LAST.
    std::array<PatchSite, kMaxCurvePatchSites> all{{
        PatchSite::u32("curve record alloc bytes", rec_site + kMovEdxImmOff, kStockCurveRecordBytes, rec_bytes),
        PatchSite::u32("curve pending alloc bytes", pend_alloc + kMovEdxImmOff, kStockCurvePendingBytes, pend_bytes),
        PatchSite::u8("curve pending fast-path cmp", pend_fast + kCurvePendFastCmpImmOff, kStockCurvePendingFastCmp,
                      fast_cmp_repl),
        PatchSite::u32("curve record capacity", rec_site + kCurveRecCountImmOff, kStockCurves, target_curves),
        PatchSite::u32("curve pending bit count", pend_alloc + kCurvePendBitsImmOff, kStockCurves, target_curves),
        PatchSite::u32("curve pending tail mask", pend_alloc + kCurvePendMaskImmOff, kStockCurvePendingMask,
                       pend_mask_repl),
        PatchSite::u32("curve gpu buffer bytes", gpu_site + kCurveGpuBytesImmOff, kStockCurveBytes, target_bytes),
        PatchSite::u32("curve allocator blocks", alloc_site + kMovR9dImmOff, kStockCurves, target_curves),
        PatchSite::u32("curve allocator bytes", alloc_site + kCurveAllocBytesImmOff, kStockCurveBytes, target_bytes),
        PatchSite::u32("curve map limit request", map_site + kMovR8dImmOff, kStockCurves, target_curves),
    }};
    if (all_sites) *all_sites = all;
    if (active_sites && active_count) {
        size_t n = 0;
        for (const PatchSite& s : all) {
            if (std::memcmp(s.original.data(), s.replacement.data(), s.width) != 0) {
                (*active_sites)[n++] = s;
            }
        }
        *active_count = n;
    }
    return true;
}

}  // namespace

// ---- 1. Exact OffsetAllocator minifloat accounting ----

uint32_t oa_uint_to_float_round_up(uint32_t size) noexcept {
    if (size < kOaMantissaValue) return size;
    const uint32_t msb = 31u - static_cast<uint32_t>(std::countl_zero(size));
    const uint32_t exp = msb - kOaMantissaBits;
    uint32_t mantissa = (size >> exp) & kOaMantissaMask;
    const uint32_t low_mask = (1u << exp) - 1u;
    uint32_t out_exp = exp + 1u;
    if ((size & low_mask) != 0u) {
        ++mantissa;
        if (mantissa == kOaMantissaValue) {
            mantissa = 0u;
            ++out_exp;
        }
    }
    return (out_exp << kOaMantissaBits) | mantissa;
}

uint32_t oa_uint_to_float_round_down(uint32_t size) noexcept {
    if (size < kOaMantissaValue) return size;
    const uint32_t msb = 31u - static_cast<uint32_t>(std::countl_zero(size));
    const uint32_t exp = msb - kOaMantissaBits;
    const uint32_t mantissa = (size >> exp) & kOaMantissaMask;
    return ((exp + 1u) << kOaMantissaBits) | mantissa;
}

uint32_t oa_float_to_uint(uint32_t f) noexcept {
    if (f < kOaMantissaValue) return f;
    const uint32_t exp = (f >> kOaMantissaBits) - 1u;
    const uint32_t mantissa = (f & kOaMantissaMask) | kOaMantissaValue;
    if (exp >= 29u) return UINT32_MAX;
    return mantissa << exp;
}

uint32_t oa_alloc_slack(uint32_t size) noexcept {
    if (size == 0u) return 0u;
    const uint32_t rounded = oa_float_to_uint(oa_uint_to_float_round_up(size));
    return rounded > size ? (rounded - size) : 0u;
}

bool oa_fits_any_order(uint64_t capacity_bytes, const std::vector<uint32_t>& curve_sizes) noexcept {
    uint64_t sum = 0;
    uint32_t max_slack = 0;
    for (uint32_t sz : curve_sizes) {
        if (!checked_add(sum, sz, &sum)) return false;
        max_slack = std::max(max_slack, oa_alloc_slack(sz));
    }
    uint64_t needed = 0;
    return oa_min_buffer_bytes(sum, max_slack, &needed) && needed <= capacity_bytes;
}

bool oa_min_buffer_bytes(uint64_t total_bytes, uint32_t max_slack, uint64_t* out_min_bytes) noexcept {
    return checked_add(total_bytes, uint64_t{max_slack}, out_min_bytes);
}

uint64_t device_max_curve_bytes(uint64_t vram_bytes) noexcept {
    if (vram_bytes == 0) return kMaxCurveBytes;
    const uint64_t share = checked_align_down(vram_bytes / 4, kCurveBytesQuantum);
    if (share < kStockCurveBytes) return kStockCurveBytes;
    return std::min<uint64_t>(share, kMaxCurveBytes);
}

// ---- 2. Width, pending bitset, and curve-record helpers ----

bool curve_offset_fits(uint64_t capacity_bytes, uint64_t byte_offset, uint64_t size_bytes) noexcept {
    if (capacity_bytes < kStockCurveBytes || capacity_bytes > kMaxCurveBytes) return false;
    if ((byte_offset % kCurveSampleBytes) != 0 || (size_bytes % kCurveSampleBytes) != 0) return false;
    uint64_t end = 0;
    if (!checked_add(byte_offset, size_bytes, &end) || end > capacity_bytes || end > UINT32_MAX) return false;
    if ((byte_offset >> 2) > UINT32_MAX || (size_bytes >> 2) > UINT32_MAX) return false;
    return true;
}

bool sound_index_fits(uint32_t capacity, uint32_t index) noexcept {
    return capacity >= kStockSounds && capacity <= kMaxSounds && index < capacity;
}

uint64_t pending_bitset_words(uint32_t bit_count) noexcept {
    return bit_count == 0 ? 0 : (uint64_t{bit_count} + 63u) / 64u;
}

uint64_t pending_bitset_bytes(uint32_t bit_count) noexcept {
    return pending_bitset_words(bit_count) * 8u;
}

uint64_t pending_last_word_mask(uint32_t bit_count) noexcept {
    if (bit_count == 0) return 0ull;
    const uint32_t rem = bit_count & 63u;
    return rem == 0 ? ~0ull : ((uint64_t{1} << rem) - 1ull);
}

bool init_extra_curve_records(Code& code, uintptr_t records_ptr, uint32_t total_curves) {
    if (total_curves <= kStockCurves) return true;
    if (!records_ptr || total_curves > kMaxCurves) return false;
    constexpr uint32_t kChunkRecords = 64u;
    constexpr size_t kChunkBytes = kChunkRecords * kCurveRecordStride;
    static const std::array<uint8_t, kChunkBytes> kZeros{};

    uint32_t idx = kStockCurves;
    while (idx < total_curves) {
        const uint32_t take = std::min<uint32_t>(kChunkRecords, total_curves - idx);
        const size_t bytes = static_cast<size_t>(take) * kCurveRecordStride;
        const uintptr_t dst = records_ptr + static_cast<uintptr_t>(idx) * kCurveRecordStride;
        if (!code.write_memory(dst, kZeros.data(), bytes)) return false;
        idx += take;
    }
    return true;
}

bool zero_pending_bitset(Code& code, uintptr_t pending_words_ptr, uint32_t bit_count) {
    if (bit_count == 0) return true;
    if (!pending_words_ptr || bit_count > kMaxCurves) return false;
    const uint64_t total_bytes = pending_bitset_bytes(bit_count);
    constexpr size_t kChunkBytes = 1024u;
    static const std::array<uint8_t, kChunkBytes> kZeros{};

    uint64_t off = 0;
    while (off < total_bytes) {
        const size_t take = static_cast<size_t>(std::min<uint64_t>(kChunkBytes, total_bytes - off));
        if (!code.write_memory(pending_words_ptr + static_cast<uintptr_t>(off), kZeros.data(), take)) return false;
        off += take;
    }
    return true;
}

// ---- 3. Separate sizing planners ----

SoundPlanResult plan_sounds(const SoundPlanInput& in) noexcept {
    SoundPlanResult r{};
    if (in.stock != kStockSounds) {
        r.status = PlanStatus::InvalidStock;
        return r;
    }
    uint32_t eff_max = kMaxSounds;
    if (in.max_override > 0) eff_max = std::min(eff_max, in.max_override);
    r.eff_max = eff_max;

    if (!in.archive_known) {
        if (in.mod_added_sounds == 0) {
            r.status = PlanStatus::Stock;
            r.capacity = kStockSounds;
            return r;
        }
        r.status = PlanStatus::UnknownArchive;
        r.capacity = kStockSounds;
        return r;
    }

    if (!checked_add(uint64_t{in.game_sounds}, uint64_t{in.mod_added_sounds}, &r.demand)) {
        r.status = PlanStatus::Overflow;
        r.capacity = kStockSounds;
        return r;
    }

    // Clean or fitting stock: zero patches, zero hooks.
    if (r.demand <= kStockSounds) {
        r.status = PlanStatus::Stock;
        r.capacity = kStockSounds;
        r.expanded = false;
        return r;
    }

    if (in.foreign) {
        r.status = PlanStatus::Foreign;
        r.capacity = kStockSounds;
        return r;
    }
    if (!in.qualified) {
        r.status = PlanStatus::Unqualified;
        r.capacity = kStockSounds;
        return r;
    }
    if (eff_max < kStockSounds || r.demand > eff_max) {
        r.status = PlanStatus::ExceedsMax;
        r.capacity = kStockSounds;
        return r;
    }

    SizePolicy pol{};
    pol.stock = kStockSounds;
    pol.floor = kStockSounds;
    pol.max_representable = eff_max;
    pol.quantum = 1u;
    pol.changed = true;
    const SizeResult sr = compute_size(r.demand, 0u, pol);
    if (sr.status == SizeStatus::Overflow) {
        r.status = PlanStatus::Overflow;
        r.capacity = kStockSounds;
        return r;
    }
    uint32_t target = 0;
    if (sr.status != SizeStatus::Ok || !checked_narrow(sr.capacity, &target) || target > eff_max) {
        r.status = PlanStatus::ExceedsMax;
        r.capacity = kStockSounds;
        return r;
    }
    r.status = sr.expanded ? PlanStatus::Expand : PlanStatus::Stock;
    r.capacity = target;
    r.expanded = sr.expanded;
    r.trimmed_headroom = sr.trimmed_headroom;
    return r;
}

CurvePlanResult plan_curves(const CurvePlanInput& in) noexcept {
    CurvePlanResult r{};
    if (in.stock_curves != kStockCurves || in.stock_bytes != kStockCurveBytes) {
        r.status = r.curves_status = r.bytes_status = PlanStatus::InvalidStock;
        return r;
    }

    uint32_t eff_max_c = kMaxCurves;
    if (in.max_curves_override > 0) eff_max_c = std::min(eff_max_c, in.max_curves_override);
    r.eff_max_curves = eff_max_c;

    uint64_t eff_max_b = device_max_curve_bytes(in.device_vram_bytes);
    if (in.max_bytes_override > 0) {
        const uint64_t aligned = checked_align_down(in.max_bytes_override, kCurveBytesQuantum);
        eff_max_b = std::min<uint64_t>(eff_max_b, aligned);
    }
    eff_max_b = std::min<uint64_t>(eff_max_b, kMaxCurveBytes);
    r.eff_max_bytes = eff_max_b;

    // ---- Dimension 1: vfx.curves (slots) ----
    if (!in.curves_archive_known) {
        r.curves_status = in.mod_added_curves == 0 ? PlanStatus::Stock : PlanStatus::UnknownArchive;
    } else if (!checked_add(uint64_t{in.game_curves}, uint64_t{in.mod_added_curves}, &r.curves_demand)) {
        r.curves_status = PlanStatus::Overflow;
    } else if (r.curves_demand <= kStockCurves) {
        r.curves_status = PlanStatus::Stock;
        r.curves_capacity = kStockCurves;
    } else if (in.foreign) {
        r.curves_status = PlanStatus::Foreign;
    } else if (!in.qualified) {
        r.curves_status = PlanStatus::Unqualified;
    } else if (eff_max_c < kStockCurves || r.curves_demand > eff_max_c) {
        r.curves_status = PlanStatus::ExceedsMax;
    } else {
        SizePolicy pol{};
        pol.stock = kStockCurves;
        pol.floor = kStockCurves;
        pol.max_representable = eff_max_c;
        pol.quantum = 1u;
        pol.changed = true;
        const SizeResult sr = compute_size(r.curves_demand, 0u, pol);
        uint32_t target = 0;
        if (sr.status == SizeStatus::Overflow) {
            r.curves_status = PlanStatus::Overflow;
        } else if (sr.status != SizeStatus::Ok || !checked_narrow(sr.capacity, &target) || target > eff_max_c) {
            r.curves_status = PlanStatus::ExceedsMax;
        } else {
            r.curves_status = sr.expanded ? PlanStatus::Expand : PlanStatus::Stock;
            r.curves_capacity = target;
            r.curves_expanded = sr.expanded;
            r.curves_trimmed = sr.trimmed_headroom;
        }
    }

    // ---- Dimension 2: vfx.curve.bytes (GPU curve data heap + OffsetAllocator slack) ----
    uint64_t raw_bytes = 0;
    if (!in.bytes_archive_known) {
        r.bytes_status = in.mod_added_bytes == 0 ? PlanStatus::Stock : PlanStatus::UnknownArchive;
    } else if (!checked_add(in.game_bytes, in.mod_added_bytes, &raw_bytes) ||
               !oa_min_buffer_bytes(raw_bytes, in.max_curve_slack, &r.bytes_demand)) {
        r.bytes_status = PlanStatus::Overflow;
    } else if (r.bytes_demand <= kStockCurveBytes) {
        r.bytes_status = PlanStatus::Stock;
        r.bytes_capacity = kStockCurveBytes;
    } else if (in.foreign) {
        r.bytes_status = PlanStatus::Foreign;
    } else if (!in.qualified) {
        r.bytes_status = PlanStatus::Unqualified;
    } else if (eff_max_b < kStockCurveBytes || r.bytes_demand > eff_max_b) {
        r.bytes_status = PlanStatus::ExceedsMax;
    } else {
        SizePolicy pol{};
        pol.stock = kStockCurveBytes;
        pol.floor = kStockCurveBytes;
        pol.max_representable = eff_max_b;
        pol.quantum = kCurveBytesQuantum;
        pol.added_bytes = in.mod_added_bytes;
        pol.changed = true;
        pol.byte_heap_margin = true;
        const SizeResult sr = compute_size(raw_bytes, uint64_t{in.max_curve_slack}, pol);
        uint32_t target = 0;
        if (sr.status == SizeStatus::Overflow) {
            r.bytes_status = PlanStatus::Overflow;
        } else if (sr.status != SizeStatus::Ok || !checked_narrow(sr.capacity, &target) || target > eff_max_b ||
                   (target % kCurveBytesQuantum) != 0) {
            r.bytes_status = PlanStatus::ExceedsMax;
        } else {
            r.bytes_status = sr.expanded ? PlanStatus::Expand : PlanStatus::Stock;
            r.bytes_capacity = target;
            r.bytes_expanded = sr.expanded;
            r.bytes_trimmed = sr.trimmed_headroom;
        }
    }

    // Overall status: any refusal fails the curve plan; otherwise Expand if either grew, else Stock.
    if (r.curves_status != PlanStatus::Stock && r.curves_status != PlanStatus::Expand) {
        r.status = r.curves_status;
    } else if (r.bytes_status != PlanStatus::Stock && r.bytes_status != PlanStatus::Expand) {
        r.status = r.bytes_status;
    } else if (r.curves_expanded || r.bytes_expanded) {
        r.status = PlanStatus::Expand;
    } else {
        r.status = PlanStatus::Stock;
    }
    return r;
}

// ---- 4. Checked patch groups ----

PatchOutcome apply_sound_group(Code& code, uint32_t target_sounds, bool already_started, SoundHandles& handles) {
    if (already_started) return {PatchStatus::Late, "resources already started", 0};
    if (target_sounds <= kStockSounds || target_sounds > kMaxSounds) {
        return {PatchStatus::InvalidTarget, "target sound count", 0};
    }
    int64_t map_req = 0, rec_bytes = 0, rec_count = 0;
    if (!code.constant("vfx/sound.map_request", &map_req) || map_req != static_cast<int64_t>(kStockSounds)) {
        return {PatchStatus::Differs, "vfx/sound.map_request", 0};
    }
    if (!code.constant("vfx/sound.record_bytes", &rec_bytes) ||
        rec_bytes != static_cast<int64_t>(kStockSoundRecordBytes)) {
        return {PatchStatus::Differs, "vfx/sound.record_bytes", 0};
    }
    if (!code.constant("vfx/sound.record_count", &rec_count) || rec_count != static_cast<int64_t>(kStockSounds)) {
        return {PatchStatus::Differs, "vfx/sound.record_count", 0};
    }
    std::array<PatchSite, 3> sites{};
    const char* missing = nullptr;
    if (!resolve_sound_sites(code, target_sounds, &sites, &missing)) {
        return {PatchStatus::Differs, missing, 0};
    }
    const PatchResult pr = PatchGroup::apply(code, sites.data(), sites.size(), handles.data(), already_started);
    return {map_patch_status(pr.status), pr.site_name, sites.size()};
}

bool restore_sound_group(Code& code, uint32_t target_sounds, SoundHandles& handles) {
    std::array<PatchSite, 3> sites{};
    if (!resolve_sound_sites(code, target_sounds, &sites, nullptr)) return false;
    return PatchGroup::restore(code, sites.data(), sites.size(), handles.data());
}

bool sound_group_foreign(Code& code) {
    std::array<PatchSite, 3> sites{};
    if (!resolve_sound_sites(code, kStockSounds, &sites, nullptr)) return true;
    return PatchGroup::any_foreign(code, sites.data(), sites.size());
}

PatchOutcome apply_curve_group(Code& code, uint32_t target_curves, uint32_t target_bytes, bool already_started,
                               CurveHandles& handles) {
    if (already_started) return {PatchStatus::Late, "resources already started", 0};
    if (target_curves < kStockCurves || target_curves > kMaxCurves || target_bytes < kStockCurveBytes ||
        target_bytes > kMaxCurveBytes || (target_bytes % kCurveBytesQuantum) != 0 ||
        (target_curves == kStockCurves && target_bytes == kStockCurveBytes)) {
        return {PatchStatus::InvalidTarget, "target curve count/bytes", 0};
    }

    const std::pair<const char*, int64_t> want_consts[] = {
        {"vfx/curve.map_request", kStockCurves},
        {"vfx/curve.record_bytes", kStockCurveRecordBytes},
        {"vfx/curve.record_count", kStockCurves},
        {"vfx/curve.pending_bytes", kStockCurvePendingBytes},
        {"vfx/curve.pending_bits", kStockCurves},
        {"vfx/curve.pending_mask", kStockCurvePendingMask},
        {"vfx/curve.gpu_bytes", kStockCurveBytes},
        {"vfx/curve.alloc_bytes", kStockCurveBytes},
        {"vfx/curve.alloc_blocks", kStockCurves},
    };
    for (const auto& [name, want] : want_consts) {
        int64_t v = 0;
        if (!code.constant(name, &v) || v != want) return {PatchStatus::Differs, name, 0};
    }

    std::array<PatchSite, kMaxCurvePatchSites> all_sites{};
    std::array<PatchSite, kMaxCurvePatchSites> active_sites{};
    size_t active_n = 0;
    const char* missing = nullptr;
    if (!resolve_curve_sites(code, target_curves, target_bytes, &all_sites, &active_n, &active_sites, &missing)) {
        return {PatchStatus::Differs, missing, 0};
    }
    if (active_n == 0) return {PatchStatus::InvalidTarget, "no curve sites changed", 0};

    // Preflight ALL 10 sites against stock before writing anything, so a foreign edit on even an unchanged site blocks patching!
    if (PatchGroup::any_foreign(code, all_sites.data(), all_sites.size())) {
        return {PatchStatus::Foreign, "foreign curve constructor bytes", 0};
    }

    const PatchResult pr = PatchGroup::apply(code, active_sites.data(), active_n, handles.data(), already_started);
    return {map_patch_status(pr.status), pr.site_name, active_n};
}

bool restore_curve_group(Code& code, uint32_t target_curves, uint32_t target_bytes, CurveHandles& handles) {
    std::array<PatchSite, kMaxCurvePatchSites> active_sites{};
    size_t active_n = 0;
    if (!resolve_curve_sites(code, target_curves, target_bytes, nullptr, &active_n, &active_sites, nullptr) ||
        active_n == 0) {
        return false;
    }
    return PatchGroup::restore(code, active_sites.data(), active_n, handles.data());
}

bool curve_group_foreign(Code& code) {
    std::array<PatchSite, kMaxCurvePatchSites> all_sites{};
    if (!resolve_curve_sites(code, kStockCurves, kStockCurveBytes, &all_sites, nullptr, nullptr, nullptr)) return true;
    return PatchGroup::any_foreign(code, all_sites.data(), all_sites.size());
}

// ---- 5. Live renderer verification ----

bool read_sound_live_offsets(Code& code, SoundLiveOffsets* out) {
    if (!out) return false;
    SoundLiveOffsets o{};
    if (!code.constant("caps/vfx.init_state", &o.init_state) ||
        !code.constant("vfx/sys.sound_map", &o.sound_map) ||
        !code.constant("vfx/sys.sound_records", &o.sound_records) ||
        !code.constant("vfx/sys.sound_count", &o.sound_count)) {
        return false;
    }
    for (int64_t v : {o.init_state, o.sound_map, o.sound_records, o.sound_count}) {
        if (v <= 0 || v > 0x100000) return false;
    }
    *out = o;
    return true;
}

LiveSoundSystem read_live_sounds(Code& code, uintptr_t sys, const SoundLiveOffsets& off) {
    LiveSoundSystem s{};
    if (!sys) return s;
    const uintptr_t map = sys + static_cast<uintptr_t>(off.sound_map);
    if (!code.read_bytes(map + kMapBitsOff, &s.map_bits, sizeof s.map_bits) ||
        !code.read_bytes(map + kMapBucketsOff, &s.map_buckets, sizeof s.map_buckets) ||
        !code.read_bytes(map + kMapKeysOff, &s.map_keys, sizeof s.map_keys) ||
        !code.read_bytes(map + kMapValsOff, &s.map_vals, sizeof s.map_vals) ||
        !code.read_bytes(map + kMapLimitOff, &s.map_limit, sizeof s.map_limit) ||
        !code.read_bytes(map + kMapCountOff, &s.map_count, sizeof s.map_count) ||
        !code.read_bytes(sys + static_cast<uintptr_t>(off.sound_records), &s.records_ptr, sizeof s.records_ptr) ||
        !code.read_bytes(sys + static_cast<uintptr_t>(off.sound_count), &s.records_cap, sizeof s.records_cap)) {
        return LiveSoundSystem{};
    }
    s.readable = true;
    return s;
}

uint32_t verified_live_sounds(const LiveSoundSystem& live) noexcept {
    if (!live.readable || !live.map_bits || !live.map_keys || !live.map_vals || !live.records_ptr ||
        !is_power_of_two(live.map_buckets) || live.map_buckets < 2 || live.map_limit < kStockSounds ||
        live.records_cap < kStockSounds) {
        return 0;
    }
    const uint64_t cap = std::min<uint64_t>({live.map_limit, live.records_cap, live.map_buckets - 1u, kMaxSounds});
    return cap >= kStockSounds ? static_cast<uint32_t>(cap) : 0u;
}

bool read_curve_live_offsets(Code& code, CurveLiveOffsets* out) {
    if (!out) return false;
    CurveLiveOffsets o{};
    if (!code.constant("caps/vfx.init_state", &o.init_state) ||
        !code.constant("vfx/sys.curve_map", &o.curve_map) ||
        !code.constant("vfx/sys.curve_records", &o.curve_records) ||
        !code.constant("vfx/sys.curve_count", &o.curve_count) ||
        !code.constant("vfx/sys.curve_pending", &o.curve_pending) ||
        !code.constant("vfx/sys.curve_pending_bits", &o.curve_pending_bits) ||
        !code.constant("vfx/sys.curve_buf", &o.curve_buf) ||
        !code.constant("vfx/sys.curve_alloc", &o.curve_alloc)) {
        return false;
    }
    for (int64_t v : {o.init_state, o.curve_map, o.curve_records, o.curve_count, o.curve_pending,
                      o.curve_pending_bits, o.curve_buf, o.curve_alloc}) {
        if (v <= 0 || v > 0x100000) return false;
    }
    *out = o;
    return true;
}

LiveCurveSystem read_live_curves(Code& code, uintptr_t sys, const CurveLiveOffsets& off) {
    LiveCurveSystem s{};
    if (!sys) return s;
    const uintptr_t map = sys + static_cast<uintptr_t>(off.curve_map);
    const uintptr_t alloc = sys + static_cast<uintptr_t>(off.curve_alloc);
    if (!code.read_bytes(map + kMapBitsOff, &s.map_bits, sizeof s.map_bits) ||
        !code.read_bytes(map + kMapBucketsOff, &s.map_buckets, sizeof s.map_buckets) ||
        !code.read_bytes(map + kMapKeysOff, &s.map_keys, sizeof s.map_keys) ||
        !code.read_bytes(map + kMapValsOff, &s.map_vals, sizeof s.map_vals) ||
        !code.read_bytes(map + kMapLimitOff, &s.map_limit, sizeof s.map_limit) ||
        !code.read_bytes(map + kMapCountOff, &s.map_count, sizeof s.map_count) ||
        !code.read_bytes(sys + static_cast<uintptr_t>(off.curve_records), &s.records_ptr, sizeof s.records_ptr) ||
        !code.read_bytes(sys + static_cast<uintptr_t>(off.curve_count), &s.records_cap, sizeof s.records_cap) ||
        !code.read_bytes(sys + static_cast<uintptr_t>(off.curve_pending), &s.pending_words, sizeof s.pending_words) ||
        !code.read_bytes(sys + static_cast<uintptr_t>(off.curve_pending_bits), &s.pending_bits, sizeof s.pending_bits) ||
        !code.read_bytes(sys + static_cast<uintptr_t>(off.curve_buf), &s.gpu_buf, sizeof s.gpu_buf) ||
        !code.read_bytes(alloc + kOaSizeOff, &s.alloc_size, sizeof s.alloc_size) ||
        !code.read_bytes(alloc + kOaMaxNodesOff, &s.alloc_max_nodes, sizeof s.alloc_max_nodes) ||
        !code.read_bytes(alloc + kOaNodesPtrOff, &s.alloc_nodes_ptr, sizeof s.alloc_nodes_ptr) ||
        !code.read_bytes(alloc + kOaNodesCountOff, &s.alloc_nodes_count, sizeof s.alloc_nodes_count) ||
        !code.read_bytes(alloc + kOaUsedBitsPtrOff, &s.alloc_used_bits_ptr, sizeof s.alloc_used_bits_ptr) ||
        !code.read_bytes(alloc + kOaUsedBitsCountOff, &s.alloc_used_bits_count, sizeof s.alloc_used_bits_count) ||
        !code.read_bytes(alloc + kOaFreeNodesPtrOff, &s.alloc_free_nodes_ptr, sizeof s.alloc_free_nodes_ptr) ||
        !code.read_bytes(alloc + kOaFreeNodesCountOff, &s.alloc_free_nodes_count, sizeof s.alloc_free_nodes_count)) {
        return LiveCurveSystem{};
    }
    s.readable = true;
    return s;
}

uint32_t verified_live_curves(const LiveCurveSystem& live, uint32_t records_inited) noexcept {
    if (!live.readable || !live.map_bits || !live.map_keys || !live.map_vals || !live.records_ptr ||
        !live.pending_words || !is_power_of_two(live.map_buckets) || live.map_buckets < 2 ||
        live.map_limit < kStockCurves || live.records_cap < kStockCurves || live.pending_bits < kStockCurves ||
        live.alloc_max_nodes < kStockCurves + 2u || !live.alloc_nodes_ptr || !live.alloc_used_bits_ptr ||
        !live.alloc_free_nodes_ptr || live.alloc_nodes_count < live.alloc_max_nodes ||
        live.alloc_used_bits_count < live.alloc_max_nodes || live.alloc_free_nodes_count < live.alloc_max_nodes) {
        return 0;
    }
    const uint64_t alloc_blocks = live.alloc_max_nodes - 2u;
    const uint64_t inited_bound = std::max<uint64_t>(kStockCurves, records_inited);
    const uint64_t cap = std::min<uint64_t>(
        {live.map_limit, live.records_cap, live.pending_bits, live.map_buckets - 1u, alloc_blocks, inited_bound,
         kMaxCurves});
    return cap >= kStockCurves ? static_cast<uint32_t>(cap) : 0u;
}

uint32_t verified_live_curve_bytes(const LiveCurveSystem& live, uint32_t gpu_created_bytes) noexcept {
    if (!live.readable || !live.gpu_buf || !gpu_created_bytes || live.alloc_size < kStockCurveBytes ||
        gpu_created_bytes < kStockCurveBytes || live.alloc_max_nodes < kStockCurves + 2u ||
        !live.alloc_nodes_ptr || !live.alloc_used_bits_ptr || !live.alloc_free_nodes_ptr ||
        live.alloc_nodes_count < live.alloc_max_nodes || live.alloc_used_bits_count < live.alloc_max_nodes ||
        live.alloc_free_nodes_count < live.alloc_max_nodes) {
        return 0;
    }
    return std::min({live.alloc_size, gpu_created_bytes, kMaxCurveBytes});
}

// ---- 6. Late definition admission & retraction planners ----

LateSoundDecision admit_late_sounds(const LateSoundInput& in) noexcept {
    LateSoundDecision d{};
    uint64_t room = 0;
    if (checked_room(in.committed_capacity, in.game_sounds, in.committed_mod_sounds, 0u, &room)) {
        d.committed_room = static_cast<uint32_t>(std::min<uint64_t>(room, UINT32_MAX));
    }
    if (in.candidate_added_sounds <= d.committed_room) {
        d.status = LateStatus::FitsCommitted;
        d.next_start_capacity = std::min(in.committed_capacity, kMaxSounds);
        return d;
    }
    d.missing_sounds = in.candidate_added_sounds - d.committed_room;

    uint64_t total_mod = 0;
    if (!checked_add(uint64_t{in.committed_mod_sounds}, uint64_t{in.candidate_added_sounds}, &total_mod) ||
        total_mod > kMaxSounds) {
        d.status = LateStatus::Refused;
        return d;
    }
    SoundPlanInput pi{};
    pi.game_sounds = in.game_sounds;
    pi.mod_added_sounds = static_cast<uint32_t>(total_mod);
    pi.max_override = in.max_next_start;
    pi.archive_known = in.archive_known;
    pi.qualified = in.next_start_growable;
    const SoundPlanResult pr = plan_sounds(pi);
    if (in.allow_next_start && (pr.status == PlanStatus::Expand || pr.status == PlanStatus::Stock)) {
        d.status = LateStatus::WaitForNextStart;
        d.next_start_capacity = pr.capacity;
        return d;
    }
    d.status = LateStatus::Refused;
    d.next_start_capacity = std::min(in.committed_capacity, kMaxSounds);
    return d;
}

LateCurveDecision admit_late_curves(const LateCurveInput& in) noexcept {
    LateCurveDecision d{};
    uint64_t c_room = 0, b_room = 0;
    if (checked_room(in.committed_curves, in.game_curves, in.committed_mod_curves, 0u, &c_room)) {
        d.committed_curve_room = static_cast<uint32_t>(std::min<uint64_t>(c_room, UINT32_MAX));
    }
    if (checked_room(in.committed_bytes, in.game_bytes, in.committed_mod_bytes, in.max_curve_slack, &b_room)) {
        d.committed_byte_room = b_room;
    }
    const bool curves_fit = in.candidate_added_curves <= d.committed_curve_room;
    const bool bytes_fit = in.candidate_added_bytes <= d.committed_byte_room;
    if (curves_fit && bytes_fit) {
        d.status = LateStatus::FitsCommitted;
        d.next_start_curves = std::min(in.committed_curves, kMaxCurves);
        d.next_start_bytes = static_cast<uint32_t>(std::min<uint64_t>(in.committed_bytes, kMaxCurveBytes));
        return d;
    }
    if (!curves_fit) d.missing_curves = in.candidate_added_curves - d.committed_curve_room;
    if (!bytes_fit) d.missing_bytes = in.candidate_added_bytes - d.committed_byte_room;

    uint64_t total_mod_c = 0, total_mod_b = 0;
    if (!checked_add(uint64_t{in.committed_mod_curves}, uint64_t{in.candidate_added_curves}, &total_mod_c) ||
        total_mod_c > kMaxCurves ||
        !checked_add(in.committed_mod_bytes, in.candidate_added_bytes, &total_mod_b)) {
        d.status = LateStatus::Refused;
        return d;
    }
    CurvePlanInput pi{};
    pi.game_curves = in.game_curves;
    pi.mod_added_curves = static_cast<uint32_t>(total_mod_c);
    pi.game_bytes = in.game_bytes;
    pi.mod_added_bytes = total_mod_b;
    pi.max_curve_slack = in.max_curve_slack;
    pi.max_curves_override = in.max_next_curves;
    pi.max_bytes_override = in.max_next_bytes;
    pi.curves_archive_known = in.curves_archive_known;
    pi.bytes_archive_known = in.bytes_archive_known;
    pi.qualified = in.next_start_growable;
    const CurvePlanResult pr = plan_curves(pi);
    if (in.allow_next_start && (pr.status == PlanStatus::Expand || pr.status == PlanStatus::Stock)) {
        d.status = LateStatus::WaitForNextStart;
        d.next_start_curves = pr.curves_capacity;
        d.next_start_bytes = pr.bytes_capacity;
        return d;
    }
    d.status = LateStatus::Refused;
    d.next_start_curves = std::min(in.committed_curves, kMaxCurves);
    d.next_start_bytes = static_cast<uint32_t>(std::min<uint64_t>(in.committed_bytes, kMaxCurveBytes));
    return d;
}

std::vector<std::string> plan_sound_retraction(const std::vector<ModSoundGroup>& groups, uint32_t game_sounds,
                                               uint32_t live_capacity, std::vector<SoundRefusal>* refusals) {
    std::vector<std::string> retracted;
    if (refusals) refusals->clear();
    std::set<std::string> seen;

    for (const ModSoundGroup& g : groups) {
        std::set<std::string> staged;
        for (const std::string& s : g.sounds) {
            if (!s.empty() && !seen.count(s)) staged.insert(s);
        }
        const uint32_t used = game_sounds + static_cast<uint32_t>(seen.size());
        const uint32_t room = live_capacity > used ? (live_capacity - used) : 0u;
        const uint32_t need = static_cast<uint32_t>(staged.size());
        if (need <= room) {
            seen.insert(staged.begin(), staged.end());
            continue;
        }
        retracted.push_back(g.mod);
        if (refusals) {
            refusals->push_back(SoundRefusal{g.mod, need, room, need - room});
        }
    }
    return retracted;
}

std::vector<std::string> plan_curve_retraction(const std::vector<ModCurveGroup>& groups, uint32_t game_curves,
                                               uint64_t game_bytes, uint32_t live_curves, uint64_t live_bytes,
                                               std::vector<CurveRefusal>* refusals) {
    std::vector<std::string> retracted;
    if (refusals) refusals->clear();

    std::map<std::array<uint8_t, 16>, uint32_t> sizes;
    std::set<std::array<uint8_t, 16>> added_records;
    std::set<std::array<uint8_t, 16>> game_overrides;
    uint64_t mod_bytes = 0;
    uint64_t replaced_game = 0;

    for (const ModCurveGroup& g : groups) {
        std::map<std::array<uint8_t, 16>, uint32_t> staged_sizes;
        std::set<std::array<uint8_t, 16>> staged_new;
        std::set<std::array<uint8_t, 16>> staged_over;
        uint64_t next_mod_bytes = mod_bytes;
        uint64_t next_replaced = replaced_game;
        uint32_t new_records = 0;
        bool overflow = false;

        for (const CurveItem& item : g.items) {
            const bool already_over = game_overrides.count(item.guid) != 0 || staged_over.count(item.guid) != 0;
            const bool is_over = item.override_game || already_over;

            bool has_prev = false;
            uint32_t prev = 0;
            if (auto it = staged_sizes.find(item.guid); it != staged_sizes.end()) {
                has_prev = true;
                prev = it->second;
            } else if (auto it2 = sizes.find(item.guid); it2 != sizes.end()) {
                has_prev = true;
                prev = it2->second;
            }

            if (is_over) {
                if (!already_over) {
                    if (!checked_add(next_replaced, uint64_t{item.replaced_bytes}, &next_replaced) ||
                        next_replaced > game_bytes) {
                        next_replaced = game_bytes;
                    }
                    staged_over.insert(item.guid);
                }
            } else if (!added_records.count(item.guid) && staged_new.insert(item.guid).second) {
                ++new_records;
            }

            if (has_prev) {
                if (next_mod_bytes < prev) {
                    overflow = true;
                    break;
                }
                next_mod_bytes -= prev;
            }
            if (!checked_add(next_mod_bytes, uint64_t{item.bytes}, &next_mod_bytes)) {
                overflow = true;
                break;
            }
            staged_sizes[item.guid] = item.bytes;
        }

        // Compute exact max OffsetAllocator slack across all active mod curves if this group commits.
        uint32_t max_slack = 0;
        for (const auto& [k, v] : sizes) {
            if (!staged_sizes.count(k)) max_slack = std::max(max_slack, oa_alloc_slack(v));
        }
        for (const auto& [k, v] : staged_sizes) {
            max_slack = std::max(max_slack, oa_alloc_slack(v));
        }

        uint32_t cur_max_slack = 0;
        for (const auto& [k, v] : sizes) cur_max_slack = std::max(cur_max_slack, oa_alloc_slack(v));
        const uint64_t cur_base = game_bytes >= replaced_game ? game_bytes - replaced_game : 0;
        uint64_t cur_total = 0, cur_used = 0;
        const bool cur_ok = checked_add(cur_base, mod_bytes, &cur_total) &&
                            oa_min_buffer_bytes(cur_total, cur_max_slack, &cur_used);
        const uint64_t room_bytes = (cur_ok && live_bytes > cur_used) ? (live_bytes - cur_used) : 0;
        const uint32_t used_records = game_curves + static_cast<uint32_t>(added_records.size());
        const uint32_t room_records = live_curves > used_records ? live_curves - used_records : 0;

        uint64_t next_total = 0, next_demand = 0;
        const uint64_t next_base = game_bytes >= next_replaced ? game_bytes - next_replaced : 0;
        if (!overflow && (!checked_add(next_base, next_mod_bytes, &next_total) ||
                          !oa_min_buffer_bytes(next_total, max_slack, &next_demand))) {
            overflow = true;
        }

        const bool bytes_ok = !overflow && next_demand <= live_bytes;
        const bool curves_ok = new_records <= room_records;
        if (bytes_ok && curves_ok) {
            mod_bytes = next_mod_bytes;
            replaced_game = next_replaced;
            for (const auto& [k, v] : staged_sizes) sizes[k] = v;
            added_records.insert(staged_new.begin(), staged_new.end());
            game_overrides.insert(staged_over.begin(), staged_over.end());
            continue;
        }

        retracted.push_back(g.mod);
        if (refusals) {
            CurveRefusal rf{};
            rf.mod = g.mod;
            rf.curves_over = !curves_ok;
            rf.bytes_over = !bytes_ok;
            rf.needed_curves = new_records;
            rf.room_curves = room_records;
            rf.room_bytes = room_bytes;
            if (overflow) {
                rf.needed_bytes = UINT64_MAX;
                rf.missing_bytes = UINT64_MAX;
            } else if (!bytes_ok) {
                const uint64_t delta = next_total > cur_total ? next_total - cur_total : 0;
                const uint64_t deficit = next_demand - live_bytes;
                rf.needed_bytes = delta > room_bytes ? delta : (room_bytes + deficit);
                rf.missing_bytes = deficit;
            }
            refusals->push_back(std::move(rf));
        }
    }
    return retracted;
}

}  // namespace kvx::effect_room
