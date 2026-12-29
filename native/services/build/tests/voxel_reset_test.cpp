// SPDX-License-Identifier: MIT
// Host tests of voxel_reset.h (and the shared scene_reset_boxes.h helper): units, exact 4 m and 16 m edges,
// negative coordinates, SceneChunk borders, kept chunk wholly vs partly inside a Flame Altar base, no kept chunk,
// Build.Release, caller qualification (SceneChunkReset vs Fog vs world-load vs foreign detour), very many kept chunks
// (5,000+ chunks in one scene, bounded checkerboard and distant misses, exact VoxelStoreReset box-comparison counts and wall-clock
// measurement), world change/unload isolation, and missing pattern / feature off.
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <map>
#include <set>
#include <vector>

#include "../voxel_reset.h"

using namespace kb::voxel_reset;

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

constexpr uint64_t kAllBlocksMask = ~uint64_t{0};

constexpr size_t block_index(int bx, int by, int bz) noexcept {
    return static_cast<size_t>(bx + by * 4 + bz * 16);
}

// Game SceneChunkReset (S:0x68e082..0x68e13d) scene_aabb for 256 m SceneChunk (scene_x, scene_z):
//   [scene_x*256 + 0.5, 0, scene_z*256 + 0.5] .. [(scene_x+1)*256 - 0.5, 3072, (scene_z+1)*256 - 0.5].
AABB32 make_game_scene_aabb(int32_t scene_x, int32_t scene_z) noexcept {
    const float x0 = static_cast<float>(scene_x) * 256.0f + 0.5f;
    const float x1 = static_cast<float>(scene_x + 1) * 256.0f - 0.5f;
    const float z0 = static_cast<float>(scene_z) * 256.0f + 0.5f;
    const float z1 = static_cast<float>(scene_z + 1) * 256.0f - 0.5f;
    return AABB32{{x0, 0.0f, z0}, 0.0f, {x1, 3072.0f, z1}, 0.0f};
}

// Faithful model of VoxelStoreReset (S:0x8532a0 / C:0x10ec4d0):
//   - Insets scene_aabb by 0.25 m on every axis (`+0.25` min, `-0.25` max).
//   - Walks every modified LOD0 16 m chunk:
//       1. Skips if chunk [16*k, 16*(k+1)] does not overlap inset scene_aabb (closed float compare).
//       2. Outer exclude-box loop (S:0x8534e3..0x85357c): walks Span{data, count} by pointer + count (no cap);
//          skips the entire 16 m chunk if any box wholly contains it (chunk.min >= B.min && B.max >= chunk.max);
//          tracks `any_overlap_scene` (bpl) if any box overlaps inset scene_aabb.
//       3. Inner 64-block loop (S:0x853590..0x85372f): for each modified 4 m block overlapping inset scene_aabb,
//          if `any_overlap_scene && count > 0`, walks Span{data, count} (S:0x853673..0x8536ba) for a closed
//          overlap (B.max >= blk.min && blk.max >= B.min); if none overlaps, clears that 4 m block bit.
struct StoreResetResult {
    uint64_t chunks_tested = 0;
    uint64_t chunks_wholly_spared = 0;
    uint64_t blocks_reset = 0;
    uint64_t blocks_spared = 0;
    uint64_t outer_box_tests = 0;
    uint64_t inner_box_tests = 0;
    double elapsed_ms = 0.0;
};

using ModifiedStore = std::map<std::array<int32_t, 3>, uint64_t>;

