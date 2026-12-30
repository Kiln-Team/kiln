// SPDX-License-Identifier: MIT
// Pure unit tests for effect_room.{h,cpp} and cook/budget.cpp sound/curve/curve_bytes accounting:
// - Sound & curve boundaries (15/16/17, 63/64/65, 128, max 65535, overflow).
// - Curve bytes boundaries (8191/8192/8193 B, 256 B quantum, VRAM & 256 MiB caps, OffsetAllocator minifloat slack).
// - Duplicate sound keys, two curves sharing identical sample data, curve GUID replacement.
// - Pending bitset partial last word (17, 63, 64, 65, 127, 128), polarity, LSB-first order, unrolled 16-record extension init.
// - Ordered PatchGroup preflight, bytes-only / curves-only / combined patching, rollback at EVERY prefix (3 sound + 10 curve),
//   and foreign byte preservation on real client 27410447 VfxCreateSystem machine code.
// - Live verification (reset/teardown, missing allocator arrays, uninitialized records), retraction, late admission.
#include "effect_room.h"
#include "cook/vfxcook.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace kvx::effect_room;

int passes = 0, failures = 0;
void check(bool ok, const std::string& what) {
    if (ok) {
        ++passes;
        return;
    }
    ++failures;
    std::fprintf(stderr, "FAIL: %s\n", what.c_str());
}

// Client 27410447 VfxCreateSystem offsets relative to cs = 0x19a8a0.
constexpr uintptr_t kImage = 0x140000000ull;
constexpr uintptr_t kBase = kImage + 0x19a8a0;
constexpr uintptr_t kCurveMapSite = kBase + 0x08c0;
constexpr uintptr_t kCurveRecSite = kBase + 0x08f4;
constexpr uintptr_t kCurvePendFast = kBase + 0x0b04;
constexpr uintptr_t kCurvePendAlloc = kBase + 0x0b34;
constexpr uintptr_t kCurveGpuSite = kBase + 0x0bc8;
constexpr uintptr_t kCurveAllocSite = kBase + 0x0c34;
constexpr uintptr_t kSoundMapSite = kBase + 0x0c5c;
constexpr uintptr_t kSoundRecSite = kBase + 0x0c90;

constexpr uintptr_t kHeapBase = 0x500000000ull;

struct FakeCode final : public Code {
    std::vector<uint8_t> text = std::vector<uint8_t>(0x1000, 0x90);
    std::vector<uint8_t> heap = std::vector<uint8_t>(0x100000, 0);
    std::map<std::string, uintptr_t> syms{
        {"vfx/GpuBufferCreate", kImage + 0xff7770},
        {"vfx/OffsetAllocatorInit", kImage + 0x8c4ac0},
        {"vfx/CurveBufferReturn", kBase + 0x0c0b},
        {"vfx/CurveAllocatorReturn", kBase + 0x0c52},
        {"vfx/CurveMapCreate", kImage + 0x198a60},
        {"vfx/SoundMapCreate", kImage + 0x1988b0},
        {"vfx/CurveMapRequestSite", kCurveMapSite},
        {"vfx/CurveRecordsSite", kCurveRecSite},
        {"vfx/CurvePendingFastSite", kCurvePendFast},
        {"vfx/CurvePendingAllocSite", kCurvePendAlloc},
        {"vfx/CurveGpuBytesSite", kCurveGpuSite},
        {"vfx/CurveAllocSite", kCurveAllocSite},
        {"vfx/SoundMapRequestSite", kSoundMapSite},
        {"vfx/SoundRecordsSite", kSoundRecSite},
    };
    std::map<std::string, int64_t> consts{
        {"caps/vfx.init_state", 0x2138},
        {"vfx/sound.map_request", kStockSounds},
        {"vfx/sound.record_bytes", kStockSoundRecordBytes},
        {"vfx/sound.record_count", kStockSounds},
        {"vfx/sys.sound_map", 0x10d0},
        {"vfx/sys.sound_records", 0x1130},
        {"vfx/sys.sound_count", 0x1138},
        {"vfx/curve.map_request", kStockCurves},
        {"vfx/curve.record_bytes", kStockCurveRecordBytes},
        {"vfx/curve.record_count", kStockCurves},
        {"vfx/curve.pending_bytes", kStockCurvePendingBytes},
        {"vfx/curve.pending_bits", kStockCurves},
        {"vfx/curve.pending_mask", kStockCurvePendingMask},
        {"vfx/curve.gpu_bytes", kStockCurveBytes},
        {"vfx/curve.alloc_bytes", kStockCurveBytes},
        {"vfx/curve.alloc_blocks", kStockCurves},
        {"vfx/sys.curve_map", 0xb90},
        {"vfx/sys.curve_records", 0xbf0},
        {"vfx/sys.curve_count", 0xbf8},
        {"vfx/sys.curve_pending", 0xc00},
        {"vfx/sys.curve_pending_bits", 0xc08},
        {"vfx/sys.curve_buf", 0xc20},
        {"vfx/sys.curve_alloc", 0xc38},
    };
    std::map<KilnHandle, std::pair<uintptr_t, std::vector<uint8_t>>> backups;
    KilnHandle next_h = 1;
    int patch_calls = 0;
    int fail_at = -1;
    std::vector<uintptr_t> write_order;

