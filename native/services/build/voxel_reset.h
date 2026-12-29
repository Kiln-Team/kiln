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
//   - Merges kept chunks Y->X->Z into disjoint cuboids so contiguous builds collapse to a handful of boxes (interior
//     chunks of a merged cuboid exit VoxelStoreReset at the whole-chunk check in 1 box test, and surface chunks match
//     on the first box in the 4 m loop).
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
inline constexpr size_t kCallerWalkFrames = 12;

// Caller qualification for build/VoxelWorldReset:
//   - Only SceneChunkReset's call (build/RetVoxelWorldResetScene) is intercepted.
//   - Direct calls from anywhere else inside the game exe (both Fog callers and the world-load caller) return false
//     at once without walking the stack.
//   - A call whose direct return address lies outside the game exe (another mod's detour on VoxelWorldReset) is
//     accepted only when `ret_scene` appears within the first kCallerWalkFrames stack frames; never fallback-accepts
//     an unknown caller (which could be Fog or world load).
inline bool is_scene_reset_caller(uintptr_t ret, uintptr_t ret_scene, bool ret_in_game_exe,
                                  const uintptr_t* stack_frames, size_t stack_count) noexcept {
    if (!ret_scene) return false;
    if (ret == ret_scene) return true;
    if (ret_in_game_exe) return false;
    if (!stack_frames) return false;
    const size_t n = std::min(stack_count, kCallerWalkFrames);
    for (size_t i = 0; i < n; ++i) {
        if (stack_frames[i] == ret_scene) return true;
    }
    return false;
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

// Build the exclude-box list for VoxelWorldReset(solid_vw, &scene_aabb, &exclude_boxes) during a SceneChunk reset.
// Native boxes come first and are never dropped. Uncovered kept 16 m chunks overlapping `scene_aabb` on all three axes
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

    const BoxFrame frame = make_voxel_frame(inset_metres);
    const std::vector<ChunkBox> merged = scene_reset::plan_kept_boxes(
        kept_chunks, frame, native, native_count,
        [&scene_aabb](const std::array<int32_t, 3>& c) noexcept { return chunk_overlaps_scene_aabb(c, scene_aabb); },
        stats.kiln_chunks_covered_by_native);
    if (merged.empty()) return;

    out.reserve(native_count + merged.size());
    for (size_t i = 0; i < native_count; ++i) out.push_back(native[i]);

    for (const ChunkBox& cb : merged) {
        AABB32 box{};
        if (!scene_reset::chunk_box_to_aabb(cb, frame, box)) continue;
        out.push_back(box);
        ++stats.kiln_boxes_added;
        stats.kiln_chunks_kept += cb.volume();
    }
    if (stats.kiln_boxes_added == 0) out.clear();
}

}  // namespace kb::voxel_reset