StoreResetResult run_game_voxel_store_reset(ModifiedStore& store, const AABB32& scene_aabb, const Span& exclude_boxes) {
    const auto t0 = std::chrono::steady_clock::now();
    StoreResetResult res{};
    const float smin[3] = {scene_aabb.min[0] + 0.25f, scene_aabb.min[1] + 0.25f, scene_aabb.min[2] + 0.25f};
    const float smax[3] = {scene_aabb.max[0] - 0.25f, scene_aabb.max[1] - 0.25f, scene_aabb.max[2] - 0.25f};

    for (auto& [ck, mask] : store) {
        if (mask == 0) continue;
        const float cmin[3] = {static_cast<float>(ck[0]) * 16.0f, static_cast<float>(ck[1]) * 16.0f,
                               static_cast<float>(ck[2]) * 16.0f};
        const float cmax[3] = {cmin[0] + 16.0f, cmin[1] + 16.0f, cmin[2] + 16.0f};
        if (!(smax[0] >= cmin[0] && cmax[0] >= smin[0] && smax[1] >= cmin[1] && cmax[1] >= smin[1] &&
              smax[2] >= cmin[2] && cmax[2] >= smin[2]))
            continue;
        ++res.chunks_tested;

        bool whole_chunk_spared = false;
        bool any_overlap_scene = false;
        for (uint64_t i = 0; i < exclude_boxes.count; ++i) {
            ++res.outer_box_tests;
            const AABB32& b = exclude_boxes.data[i];
            if (cmin[0] >= b.min[0] && b.max[0] >= cmax[0] && cmin[1] >= b.min[1] && b.max[1] >= cmax[1] &&
                cmin[2] >= b.min[2] && b.max[2] >= cmax[2]) {
                whole_chunk_spared = true;
                break;
            }
            if (smax[0] >= b.min[0] && b.max[0] >= smin[0] && smax[1] >= b.min[1] && b.max[1] >= smin[1] &&
                smax[2] >= b.min[2] && b.max[2] >= smin[2]) {
                any_overlap_scene = true;
            }
        }
        if (whole_chunk_spared) {
            ++res.chunks_wholly_spared;
            for (int b = 0; b < 64; ++b)
                if (mask & (uint64_t{1} << b)) ++res.blocks_spared;
            continue;
        }

        for (size_t rsi = 0; rsi < 64; ++rsi) {
            const uint64_t bit = uint64_t{1} << rsi;
            if ((mask & bit) == 0) continue;
            const int bx = static_cast<int>(rsi & 3u);
            const int by = static_cast<int>((rsi >> 2) & 3u);
            const int bz = static_cast<int>((rsi >> 4) & 3u);
            const float bmin[3] = {cmin[0] + static_cast<float>(bx) * 4.0f, cmin[1] + static_cast<float>(by) * 4.0f,
                                   cmin[2] + static_cast<float>(bz) * 4.0f};
            const float bmax[3] = {bmin[0] + 4.0f, bmin[1] + 4.0f, bmin[2] + 4.0f};
            if (!(smax[0] >= bmin[0] && bmax[0] >= smin[0] && smax[1] >= bmin[1] && bmax[1] >= smin[1] &&
                  smax[2] >= bmin[2] && bmax[2] >= smin[2]))
                continue;

            bool spared = false;
            if (any_overlap_scene && exclude_boxes.count > 0) {
                for (uint64_t i = 0; i < exclude_boxes.count; ++i) {
                    ++res.inner_box_tests;
                    const AABB32& b = exclude_boxes.data[i];
                    if (b.max[0] >= bmin[0] && bmax[0] >= b.min[0] && b.max[1] >= bmin[1] && bmax[1] >= b.min[1] &&
                        b.max[2] >= bmin[2] && bmax[2] >= b.min[2]) {
                        spared = true;
                        break;
                    }
                }
            }
            if (spared) {
                ++res.blocks_spared;
            } else {
                mask &= ~bit;
                ++res.blocks_reset;
            }
        }
    }
    const auto t1 = std::chrono::steady_clock::now();
    res.elapsed_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    return res;
}

// End-to-end harness mimicking voxel_reset.cpp's Before hook + caller filtering + world session state.
struct WorldHarness {
    static constexpr uintptr_t kRetScene = 0x14068E148ull;
    static constexpr uintptr_t kRetWorldLoad = 0x1407CB9EEull;
    static constexpr uintptr_t kRetFog1 = 0x140979018ull;
    static constexpr uintptr_t kRetFog2 = 0x140979136ull;
    static constexpr uintptr_t kForeignMod = 0x7FF812340050ull;

    bool feature_on = true;
    uintptr_t ret_scene = kRetScene;
    std::set<std::array<int32_t, 3>> kept_chunks;
    std::vector<AABB32> native_boxes;
    ModifiedStore solid_store;
    ModifiedStore fog_store;
    uint64_t hook_replacements = 0;

    void close_world() {
        kept_chunks.clear();
        native_boxes.clear();
        solid_store.clear();
        fog_store.clear();
    }

    std::vector<std::array<int32_t, 3>> snapshot_xz(const ChunkRangeXZ& r) const {
        std::vector<std::array<int32_t, 3>> out;
        if (!r.valid()) return out;
        auto it = kept_chunks.lower_bound({r.min_kx, std::numeric_limits<int32_t>::min(),
                                           std::numeric_limits<int32_t>::min()});
        for (; it != kept_chunks.end() && (*it)[0] <= r.max_kx; ++it) {
            if ((*it)[2] >= r.min_kz && (*it)[2] <= r.max_kz) out.push_back(*it);
        }
        return out;
    }

    StoreResetResult call_voxel_world_reset(ModifiedStore& store, const AABB32& box, uintptr_t caller,
                                            Stats* out_stats = nullptr, size_t* out_span_len = nullptr) {
        Span span{native_boxes.data(), static_cast<uint64_t>(native_boxes.size())};
        std::vector<AABB32> combined;
        Stats st{};
        if (feature_on && is_scene_reset_caller(caller, ret_scene)) {
            const ChunkRangeXZ range = scene_chunk_range_xz(box);
            const auto kept = snapshot_xz(range);
            if (!kept.empty()) {
                build_voxel_reset_boxes(box, native_boxes.data(), native_boxes.size(), kept, combined, st);
                if (st.kiln_boxes_added > 0 && !combined.empty()) {
                    span.data = combined.data();
                    span.count = static_cast<uint64_t>(combined.size());
                    ++hook_replacements;
                }
            }
        }
        if (out_stats) *out_stats = st;
        if (out_span_len) *out_span_len = static_cast<size_t>(span.count);
        return run_game_voxel_store_reset(store, box, span);
    }
};