    uint8_t* ptr(uintptr_t a, size_t n) {
        if (a >= kBase && a - kBase <= text.size() && n <= text.size() - (a - kBase)) return text.data() + (a - kBase);
        if (a >= kHeapBase && a - kHeapBase <= heap.size() && n <= heap.size() - (a - kHeapBase))
            return heap.data() + (a - kHeapBase);
        return nullptr;
    }
    void put(uintptr_t at, const char* hex) {
        uint8_t* p = ptr(at, 1);
        for (const char* s = hex; *s;) {
            if (*s == ' ') {
                ++s;
                continue;
            }
            unsigned v = 0;
            std::sscanf(s, "%2x", &v);
            *p++ = static_cast<uint8_t>(v);
            s += 2;
        }
    }
    void load_client_27410447() {
        // Exact verified VfxCreateSystem machine code slices from client 27410447.
        put(kCurveMapSite - 10, "48 8d 8b 90 0b 00 00 45 33 c9 41 b8 10 00 00 00 48 8b d6 e8 f2 d8 ff ff");
        put(kCurveRecSite,
            "ba 80 02 00 00 4c 89 ab f8 0b 00 00 41 b8 08 00 00 00 48 89 b3 e8 0b 00 00 48 8b ce 44 88 ad 90 08 00 00 "
            "e8 c4 22 6f 00 48 89 83 f0 0b 00 00 33 c9 48 c7 83 f8 0b 00 00 10 00 00 00 "
            "4c 89 68 08 48 89 48 10 4c 89 68 18 89 48 20");
        put(kCurveRecSite + 0x1ad, "4c 89 a8 60 02 00 00 48 89 88 68 02 00 00 4c 89 a8 70 02 00 00 89 88 78 02 00 00");
        put(kCurvePendFast, "48 83 f8 40 75 1b");
        put(kCurvePendAlloc,
            "ba 08 00 00 00 44 88 6c 24 20 41 b8 10 00 00 00 ff 50 08 48 8b f8 48 85 c0 0f 84 9a 0c 00 00 "
            "48 8b 93 00 0c 00 00 48 85 d2 74 14 48 8b 8b 10 0c 00 00 4c 8b 01 4d 8b 48 10 45 33 c0 41 ff d1 "
            "48 89 bb 00 0c 00 00 48 c7 83 08 0c 00 00 10 00 00 00 48 81 27 ff ff 00 00");
        put(kCurveGpuSite + 0x3e, "e8 c5 c2 e5 00");
        put(kCurveGpuSite, "48 c7 44 24 78 00 20 00 00");
        put(kCurveAllocSite - 7,
            "48 8d 8b 38 0c 00 00 41 b9 10 00 00 00 41 b8 00 20 00 00 48 8b d6 0f 10 00 0f 11 83 28 0c 00 00 e8 ce 95 72 00");
        put(kSoundMapSite - 10, "48 8d 8b d0 10 00 00 45 33 c9 41 b8 10 00 00 00 48 8b d6 e8 a6 d3 ff ff");
        put(kSoundRecSite,
            "ba 00 01 00 00 4c 89 ab 38 11 00 00 41 b8 04 00 00 00 48 89 b3 28 11 00 00 48 8b ce 44 88 ad 90 08 00 00 "
            "e8 28 1f 6f 00 48 89 83 30 11 00 00 48 c7 83 38 11 00 00 10 00 00 00");
    }
    uint32_t u32(uintptr_t a) {
        uint32_t v = 0;
        std::memcpy(&v, ptr(a, 4), 4);
        return v;
    }
    uint8_t u8(uintptr_t a) { return *ptr(a, 1); }

