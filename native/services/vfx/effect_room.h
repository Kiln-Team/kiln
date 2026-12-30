// SPDX-License-Identifier: MIT
// gate: binder vfx (checked sizing and ordered patch groups for VFX sound and curve tables and curve byte buffer; effect_room.cpp writes via kiln.hooks)
// Pure portable logic for vfx.sounds, vfx.curves, and vfx.curve.bytes (LIMITS.md rows 7 & 8):
// - Three distinct limits sized independently from complete clean + mod demand.
// - Exact OffsetAllocator minifloat accounting for curve data bytes (never aborts on bin-rounding overshoot).
// - Checked ordered PatchGroup operations for sound (3 sites) and curve (up to 10 sites) constructors.
// - Unrolled 16-record curve table extension initialization and pending bitset partial-word helpers.
// - Live renderer verification, reset/teardown checks, retraction planning, and late admission.
// Zero Windows headers, zero hardcoded build addresses; runs directly in host tests under ASan/UBSan.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "kiln_api.h"
#include "services/kiln_limits_util.hpp"

namespace kvx::effect_room {

// ---- stock constants & hard bounds (LIMITS.md rows 7 & 8; sigdb vfx.sound_room & vfx.curve_room) ----

// kiln-game-value: sigdb vfx/sound.map_request (verified equal to vfx/sound.record_count and live bytes before patching)
inline constexpr uint32_t kStockSounds = 16u;
// kiln-game-value: sigdb vfx/sound.record_bytes (16 * sizeof(Guid) = 256)
inline constexpr uint32_t kStockSoundRecordBytes = 256u;
// kiln-game-value: kept: sizeof(keen::Guid) in VfxSystem sound record array (+0x1130)
inline constexpr uint32_t kSoundRecordStride = 16u;
// Hard ceiling from limits.def (u32 sound index everywhere; 65535 * 16 B = ~1 MiB, map 2 * 65536 buckets).
inline constexpr uint32_t kMaxSounds = 65535u;

// kiln-game-value: sigdb vfx/curve.map_request (verified equal to record_count, pending_bits, alloc_blocks)
inline constexpr uint32_t kStockCurves = 16u;
// kiln-game-value: sigdb vfx/curve.record_bytes (16 * 40 = 640)
inline constexpr uint32_t kStockCurveRecordBytes = 640u;
// kiln-game-value: kept: sizeof(VfxCurveRecord) = 40 bytes (lea rcx, [r15+r15*4]; [rax+rcx*8] in CurveUpload)
inline constexpr uint32_t kCurveRecordStride = 40u;
// kiln-game-value: sigdb vfx/curve.pending_bytes (ceil(16/64) * 8 = 8)
inline constexpr uint32_t kStockCurvePendingBytes = 8u;
// kiln-game-value: sigdb vfx/curve.pending_mask (stock word-0 tail mask 0x0000ffff; patched to 0xffffffff before memset)
inline constexpr uint32_t kStockCurvePendingMask = 0x0000ffffu;
// kiln-game-value: kept: pending bitset fast-path cmp rax, 0x40 imm8; patched to 0x01 (unreachable) when N_curves > 16
inline constexpr uint8_t kStockCurvePendingFastCmp = 0x40u;
inline constexpr uint8_t kForceCurvePendingSlowCmp = 0x01u;
// Hard ceiling from limits.def (65535 * 40 B = 2.5 MiB, pending 8 KiB, OffsetAllocator 65537 nodes = 1.8 MiB).
inline constexpr uint32_t kMaxCurves = 65535u;

// kiln-game-value: sigdb vfx/curve.gpu_bytes (verified equal to vfx/curve.alloc_bytes and live bytes before patching)
inline constexpr uint32_t kStockCurveBytes = 0x2000u;
inline constexpr uint64_t kCurveBytesQuantum = 256u;
// Hard ceiling from limits.def (256 MiB, fits signed imm32, u32 byte offset, u32 float index offset>>2, topBin 26 < 32).
inline constexpr uint32_t kMaxCurveBytes = 0x10000000u;
// kiln-game-value: kept: sizeof(float) per VfxCurveResource sample (shl r8d, 2 in CurveUpload)
inline constexpr uint32_t kCurveSampleBytes = 4u;

// ---- x86-64 instruction operand offsets within sigdb sites (not game values) ----
// kiln-game-value: not a game value: imm32 offset in mov r8d, imm32 (41 b8 imm32)
inline constexpr uint32_t kMovR8dImmOff = 2u;
// kiln-game-value: not a game value: imm32 offset in mov r9d, imm32 (41 b9 imm32)
inline constexpr uint32_t kMovR9dImmOff = 2u;
// kiln-game-value: not a game value: imm32 offset in mov edx, imm32 (ba imm32)
inline constexpr uint32_t kMovEdxImmOff = 1u;
// kiln-game-value: not a game value: imm32 offset in mov qword [rbx+disp32], imm32 inside SoundRecordsSite (+0x2f + 7)
inline constexpr uint32_t kSoundRecCountImmOff = 0x36u;
// kiln-game-value: not a game value: imm32 offset in mov qword [rbx+disp32], imm32 inside CurveRecordsSite (+0x31 + 7)
inline constexpr uint32_t kCurveRecCountImmOff = 0x38u;
// kiln-game-value: not a game value: imm8 offset in cmp rax, 0x40 (48 83 f8 40)
inline constexpr uint32_t kCurvePendFastCmpImmOff = 3u;
// kiln-game-value: not a game value: imm32 offset in mov qword [rbx+0xc08], 0x10 inside CurvePendingAllocSite (+0x46 + 7)
inline constexpr uint32_t kCurvePendBitsImmOff = 0x4du;
// kiln-game-value: not a game value: imm32 offset in and qword [rdi], 0xffff inside CurvePendingAllocSite (+0x51 + 3)
inline constexpr uint32_t kCurvePendMaskImmOff = 0x54u;
// kiln-game-value: not a game value: imm32 offset in mov qword [rsp+0x78], 0x2000 (48 c7 44 24 78 imm32)
inline constexpr uint32_t kCurveGpuBytesImmOff = 5u;
// kiln-game-value: not a game value: imm32 offset in mov r8d, 0x2000 inside CurveAllocSite (+0x06 + 2)
inline constexpr uint32_t kCurveAllocBytesImmOff = 8u;

// ---- HashMap and OffsetAllocator live struct offsets (verified in OffsetAllocatorInit & VfxCreateSystem) ----
// kiln-game-value: kept: keen HashMap header relative offsets (+0x08 bits, +0x10 buckets, +0x28 keys, +0x40 vals, +0x50 limit, +0x54 count)
inline constexpr uint32_t kMapBitsOff = 0x08u;
inline constexpr uint32_t kMapBucketsOff = 0x10u;
inline constexpr uint32_t kMapKeysOff = 0x28u;
inline constexpr uint32_t kMapValsOff = 0x40u;
inline constexpr uint32_t kMapLimitOff = 0x50u;
inline constexpr uint32_t kMapCountOff = 0x54u;

// kiln-game-value: kept: OffsetAllocator live header and internal backing array offsets (verified in OffsetAllocatorInit 0x8c4ac0)
inline constexpr uint32_t kOaSizeOff = 0x08u;
inline constexpr uint32_t kOaMaxNodesOff = 0x0cu;
inline constexpr uint32_t kOaNodesPtrOff = 0x450u;
inline constexpr uint32_t kOaNodesCountOff = 0x458u;
inline constexpr uint32_t kOaUsedBitsPtrOff = 0x460u;
inline constexpr uint32_t kOaUsedBitsCountOff = 0x468u;
inline constexpr uint32_t kOaFreeNodesPtrOff = 0x480u;
inline constexpr uint32_t kOaFreeNodesCountOff = 0x488u;

using SoundHandles = std::array<KilnHandle, 3>;
inline constexpr size_t kMaxCurvePatchSites = 10u;
using CurveHandles = std::array<KilnHandle, kMaxCurvePatchSites>;

// Game memory / sigdb abstraction (backed by kiln.hooks in runtime, in-memory buffer in host tests).
class Code : public kiln::limits_util::PatchTarget {
public:
    virtual bool symbol(const char* name, uintptr_t* address) = 0;
    virtual bool constant(const char* name, int64_t* value) = 0;
    // Writes live data memory (e.g. initializing curve records 16..N-1 in VfxCreateSystem heap storage).
    virtual bool write_memory(uintptr_t address, const void* bytes, size_t n) = 0;

protected:
    ~Code() = default;
};

// ---- 1. Exact OffsetAllocator minifloat accounting (3-bit mantissa, 5-bit exponent) ----

uint32_t oa_uint_to_float_round_up(uint32_t size) noexcept;
uint32_t oa_uint_to_float_round_down(uint32_t size) noexcept;
uint32_t oa_float_to_uint(uint32_t f) noexcept;
// Worst-case rounding overshoot (bin_size - size) for a single allocation of `size` bytes.
uint32_t oa_alloc_slack(uint32_t size) noexcept;
// True iff a fresh OffsetAllocator of `capacity_bytes` can allocate `curve_sizes` in ANY permutation order
// without hitting "out of vfx curve data memory".
bool oa_fits_any_order(uint64_t capacity_bytes, const std::vector<uint32_t>& curve_sizes) noexcept;
// Minimum exact buffer byte size needed so `total_bytes` with `max_slack` (max_i oa_alloc_slack(s_i)) succeeds in any order.
bool oa_min_buffer_bytes(uint64_t total_bytes, uint32_t max_slack, uint64_t* out_min_bytes) noexcept;
// Device VRAM policy ceiling for vfx.curve.bytes: quarter of VRAM aligned down to 256 B, floored at stock, capped at 256 MiB.
uint64_t device_max_curve_bytes(uint64_t vram_bytes) noexcept;

// ---- 2. Width, pending bitset, and curve-record helpers ----

bool curve_offset_fits(uint64_t capacity_bytes, uint64_t byte_offset, uint64_t size_bytes) noexcept;
bool sound_index_fits(uint32_t capacity, uint32_t index) noexcept;
uint64_t pending_bitset_words(uint32_t bit_count) noexcept;
uint64_t pending_bitset_bytes(uint32_t bit_count) noexcept;
// Valid-bit mask for the final 64-bit word of a bitset with `bit_count` bits (all-ones when bit_count % 64 == 0).
uint64_t pending_last_word_mask(uint32_t bit_count) noexcept;
// Initializes curve records [kStockCurves .. total_curves - 1] (40 B each) to exact stock defaults (all zero fields)
// because VfxCreateSystem's unrolled initializer only touches records 0..15.
bool init_extra_curve_records(Code& code, uintptr_t records_ptr, uint32_t total_curves);
// Verifies and zeroes all pending bitset words (including unused high bits of a partial last word).
bool zero_pending_bitset(Code& code, uintptr_t pending_words_ptr, uint32_t bit_count);

// ---- 3. Separate sizing planners (vfx.sounds, vfx.curves, vfx.curve.bytes) ----

enum class PlanStatus : uint8_t {
    Stock = 0,          // fits stock cleanly: zero patches, zero hooks
    Expand = 1,         // checked target > stock, ready to prepare & patch
    InvalidStock = 2,   // measured stock constant != expected stock
    UnknownArchive = 3, // archive census unreadable/unverified when mods add beyond stock
    Foreign = 4,        // live code operands differ from stock: do not overwrite foreign edits
    Unqualified = 5,    // build not qualified for this feature
    ExceedsMax = 6,     // demand exceeds architectural or device policy ceiling
    Overflow = 7,       // 64-bit arithmetic overflow
};

struct SoundPlanInput {
    uint32_t stock = kStockSounds;
    uint32_t game_sounds = 0;
    uint32_t mod_added_sounds = 0;
    uint32_t max_override = 0;  // 0: none; >0: tighter ceiling for tests
    bool archive_known = true;
    bool qualified = true;
    bool foreign = false;
};

struct SoundPlanResult {
    PlanStatus status = PlanStatus::Stock;
    uint64_t demand = 0;
    uint32_t eff_max = kMaxSounds;
    uint32_t capacity = kStockSounds;
    bool expanded = false;
    bool trimmed_headroom = false;
};

SoundPlanResult plan_sounds(const SoundPlanInput& in) noexcept;

struct CurvePlanInput {
    uint32_t stock_curves = kStockCurves;
    uint32_t stock_bytes = kStockCurveBytes;
    uint32_t game_curves = 0;
    uint32_t mod_added_curves = 0;
    uint64_t game_bytes = 0;
    uint64_t mod_added_bytes = 0;
    uint32_t max_curve_slack = 0;      // max_i oa_alloc_slack(size_i) across all curves
    uint64_t device_vram_bytes = 0;    // 0: unknown -> kMaxCurveBytes
    uint32_t max_curves_override = 0;  // 0: none
    uint64_t max_bytes_override = 0;   // 0: none
    bool curves_archive_known = true;
    bool bytes_archive_known = true;
    bool qualified = true;
    bool foreign = false;
};

struct CurvePlanResult {
    // Overall status (Stock if both stock; Expand if either expands and neither failed; else first refusal).
    PlanStatus status = PlanStatus::Stock;
    PlanStatus curves_status = PlanStatus::Stock;
    PlanStatus bytes_status = PlanStatus::Stock;
    uint64_t curves_demand = 0;
    uint64_t bytes_demand = 0;         // total curve bytes + max_curve_slack
    uint32_t eff_max_curves = kMaxCurves;
    uint64_t eff_max_bytes = kMaxCurveBytes;
    uint32_t curves_capacity = kStockCurves;
    uint32_t bytes_capacity = kStockCurveBytes;
    bool curves_expanded = false;
    bool bytes_expanded = false;
    bool curves_trimmed = false;
    bool bytes_trimmed = false;
};

CurvePlanResult plan_curves(const CurvePlanInput& in) noexcept;

// ---- 4. Checked patch groups (sounds: 3 sites; curves+bytes: 2..9 sites) ----

enum class PatchStatus : uint8_t {
    Installed = 0,
    Late = 1,
    InvalidTarget = 2,
    Differs = 3,
    Foreign = 4,
    WriteFailed = 5,
    RollbackFailed = 6,
};

struct PatchOutcome {
    PatchStatus status = PatchStatus::Installed;
    const char* what = nullptr;
    size_t site_count = 0;
};

// Sound patch group: alloc bytes -> record capacity -> map request LAST.
PatchOutcome apply_sound_group(Code& code, uint32_t target_sounds, bool already_started, SoundHandles& handles);
bool restore_sound_group(Code& code, uint32_t target_sounds, SoundHandles& handles);
bool sound_group_foreign(Code& code);

// Curve patch group: backing arrays -> counts & pending mask -> GPU buffer bytes -> OffsetAllocator blocks & bytes -> curve map request LAST.
// Sites whose target equals stock are omitted from writes (but ALL 9 sites are still preflighted against stock!).
PatchOutcome apply_curve_group(Code& code, uint32_t target_curves, uint32_t target_bytes, bool already_started,
                               CurveHandles& handles);
bool restore_curve_group(Code& code, uint32_t target_curves, uint32_t target_bytes, CurveHandles& handles);
bool curve_group_foreign(Code& code);

// ---- 5. Live renderer verification (state 0, reset, teardown) ----

struct SoundLiveOffsets {
    int64_t init_state = 0;
    int64_t sound_map = 0;
    int64_t sound_records = 0;
    int64_t sound_count = 0;
};

struct LiveSoundSystem {
    bool readable = false;
    uintptr_t map_bits = 0;
    uintptr_t map_keys = 0;
    uintptr_t map_vals = 0;
    uint64_t map_buckets = 0;
    uint32_t map_limit = 0;
    uint32_t map_count = 0;
    uintptr_t records_ptr = 0;
    uint64_t records_cap = 0;
};

bool read_sound_live_offsets(Code& code, SoundLiveOffsets* out);
LiveSoundSystem read_live_sounds(Code& code, uintptr_t sys, const SoundLiveOffsets& off);
uint32_t verified_live_sounds(const LiveSoundSystem& live) noexcept;

struct CurveLiveOffsets {
    int64_t init_state = 0;
    int64_t curve_map = 0;
    int64_t curve_records = 0;
    int64_t curve_count = 0;
    int64_t curve_pending = 0;
    int64_t curve_pending_bits = 0;
    int64_t curve_buf = 0;
    int64_t curve_alloc = 0;
};

struct LiveCurveSystem {
    bool readable = false;
    uintptr_t map_bits = 0;
    uintptr_t map_keys = 0;
    uintptr_t map_vals = 0;
    uint64_t map_buckets = 0;
    uint32_t map_limit = 0;
    uint32_t map_count = 0;
    uintptr_t records_ptr = 0;
    uint64_t records_cap = 0;
    uintptr_t pending_words = 0;
    uint64_t pending_bits = 0;
    uintptr_t gpu_buf = 0;
    uint32_t alloc_size = 0;
    uint32_t alloc_max_nodes = 0;
    uintptr_t alloc_nodes_ptr = 0;
    uint64_t alloc_nodes_count = 0;
    uintptr_t alloc_used_bits_ptr = 0;
    uint64_t alloc_used_bits_count = 0;
    uintptr_t alloc_free_nodes_ptr = 0;
    uint64_t alloc_free_nodes_count = 0;
};

bool read_curve_live_offsets(Code& code, CurveLiveOffsets* out);
LiveCurveSystem read_live_curves(Code& code, uintptr_t sys, const CurveLiveOffsets& off);
// Verified usable curve slot count (clamped to <= kStockCurves if extra records 16..N-1 were not initialized!).
uint32_t verified_live_curves(const LiveCurveSystem& live, uint32_t records_inited) noexcept;
// Verified usable curve GPU byte buffer (zero without proof of both GPU buffer creation and live OffsetAllocator backing!).
uint32_t verified_live_curve_bytes(const LiveCurveSystem& live, uint32_t gpu_created_bytes) noexcept;

// ---- 6. Late definition admission & retraction planners ----

enum class LateStatus : uint8_t {
    FitsCommitted = 0,
    WaitForNextStart = 1,
    Refused = 2,
};

struct LateSoundInput {
    uint32_t game_sounds = 0;
    uint32_t committed_mod_sounds = 0;
    uint32_t candidate_added_sounds = 0;
    uint32_t committed_capacity = kStockSounds;
    uint32_t max_next_start = kMaxSounds;
    bool next_start_growable = true;
    bool allow_next_start = true;
    bool archive_known = true;
};

struct LateSoundDecision {
    LateStatus status = LateStatus::FitsCommitted;
    uint32_t committed_room = 0;
    uint32_t missing_sounds = 0;
    uint32_t next_start_capacity = kStockSounds;
};

LateSoundDecision admit_late_sounds(const LateSoundInput& in) noexcept;

struct LateCurveInput {
    uint32_t game_curves = 0;
    uint32_t committed_mod_curves = 0;
    uint32_t candidate_added_curves = 0;
    uint32_t committed_curves = kStockCurves;
    uint64_t game_bytes = 0;
    uint64_t committed_mod_bytes = 0;
    uint64_t candidate_added_bytes = 0;
    uint32_t max_curve_slack = 0;
    uint64_t committed_bytes = kStockCurveBytes;
    uint32_t max_next_curves = kMaxCurves;
    uint64_t max_next_bytes = kMaxCurveBytes;
    bool next_start_growable = true;
    bool allow_next_start = true;
    bool curves_archive_known = true;
    bool bytes_archive_known = true;
};

struct LateCurveDecision {
    LateStatus status = LateStatus::FitsCommitted;
    uint32_t committed_curve_room = 0;
    uint64_t committed_byte_room = 0;
    uint32_t missing_curves = 0;
    uint64_t missing_bytes = 0;
    uint32_t next_start_curves = kStockCurves;
    uint32_t next_start_bytes = kStockCurveBytes;
};

LateCurveDecision admit_late_curves(const LateCurveInput& in) noexcept;

// Retraction planner for sound mods (whole-mod grouping in loader order).
struct ModSoundGroup {
    std::string mod;
    std::vector<std::string> sounds;  // unique sound keys (GUID hex or sound name)
};
struct SoundRefusal {
    std::string mod;
    uint32_t needed = 0;
    uint32_t room = 0;
    uint32_t missing = 0;
};
std::vector<std::string> plan_sound_retraction(const std::vector<ModSoundGroup>& groups, uint32_t game_sounds,
                                               uint32_t live_capacity, std::vector<SoundRefusal>* refusals = nullptr);

// Retraction planner for curve mods (whole-mod grouping in loader order, checking BOTH curves and bytes+slack).
struct CurveItem {
    std::array<uint8_t, 16> guid{};
    uint32_t bytes = 0;
    bool override_game = false;
    uint32_t replaced_bytes = 0;
};
struct ModCurveGroup {
    std::string mod;
    std::vector<CurveItem> items;
};
struct CurveRefusal {
    std::string mod;
    bool curves_over = false;
    bool bytes_over = false;
    uint32_t needed_curves = 0;
    uint32_t room_curves = 0;
    uint64_t needed_bytes = 0;
    uint64_t room_bytes = 0;
    uint64_t missing_bytes = 0;
};
std::vector<std::string> plan_curve_retraction(const std::vector<ModCurveGroup>& groups, uint32_t game_curves,
                                               uint64_t game_bytes, uint32_t live_curves, uint64_t live_bytes,
                                               std::vector<CurveRefusal>* refusals = nullptr);

}  // namespace kvx::effect_room