// 1. Units, 4 m block edges, 16 m chunk edges, zero leakage across shared faces, and inset parameterization.
void test_units_and_edges_4m_16m() {
    AABB32 box{};
    check(chunk_box_to_world_aabb(ChunkBox{{1, 2, 3}, {1, 2, 3}}, box), "positive 16 m chunk converts cleanly");
    check(box.min[0] == 16.0f + kInsetMetres && box.max[0] == 32.0f - kInsetMetres, "X uses 16 m unit + 0.0625 m inset");
    check(box.min[1] == 32.0f + kInsetMetres && box.max[1] == 48.0f - kInsetMetres, "Y uses 16 m unit + 0.0625 m inset");
    check(box.min[2] == 48.0f + kInsetMetres && box.max[2] == 64.0f - kInsetMetres, "Z uses 16 m unit + 0.0625 m inset");

    // Parameterized inset (e.g. 0.05 m) works through the shared helper too.
    AABB32 custom{};
    check(chunk_box_to_world_aabb(ChunkBox{{1, 2, 3}, {1, 2, 3}}, custom, 0.05f), "custom 0.05 m inset converts cleanly");
    check(custom.min[0] > 16.0f && custom.max[0] < 32.0f && custom.min[0] < box.min[0], "custom inset applied per caller");

    // Kept chunk (1, 2, 3) plus all 6 face-adjacent neighboring chunks populated with all 64 modified 4 m blocks.
    WorldHarness h;
    const std::array<int32_t, 3> kept = {1, 2, 3};
    const std::array<int32_t, 3> neighbors[6] = {
        {0, 2, 3}, {2, 2, 3}, {1, 1, 3}, {1, 3, 3}, {1, 2, 2}, {1, 2, 4},
    };
    h.kept_chunks.insert(kept);
    h.solid_store[kept] = kAllBlocksMask;
    for (const auto& nb : neighbors) h.solid_store[nb] = kAllBlocksMask;

    Stats st{};
    const StoreResetResult rr =
        h.call_voxel_world_reset(h.solid_store, make_game_scene_aabb(0, 0), WorldHarness::kRetScene, &st);
    check(st.kiln_boxes_added == 1 && st.kiln_chunks_kept == 1, "single kept chunk adds 1 box");
    check(h.solid_store[kept] == kAllBlocksMask, "all 64 4 m blocks inside kept 16 m chunk survive");
    check(rr.blocks_spared == 64, "exact 64 blocks spared");
    for (const auto& nb : neighbors) {
        check(h.solid_store[nb] == 0, "all 64 4 m blocks in face-adjacent unkept chunk reset (zero leakage at 4 m edge)");
    }
    check(rr.blocks_reset == 6 * 64, "all 384 blocks in the 6 adjacent chunks reset");
}

// 2. Negative world coordinates (negative X, Y, Z chunks and negative native Flame Altar boxes).
void test_negative_coordinates() {
    const AABB32 neg_scene{{-255.5f, -64.0f, -255.5f}, 0.0f, {-0.5f, 64.0f, -0.5f}, 0.0f};
    const ChunkRangeXZ r = scene_chunk_range_xz(neg_scene);
    check(r.valid() && r.min_kx == -16 && r.max_kx == -1 && r.min_kz == -16 && r.max_kz == -1,
          "scene_chunk_range_xz maps [-255.5, -0.5] to [-16, -1]");

    AABB32 b{};
    check(chunk_box_to_world_aabb(ChunkBox{{-1, -1, -1}, {-1, -1, -1}}, b), "negative chunk (-1,-1,-1) converts cleanly");
    check(b.min[0] == -16.0f + kInsetMetres && b.max[0] == -kInsetMetres, "(-1,-1,-1) spans [-15.9375, -0.0625]");

    WorldHarness h;
    // Negative native base wholly covering (-3, -1, -3) = [-48..-32] x [-16..0] x [-48..-32].
    h.native_boxes.push_back(AABB32{{-56.0f, -24.0f, -56.0f}, 0.0f, {-24.0f, 8.0f, -24.0f}, 0.0f});
    h.kept_chunks.insert({-3, -1, -3});  // wholly covered by negative native box
    h.kept_chunks.insert({-1, -1, -1});  // outside native box, right at the 0 m axis boundary
    h.solid_store[{-3, -1, -3}] = kAllBlocksMask;
    h.solid_store[{-1, -1, -1}] = kAllBlocksMask;
    h.solid_store[{-2, -1, -1}] = kAllBlocksMask;  // unkept neighbor at [-32, -16]
    h.solid_store[{0, -1, -1}] = kAllBlocksMask;   // outside neg_scene (at [0, 16])

    Stats st{};
    h.call_voxel_world_reset(h.solid_store, neg_scene, WorldHarness::kRetScene, &st);
    check(st.kiln_chunks_covered_by_native == 1, "negative native base deduplicates wholly covered negative kept chunk");
    check(st.kiln_boxes_added == 1, "only uncovered negative kept chunk (-1,-1,-1) emits a Kiln box");
    check(h.solid_store[{-3, -1, -3}] == kAllBlocksMask, "negative chunk in negative base survives");
    check(h.solid_store[{-1, -1, -1}] == kAllBlocksMask, "negative kept chunk (-1,-1,-1) survives whole");
    check(h.solid_store[{-2, -1, -1}] == 0, "adjacent negative unkept chunk (-2,-1,-1) resets cleanly");
    check(h.solid_store[{0, -1, -1}] == kAllBlocksMask, "chunk across 0 m border outside neg_scene is untouched");
}