    bool symbol(const char* name, uintptr_t* out) override {
        auto it = syms.find(name);
        if (it == syms.end()) return false;
        *out = it->second;
        return true;
    }
    bool constant(const char* name, int64_t* out) override {
        auto it = consts.find(name);
        if (it == consts.end()) return false;
        *out = it->second;
        return true;
    }
    bool read_bytes(uintptr_t a, void* out, size_t n) override {
        uint8_t* p = ptr(a, n);
        if (!p) return false;
        std::memcpy(out, p, n);
        return true;
    }
    bool write_memory(uintptr_t a, const void* in, size_t n) override {
        uint8_t* p = ptr(a, n);
        if (!p) return false;
        std::memcpy(p, in, n);
        return true;
    }
    bool apply_patch(uintptr_t a, const void* in, size_t n, KilnHandle* out) override {
        if (patch_calls++ == fail_at) return false;
        uint8_t* p = ptr(a, n);
        if (!p) return false;
        backups[next_h] = {a, std::vector<uint8_t>(p, p + n)};
        std::memcpy(p, in, n);
        write_order.push_back(a);
        *out = next_h++;
        return true;
    }
    bool revert_patch(KilnHandle h) override {
        auto it = backups.find(h);
        if (it == backups.end()) return false;
        std::memcpy(ptr(it->second.first, it->second.second.size()), it->second.second.data(), it->second.second.size());
        backups.erase(it);
        return true;
    }
    bool fallback_restore(uintptr_t a, const void* in, size_t n) override { return write_memory(a, in, n); }
};

void test_sound_planning_boundaries() {
    // 15, 16 stay stock; 17 grows with +1/8 margin (17 + ceil(17/8) = 20).
    for (uint32_t total : {0u, 6u, 15u, 16u}) {
        SoundPlanInput in{};
        in.game_sounds = std::min(total, 6u);
        in.mod_added_sounds = total > 6u ? total - 6u : 0u;
        const auto r = plan_sounds(in);
        check(r.status == PlanStatus::Stock && !r.expanded && r.capacity == 16u,
              "sounds total " + std::to_string(total) + " keeps stock 16");
    }
    {
        SoundPlanInput in{};
        in.game_sounds = 6;
        in.mod_added_sounds = 11;  // 17
        const auto r = plan_sounds(in);
        check(r.status == PlanStatus::Expand && r.expanded && r.capacity == 20u, "17 sounds grows to 20");
    }
    for (uint32_t total : {63u, 64u, 65u}) {
        SoundPlanInput in{};
        in.game_sounds = 6;
        in.mod_added_sounds = total - 6;
        const auto r = plan_sounds(in);
        check(r.status == PlanStatus::Expand && r.capacity >= total && r.capacity <= kMaxSounds,
              "sounds boundary " + std::to_string(total) + " expands cleanly");
    }
    {
        SoundPlanInput in{};
        in.game_sounds = 6;
        in.mod_added_sounds = kMaxSounds - 6;
        const auto r = plan_sounds(in);
        check(r.status == PlanStatus::Expand && r.capacity == kMaxSounds && r.trimmed_headroom,
              "sounds at 65535 trims headroom cleanly");
    }
    {
        SoundPlanInput in{};
        in.game_sounds = 6;
        in.mod_added_sounds = kMaxSounds - 5;  // 65536
        check(plan_sounds(in).status == PlanStatus::ExceedsMax, "65536 sounds refused ExceedsMax");
    }
    {
        SoundPlanInput in{};
        in.game_sounds = 6;
        in.mod_added_sounds = 20;
        in.foreign = true;
        check(plan_sounds(in).status == PlanStatus::Foreign, "foreign sound code refuses growth");
        in.foreign = false;
        in.qualified = false;
        check(plan_sounds(in).status == PlanStatus::Unqualified, "unqualified sound build refuses growth");
        in.qualified = true;
        in.archive_known = false;
        check(plan_sounds(in).status == PlanStatus::UnknownArchive, "unknown archive refuses sound growth");
    }
    check(sound_index_fits(65535, 65534) && !sound_index_fits(65535, 65535), "sound_index_fits bounds");
}

