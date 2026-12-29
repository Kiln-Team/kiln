// SPDX-License-Identifier: MIT
// Host tests of water_reset.h: coordinate conversion, rounding, negative coordinates, chunk edges, Y-first merging,
// per-8m-chunk limit enforcement (5,000 kept chunks and pathological overflow), faithful models of WaterSceneReset
// (S:0x8f48c0) and WaterReloadChunk (S:0x8ccfc0), world change/unload isolation, and invalid/missing sigdb layout.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <vector>

#include "../water_reset.h"

using namespace kb::water_reset;

namespace {

int g_checks = 0;
int g_fail = 0;

void check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) {
        ++g_fail;
        std::printf("FAIL: %s\n", what);
    }
}

struct IntBox6 {
    int32_t min[3]{};
    int32_t max[3]{};
};

// Faithful model of WaterSceneReset (S:0x8f48c0 / C:0x118c660) on one 256 m SceneChunk.
// Uses closed float overlap (comiss; jb skip), clamps to each 8 m chunk, converts via floorf(lo*2) / ceilf(hi*2),
// and flags overflow if any 8 m chunk collects more than `reset_limit` (255) IntBox6 entries.
struct ResetModelResult {
    bool overflowed = false;
    size_t max_boxes_in_chunk = 0;
    // Per 8 m chunk (dx, dz) inside the scene: collected IntBox6 list (empty => chunk deleted).
    std::map<std::pair<int, int>, std::vector<IntBox6>> kept_boxes;
};

ResetModelResult run_game_scene_reset(uint32_t scene_x, uint32_t scene_z, const Span& boxes, size_t reset_limit) {
    ResetModelResult res{};
    const uint32_t base_wx = scene_x * static_cast<uint32_t>(kSceneWaterChunks);
    const uint32_t base_wz = scene_z * static_cast<uint32_t>(kSceneWaterChunks);
    for (int dx = 0; dx < kSceneWaterChunks; ++dx) {
        for (int dz = 0; dz < kSceneWaterChunks; ++dz) {
            const uint32_t wx = base_wx + static_cast<uint32_t>(dx);
            const uint32_t wz = base_wz + static_cast<uint32_t>(dz);
            const float cmin[3] = {static_cast<float>(wx * 8u), 0.0f, static_cast<float>(wz * 8u)};
            const float cmax[3] = {cmin[0] + 8.0f, 4096.0f, cmin[2] + 8.0f};
            std::vector<IntBox6> list;
            for (uint64_t i = 0; i < boxes.count; ++i) {
                const AABB32& b = boxes.data[i];
                if (!aabb_overlaps_reset_chunk(b, wx, wz)) continue;
                if (list.size() >= reset_limit) {
                    res.overflowed = true;
                    break;
                }
                IntBox6 ib{};
                for (int a = 0; a < 3; ++a) {
                    const float lo = std::max(cmin[a], b.min[a]);
                    const float hi = std::min(cmax[a], b.max[a]);
                    ib.min[a] = static_cast<int32_t>(std::floor(lo * 2.0f));
                    ib.max[a] = static_cast<int32_t>(std::ceil(hi * 2.0f));
                }
                list.push_back(ib);
            }
            if (list.size() > res.max_boxes_in_chunk) res.max_boxes_in_chunk = list.size();
            if (!list.empty()) res.kept_boxes[{dx, dz}] = std::move(list);
        }
    }
    return res;
}

bool cell_in_any(const std::vector<IntBox6>& boxes, int32_t cx, int32_t cy, int32_t cz) {
    for (const IntBox6& b : boxes) {
        if (cx >= b.min[0] && cx < b.max[0] && cy >= b.min[1] && cy < b.max[1] && cz >= b.min[2] && cz < b.max[2])
            return true;
    }
    return false;
}

// Faithful model of WaterReloadChunk (S:0x8ccfc0 / C:0x1164f80) on one 8 m chunk (wx, wz).
// Reads sim_world + base_boxes (Span), uses unsigned cell overlap (jbe/jae) and fixed 32-entry stack array.
struct ReloadModelResult {
    bool overflowed = false;
    bool overwrote_whole_chunk = false;  // true when 0 boxes overlapped -> game deletes preserved chunk and loads baked
    std::vector<IntBox6> merge_boxes;
};

ReloadModelResult run_game_reload_chunk(uint32_t wx, uint32_t wz, const Span& world_base_boxes, size_t reload_limit) {
    ReloadModelResult res{};
    const uint32_t cx0 = wx * static_cast<uint32_t>(kWaterChunkCells);
    const uint32_t cx1 = cx0 + static_cast<uint32_t>(kWaterChunkCells);
    const uint32_t cz0 = wz * static_cast<uint32_t>(kWaterChunkCells);
    const uint32_t cz1 = cz0 + static_cast<uint32_t>(kWaterChunkCells);
    for (uint64_t i = 0; i < world_base_boxes.count; ++i) {
        const AABB32& b = world_base_boxes.data[i];
        if (!aabb_overlaps_reload_chunk(b, wx, wz)) continue;
        if (res.merge_boxes.size() >= reload_limit) {
            res.overflowed = true;
            break;
        }
        const uint32_t lo_x = std::max(cx0, float_to_u32_trunc(std::floor(b.min[0] * 2.0f)));
        const uint32_t lo_y = float_to_u32_trunc(std::floor(b.min[1] * 2.0f));
        const uint32_t lo_z = std::max(cz0, float_to_u32_trunc(std::floor(b.min[2] * 2.0f)));
        const uint32_t hi_x = std::min(cx1, float_to_u32_trunc(std::ceil(b.max[0] * 2.0f)));
        const uint32_t hi_y = std::min(static_cast<uint32_t>(kMaxCellY), float_to_u32_trunc(std::ceil(b.max[1] * 2.0f)));
        const uint32_t hi_z = std::min(cz1, float_to_u32_trunc(std::ceil(b.max[2] * 2.0f)));
        res.merge_boxes.push_back(IntBox6{
            {static_cast<int32_t>(lo_x), static_cast<int32_t>(lo_y), static_cast<int32_t>(lo_z)},
            {static_cast<int32_t>(hi_x), static_cast<int32_t>(hi_y), static_cast<int32_t>(hi_z)},
        });
    }
    res.overwrote_whole_chunk = res.merge_boxes.empty();
    return res;
}