// 3. Scene borders (X, Y, Z) and neighbor-scene isolation.
void test_scene_borders() {
    // Scene (1, 1) covers X,Z in [256.5, 511.5] (chunks 16..31) and Y in [0, 3072] (chunks 0..191).
    const AABB32 s11 = make_game_scene_aabb(1, 1);
    const ChunkRangeXZ r = scene_chunk_range_xz(s11);
    check(r.min_kx == 16 && r.max_kx == 31 && r.min_kz == 16 && r.max_kz == 31, "scene (1,1) maps to chunks 16..31");

    WorldHarness h;
    // Only neighbor scenes and out-of-Y-range chunks are kept: scene (1,1) must add 0 boxes and not swap span.
    h.kept_chunks.insert({15, 10, 16});   // scene (0,1), X just below border
    h.kept_chunks.insert({32, 10, 16});   // scene (2,1), X just above border
    h.kept_chunks.insert({16, -1, 16});   // below Y=0
    h.kept_chunks.insert({16, 192, 16});  // above Y=3072
    h.solid_store[{16, 10, 16}] = kAllBlocksMask;  // unkept inside scene (1,1)
    h.solid_store[{15, 10, 16}] = kAllBlocksMask;  // kept in neighbor scene (0,1)

    Stats st{};
    h.call_voxel_world_reset(h.solid_store, s11, WorldHarness::kRetScene, &st);
    check(st.kiln_boxes_added == 0 && h.hook_replacements == 0, "neighbor-only kept chunks do not touch resetting scene");
    check(h.solid_store[{16, 10, 16}] == 0, "unkept chunk inside scene (1,1) resets");
    check(h.solid_store[{15, 10, 16}] == kAllBlocksMask, "neighbor-scene chunk is untouched by scene (1,1) reset");

    // Now keep corner border chunks inside scene (1,1): (16, 0, 16) and (31, 191, 31).
    h.kept_chunks.insert({16, 0, 16});
    h.kept_chunks.insert({31, 191, 31});
    h.solid_store[{16, 0, 16}] = kAllBlocksMask;
    h.solid_store[{31, 191, 31}] = kAllBlocksMask;
    h.solid_store[{17, 0, 16}] = kAllBlocksMask;  // unkept neighbor inside scene (1,1)
    h.call_voxel_world_reset(h.solid_store, s11, WorldHarness::kRetScene, &st);
    check(st.kiln_boxes_added == 2 && st.kiln_chunks_kept == 2, "border chunks inside scene (1,1) each get a box");
    check(h.solid_store[{16, 0, 16}] == kAllBlocksMask && h.solid_store[{31, 191, 31}] == kAllBlocksMask,
          "both X/Y/Z border kept chunks survive");
    check(h.solid_store[{17, 0, 16}] == 0, "unkept chunk next to border kept chunk resets");

    // A base ending exactly at the scene's left edge touches a 4 m block, but the game's scene test
    // skips its block loop entirely. A kept chunk at the far corner must not switch that base on.
    WorldHarness edge;
    edge.native_boxes.push_back(AABB32{{224, 0, 256}, 0, {256, 32, 288}, 0});
    edge.solid_store[{16, 0, 16}] = kAllBlocksMask;
    auto vanilla = edge.solid_store;
    run_game_voxel_store_reset(vanilla, s11, Span{edge.native_boxes.data(), 1});
    edge.kept_chunks.insert({31, 0, 31});
    size_t span_len = 0;
    edge.call_voxel_world_reset(edge.solid_store, s11, WorldHarness::kRetScene, &st, &span_len);
    check(vanilla[{16, 0, 16}] == 0 && edge.solid_store == vanilla && span_len == 1,
          "a remote kept chunk does not activate a base in the adjacent scene");
}