void test_curve_and_bytes_planning_and_oa_slack() {
    // Verify OffsetAllocator minifloat exact formulas!
    check(oa_uint_to_float_round_up(0) == 0 && oa_uint_to_float_round_down(0) == 0, "OA 0");
    check(oa_uint_to_float_round_up(7) == 7 && oa_float_to_uint(7) == 7, "OA sub-8 exact");
    check(oa_uint_to_float_round_up(8) == 8 && oa_float_to_uint(8) == 8, "OA 8 exact");
    check(oa_uint_to_float_round_up(16) == 16 && oa_float_to_uint(16) == 16, "OA 16 exact");
    // 17 rounds up to 18 (bin 17 -> (8+1)<<1 = 18), slack = 1
    check(oa_uint_to_float_round_up(17) == 17 && oa_float_to_uint(17) == 18 && oa_alloc_slack(17) == 1,
          "OA 17 rounds up to 18 (slack 1)");
    // 2052 bytes (513 floats): msb=11, exp=8, mantissa=(2052>>8)&7=0, low=4!=0 -> mantissa=1, out_exp=9 -> (8+1)<<8=2304, slack=252!
    check(oa_alloc_slack(2052) == 252u, "OA 2052 B curve has 252 B rounding slack (rounds up to 2304 B)");
    // 4 curves summing to 8188 B, with one 2052 B curve: DOES NOT FIT 8192 B in every order (8188 + 252 = 8440 > 8192)!
    check(!oa_fits_any_order(8192, {2044, 2044, 2048, 2052}), "8188 B sum with 2052 B curve fails 8192 B in worst order");
    check(oa_fits_any_order(8448, {2044, 2044, 2048, 2052}), "8448 B (256-aligned) fits all permutations");

    // Curve counts 15/16 stock, 17/63/64/65/65535 expand, 65536 refused.
    for (uint32_t c : {8u, 15u, 16u}) {
        CurvePlanInput in{};
        in.game_curves = 8;
        in.mod_added_curves = c - 8;
        in.game_bytes = 1024;
        in.mod_added_bytes = 1024;
        const auto r = plan_curves(in);
        check(r.status == PlanStatus::Stock && !r.curves_expanded && !r.bytes_expanded &&
                  r.curves_capacity == 16 && r.bytes_capacity == 8192,
              "curves=" + std::to_string(c) + " stays stock");
    }
    for (uint32_t c : {17u, 63u, 64u, 65u}) {
        CurvePlanInput in{};
        in.game_curves = 8;
        in.mod_added_curves = c - 8;
        in.game_bytes = 1024;
        in.mod_added_bytes = 1024;
        const auto r = plan_curves(in);
        check(r.status == PlanStatus::Expand && r.curves_expanded && !r.bytes_expanded &&
                  r.curves_capacity >= c && r.bytes_capacity == 8192,
              "curves=" + std::to_string(c) + " expands curves ONLY, keeping bytes at stock 8192");
    }

    // Curve bytes 8191, 8192 stock; 8193 grows to 256-byte quantum (8193 + ceil(mod/8) aligned up to 256).
    for (uint64_t b : {8191ull, 8192ull}) {
        CurvePlanInput in{};
        in.game_curves = 8;
        in.mod_added_curves = 2;
        in.game_bytes = 1024;
        in.mod_added_bytes = b - 1024;
        const auto r = plan_curves(in);
        check(r.status == PlanStatus::Stock && !r.bytes_expanded && r.bytes_capacity == 8192,
              "curve bytes " + std::to_string(b) + " fits stock 8192");
    }
    {
        CurvePlanInput in{};
        in.game_curves = 8;
        in.mod_added_curves = 2;
        in.game_bytes = 1024;
        in.mod_added_bytes = 8193 - 1024;  // 7169 added -> +ceil(7169/8)=897 -> 9090 -> aligned 256 = 9216
        const auto r = plan_curves(in);
        check(r.status == PlanStatus::Expand && !r.curves_expanded && r.bytes_expanded &&
                  r.curves_capacity == 16 && r.bytes_capacity == 9216u && (r.bytes_capacity % 256) == 0,
              "curve bytes 8193 grows bytes ONLY to 9216 B, keeping curves at stock 16");
    }
    // OffsetAllocator slack pushes 8188 + 252 = 8440 > 8192 -> expands bytes!
    {
        CurvePlanInput in{};
        in.game_curves = 8;
        in.mod_added_curves = 1;
        in.game_bytes = 6136;
        in.mod_added_bytes = 2052;
        in.max_curve_slack = oa_alloc_slack(2052);
        const auto r = plan_curves(in);
        check(r.status == PlanStatus::Expand && r.bytes_expanded && r.bytes_capacity >= 8448u,
              "OA slack triggers curve bytes growth even when linear sum 8188 <= 8192");
    }
    // Device VRAM & 256 MiB ceilings + overflow.
    check(device_max_curve_bytes(0) == kMaxCurveBytes, "unknown VRAM -> 256 MiB max");
    check(device_max_curve_bytes(uint64_t{4} << 30) == kMaxCurveBytes, "4 GiB VRAM -> 256 MiB cap");
    check(device_max_curve_bytes(uint64_t{16} << 20) == (uint64_t{4} << 20), "16 MiB VRAM -> 4 MiB quarter");
    check(device_max_curve_bytes(1000) == kStockCurveBytes, "tiny VRAM floors at stock 8192 B");
    {
        CurvePlanInput in{};
        in.game_curves = 8;
        in.mod_added_curves = 1;
        in.game_bytes = 0;
        in.mod_added_bytes = kMaxCurveBytes + 256;
        check(plan_curves(in).status == PlanStatus::ExceedsMax, "curve bytes > 256 MiB refused");
        in.mod_added_bytes = UINT64_MAX;
        in.game_bytes = 100;
        check(plan_curves(in).status == PlanStatus::Overflow, "curve bytes u64 overflow refused");
    }
    check(curve_offset_fits(kMaxCurveBytes, kMaxCurveBytes - 4, 4) &&
              !curve_offset_fits(kMaxCurveBytes, kMaxCurveBytes - 4, 8) &&
              !curve_offset_fits(kMaxCurveBytes, 2, 4),
          "curve_offset_fits 4-byte float alignment & bounds");
}