// End-to-end harness mimicking water_reset.cpp's hooks + world session state (world switch, unload, missing pattern).
struct WorldHarness {
    Layout layout{0x40, 0x78, 0x84, 0x8c, 0x1330, 0x1338, 255, 32};
    bool feature_on = true;
    const void* reset_sim = nullptr;
    bool drop_warned = false;
    int drop_warnings = 0;
    int32_t origin[3]{0, 0, 0};
    std::vector<AABB32> sim_base_boxes;
    Span live_base_boxes{};  // mirrors [sim_world + base_boxes]
    std::set<std::array<int32_t, 3>> kept_chunks;

    void sync_live_span() {
        live_base_boxes.data = sim_base_boxes.data();
        live_base_boxes.count = static_cast<uint64_t>(sim_base_boxes.size());
    }

    void close_world() {
        reset_sim = nullptr;
        kept_chunks.clear();
        sim_base_boxes.clear();
        sync_live_span();
        drop_warned = false;
    }

    std::vector<std::array<int32_t, 3>> snapshot_xz(const ChunkRangeXZ& r) const {
        std::vector<std::array<int32_t, 3>> out;
        if (!r.valid()) return out;
        auto it = kept_chunks.lower_bound({r.min_kx, INT32_MIN, INT32_MIN});
        for (; it != kept_chunks.end() && (*it)[0] <= r.max_kx; ++it) {
            if ((*it)[2] >= r.min_kz && (*it)[2] <= r.max_kz) out.push_back(*it);
        }
        return out;
    }

    ResetModelResult scene_reset(uint32_t scene_x, uint32_t scene_z, Stats* out_stats = nullptr) {
        sync_live_span();
        // WaterSceneResetDispatch filters sim_base_boxes to boxes overlapping this scene.
        std::vector<AABB32> native_for_scene = sim_base_boxes;
        Span span{native_for_scene.data(), static_cast<uint64_t>(native_for_scene.size())};
        std::vector<AABB32> combined;
        Stats st{};
        if (feature_on && layout.valid()) {
            const ChunkRangeXZ range = scene_chunk_range_xz(scene_x, scene_z, origin);
            const auto kept = snapshot_xz(range);
            if (!kept.empty()) {
                build_scene_reset_boxes(scene_x, scene_z, origin, native_for_scene.data(), native_for_scene.size(), kept,
                                        static_cast<size_t>(layout.reset_box_limit), combined, st);
                if (st.dropped_boxes > 0 && !drop_warned) {
                    drop_warned = true;
                    ++drop_warnings;
                }
                if (st.kiln_boxes_added > 0 && !combined.empty()) {
                    reset_sim = this;
                    span.data = combined.data();
                    span.count = static_cast<uint64_t>(combined.size());
                }
            }
        }
        if (out_stats) *out_stats = st;
        return run_game_scene_reset(scene_x, scene_z, span, static_cast<size_t>(layout.reset_box_limit > 0 ? layout.reset_box_limit : 255));
    }

    ReloadModelResult reload_chunk(uint32_t wx, uint32_t wz, bool simulate_unwind = false, Stats* out_stats = nullptr) {
        sync_live_span();
        const Span before = live_base_boxes;
        std::vector<AABB32> temp;
        Stats st{};
        bool swapped = false;
        if (feature_on && layout.valid() && reset_sim == this) {
            const ChunkRangeXZ range = water_chunk_range_xz(wx, wz, origin);
            const auto kept = snapshot_xz(range);
            if (!kept.empty()) {
                build_reload_chunk_boxes(wx, wz, origin, before.data, static_cast<size_t>(before.count), kept,
                                         static_cast<size_t>(layout.reload_box_limit), temp, st);
                if (st.dropped_boxes > 0 && !drop_warned) {
                    drop_warned = true;
                    ++drop_warnings;
                }
                if (st.kiln_boxes_added > 0 && !temp.empty()) {
                    live_base_boxes.data = temp.data();
                    live_base_boxes.count = static_cast<uint64_t>(temp.size());
                    swapped = true;
                }
            }
        }
        if (out_stats) *out_stats = st;
        ReloadModelResult r{};
        if (!simulate_unwind) {
            r = run_game_reload_chunk(wx, wz, live_base_boxes, static_cast<size_t>(layout.reload_box_limit > 0 ? layout.reload_box_limit : 32));
        }
        // After hook always restores saved {data, count} even on unwind.
        if (swapped) live_base_boxes = before;
        check(live_base_boxes.data == before.data && live_base_boxes.count == before.count,
              "WaterReloadChunk After restores world+base_boxes {data, count} identically");
        return r;
    }
};

