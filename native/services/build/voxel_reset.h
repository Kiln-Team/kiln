// SPDX-License-Identifier: MIT
// gate: binder worldState (kept terrain and blocks across the game's 30-minute SceneChunk reset)
// The server resets an unused 256 m SceneChunk 30 minutes after the last player left it (docs/re/build.md;
// docs/re/world.md "The 30-minute SceneChunk reset"). Inside SceneChunkReset (S:0x68dd20 / C:0x9f4c10 on
// 27410843 / 27410447), before queueing the water reset, the game calls build/VoxelWorldReset(solid_vw, &scene_aabb,
// &exclude_boxes) -> build/VoxelStoreReset(store, &scene_aabb, &exclude_boxes):
//   - Insets scene_aabb by 0.25 m on every axis.
//   - Walks every modified LOD0 16 m chunk overlapping the inset scene_aabb:
//       1. If any box in exclude_boxes wholly contains the 16 m chunk (closed interval), skips the entire chunk.
//       2. Otherwise iterates all 64 modified 4 m blocks (8 cells per edge) inside the chunk; any 4 m block whose
//          closed world-metre box overlaps any box in exclude_boxes is spared, and every other modified 4 m block is
//          cleared back to generated terrain/air.
//   - Both exclude_boxes loops walk Span<AABB32>{data, count} strictly by pointer + 64-bit count (stride 0x20), with
//     no fixed stack buffer or 255-entry cap (verified by @build/VoxelStoreReset.span on all 11 pinned builds).
//
// This header builds world-metre exclude boxes on top of the shared scene_reset_boxes.h helper:
//   - World-metre frame (origin = {0, 0, 0}, signed coordinates allowed, no clamping to 0).
//   - Inset kInsetMetres = 0.0625 m (exact binary fraction 2^-4 m): spares all 64 4 m blocks of every kept 16 m chunk
//     while keeping every adjacent 4 m block outside the kept chunk strictly untouched (0.0625 m away).
//   - Merges kept chunks Y->X->Z. Above 32 exact boxes, bound the work in the game's two linear searches by
//     sparing gaps inside at most 32 tight groups. Only this terrain reset sees those groups.
// Header-only and free of Windows and game dependencies: the host tests run it.
#pragma once

#include "scene_reset_boxes.h"