void test_pending_bitset_and_extra_records() {
    check(pending_bitset_words(16) == 1 && pending_bitset_bytes(16) == 8, "16 bits = 1 word / 8 B");
    check(pending_bitset_words(17) == 1 && pending_bitset_bytes(17) == 8, "17 bits = 1 word / 8 B");
    check(pending_bitset_words(63) == 1 && pending_bitset_bytes(63) == 8, "63 bits = 1 word / 8 B");
    check(pending_bitset_words(64) == 1 && pending_bitset_bytes(64) == 8, "64 bits = 1 word / 8 B");
    check(pending_bitset_words(65) == 2 && pending_bitset_bytes(65) == 16, "65 bits = 2 words / 16 B");
    check(pending_bitset_words(128) == 2 && pending_bitset_bytes(128) == 16, "128 bits = 2 words / 16 B");
    check(pending_bitset_words(129) == 3 && pending_bitset_bytes(129) == 24, "129 bits = 3 words / 24 B");

    check(pending_last_word_mask(16) == 0xffffull, "16-bit tail mask");
    check(pending_last_word_mask(17) == 0x1ffffull, "17-bit partial word mask");
    check(pending_last_word_mask(63) == 0x7fffffffffffffffull, "63-bit partial word mask");
    check(pending_last_word_mask(64) == ~0ull, "64-bit full word mask");
    check(pending_last_word_mask(65) == 0x1ull, "65-bit partial last word has only bit 0 valid");
    check(pending_last_word_mask(127) == 0x7fffffffffffffffull, "127-bit partial last word");
    check(pending_last_word_mask(128) == ~0ull, "128-bit full last word");

    FakeCode code;
    // Fill 100 curve records (40 B each) with 0xA5; records 0..15 must be untouched, 16..99 all zero!
    std::memset(code.ptr(kHeapBase, 100 * kCurveRecordStride), 0xA5, 100 * kCurveRecordStride);
    check(init_extra_curve_records(code, kHeapBase, 100), "init_extra_curve_records(100) succeeds");
    bool head_untouched = true, tail_zeroed = true;
    for (size_t i = 0; i < 16 * kCurveRecordStride; ++i)
        if (code.heap[i] != 0xA5) head_untouched = false;
    for (size_t i = 16 * kCurveRecordStride; i < 100 * kCurveRecordStride; ++i)
        if (code.heap[i] != 0) tail_zeroed = false;
    check(head_untouched && tail_zeroed, "records 0..15 untouched by helper, records 16..99 zero-initialized");

    // Partial last word zeroing (65 bits -> 2 words = 16 B, high 63 bits of word 1 must be 0!).
    const uintptr_t bits_addr = kHeapBase + 0x10000;
    std::memset(code.ptr(bits_addr, 24), 0xFF, 24);
    check(zero_pending_bitset(code, bits_addr, 65), "zero_pending_bitset(65) succeeds");
    uint64_t w0 = 1, w1 = 1, guard = 0;
    std::memcpy(&w0, code.ptr(bits_addr, 8), 8);
    std::memcpy(&w1, code.ptr(bits_addr + 8, 8), 8);
    std::memcpy(&guard, code.ptr(bits_addr + 16, 8), 8);
    check(w0 == 0 && w1 == 0 && (w1 & ~pending_last_word_mask(65)) == 0 && guard == ~0ull,
          "pending bitset zeroes both words including unused bits 1..63 of partial last word without overrunning");

    // Bitset polarity (0 = idle, 1 = pending), LSB-first addressing across the 63/64 word border,
    // and patched AND [rdi], 0xffffffff (sign-extended to ~0ULL) preserving 0 = idle without setting stray bits!
    uint64_t words[2] = {w0, w1};
    words[0] &= static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(0xffffffffu)));
    check(words[0] == 0 && words[1] == 0, "patched AND sign-extended 0xffffffff keeps zeroed word 0 idle (polarity 0)");
    auto mark_pending = [&](uint32_t idx) { words[idx / 64u] |= (uint64_t{1} << (idx & 63u)); };
    auto is_pending = [&](uint32_t idx) { return (words[idx / 64u] & (uint64_t{1} << (idx & 63u))) != 0; };
    mark_pending(63);
    mark_pending(64);
    check(words[0] == (uint64_t{1} << 63) && words[1] == 1ull && is_pending(63) && is_pending(64) &&
              !is_pending(62) && !is_pending(65) && (words[1] & ~pending_last_word_mask(65)) == 0,
          "pending bitset polarity (0=idle, 1=pending) and LSB-first 63/64 word-border addressing");
}