// 4. Kept chunk wholly inside a base vs partly inside a base.
void test_kept_partly_inside_base() {
    WorldHarness h;
    // Flame Altar base [40, 100, 40] .. [80, 140, 80]:
    //   - Chunk (3, 7, 3) = [48..64] x [112..128] x [48..64] is WHOLLY inside the base.
    //   - Chunk (2, 7, 3) = [32..48] x [112..128] x [48..64] is PARTLY inside ([40..48] inside, [32..40] outside!).
    //   - Chunk (1, 7, 3) = [16..32] x [112..128] x [48..64] is unkept outside the base.
    h.native_boxes.push_back(AABB32{{40.0f, 100.0f, 40.0f}, 0.0f, {80.0f, 140.0f, 80.0f}, 0.0f});
    h.kept_chunks.insert({3, 7, 3});
    h.kept_chunks.insert({2, 7, 3});
    h.solid_store[{3, 7, 3}] = kAllBlocksMask;
    h.solid_store[{2, 7, 3}] = kAllBlocksMask;
    h.solid_store[{1, 7, 3}] = kAllBlocksMask;

    // First verify that WITHOUT our repair, the outer 4 m blocks of (2, 7, 3) (bx=0: [32..36], bx=1: [36..40])
    // actually reset while bx=2 ([40..44]) and bx=3 ([44..48]) survive.
    {
        ModifiedStore baseline = h.solid_store;
        run_game_voxel_store_reset(baseline, make_game_scene_aabb(0, 0),
                                   Span{h.native_boxes.data(), static_cast<uint64_t>(h.native_boxes.size())});
        check((baseline[{2, 7, 3}] & (uint64_t{1} << block_index(0, 0, 0))) == 0,
              "without repair, outer 4 m block [32..36] of partly-in-base chunk resets");
        check((baseline[{2, 7, 3}] & (uint64_t{1} << block_index(2, 0, 0))) != 0,
              "without repair, inner 4 m block [40..44] inside altar survives");
    }

    // With our repair: (3, 7, 3) is deduplicated; (2, 7, 3) is NOT skipped and all 64 of its 4 m blocks survive;
    // unkept (1, 7, 3) still resets completely.
    Stats st{};
    h.call_voxel_world_reset(h.solid_store, make_game_scene_aabb(0, 0), WorldHarness::kRetScene, &st);
    check(st.kiln_chunks_covered_by_native == 1, "wholly-in-base chunk is deduplicated");
    check(st.kiln_boxes_added == 1 && st.kiln_chunks_kept == 1, "partly-in-base chunk gets 1 Kiln box");
    check(h.solid_store[{3, 7, 3}] == kAllBlocksMask, "wholly-in-base kept chunk survives");
    check(h.solid_store[{2, 7, 3}] == kAllBlocksMask, "partly-in-base kept chunk survives whole (including [32..40])");
    check(h.solid_store[{1, 7, 3}] == 0, "unkept neighbor outside partly-in-base chunk still resets");
}

// 5. No kept chunk, zero native bases, and Build.Release returning terrain/blocks to reset in the running world.
void test_no_kept_and_build_release() {
    WorldHarness h;
    // Scene (0, 0) with 0 native bases and 0 kept chunks: everything resets, hook does zero span replacement.
    h.solid_store[{4, 4, 4}] = kAllBlocksMask;
    Stats st{};
    h.call_voxel_world_reset(h.solid_store, make_game_scene_aabb(0, 0), WorldHarness::kRetScene, &st);
    check(h.hook_replacements == 0 && h.solid_store[{4, 4, 4}] == 0, "no kept chunk: vanilla reset, zero hook work");

    // Keep chunk (4, 4, 4) with 0 native bases -> survives reset; adjacent GameSave chunk (5, 4, 4) resets.
    h.kept_chunks.insert({4, 4, 4});
    h.solid_store[{4, 4, 4}] = kAllBlocksMask;
    h.solid_store[{5, 4, 4}] = kAllBlocksMask;
    h.call_voxel_world_reset(h.solid_store, make_game_scene_aabb(0, 0), WorldHarness::kRetScene, &st);
    check(st.native_boxes == 0 && st.kiln_boxes_added == 1, "0 native bases + 1 kept chunk passes 1 Kiln box");
    check(h.solid_store[{4, 4, 4}] == kAllBlocksMask && h.solid_store[{5, 4, 4}] == 0,
          "kept chunk survives with 0 bases while GameSave neighbor resets");

    // Simulate Build.Release on (4, 4, 4): the very next SceneChunk reset clears it in the running world!
    h.kept_chunks.erase({4, 4, 4});
    const uint64_t prev_rep = h.hook_replacements;
    h.call_voxel_world_reset(h.solid_store, make_game_scene_aabb(0, 0), WorldHarness::kRetScene, &st);
    check(h.hook_replacements == prev_rep && h.solid_store[{4, 4, 4}] == 0,
          "Build.Release returns previously kept chunk to vanilla reset on the next SceneChunk reset");
}