void test_reload_restore() {
    const auto copy = [](void* dst, const void* src, size_t n) {
        std::memcpy(dst, src, n);
        return true;
    };
    ReloadFrames calls;
    AABB32 bases[2]{};
    Span live{bases, 2}, other{};
    calls.enter();
    auto& outer = calls.current().boxes;
    outer.resize(3);
    check(calls.substitute(&live, live, {outer.data(), 3}, copy), "outer reload swaps");
    calls.enter();
    check(calls.restore(copy) && live.data == outer.data() && live.count == 3,
          "a cancelled or skipped inner call cannot restore the outer swap");
    calls.enter();
    const Span* original = calls.native_for(&live);
    check(original && original->data == bases && original->count == 2 && !calls.native_for(&other),
          "nested planning sees the original bases for this world alone");
    check(calls.substitute(&live, live, {bases, 2}, copy), "unkept nested chunk sees all bases");
    calls.enter();
    auto& nested = calls.current().boxes;
    nested.resize(32);
    check(calls.substitute(&live, live, {nested.data(), 32}, copy), "third call swaps independently");
    check(calls.restore(copy) && live.data == bases && live.count == 2, "unwind to unkept call");
    check(calls.restore(copy) && live.data == outer.data() && live.count == 3, "unwind to kept call");
    check(calls.restore(copy) && live.data == bases && live.count == 2, "outer unwind restores game array");
    calls.enter();
    const auto partial = [](void* dst, const void* src, size_t) {
        std::memcpy(dst, src, sizeof(void*));
        return false;
    };
    check(!calls.substitute(&live, live, {outer.data(), 3}, partial) && live.data == bases,
          "partial span copy rolls back before the game reads it");
    check(calls.restore(copy) && live.data == bases && live.count == 2, "After retries the failed swap rollback");
}

void test_nested_spans() {
    kb::scene_reset::CallFrames<> frames;
    frames.enter();
    frames.leave();
    check(frames.slots.empty(), "an empty reset allocates no span storage");
    frames.enter();
    frames.current().boxes.resize(1);
    frames.current().boxes.front().min[0] = 42;
    const Span* outer = frames.current().publish();
    const Span copied = *outer;  // the voxel wrapper makes this copy, the water reset reads the span directly
    frames.enter();
    frames.current().boxes.resize(1024);
    (void)frames.current().publish();
    frames.leave();
    check(outer->data == copied.data && outer->count == 1 && copied.data[0].min[0] == 42,
          "a larger nested reset leaves both the outer span and its buffer live");
    frames.leave();
    frames.enter();
    check(frames.current().publish() == outer, "the next top-level call reuses storage");
    frames.leave();
}