void test_sound_patch_group_and_rollback() {
    FakeCode code;
    code.load_client_27410447();
    const std::vector<uint8_t> stock_snapshot = code.text;

    SoundHandles h{};
    check(apply_sound_group(code, 32, /*already_started=*/true, h).status == PatchStatus::Late,
          "late sound patch writes nothing");
    check(code.text == stock_snapshot, "late sound patch leaves code bit-identical");

    // Apply target 32: verify safe write order (alloc bytes -> capacity -> map request LAST!).
    const auto res = apply_sound_group(code, 32, false, h);
    check(res.status == PatchStatus::Installed && res.site_count == 3, "sound group applies 3 sites");
    check(code.write_order.size() == 3 &&
              code.write_order[0] == kSoundRecSite + kMovEdxImmOff &&
              code.write_order[1] == kSoundRecSite + kSoundRecCountImmOff &&
              code.write_order[2] == kSoundMapSite + kMovR8dImmOff,
          "sound patch order writes backing bytes & capacity BEFORE map request");
    check(code.u32(kSoundRecSite + kMovEdxImmOff) == 32 * 16 &&
              code.u32(kSoundRecSite + kSoundRecCountImmOff) == 32 &&
              code.u32(kSoundMapSite + kMovR8dImmOff) == 32,
          "sound sites hold target 32 / 512 B");
    check(restore_sound_group(code, 32, h) && code.text == stock_snapshot,
          "restore_sound_group restores stock bit-for-bit");

    // Rollback at EVERY prefix (fail at write 0, 1, 2)!
    for (int fail_idx = 0; fail_idx < 3; ++fail_idx) {
        FakeCode c;
        c.load_client_27410447();
        c.fail_at = fail_idx;
        SoundHandles fh{};
        const auto fr = apply_sound_group(c, 48, false, fh);
        check(fr.status == PatchStatus::WriteFailed && c.text == stock_snapshot,
              "sound patch rollback clean on failure at prefix " + std::to_string(fail_idx));
    }

    FakeCode redirected;
    redirected.load_client_27410447();
    *redirected.ptr(kSoundMapSite + 10, 1) ^= 1;
    check(apply_sound_group(redirected, 32, false, h).status == PatchStatus::Differs && !redirected.patch_calls,
          "changed sound map callee prevents all writes");

    // Foreign bytes on any of the 3 sites blocks patching and leaves foreign bytes untouched!
    for (uintptr_t addr : {kSoundRecSite + kMovEdxImmOff, kSoundRecSite + kSoundRecCountImmOff,
                           kSoundMapSite + kMovR8dImmOff}) {
        FakeCode c;
        c.load_client_27410447();
        const uint32_t alien = 0x12345678u;
        std::memcpy(c.ptr(addr, 4), &alien, 4);
        const auto snap = c.text;
        check(sound_group_foreign(c), "foreign sound operand detected");
        SoundHandles fh{};
        check(apply_sound_group(c, 48, false, fh).status == PatchStatus::Foreign && c.text == snap,
              "foreign sound site blocks group and leaves foreign bytes untouched");
    }
}