// 6. Caller qualification: SceneChunkReset vs Fog callers vs world-load caller vs foreign detours.
void test_caller_qualification() {
    WorldHarness h;
    h.kept_chunks.insert({2, 4, 2});
    h.solid_store[{2, 4, 2}] = kAllBlocksMask;
    h.fog_store[{2, 4, 2}] = kAllBlocksMask;

    // Fog caller #1 and #2 (in game exe): MUST behave identically to vanilla (Fog cleared, 0 hook replacements).
    const uint64_t rep0 = h.hook_replacements;
    h.call_voxel_world_reset(h.fog_store, make_game_scene_aabb(0, 0), WorldHarness::kRetFog1);
    check(h.hook_replacements == rep0 && h.fog_store[{2, 4, 2}] == 0, "Fog caller #1 untouched (exact vanilla)");

    h.fog_store[{2, 4, 2}] = kAllBlocksMask;
    h.call_voxel_world_reset(h.fog_store, make_game_scene_aabb(0, 0), WorldHarness::kRetFog2);
    check(h.hook_replacements == rep0 && h.fog_store[{2, 4, 2}] == 0, "Fog caller #2 untouched (exact vanilla)");

    // World-load caller (Solid VoxelWorld, in game exe): MUST behave identically to vanilla!
    ModifiedStore load_store = h.solid_store;
    h.call_voxel_world_reset(load_store, make_game_scene_aabb(0, 0), WorldHarness::kRetWorldLoad);
    check(h.hook_replacements == rep0 && load_store[{2, 4, 2}] == 0, "world-load caller untouched (exact vanilla)");

    // A nested call by a foreign hook can have kRetScene deeper on its stack and still target Fog.
    h.fog_store[{2, 4, 2}] = kAllBlocksMask;
    h.call_voxel_world_reset(h.fog_store, make_game_scene_aabb(0, 0), WorldHarness::kForeignMod);
    check(h.hook_replacements == rep0 && h.fog_store[{2, 4, 2}] == 0,
          "an unknown direct caller cannot borrow an outer scene reset's authority");

    // Unresolved return anchor (0) never intercepts anything.
    check(!is_scene_reset_caller(WorldHarness::kRetScene, 0), "ret_scene == 0 never matches");
}