// 1. Box conversion: units, rounding, negative coordinates, chunk edges, unaligned origins, zero leakage.
void test_box_conversion_and_edges() {
    // A native box spanning the entire scene must count towards the cap even for out-of-int endpoints.
    constexpr float huge = std::numeric_limits<float>::max();
    int x0, x1, z0, z1;
    scene_candidate_chunk_span(AABB32{{-huge, 0, -huge}, 0, {huge, 1, huge}, 0}, 1, 1, x0, x1, z0, z1);
    check(x0 == 0 && x1 == 31 && z0 == 0 && z1 == 31, "clip before narrowing native chunk ranges");
    // Zero origin, positive chunk (kx=1, ky=2, kz=3) -> world metres [16,32]x[32,48]x[48,64], cells [32,64)x[64,96)x[96,128).
    const int32_t origin0[3] = {0, 0, 0};
    const int64_t scene_lo[3] = {0, 0, 0};
    const int64_t scene_hi[3] = {512, 8192, 512};
    AABB32 box{};
    const bool ok0 = chunk_box_to_sim_aabb(ChunkBox{{1, 2, 3}, {1, 2, 3}}, origin0, scene_lo, scene_hi, box);
    check(ok0, "positive chunk converts cleanly");
    check(box.min[0] == 16.0f + kInsetMetres && box.max[0] == 32.0f - kInsetMetres, "X bounds use 16 m unit and 0.0625 m inset");
    check(box.min[1] == 32.0f + kInsetMetres && box.max[1] == 48.0f - kInsetMetres, "Y bounds use 16 m unit and 0.0625 m inset");
    check(box.min[2] == 48.0f + kInsetMetres && box.max[2] == 64.0f - kInsetMetres, "Z bounds use 16 m unit and 0.0625 m inset");
    check(static_cast<int32_t>(std::floor(box.min[0] * 2.0f)) == 32 && static_cast<int32_t>(std::ceil(box.max[0] * 2.0f)) == 64,
          "floorf/ceilf recover exact half-metre cells [32, 64)");

    // Adjacent 8 m water chunks MUST NOT overlap (wx=1 is [8,16], wx=4 is [32,40], wz=5 is [40,48], wz=8 is [64,72]).
    check(!aabb_overlaps_reset_chunk(box, 1, 6), "closed overlap skips adjacent wx-1 chunk (zero leakage)");
    check(!aabb_overlaps_reset_chunk(box, 4, 6), "closed overlap skips adjacent wx+1 chunk (zero leakage)");
    check(!aabb_overlaps_reset_chunk(box, 2, 5), "closed overlap skips adjacent wz-1 chunk (zero leakage)");
    check(!aabb_overlaps_reset_chunk(box, 2, 8), "closed overlap skips adjacent wz+1 chunk (zero leakage)");
    check(aabb_overlaps_reset_chunk(box, 2, 6) && aabb_overlaps_reset_chunk(box, 3, 7), "interior 8 m chunks overlap");
    check(!aabb_overlaps_reload_chunk(box, 1, 6) && !aabb_overlaps_reload_chunk(box, 4, 6),
          "WaterReloadChunk skips adjacent 8 m chunks");
    check(aabb_overlaps_reload_chunk(box, 2, 6) && aabb_overlaps_reload_chunk(box, 3, 7),
          "WaterReloadChunk matches interior 8 m chunks");

    // Negative world coordinates with positive simulation origin (e.g. origin = +2048 cells = +1024 m).
    // World chunk kx=-1 covers world [-16, 0] m -> world cells [-32, 0) -> sim cells [2016, 2048) = sim metres [1008, 1024].
    const int32_t origin_pos[3] = {2048, 0, 2048};
    const ChunkRangeXZ r_neg = scene_chunk_range_xz(3, 3, origin_pos);  // sim cells [1536, 2048) -> world [-512, 0) -> kx in [-16, -1]
    check(r_neg.min_kx == -16 && r_neg.max_kx == -1 && r_neg.min_kz == -16 && r_neg.max_kz == -1,
          "scene_chunk_range_xz handles negative world chunks cleanly");
    const int64_t s3_lo[3] = {1536, 0, 1536};
    const int64_t s3_hi[3] = {2048, 8192, 2048};
    AABB32 neg_box{};
    check(chunk_box_to_sim_aabb(ChunkBox{{-1, 0, -1}, {-1, 0, -1}}, origin_pos, s3_lo, s3_hi, neg_box),
          "negative chunk kx=-1, kz=-1 converts cleanly with positive sim origin");
    check(neg_box.min[0] == 1008.0f + kInsetMetres && neg_box.max[0] == 1024.0f - kInsetMetres,
          "kx=-1 maps to sim [1008+inset, 1024-inset]");
    check(aabb_overlaps_reload_chunk(neg_box, 126, 126) && aabb_overlaps_reload_chunk(neg_box, 127, 127),
          "kx=-1 overlaps 8 m chunks 126..127");
    check(!aabb_overlaps_reset_chunk(neg_box, 125, 126) && !aabb_overlaps_reset_chunk(neg_box, 128, 126),
          "kx=-1 does not leak to 8 m chunks 125 or 128");

    // Chunk straddling sim-local 0 (kx=-32 with origin_x=1000 -> world cells [-1024, -992) -> sim cells [-24, +8)).
    // Must clamp min to cell 0 so WaterReloadChunk's unsigned u32 comparison does NOT wrap negative to 0xffffffe8!
    const int32_t origin_straddle[3] = {1000, 0, 1000};
    const ChunkRangeXZ r_straddle = water_chunk_range_xz(0, 0, origin_straddle);
    check(r_straddle.min_kx == -32 && r_straddle.max_kx == -31, "unaligned origin straddling chunk finds kx=-32..-31");
    AABB32 clamped_box{};
    check(chunk_box_to_sim_aabb(ChunkBox{{-32, 0, -32}, {-32, 0, -32}}, origin_straddle, scene_lo, scene_hi, clamped_box),
          "chunk straddling sim-local 0 clamps cleanly to [0, 8) cells");
    check(clamped_box.min[0] == kInsetMetres && clamped_box.max[0] == 4.0f - kInsetMetres,
          "clamped min is +0.0625 m (non-negative), max is 4 - 0.0625 m");
    check(aabb_overlaps_reload_chunk(clamped_box, 0, 0),
          "clamped straddling box passes WaterReloadChunk unsigned overlap test");
    const ReloadModelResult r_str = run_game_reload_chunk(0, 0, Span{&clamped_box, 1}, 32);
    check(!r_str.overwrote_whole_chunk && r_str.merge_boxes.size() == 1 &&
              r_str.merge_boxes[0].min[0] == 0 && r_str.merge_boxes[0].max[0] == 8,
          "WaterReloadChunk recovers exact clamped cells [0, 8) without unsigned wrap");

    // Completely negative in sim-local space (ky=-1 with origin_y=0 -> sim Y [-32, 0)): rejected cleanly.
    check(!chunk_box_to_sim_aabb(ChunkBox{{0, -1, 0}, {0, -1, 0}}, origin0, scene_lo, scene_hi, box),
          "chunk wholly below Y=0 is skipped");
    // Chunk straddling Y=8192 (ky=255 -> [8160, 8192), ky=256 -> [8192, 8224)): ky=255 kept, ky=256 skipped.
    check(chunk_box_to_sim_aabb(ChunkBox{{0, 255, 0}, {0, 255, 0}}, origin0, scene_lo, scene_hi, box) &&
              box.max[1] == 4096.0f - kInsetMetres,
          "topmost valid Y chunk ky=255 maps to max 4096 - inset");
    check(!chunk_box_to_sim_aabb(ChunkBox{{0, 256, 0}, {0, 256, 0}}, origin0, scene_lo, scene_hi, box),
          "chunk at ky=256 above 4096 m is skipped");

    // Non-8m-aligned origin (origin = {5, 3, 7} cells = {2.5, 1.5, 3.5} m): exact half-metre clipping at chunk edge!
    const int32_t origin_odd[3] = {5, 3, 7};
    WorldHarness h;
    h.origin[0] = origin_odd[0];
    h.origin[1] = origin_odd[1];
    h.origin[2] = origin_odd[2];
    h.kept_chunks.insert({1, 2, 1});  // sim cells [37, 69) x [67, 99) x [39, 71)
    const ResetModelResult rr = h.scene_reset(0, 0);
    check(!rr.overflowed, "unaligned origin scene reset does not overflow");
    // wx=2 is cells [32,48), wx=3 is [48,64), wx=4 is [64,80); wx=1 [16,32) and wx=5 [80,96) must be empty!
    check(rr.kept_boxes.count({1, 2}) == 0 && rr.kept_boxes.count({5, 2}) == 0,
          "unaligned origin keeps zero boxes in untouched neighboring 8 m chunks");
    check(rr.kept_boxes.count({2, 2}) == 1 && rr.kept_boxes.count({4, 4}) == 1,
          "unaligned origin preserves partial edge 8 m chunks");
    check(!cell_in_any(rr.kept_boxes.at({2, 2}), 36, 67, 39) && cell_in_any(rr.kept_boxes.at({2, 2}), 37, 67, 39),
          "unaligned origin preserves exact cell 37 and excludes cell 36 inside partial 8 m chunk");
    check(cell_in_any(rr.kept_boxes.at({4, 4}), 68, 98, 70) && !cell_in_any(rr.kept_boxes.at({4, 4}), 69, 98, 70),
          "unaligned origin preserves exact cell 68 and excludes cell 69 inside partial 8 m chunk");
}