namespace kb::voxel_reset {

using scene_reset::AABB32;
using scene_reset::BoxFrame;
using scene_reset::ChunkBox;
using scene_reset::ChunkRangeXZ;
using scene_reset::Span;
using scene_reset::Stats;
using scene_reset::aabb_valid;
using scene_reset::clamp_i32;
using scene_reset::floor_div;
using scene_reset::kCellMetres;
using scene_reset::kKilnChunkCells;
using scene_reset::kMaxNativeBoxes;
using scene_reset::merge_chunks_yxz;
using scene_reset::sort_boxes_for_priority;

inline constexpr float kInsetMetres = scene_reset::kDefaultInsetMetres;

inline bool is_scene_reset_caller(uintptr_t ret, uintptr_t ret_scene) noexcept {
    return ret_scene != 0 && ret == ret_scene;
}

// World-metre BoxFrame for Solid VoxelWorldReset (signed world coords, no clamping, no partial-chunk clipping).
inline BoxFrame make_voxel_frame(float inset_metres = kInsetMetres) noexcept {
    BoxFrame f{};
    f.inset_metres = inset_metres;
    f.clamp_nonneg = false;
    f.has_clip = false;
    f.require_nonneg_native = false;
    return f;
}

// Inclusive 16 m Kiln chunk X/Z range whose interior overlaps `scene_aabb`.
// Returns an invalid range when `scene_aabb` is non-finite, inverted, or empty on any axis.
inline ChunkRangeXZ scene_chunk_range_xz(const AABB32& scene_aabb) noexcept {
    if (!aabb_valid(scene_aabb)) return {};
    for (int a = 0; a < 3; ++a)
        if (!(scene_aabb.min[a] < scene_aabb.max[a])) return {};
    auto axis = [](float lo, float hi, int32_t& out_min, int32_t& out_max) noexcept {
        const double dmin = std::floor(static_cast<double>(lo) / 16.0);
        const double dmax = std::ceil(static_cast<double>(hi) / 16.0) - 1.0;
        constexpr double kMinI = static_cast<double>(std::numeric_limits<int32_t>::min());
        constexpr double kMaxI = static_cast<double>(std::numeric_limits<int32_t>::max());
        if (!std::isfinite(dmin) || !std::isfinite(dmax) || dmin > dmax || dmax < kMinI || dmin > kMaxI) return false;
        out_min = dmin <= kMinI ? std::numeric_limits<int32_t>::min() : static_cast<int32_t>(dmin);
        out_max = dmax >= kMaxI ? std::numeric_limits<int32_t>::max() : static_cast<int32_t>(dmax);
        return out_min <= out_max;
    };
    ChunkRangeXZ r{};
    if (!axis(scene_aabb.min[0], scene_aabb.max[0], r.min_kx, r.max_kx) ||
        !axis(scene_aabb.min[2], scene_aabb.max[2], r.min_kz, r.max_kz))
        return {};
    return r;
}

// True when 16 m chunk `c` ([c*16, (c+1)*16]) has non-empty interior overlap with `scene_aabb` on all three axes.
inline bool chunk_overlaps_scene_aabb(const std::array<int32_t, 3>& chunk, const AABB32& scene_aabb) noexcept {
    for (int a = 0; a < 3; ++a) {
        const double clo = static_cast<double>(chunk[a]) * 16.0;
        const double chi = clo + 16.0;
        if (!(clo < static_cast<double>(scene_aabb.max[a]) && chi > static_cast<double>(scene_aabb.min[a])))
            return false;
    }
    return true;
}

// Convert inclusive 16 m ChunkBox `box` to an inset world-metre AABB32.
inline bool chunk_box_to_world_aabb(const ChunkBox& box, AABB32& out, float inset_metres = kInsetMetres) noexcept {
    return scene_reset::chunk_box_to_aabb(box, make_voxel_frame(inset_metres), out);
}

// Each modified chunk can scan the entire span 65 times under the store's write lock. Split on the longest
// occupied axis, then shrink each half to its actual contents. Five splits deep, no intersections, no lost keeps.
inline constexpr size_t kMaxVoxelBoxes = 32;
using ChunkIt = std::vector<std::array<int32_t, 3>>::iterator;
inline void group_chunks(ChunkIt first, ChunkIt last, size_t budget, std::vector<ChunkBox>& out) {
    ChunkBox bounds{};
    int axis = 0;
    int64_t longest = 0;
    for (int a = 0; a < 3; ++a) {
        int32_t lo = (*first)[a], hi = lo;
        for (auto it = first + 1; it != last; ++it) {
            lo = std::min(lo, (*it)[a]);
            hi = std::max(hi, (*it)[a]);
        }
        bounds.lo[a] = lo;
        bounds.hi[a] = hi;
        const int64_t length = static_cast<int64_t>(hi) - lo;
        if (length > longest) {
            longest = length;
            axis = a;
        }
    }
    if (budget == 1 || !longest || bounds.volume() == static_cast<uint64_t>(last - first)) {
        out.push_back(bounds);
        return;
    }
    const int64_t mid = bounds.lo[axis] + longest / 2;
    const auto cut = std::partition(first, last, [=](const auto& c) { return c[axis] <= mid; });
    const size_t start = out.size();
    group_chunks(first, cut, budget / 2, out);
    group_chunks(cut, last, budget - budget / 2, out);
    // If the two disjoint halves already fill their parent, their shared face costs tests for no gain.
    if (out.size() == start + 2 && out[start].volume() + out.back().volume() == bounds.volume()) {
        out.pop_back();
        out[start] = bounds;
    }
}

// Build the exclude-box list for VoxelWorldReset(solid_vw, &scene_aabb, &exclude_boxes) during a SceneChunk reset.
// Native boxes the game tests against blocks come first. Uncovered kept 16 m chunks overlapping `scene_aabb` on all three axes
// are merged Y->X->Z via the shared scene_reset::plan_kept_boxes helper, sorted largest volume first, and appended as
// inset world-metre AABB32 boxes (no 255-entry cap). Leaves `out` empty when no Kiln box is needed so the hook does
// not replace the game's span.
inline void build_voxel_reset_boxes(const AABB32& scene_aabb, const AABB32* native, size_t native_count,
                                    const std::vector<std::array<int32_t, 3>>& kept_chunks, std::vector<AABB32>& out,
                                    Stats& stats, float inset_metres = kInsetMetres) {
    out.clear();
    stats = {};
    if (!native) native_count = 0;
    stats.native_boxes = native_count;
    if (!aabb_valid(scene_aabb)) return;
    for (int a = 0; a < 3; ++a)
        if (!(scene_aabb.min[a] < scene_aabb.max[a])) return;

    // At 0x85366e the game skips ALL native block tests if no native box overlaps the inset scene. Adding
    // our first box would otherwise activate distant bases (and spare a border block touching a base next door).
    // A native box containing a tested chunk necessarily overlaps that scene too.
    // kiln-game-value: kept: VoxelStoreReset insets the caller's scene bounds by 0.25 m (S:0x853325..0x85338b).
    constexpr float store_inset = 0.25f;
    bool native_active = false;
    for (size_t i = 0; i < native_count && !native_active; ++i) {
        native_active = true;
        for (int a = 0; a < 3; ++a)
            if (!(native[i].max[a] >= scene_aabb.min[a] + store_inset &&
                  native[i].min[a] <= scene_aabb.max[a] - store_inset))
                native_active = false;
    }
    if (!native_active) native_count = 0;
    const BoxFrame frame = make_voxel_frame(inset_metres);
    std::vector<std::array<int32_t, 3>> points;
    auto merged = scene_reset::plan_kept_boxes(
        kept_chunks, frame, native, native_count,
        [&scene_aabb](const std::array<int32_t, 3>& c) noexcept { return chunk_overlaps_scene_aabb(c, scene_aabb); },
        stats.kiln_chunks_covered_by_native, &points);
    if (merged.empty()) return;
    if (merged.size() > kMaxVoxelBoxes) {
        merged.clear();
        group_chunks(points.begin(), points.end(), kMaxVoxelBoxes, merged);
        sort_boxes_for_priority(merged);
    }

    out.reserve(native_count + merged.size());
    for (size_t i = 0; i < native_count; ++i) out.push_back(native[i]);

    for (const ChunkBox& cb : merged) {
        AABB32 box{};
        if (!scene_reset::chunk_box_to_aabb(cb, frame, box)) continue;
        out.push_back(box);
        ++stats.kiln_boxes_added;
    }
    if (stats.kiln_boxes_added == merged.size()) stats.kiln_chunks_kept = points.size();
    if (stats.kiln_boxes_added == 0) out.clear();
}

}  // namespace kb::voxel_reset