void test_curve_patch_group_and_rollback() {
    FakeCode base;
    base.load_client_27410447();
    const std::vector<uint8_t> stock_snapshot = base.text;

    // 1. Bytes-only growth (curves=16, bytes=16384): ONLY 2 byte sites written!
    {
        FakeCode c = base;
        CurveHandles h{};
        const auto r = apply_curve_group(c, 16, 16384, false, h);
        check(r.status == PatchStatus::Installed && r.site_count == 2, "bytes-only curve patch writes ONLY 2 sites");
        check(c.write_order.size() == 2 &&
                  c.write_order[0] == kCurveGpuSite + kCurveGpuBytesImmOff &&
                  c.write_order[1] == kCurveAllocSite + kCurveAllocBytesImmOff,
              "bytes-only writes GPU buffer bytes BEFORE allocator bytes");
        check(c.u32(kCurveGpuSite + kCurveGpuBytesImmOff) == 16384 &&
                  c.u32(kCurveAllocSite + kCurveAllocBytesImmOff) == 16384 &&
                  c.u32(kCurveMapSite + kMovR8dImmOff) == 16,
              "bytes-only keeps curve map at 16");
        check(restore_curve_group(c, 16, 16384, h) && c.text == stock_snapshot,
              "bytes-only restore returns bit-identical stock");
    }

    // 2. Curves-only at N=20 (<=64: pending_bytes stays 8 -> 7 active sites, bytes stay 8192).
    {
        FakeCode c = base;
        CurveHandles h{};
        const auto r = apply_curve_group(c, 20, 8192, false, h);
        check(r.status == PatchStatus::Installed && r.site_count == 7, "curves=20,bytes=8192 writes 7 sites");
        check(c.u32(kCurveRecSite + kMovEdxImmOff) == 20 * 40 &&
                  c.u32(kCurvePendAlloc + kMovEdxImmOff) == 8 &&
                  c.u8(kCurvePendFast + kCurvePendFastCmpImmOff) == kForceCurvePendingSlowCmp &&
                  c.u32(kCurvePendAlloc + kCurvePendMaskImmOff) == 0xffffffffu &&
                  c.u32(kCurveGpuSite + kCurveGpuBytesImmOff) == 8192 &&
                  c.write_order.back() == kCurveMapSite + kMovR8dImmOff,
              "curves=20 patches counts, mask, slow-path guard, and map request LAST");
        check(restore_curve_group(c, 20, 8192, h) && c.text == stock_snapshot,
              "curves=20 restore returns bit-identical stock");
    }

    // 3. Combined growth (curves=65, bytes=16384): ALL 10 sites written in safe order!
    {
        FakeCode c = base;
        CurveHandles h{};
        const auto r = apply_curve_group(c, 65, 16384, false, h);
        check(r.status == PatchStatus::Installed && r.site_count == 10, "curves=65,bytes=16384 writes all 10 sites");
        check(c.u32(kCurveRecSite + kMovEdxImmOff) == 65 * 40 &&
                  c.u32(kCurvePendAlloc + kMovEdxImmOff) == 16 &&
                  c.u8(kCurvePendFast + kCurvePendFastCmpImmOff) == kForceCurvePendingSlowCmp &&
                  c.u32(kCurveRecSite + kCurveRecCountImmOff) == 65 &&
                  c.u32(kCurvePendAlloc + kCurvePendBitsImmOff) == 65 &&
                  c.u32(kCurvePendAlloc + kCurvePendMaskImmOff) == 0xffffffffu &&
                  c.u32(kCurveGpuSite + kCurveGpuBytesImmOff) == 16384 &&
                  c.u32(kCurveAllocSite + kMovR9dImmOff) == 65 &&
                  c.u32(kCurveAllocSite + kCurveAllocBytesImmOff) == 16384 &&
                  c.u32(kCurveMapSite + kMovR8dImmOff) == 65,
              "all 10 curve operands match 65 curves / 16384 B");
        check(c.write_order.front() == kCurveRecSite + kMovEdxImmOff &&
                  c.write_order.back() == kCurveMapSite + kMovR8dImmOff,
              "backing written first, map limit written LAST");
        check(restore_curve_group(c, 65, 16384, h) && c.text == stock_snapshot,
              "all-10 restore returns bit-identical stock");
    }

    // 4. Rollback at EVERY prefix 0..9!
    for (int fail_idx = 0; fail_idx < 10; ++fail_idx) {
        FakeCode c = base;
        c.fail_at = fail_idx;
        CurveHandles fh{};
        const auto fr = apply_curve_group(c, 65, 16384, false, fh);
        check(fr.status == PatchStatus::WriteFailed && c.text == stock_snapshot,
              "curve patch rollback clean on failure at prefix " + std::to_string(fail_idx));
    }

    for (const uintptr_t addr : {kCurveMapSite + 10, kCurveGpuSite + 0x3f, kCurveAllocSite + 0x1a,
                                 kCurveRecSite + 0x1c4}) {
        FakeCode c = base;
        *c.ptr(addr, 1) ^= 1;
        CurveHandles fh{};
        check(apply_curve_group(c, 65, 16384, false, fh).status == PatchStatus::Differs && !c.patch_calls,
              "changed curve callee or last initializer prevents all writes");
    }

    // 5. Foreign edit on ANY site (even an unchanged count site during bytes-only growth!) blocks patching!
    {
        FakeCode c = base;
        const uint32_t alien = 99;
        std::memcpy(c.ptr(kCurveMapSite + kMovR8dImmOff, 4), &alien, 4);
        const auto snap = c.text;
        check(curve_group_foreign(c), "foreign curve map detected");
        CurveHandles fh{};
        check(apply_curve_group(c, 16, 16384, false, fh).status == PatchStatus::Foreign && c.text == snap,
              "foreign curve count blocks bytes-only growth and preserves foreign bytes");
    }
}