// 2. Scene reset + static-water reload with none / some kept chunks, GameSave basin, and native base in same scene.
void test_none_and_some_in_same_scene() {
    // Scene (1, 1) covers sim metres [256, 512] x [256, 512], water chunks wx,wz in [32, 63], Kiln chunks kx,kz in [16, 31].
    // Three basins inside scene (1, 1):
    //   - Kept basin outside base: kx=18, ky=4, kz=18 -> sim cells [576, 608) x [128, 160) x [576, 608), 8 m chunks 36..37.
    //   - GameSave basin outside base (NOT in kept_chunks!): kx=22, ky=4, kz=22 -> 8 m chunks 44..45.
    //   - Base basin inside Flame Altar: sim metres [416, 456] x [100, 200] x [416, 456] -> 8 m chunks 52..56.
    const AABB32 altar{{416.0f, 100.0f, 416.0f}, 0.0f, {456.0f, 200.0f, 456.0f}, 0.0f};

    // Baseline: NO repair (feature off) -> kept basin & GameSave basin BOTH lost; only altar survives.
    {
        WorldHarness off;
        off.feature_on = false;
        off.sim_base_boxes.push_back(altar);
        off.kept_chunks.insert({18, 4, 18});
        const ResetModelResult rr = off.scene_reset(1, 1);
        const ReloadModelResult rl_kept = off.reload_chunk(36, 36);
        const ReloadModelResult rl_base = off.reload_chunk(53, 53);
        check(rr.kept_boxes.count({4, 4}) == 0, "without repair: kept basin outside base is deleted on reset");
        check(rr.kept_boxes.count({12, 12}) == 0, "without repair: GameSave basin is deleted on reset");
        check(rr.kept_boxes.count({21, 21}) == 1, "without repair: altar basin survives reset");
        check(rl_kept.overwrote_whole_chunk, "without repair: static-water reload overwrites kept chunk");
        check(!rl_base.overwrote_whole_chunk, "without repair: static-water reload preserves altar chunk");
    }

    // With repair ON: kept basin survives BOTH reset AND static-water reload; GameSave basin STILL resets!
    {
        WorldHarness on;
        on.sim_base_boxes.push_back(altar);
        on.kept_chunks.insert({18, 4, 18});
        // Also put a kept chunk fully INSIDE the altar (kx=26, ky=7, kz=26 -> [416, 432] x [112, 128] x [416, 432]):
        // should be skipped as covered by native altar (zero redundant boxes!).
        on.kept_chunks.insert({26, 7, 26});
        // Also put a kept chunk in another scene (0, 0): must NOT leak into scene (1, 1)!
        on.kept_chunks.insert({2, 4, 2});

        Stats reset_st{};
        const ResetModelResult rr = on.scene_reset(1, 1, &reset_st);
        check(!rr.overflowed, "with repair: scene reset does not overflow");
        check(reset_st.kiln_boxes_added == 1 && reset_st.kiln_chunks_covered_by_native == 1,
              "with repair: 1 uncovered kept chunk added, 1 base-covered chunk deduplicated, other scene ignored");
        // Kept basin (dx=4..5, dz=4..5 -> wx=36..37, wz=36..37) preserved; neighbors dx=3 and dx=6 deleted!
        check(rr.kept_boxes.count({4, 4}) == 1 && rr.kept_boxes.count({5, 5}) == 1,
              "with repair: kept basin chunks survive scene reset");
        check(rr.kept_boxes.count({3, 4}) == 0 && rr.kept_boxes.count({6, 4}) == 0,
              "with repair: unkept chunks right beside kept basin are still deleted");
        // GameSave basin (dx=12..13, dz=12..13 -> wx=44..45, wz=44..45) deleted!
        check(rr.kept_boxes.count({12, 12}) == 0 && rr.kept_boxes.count({13, 13}) == 0,
              "with repair: GameSave basin in the same scene is still deleted");
        // Altar basin survives!
        check(rr.kept_boxes.count({21, 21}) == 1, "with repair: altar basin still survives");

        // Static-water reload on kept chunk (36, 36): merges preserved water in Y=[128,160), restores baked outside it!
        Stats rl_st{};
        const ReloadModelResult rl_kept = on.reload_chunk(36, 36, false, &rl_st);
        check(!rl_kept.overflowed && !rl_kept.overwrote_whole_chunk && rl_kept.merge_boxes.size() == 1,
              "with repair: static-water reload merges kept chunk instead of wiping it");
        check(cell_in_any(rl_kept.merge_boxes, 576, 128, 576) && cell_in_any(rl_kept.merge_boxes, 591, 159, 591) &&
                  !cell_in_any(rl_kept.merge_boxes, 576, 127, 576) && !cell_in_any(rl_kept.merge_boxes, 576, 160, 576),
              "with repair: static-water reload preserves exact kept Y band [128, 160) and lets outside Y reload");
        // Static-water reload on GameSave chunk (44, 44): overwrites whole chunk back to baked static water!
        const ReloadModelResult rl_gs = on.reload_chunk(44, 44);
        check(rl_gs.overwrote_whole_chunk, "with repair: static-water reload still resets GameSave chunk");
        // Static-water reload with simulated unwind: base_boxes restored cleanly!
        (void)on.reload_chunk(36, 36, true);
        // Zero native bases + 1 kept chunk (scene with no Flame Altar at all!): still works!
        on.sim_base_boxes.clear();
        const ResetModelResult rr_no_base = on.scene_reset(1, 1);
        check(rr_no_base.kept_boxes.count({4, 4}) == 1 && rr_no_base.kept_boxes.count({12, 12}) == 0,
              "with repair: scene with 0 native bases still preserves kept chunk");
    }

    // Kept chunk partially overlapping a native base: must NOT be skipped as covered!
    {
        WorldHarness part;
        // Native base covers only X=[256, 264] (half of kx=16 which is [256, 272]).
        part.sim_base_boxes.push_back(AABB32{{256.0f, 0.0f, 256.0f}, 0.0f, {264.0f, 512.0f, 272.0f}, 0.0f});
        part.kept_chunks.insert({16, 0, 16});
        Stats st{};
        const ResetModelResult rr = part.scene_reset(1, 1, &st);
        check(st.kiln_chunks_covered_by_native == 0 && st.kiln_boxes_added == 1,
              "partially base-covered kept chunk is still boxed so its outer half survives");
        check(rr.kept_boxes.count({1, 0}) == 1 && cell_in_any(rr.kept_boxes.at({1, 0}), 535, 10, 520),
              "outer half of partially base-covered kept chunk survives reset");
    }
}