// 7. Very many kept chunks (5,000+ in one scene, bounded checkerboard and distant misses, multi-scene, exact cost measurement).
void test_very_many_and_cost() {
    // Case A: 5,120 contiguous kept chunks in one 256 m scene (16 x 20 x 16 = 327,680 modified 4 m blocks).
    // Merging collapses all 5,120 chunks into 1 single box; interior 14 x 18 x 14 = 3,528 chunks exit VoxelStoreReset
    // at the whole-chunk check in 1 test each!
    {
        WorldHarness h;
        for (int32_t kx = 0; kx < 16; ++kx)
            for (int32_t ky = 10; ky < 30; ++ky)
                for (int32_t kz = 0; kz < 16; ++kz) {
                    h.kept_chunks.insert({kx, ky, kz});
                    h.solid_store[{kx, ky, kz}] = kAllBlocksMask;
                }
        Stats st{};
        size_t span_len = 0;
        const auto t_build0 = std::chrono::steady_clock::now();
        const StoreResetResult rr = h.call_voxel_world_reset(
            h.solid_store, make_game_scene_aabb(0, 0), WorldHarness::kRetScene, &st, &span_len);
        const double total_ms =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_build0).count();
        check(st.kiln_boxes_added == 1 && span_len == 1, "5,120 contiguous kept chunks merge to 1 box");
        check(st.kiln_chunks_kept == 5120, "all 5,120 kept chunks accounted for");
        check(rr.blocks_reset == 0 && rr.blocks_spared == 5120ull * 64ull, "0 of 327,680 blocks lost");
        check(rr.chunks_wholly_spared == 14ull * 18ull * 14ull, "all 3,528 interior chunks hit whole-chunk fast exit");
        // Exact test count: 3,528 interior chunks * 1 outer + 1,592 surface chunks * (1 outer + 64 inner) = 107,008.
        const uint64_t expected_tests = 3528ull + 1592ull * 65ull;
        check(rr.outer_box_tests + rr.inner_box_tests == expected_tests,
              "5,120-chunk contiguous scene takes exact 107,008 box tests");
        std::printf("  [cost] 5,120 contiguous chunks in 1 scene -> %zu box, %llu tests "
                    "(%llu outer + %llu inner, %llu whole-chunk exits), reset=%.2f ms, total=%.2f ms\n",
                    span_len, static_cast<unsigned long long>(rr.outer_box_tests + rr.inner_box_tests),
                    static_cast<unsigned long long>(rr.outer_box_tests),
                    static_cast<unsigned long long>(rr.inner_box_tests),
                    static_cast<unsigned long long>(rr.chunks_wholly_spared), rr.elapsed_ms, total_ms);
    }

    // Case B: 5,120 chunks in 20 non-adjacent Y layers (every even ky in 0..38, full 16x16 scene) -> merges to 20 slabs.
    {
        WorldHarness h;
        for (int32_t layer = 0; layer < 20; ++layer)
            for (int32_t kx = 0; kx < 16; ++kx)
                for (int32_t kz = 0; kz < 16; ++kz) {
                    h.kept_chunks.insert({kx, layer * 2, kz});
                    h.solid_store[{kx, layer * 2, kz}] = kAllBlocksMask;
                }
        Stats st{};
        size_t span_len = 0;
        const StoreResetResult rr = h.call_voxel_world_reset(
            h.solid_store, make_game_scene_aabb(0, 0), WorldHarness::kRetScene, &st, &span_len);
        check(st.kiln_boxes_added == 20 && span_len == 20, "5,120 chunks across 20 alternating-Y layers merge to 20 slabs");
        check(rr.blocks_reset == 0 && rr.blocks_spared == 5120ull * 64ull, "all 327,680 blocks across 20 slabs survive");
        std::printf("  [cost] 5,120 chunks in 20 alternating-Y slabs -> %zu boxes, %llu tests "
                    "(%llu outer + %llu inner), reset=%.2f ms\n",
                    span_len, static_cast<unsigned long long>(rr.outer_box_tests + rr.inner_box_tests),
                    static_cast<unsigned long long>(rr.outer_box_tests),
                    static_cast<unsigned long long>(rr.inner_box_tests), rr.elapsed_ms);
    }

    // Case C: 5,000 disjoint keeps and 5,000 holes in a 10 x 100 x 10 checkerboard. Before grouping
    // the all-blocks case took 2,450,160,000 tests. Also model a single modified block in each chunk.
    for (uint64_t mask : {kAllBlocksMask, uint64_t{1}}) {
        WorldHarness h;
        for (int x = 0; x < 10; ++x)
            for (int y = 0; y < 100; ++y)
                for (int z = 0; z < 10; ++z) {
                    if ((x + y + z) % 2 == 0) h.kept_chunks.insert({x, y, z});
                    h.solid_store[{x, y, z}] = mask;
                }
        Stats st{};
        size_t span_len = 0;
        const auto start = std::chrono::steady_clock::now();
        const auto rr = h.call_voxel_world_reset(
            h.solid_store, make_game_scene_aabb(0, 0), WorldHarness::kRetScene, &st, &span_len);
        const double total_ms = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - start).count();
        const uint64_t blocks = mask == 1 ? 1 : 64;
        check(span_len == 1 && st.kiln_chunks_kept == 5000 && st.dropped_boxes == 0,
              "checkerboard groups fill one box without counting the 5,000 holes as keeps");
        check(rr.blocks_reset == 0 && rr.blocks_spared == 10000 * blocks && h.kept_chunks.size() == 5000,
              "checkerboard temporarily spares all holes, without changing the kept set");
        check(rr.outer_box_tests == 10000 && rr.inner_box_tests == (10000 - 8 * 98 * 8) * blocks,
              "checkerboard has one outer test per chunk and only surface block tests");
        std::printf("  [cost] checkerboard 5000 + 5000, %llu blocks/chunk -> %zu boxes, %llu tests, "
                    "reset=%.2f ms, total=%.2f ms\n", static_cast<unsigned long long>(blocks), span_len,
                    static_cast<unsigned long long>(rr.outer_box_tests + rr.inner_box_tests), rr.elapsed_ms, total_ms);
    }

    // All 32 groups needed. Each spans x=0..2 at its own height and spares exactly one extra chunk.
    // 5,000 unrelated modified chunks miss every box, with 64 modified blocks in each.
    {
        WorldHarness h;
        for (int y = 0; y < 192; y += 6) {
            for (int x : {0, 2}) h.kept_chunks.insert({x, y, 0});
            for (int x = 0; x < 3; ++x) h.solid_store[{x, y, 0}] = kAllBlocksMask;
        }
        for (int x = 6; x < 16; ++x)
            for (int y = 0; y < 50; ++y)
                for (int z = 0; z < 10; ++z) h.solid_store[{x, y, z}] = kAllBlocksMask;
        Stats st{};
        size_t span_len = 0;
        const auto rr = h.call_voxel_world_reset(
            h.solid_store, make_game_scene_aabb(0, 0), WorldHarness::kRetScene, &st, &span_len);
        check(span_len == kMaxVoxelBoxes && st.kiln_chunks_kept == 64, "bounded list retains every isolated pair");
        check(rr.blocks_spared == 96 * 64 && rr.blocks_reset == 5000 * 64,
              "only the 32 holes between pairs survive in addition to kept chunks");
        check(rr.outer_box_tests == 5096 * 32 && rr.inner_box_tests == 64 * (5000 * 32 + 3 * 528),
              "distant misses pay at most 32 tests per chunk and modified block");
        std::printf("  [cost] 32 groups and 5000 misses -> %zu boxes, %llu tests, reset=%.2f ms\n",
                    span_len, static_cast<unsigned long long>(rr.outer_box_tests + rr.inner_box_tests), rr.elapsed_ms);
    }

    // Case D: 5,000 kept chunks spread across 50 scenes (100 per scene) — resetting 1 scene pays only for that scene.
    {
        WorldHarness h;
        for (int32_t s = 0; s < 50; ++s) {
            for (int32_t dx = 0; dx < 10; ++dx)
                for (int32_t dz = 0; dz < 10; ++dz) h.kept_chunks.insert({s * 16 + dx, 5, dz});
        }
        h.solid_store[{17 * 16 + 3, 5, 3}] = kAllBlocksMask;
        Stats st{};
        size_t span_len = 0;
        h.call_voxel_world_reset(h.solid_store, make_game_scene_aabb(17, 0), WorldHarness::kRetScene, &st,
                                 &span_len);
        check(st.kiln_boxes_added == 1 && st.kiln_chunks_kept == 100 && span_len == 1,
              "5,000 chunks across 50 scenes: resetting scene 17 emits 1 box for only its 100 chunks");
        check(h.solid_store[{17 * 16 + 3, 5, 3}] == kAllBlocksMask, "kept chunk in scene 17 survives");
    }
}