void test_live_verification_budget_and_retraction() {
    // Live sound verification
    LiveSoundSystem ls{};
    ls.readable = true;
    ls.map_bits = ls.map_keys = ls.map_vals = ls.records_ptr = 0x1000;
    ls.map_buckets = 64;
    ls.map_limit = 32;
    ls.records_cap = 32;
    check(verified_live_sounds(ls) == 32, "verified_live_sounds 32");
    ls.records_cap = 20;
    check(verified_live_sounds(ls) == 20, "verified_live_sounds takes minimum of map_limit & records_cap");
    ls.records_ptr = 0;
    check(verified_live_sounds(ls) == 0, "null sound records pointer verifies 0");

    // Live curve verification (records_inited clamp + independent OffsetAllocator array null checks!)
    LiveCurveSystem lc{};
    lc.readable = true;
    lc.map_bits = lc.map_keys = lc.map_vals = lc.records_ptr = lc.pending_words = lc.gpu_buf = 0x2000;
    lc.map_buckets = 128;
    lc.map_limit = 65;
    lc.records_cap = 65;
    lc.pending_bits = 65;
    lc.alloc_size = 16384;
    lc.alloc_max_nodes = 67;
    lc.alloc_nodes_ptr = lc.alloc_used_bits_ptr = lc.alloc_free_nodes_ptr = 0x3000;
    lc.alloc_nodes_count = lc.alloc_used_bits_count = lc.alloc_free_nodes_count = 67;
    check(verified_live_curves(lc, 65) == 65 && verified_live_curve_bytes(lc, 16384) == 16384,
          "live curves=65 & bytes=16384 verified");
    check(verified_live_curves(lc, 16) == 16, "uninitialized records 16..64 clamps verified_live_curves to stock 16");
    lc.alloc_free_nodes_ptr = 0;
    check(verified_live_curves(lc, 65) == 0 && verified_live_curve_bytes(lc, 16384) == 0,
          "null OffsetAllocator backing array invalidates both live curve counts and bytes");

    // Budget duplicate sound keys, two distinct curve GUIDs sharing data, and curve GUID replacement!
    kvb::Budget b;
    kvb::Guid g1{}, g2{};
    g1.b[0] = 1;
    g2.b[0] = 2;
    kvb::BudgetNeed n1;
    n1.sounds = {"s_a", "s_a", "s_b"};
    n1.curve_entries = {{g1, 2048, false, 0, "m1"}, {g2, 2048, false, 0, "m1"}};
    auto c1 = b.check_add(n1);
    check(c1.ok && c1.new_sounds == 2 && c1.new_curves == 2 && c1.curve_bytes_needed == 4096 && b.commit_add(n1, &c1),
          "duplicate sound counts once; two distinct curve GUIDs sharing sample size charge twice");

    // Replacing g1 (2048 -> 1024) charges net -1024 and 0 new curve slots!
    kvb::BudgetNeed n2;
    n2.sounds = {"s_a"};
    n2.curve_entries = {{g1, 1024, false, 0, "m2"}};
    auto c2 = b.check_add(n2);
    check(c2.ok && c2.new_sounds == 0 && c2.new_curves == 0 && c2.curve_bytes_delta == -1024 && b.commit_add(n2, &c2) &&
              b.used_curves() == 2 && b.used_curve_bytes() == 3072,
          "replacing curve GUID charges net delta and 0 new curve slots");

    // Retraction planners (sound & curve whole-mod in loader order)
    std::vector<SoundRefusal> sref;
    auto sdrop = plan_sound_retraction({{"m1", {"a", "b", "c"}}, {"m2", {"c", "d", "e", "f"}}, {"m3", {"g"}}}, 12, 16,
                                       &sref);
    check(sdrop == std::vector<std::string>{"m2"} && sref.size() == 1 && sref[0].needed == 3 && sref[0].room == 1,
          "sound retraction skips oversized m2 (3 new, 1 left) while retaining m1 (3) and m3 (1)");

    std::vector<CurveRefusal> cref;
    auto cdrop = plan_curve_retraction(
        {{"c1", {{{1}, 4096, false, 0}}}, {"c2", {{{2}, 4096, false, 0}}}, {"c3", {{{3}, 1024, false, 0}}}}, 8, 2048,
        16, 8192, &cref);
    check(cdrop == std::vector<std::string>{"c2"} && cref.size() == 1 && cref[0].bytes_over,
          "curve retraction drops c2 over 8192 B while retaining c1 (4096) and c3 (1024)");

    // Late admission checks
    LateSoundInput lsi{6, 10, 1, 16, kMaxSounds, true, true, true};
    auto lsd = admit_late_sounds(lsi);
    check(lsd.status == LateStatus::WaitForNextStart && lsd.next_start_capacity == 20,
          "late 17th sound waits for next start with capacity 20");
    lsi.allow_next_start = false;
    check(admit_late_sounds(lsi).status == LateStatus::Refused, "REQUIRE_REGISTERED refuses sound past active table");
}

}  // namespace

int main() {
    test_sound_planning_boundaries();
    test_curve_and_bytes_planning_and_oa_slack();
    test_pending_bitset_and_extra_records();
    test_sound_patch_group_and_rollback();
    test_curve_patch_group_and_rollback();
    test_live_verification_budget_and_retraction();
    std::printf("test_effect_room: %d passed, %d failed\n", passes, failures);
    return failures ? 1 : 0;
}