// 3. Very many (5,000+) kept chunks and pathological per-8m-chunk limit enforcement (32 reload / 255 reset).
void test_five_thousand_and_caps() {
    // 3a. 5,120 kept chunks solid block (16 x 20 x 16) in one scene -> merges into 1 single box!
    {
        WorldHarness h;
        for (int32_t kx = 0; kx < 16; ++kx)
            for (int32_t ky = 0; ky < 20; ++ky)
                for (int32_t kz = 0; kz < 16; ++kz)
                    h.kept_chunks.insert({kx, ky, kz});
        Stats st{};
        const ResetModelResult rr = h.scene_reset(0, 0, &st);
        check(!rr.overflowed && st.kiln_boxes_added == 1 && st.kiln_chunks_kept == 5120 && st.dropped_boxes == 0,
              "5,120 contiguous kept chunks in one scene merge into 1 single box with 0 drops");
        Stats rlst{};
        const ReloadModelResult rl = h.reload_chunk(5, 5, false, &rlst);
        check(!rl.overflowed && !rl.overwrote_whole_chunk && rlst.kiln_boxes_added == 1 && rlst.dropped_boxes == 0,
              "5,120 contiguous kept chunks produce 1 box in WaterReloadChunk");
    }

    // 3b. 5,000 kept chunks spread across 50 scenes (100 scattered per scene) -> only target scene queried, 0 drops.
    {
        WorldHarness h;
        for (int32_t s = 0; s < 50; ++s) {
            for (int32_t i = 0; i < 100; ++i) {
                const int32_t kx = s * 16 + (i % 8) * 2;
                const int32_t kz = ((i / 8) % 8) * 2;
                const int32_t ky = (i / 64) * 2;
                h.kept_chunks.insert({kx, ky, kz});
            }
        }
        check(h.kept_chunks.size() == 5000, "prepared 5,000 scattered kept chunks across 50 scenes");
        Stats st{};
        const ResetModelResult rr = h.scene_reset(17, 0, &st);
        check(!rr.overflowed && st.dropped_boxes == 0 && st.kiln_chunks_kept == 100 && st.kiln_boxes_added == 100,
              "5,000 chunks across 50 scenes: resetting scene 17 preserves all 100 local chunks with 0 drops");
    }

    // 3c. 5,120 fragmented kept chunks in ONE scene (20 disjoint alternating Y layers x 256 columns):
    // 20 boxes per 8 m chunk <= 32 (reload cap) and <= 255 (reset cap) -> ZERO drops!
    {
        WorldHarness h;
        for (int32_t kx = 0; kx < 16; ++kx)
            for (int32_t kz = 0; kz < 16; ++kz)
                for (int32_t i = 0; i < 20; ++i)
                    h.kept_chunks.insert({kx, i * 2, kz});
        Stats st{};
        const ResetModelResult rr = h.scene_reset(0, 0, &st);
        check(!rr.overflowed && st.dropped_boxes == 0 && st.kiln_chunks_kept == 5120 && st.kiln_boxes_added == 20,
              "5,120 alternating-Y chunks across all 256 columns merge into 20 horizontal slabs with 0 drops");
        Stats rlst{};
        const ReloadModelResult rl = h.reload_chunk(0, 0, false, &rlst);
        check(!rl.overflowed && rlst.dropped_boxes == 0 && rlst.kiln_boxes_added == 20,
              "20 alternating-Y layers fit inside WaterReloadChunk's 32-box cap with 0 drops");
    }

    // 3d. Pathological reload-cap overflow (>32 disjoint Y layers in one 8 m chunk + 2 native bases):
    // 2 native bases + 30 largest/lowest Kiln boxes kept; remaining dropped deterministically; ONE warning emitted.
    {
        WorldHarness h;
        // 2 native bases overlapping 8 m chunk (0, 0) in Y=[0,10] and Y=[20,30].
        h.sim_base_boxes.push_back(AABB32{{0.0f, 0.0f, 0.0f}, 0.0f, {8.0f, 10.0f, 8.0f}, 0.0f});
        h.sim_base_boxes.push_back(AABB32{{0.0f, 20.0f, 0.0f}, 0.0f, {8.0f, 30.0f, 8.0f}, 0.0f});
        // 35 disjoint single-chunk Y layers at ky = 4, 6, 8, ..., 72 (all outside native bases' Y)
        // PLUS 1 larger 2-chunk vertical stack at ky = 100..101 (volume 2 -> MUST be prioritized over volume-1 boxes!).
        for (int32_t i = 0; i < 35; ++i) h.kept_chunks.insert({0, 4 + i * 2, 0});
        h.kept_chunks.insert({0, 100, 0});
        h.kept_chunks.insert({0, 101, 0});

        (void)h.scene_reset(0, 0);
        Stats rlst{};
        const ReloadModelResult rl = h.reload_chunk(0, 0, false, &rlst);
        check(!rl.overflowed, "WaterReloadChunk NEVER overflows its 32-box cap");
        check(rlst.native_boxes == 2 && rlst.kiln_boxes_added == 30 && rlst.dropped_boxes == 6 && rlst.dropped_chunks == 6,
              "reload cap keeps both native boxes + 30 Kiln boxes and drops the 6 smallest/highest");
        check(rl.merge_boxes.size() == 32, "WaterReloadChunk sees exactly 32 boxes");
        // Verify the volume-2 stack (ky=100..101 -> cells [3200, 3264)) WAS kept!
        check(cell_in_any(rl.merge_boxes, 1, 3200, 1) && cell_in_any(rl.merge_boxes, 1, 3263, 1),
              "reload drop policy prioritizes larger merged volume (ky=100..101) over smaller higher boxes");
        // Verify the lowest volume-1 box (ky=4 -> cells [128,160)) WAS kept and highest (ky=72 -> [2304,2336)) was dropped!
        check(cell_in_any(rl.merge_boxes, 1, 128, 1) && !cell_in_any(rl.merge_boxes, 1, 2304, 1),
              "reload drop tie-breaks deterministically by lowest (x, y, z)");
        check(h.drop_warnings == 1, "drop logs one warning");
        // A second reload in the same world must NOT spam the warning again.
        (void)h.reload_chunk(0, 0);
        check(h.drop_warnings == 1, "drop warning is emitted at most once per world");
    }

    // 3e. Pathological reset-cap overflow (>255 boxes in ONE 8 m chunk using unaligned origin straddling 4 (kx,kz) columns):
    // origin = {8, 0, 8} cells (4 m): 8 m chunk (wx=2, wz=2) = sim cells [32, 48) x [32, 48) straddles
    // kx=0 ([8, 40)) and kx=1 ([40, 72)), kz=0 ([8, 40)) and kz=1 ([40, 72)) -> 4 independent (kx,kz) columns!
    // Putting 70 disjoint alternating Y chunks in each of those 4 columns (staggered so X/Z cannot merge) gives 280 boxes
    // all overlapping 8 m chunk (2, 2), plus 5 native boxes = 285 > 255!
    {
        WorldHarness h;
        h.origin[0] = 8;
        h.origin[1] = 0;
        h.origin[2] = 8;
        for (int i = 0; i < 5; ++i) {
            const float y = static_cast<float>(i * 10);
            h.sim_base_boxes.push_back(AABB32{{16.0f, y, 16.0f}, 0.0f, {24.0f, y + 4.0f, 24.0f}, 0.0f});
        }
        // Stagger Y offsets by (kx + 2*kz) so none of the 4 columns merge across X or Z, and add 4-chunk vertical stacks
        // only at the top of each column to verify volume priority too.
        const int32_t cols[4][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 1}};
        for (int c = 0; c < 4; ++c) {
            for (int32_t i = 0; i < 70; ++i) {
                // Stagger mod-3 residues so no two edge-adjacent columns ever share the same Y (preventing X/Z merges):
                // (0,0) -> +0, (1,0) -> +1, (0,1) -> +2, (1,1) -> +0 (diagonal to (0,0), never merges).
                const int32_t ky_staggered = 10 + i * 3 + (c == 0 ? 0 : c == 1 ? 1 : c == 2 ? 2 : 0);
                h.kept_chunks.insert({cols[c][0], ky_staggered, cols[c][1]});
            }
        }
        Stats st{};
        const ResetModelResult rr = h.scene_reset(0, 0, &st);
        check(!rr.overflowed, "WaterSceneReset NEVER overflows its 255-box cap");
        check(rr.max_boxes_in_chunk == 255, "straddled 8 m chunk reaches exactly 255 boxes (5 native + 250 Kiln)");
        check(st.kiln_boxes_added == 250 && st.dropped_boxes == 30 && st.dropped_chunks == 30,
              "reset cap preserves all 5 native boxes + 250 Kiln boxes and drops the 30 excess boxes");
        check(h.drop_warnings == 1, "reset drop emits one warning");
    }
}