// 8. World change, unload isolation, and missing pattern / feature off.
void test_world_change_unload_and_missing_pattern() {
    WorldHarness h;
    // World A keeps (2, 4, 2) -> survives reset.
    h.kept_chunks.insert({2, 4, 2});
    h.solid_store[{2, 4, 2}] = kAllBlocksMask;
    h.call_voxel_world_reset(h.solid_store, make_game_scene_aabb(0, 0), WorldHarness::kRetScene);
    check(h.solid_store[{2, 4, 2}] == kAllBlocksMask, "world A kept chunk survives reset");

    // World A unloads, World B opens with 0 kept chunks -> (2, 4, 2) resets in World B (no leak from World A).
    h.close_world();
    h.solid_store[{2, 4, 2}] = kAllBlocksMask;
    const uint64_t rep_b = h.hook_replacements;
    h.call_voxel_world_reset(h.solid_store, make_game_scene_aabb(0, 0), WorldHarness::kRetScene);
    check(h.hook_replacements == rep_b && h.solid_store[{2, 4, 2}] == 0,
          "world B does not inherit world A's kept chunks after unload");

    // Missing sigdb pattern / feature off (build.voxel_reset_keep unavailable): vanilla behavior (bases survive,
    // kept chunks outside bases reset cleanly without crashing or disturbing native boxes).
    h.feature_on = false;
    h.native_boxes.push_back(AABB32{{128.0f, 0.0f, 128.0f}, 0.0f, {176.0f, 128.0f, 176.0f}, 0.0f});
    h.kept_chunks.insert({2, 4, 2});
    h.solid_store[{2, 4, 2}] = kAllBlocksMask;
    h.solid_store[{9, 4, 9}] = kAllBlocksMask;  // inside native base [144..160]
    h.call_voxel_world_reset(h.solid_store, make_game_scene_aabb(0, 0), WorldHarness::kRetScene);
    check(h.solid_store[{2, 4, 2}] == 0 && h.solid_store[{9, 4, 9}] == kAllBlocksMask,
          "feature off: kept chunk outside base resets as vanilla while native base survives");

    // Feature on but RetVoxelWorldResetScene missing (ret_scene == 0): also safely off.
    h.feature_on = true;
    h.ret_scene = 0;
    h.solid_store[{2, 4, 2}] = kAllBlocksMask;
    h.call_voxel_world_reset(h.solid_store, make_game_scene_aabb(0, 0), WorldHarness::kRetScene);
    check(h.solid_store[{2, 4, 2}] == 0 && h.solid_store[{9, 4, 9}] == kAllBlocksMask,
          "missing return-address anchor: hook stays off and behaves identically to vanilla");
}

}  // namespace

int main() {
    test_units_and_edges_4m_16m();
    test_negative_coordinates();
    test_scene_borders();
    test_kept_partly_inside_base();
    test_no_kept_and_build_release();
    test_caller_qualification();
    test_very_many_and_cost();
    test_world_change_unload_and_missing_pattern();
    std::printf("voxel_reset_test: %d/%d checks passed\n", g_checks - g_fail, g_checks);
    return g_fail ? 1 : 0;
}