// 4. World change and unload in between (no cross-world leakage, drop warning resets per world).
void test_world_change_and_unload() {
    WorldHarness h;
    // World A keeps chunk (2, 1, 2) and triggers a reload drop warning.
    for (int32_t i = 0; i < 34; ++i) h.kept_chunks.insert({2, i * 2, 2});
    check(h.reload_chunk(4, 4).overwrote_whole_chunk && h.drop_warnings == 0,
          "initial static load does not consult saved keeps");
    (void)h.scene_reset(0, 0);
    (void)h.reload_chunk(4, 4);
    check(h.drop_warnings == 1, "World A logs its drop warning");

    // Unload World A -> load World B with a completely different kept chunk (10, 1, 10).
    h.close_world();
    h.kept_chunks.insert({10, 1, 10});
    check(h.reload_chunk(20, 20).overwrote_whole_chunk, "reused simulation address stays vanilla during load");

    const ResetModelResult rr_b = h.scene_reset(0, 0);
    check(rr_b.kept_boxes.count({4, 4}) == 0, "World A's kept chunks do not survive into World B");
    check(rr_b.kept_boxes.count({20, 20}) == 1, "World B's own kept chunk survives reset");

    // A new cap hit in World B logs its own warning once (latch was cleared on World A unload).
    for (int32_t i = 0; i < 34; ++i) h.kept_chunks.insert({10, 4 + i * 2, 10});
    (void)h.reload_chunk(20, 20);
    check(h.drop_warnings == 2, "drop warning latch resets across world unload/change");
}

// 5. Missing pattern / invalid sigdb Layout leaves repair off and behaves identically to vanilla.
void test_missing_pattern_and_layout() {
    const Layout good{0x40, 0x78, 0x84, 0x8c, 0x1330, 0x1338, 255, 32};
    check(good.valid(), "2705..2741 layout is valid");
    const Layout older{0x40, 0x78, 0x84, 0x8c, 0x12f0, 0x12f8, 255, 32};
    check(older.valid(), "26430253/26430625 layout is valid");

    Layout bad = good;
    bad.sim_origin_z = 0x90;  // drifted away from sim_origin + 8
    check(!bad.valid(), "mismatched sim_origin_z rejected");

    bad = good;
    bad.base_boxes_count = 0x1340;  // drifted away from base_boxes + 8
    check(!bad.valid(), "mismatched base_boxes_count rejected");

    bad = good;
    bad.reload_box_limit = 0;
    check(!bad.valid(), "zero reload_box_limit rejected");

    bad = good;
    bad.reset_box_limit = 256;
    check(!bad.valid(), "reset limit above the verified stack capacity rejected");

    bad = good;
    bad.reload_box_limit = 33;
    check(!bad.valid(), "reload limit above the verified stack capacity rejected");

    bad = good;
    bad.base_boxes = -1;
    check(!bad.valid(), "missing constant (-1) rejected");

    // With invalid layout, harness acts identically to feature off (vanilla behavior).
    WorldHarness h;
    h.layout = bad;
    h.kept_chunks.insert({4, 2, 4});
    const ResetModelResult rr = h.scene_reset(0, 0);
    const ReloadModelResult rl = h.reload_chunk(8, 8);
    check(rr.kept_boxes.empty() && rl.overwrote_whole_chunk,
          "missing pattern / invalid layout leaves scene reset and static reload untouched");
}

}  // namespace

int main() {
    test_reload_restore();
    test_nested_spans();
    test_box_conversion_and_edges();
    test_none_and_some_in_same_scene();
    test_five_thousand_and_caps();
    test_world_change_and_unload();
    test_missing_pattern_and_layout();
    std::printf("water_reset_test: %d/%d checks passed\n", g_checks - g_fail, g_checks);
    return g_fail ? 1 : 0;
}
