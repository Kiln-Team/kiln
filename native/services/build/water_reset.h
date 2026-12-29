// SPDX-License-Identifier: MIT
// gate: binder worldState (kept water across the game's 30-minute SceneChunk reset and static-water reload)
// The server resets an unused 256 m SceneChunk 30 minutes after the last player left it (docs/re/world.md
// "The 30-minute SceneChunk reset"). For water that reset runs in two coupled steps inside the water simulation:
//   1. build/WaterSceneReset deletes WaterFlows and 8 m water chunks outside a simulation-local box span, clipping
//      overlapping chunks cell-by-cell to it (stack SmallVector of at most build/water.reset_box_limit = 255 IntBox6
//      per 8 m chunk, no allocator: >255 is fatal), then queues the scene for static-water reload.
//   2. build/WaterReloadChunk reloads each 8 m chunk that has baked static water in WaterChunkResource, reading
//      [sim + build/water.sim_world] + build/water.base_boxes into a fixed build/water.reload_box_limit = 32-entry
//      stack array (>32 is fatal). With 0 overlapping boxes it deletes any preserved water chunk and restores baked
//      water; with >=1 it merges preserved water inside the boxes with baked water outside them.
// Both steps normally see only Flame Altar base boxes (synced every server step from ECS into sim_world + base_boxes).
// This header builds simulation-local water box lists on top of the shared scene_reset_boxes.h helper, adding the
// water simulation's origin offset, non-negative [0, 8192) cell clamping, and per-8m-chunk 255 / 32 cap enforcement
// while never dropping any native base box.
// Header-only and free of Windows and game dependencies: the host tests run it.
#pragma once

#include "scene_reset_boxes.h"

namespace kb::water_reset {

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
using scene_reset::kSceneCells;
using scene_reset::kSceneWaterChunks;
using scene_reset::kWaterChunkCells;
using scene_reset::merge_chunks_yxz;
using scene_reset::sort_boxes_for_priority;

inline constexpr int32_t kMaxCellY = scene_reset::kMaxWaterCellY;
// Exact binary fraction 2^-4 m (1/8 cell): keeps closed-interval WaterSceneReset overlap strictly off adjacent 8 m
// chunks while floorf((0.5*c + 0.0625f)*2) == c and ceilf((0.5*c - 0.0625f)*2) == c for every integer cell c.
inline constexpr float kInsetMetres = scene_reset::kDefaultInsetMetres;
// Sanity cap when reading sim_chunks_z in the hooks (a real game has <4096 Z chunks).
inline constexpr uint32_t kMaxChunksZ = 65536;

struct ReloadFrame {
    std::vector<AABB32> boxes;
    void* field = nullptr;
    Span saved{};
};

struct ReloadFrames : scene_reset::CallFrames<ReloadFrame> {
    // An outer call's list is clipped to its own chunk. Plan a nested call from the original bases instead.
    const Span* native_for(void* field) const noexcept {
        for (size_t i = 0; i + 1 < depth && i < slots.size(); ++i)
            if (slots[i] && slots[i]->field == field) return &slots[i]->saved;
        return nullptr;
    }

    using Copy = bool (*)(void*, const void*, size_t);
    bool substitute(void* field, Span live, Span next, Copy copy) {
        auto& frame = current();
        frame.saved = live;
        frame.field = field;
        if (copy(field, &next, sizeof(next))) return true;
        // A failed copy may have written a prefix. Roll back now and try again in After.
        (void)copy(field, &live, sizeof(live));
        return false;
    }

    bool restore(Copy copy) noexcept {
        auto* frame = leave();
        if (!frame || !frame->field) return true;
        const bool ok = copy(frame->field, &frame->saved, sizeof(frame->saved));
        frame->field = nullptr;
        return ok;
    }
};

// Sigdb-resolved offsets and per-8m-chunk box limits for build.water_reset_keep. -1: unavailable.
struct Layout {
    int64_t sim_world = -1;         // [sim + sim_world] -> WaterSimWorld*
    int64_t sim_chunks_z = -1;      // u32 at sim + sim_chunks_z
    int64_t sim_origin = -1;        // i32[3] at sim + sim_origin (X, Y, Z cells)
    int64_t sim_origin_z = -1;      // i32 at sim + sim_origin_z (must equal sim_origin + 8)
    int64_t base_boxes = -1;        // AABB32* at world + base_boxes
    int64_t base_boxes_count = -1;  // u64 at world + base_boxes_count (must equal base_boxes + 8)
    int64_t reset_box_limit = -1;   // WaterSceneReset per-8m-chunk SmallVector<IntBox6> inline cap (255)
    int64_t reload_box_limit = -1;  // WaterReloadChunk per-8m-chunk fixed IntBox6 array cap (32)

    bool valid() const noexcept {
        auto off = [](int64_t at, int64_t align) noexcept {
            return at > 0 && at < 0x100000 && (at % align) == 0;
        };
        return off(sim_world, 8) && off(sim_chunks_z, 4) && off(sim_origin, 4) &&
               sim_origin_z == sim_origin + 8 && off(base_boxes, 8) &&
               base_boxes_count == base_boxes + 8 &&
               // kiln-game-value: kept: verified reset stack capacity at S:0x8f4e37. A larger capture cannot prove the buffer grew.
               reset_box_limit > 0 && reset_box_limit <= 255 &&
               // kiln-game-value: kept: verified static reload stack capacity at S:0x8cd1a7.
               reload_box_limit > 0 && reload_box_limit <= 32;
    }
};

// Inclusive 16 m Kiln chunk X/Z range overlapping SceneChunk (scene_x, scene_z).
// Water simulation coordinates satisfy sim_cell = world_cell + origin_cell.
inline ChunkRangeXZ scene_chunk_range_xz(uint32_t scene_x, uint32_t scene_z, const int32_t origin[3]) noexcept {
    const int64_t sx0 = static_cast<int64_t>(scene_x) * kSceneCells - origin[0];
    const int64_t sx1 = sx0 + kSceneCells - 1;
    const int64_t sz0 = static_cast<int64_t>(scene_z) * kSceneCells - origin[2];
    const int64_t sz1 = sz0 + kSceneCells - 1;
    return {clamp_i32(floor_div(sx0, kKilnChunkCells)), clamp_i32(floor_div(sx1, kKilnChunkCells)),
            clamp_i32(floor_div(sz0, kKilnChunkCells)), clamp_i32(floor_div(sz1, kKilnChunkCells))};
}

// Inclusive 16 m Kiln chunk X/Z range overlapping 8 m water chunk (wx, wz).
inline ChunkRangeXZ water_chunk_range_xz(uint32_t wx, uint32_t wz, const int32_t origin[3]) noexcept {
    const int64_t cx0 = static_cast<int64_t>(wx) * kWaterChunkCells - origin[0];
    const int64_t cx1 = cx0 + kWaterChunkCells - 1;
    const int64_t cz0 = static_cast<int64_t>(wz) * kWaterChunkCells - origin[2];
    const int64_t cz1 = cz0 + kWaterChunkCells - 1;
    return {clamp_i32(floor_div(cx0, kKilnChunkCells)), clamp_i32(floor_div(cx1, kKilnChunkCells)),
            clamp_i32(floor_div(cz0, kKilnChunkCells)), clamp_i32(floor_div(cz1, kKilnChunkCells))};
}

// Simulation-local frame over clipped cell window [clip_min, clip_max) (non-negative, Y < kMaxCellY).
inline BoxFrame make_water_frame(const int32_t origin[3], const int64_t clip_min[3], const int64_t clip_max[3],
                                 float inset_metres = kInsetMetres) noexcept {
    BoxFrame f{};
    for (int a = 0; a < 3; ++a) {
        f.origin_cells[a] = origin[a];
        f.clip_min[a] = clip_min[a];
        f.clip_max[a] = clip_max[a];
    }
    f.inset_metres = inset_metres;
    f.clamp_nonneg = true;
    f.max_y_cell = kMaxCellY;
    f.has_clip = true;
    f.require_nonneg_native = true;
    return f;
}

// Exact match to WaterSceneReset's (S:0x8f48c0) closed float overlap test (`comiss; jb skip`) against
// 8 m water chunk (wx, wz) bounds [wx*8, wx*8+8] x [0, 4096] x [wz*8, wz*8+8].
inline bool aabb_overlaps_reset_chunk(const AABB32& b, uint32_t wx, uint32_t wz) noexcept {
    const float x0 = static_cast<float>(static_cast<uint64_t>(wx) * 8ull);
    const float x1 = x0 + 8.0f;
    const float z0 = static_cast<float>(static_cast<uint64_t>(wz) * 8ull);
    const float z1 = z0 + 8.0f;
    constexpr float y0 = 0.0f;
    constexpr float y1 = static_cast<float>(kMaxCellY) * kCellMetres;
    return x1 >= b.min[0] && b.max[0] >= x0 && y1 >= b.min[1] && b.max[1] >= y0 && z1 >= b.min[2] && b.max[2] >= z0;
}

// Matches x86 `cvttss2si r64, xmm0` truncated to low 32 bits without C++ UB on out-of-range/NaN floats.
inline uint32_t float_to_u32_trunc(float f) noexcept {
    if (!std::isfinite(f) || f < -9223372036854775808.0f || f >= 9223372036854775808.0f) return 0u;
    return static_cast<uint32_t>(static_cast<int64_t>(f));
}

// Exact match to WaterReloadChunk's (S:0x8ccfc0) unsigned cell overlap test against
// [wx*16, wx*16+16) x [0, 8192) x [wz*16, wz*16+16).
inline bool aabb_overlaps_reload_chunk(const AABB32& b, uint32_t wx, uint32_t wz) noexcept {
    const uint32_t lo_x = float_to_u32_trunc(std::floor(b.min[0] * 2.0f));
    const uint32_t lo_y = float_to_u32_trunc(std::floor(b.min[1] * 2.0f));
    const uint32_t lo_z = float_to_u32_trunc(std::floor(b.min[2] * 2.0f));
    const uint32_t hi_x = float_to_u32_trunc(std::ceil(b.max[0] * 2.0f));
    const uint32_t hi_y = float_to_u32_trunc(std::ceil(b.max[1] * 2.0f));
    const uint32_t hi_z = float_to_u32_trunc(std::ceil(b.max[2] * 2.0f));
    const uint32_t cx0 = wx * static_cast<uint32_t>(kWaterChunkCells);
    const uint32_t cx1 = cx0 + static_cast<uint32_t>(kWaterChunkCells);
    const uint32_t cz0 = wz * static_cast<uint32_t>(kWaterChunkCells);
    const uint32_t cz1 = cz0 + static_cast<uint32_t>(kWaterChunkCells);
    return cx1 > lo_x && hi_x > cx0 && lo_y < static_cast<uint32_t>(kMaxCellY) && hi_y != 0u &&
           cz1 > lo_z && hi_z > cz0;
}

// Clips inclusive 16 m chunk box `box` to simulation-local cell window [clip_min, clip_max) (always >= 0 and
// Y <= kMaxCellY) and writes its inset simulation-local AABB32. Returns false when clipped empty or unrepresentable.
inline bool chunk_box_to_sim_aabb(const ChunkBox& box, const int32_t origin[3], const int64_t clip_min[3],
                                  const int64_t clip_max[3], AABB32& out) noexcept {
    return scene_reset::chunk_box_to_aabb(box, make_water_frame(origin, clip_min, clip_max), out);
}

// Clipped simulation-local cell bounds of one 16 m chunk inside [clip_min, clip_max). False if empty.
inline bool chunk_clipped_cells(const std::array<int32_t, 3>& chunk, const int32_t origin[3], const int64_t clip_min[3],
                                const int64_t clip_max[3], int64_t lo_out[3], int64_t hi_out[3]) noexcept {
    return scene_reset::chunk_frame_cells(chunk, make_water_frame(origin, clip_min, clip_max), lo_out, hi_out);
}

// True when a single valid native base box (with non-negative mins, so WaterReloadChunk's unsigned test also accepts it)
// wholly covers the chunk's clipped simulation-local cell bounds [lo, hi).
inline bool cells_covered_by_native(const int64_t lo[3], const int64_t hi[3], const AABB32* native,
                                    size_t native_count) noexcept {
    return scene_reset::cells_covered_by_native(lo, hi, native, native_count, true);
}

// Compute the 8 m chunk sub-range [dx0..dx1] x [dz0..dz1] (within 0..31) that a box could touch, using a +/-1 margin
// around floor((coord - scene_min) / 8) and deferring exact overlap to aabb_overlaps_reset_chunk.
inline void scene_candidate_chunk_span(const AABB32& b, uint32_t scene_x, uint32_t scene_z, int& dx0, int& dx1,
                                       int& dz0, int& dz1) noexcept {
    const double sx0 = static_cast<double>(static_cast<uint64_t>(scene_x) * 256ull);
    const double sz0 = static_cast<double>(static_cast<uint64_t>(scene_z) * 256ull);
    auto axis_span = [](float bmin, float bmax, double s0, int& lo, int& hi) noexcept {
        if (!std::isfinite(bmin) || !std::isfinite(bmax)) {
            lo = 0;
            hi = kSceneWaterChunks - 1;
            return;
        }
        const double f0 = std::floor((static_cast<double>(bmin) - s0) / 8.0) - 1.0;
        const double f1 = std::floor((static_cast<double>(bmax) - s0) / 8.0) + 1.0;
        if (f1 < 0.0 || f0 >= static_cast<double>(kSceneWaterChunks)) {
            lo = 1;
            hi = 0;
            return;
        }
        lo = f0 <= 0.0 ? 0 : static_cast<int>(f0);
        hi = f1 >= kSceneWaterChunks - 1 ? kSceneWaterChunks - 1 : static_cast<int>(f1);
    };
    axis_span(b.min[0], b.max[0], sx0, dx0, dx1);
    axis_span(b.min[2], b.max[2], sz0, dz0, dz1);
}

// Build the box list for WaterSceneReset(sim, {scene_x, scene_z}, boxes).
// Native boxes come first and are never dropped. Uncovered Kiln chunks overlapping the scene are merged Y->X->Z via
// the shared scene_reset::plan_kept_boxes helper, prioritized by largest chunk volume (tie-break lowest lo[0..2]),
// and accepted only when every overlapped 8 m chunk stays within `max_per_8m_chunk` (WaterSceneReset's 255-entry cap).
inline void build_scene_reset_boxes(uint32_t scene_x, uint32_t scene_z, const int32_t origin[3], const AABB32* native,
                                    size_t native_count, const std::vector<std::array<int32_t, 3>>& kept_chunks,
                                    size_t max_per_8m_chunk, std::vector<AABB32>& out, Stats& stats) {
    out.clear();
    stats = {};
    stats.native_boxes = native_count;

    const int64_t clip_min[3] = {static_cast<int64_t>(scene_x) * kSceneCells, 0,
                                 static_cast<int64_t>(scene_z) * kSceneCells};
    const int64_t clip_max[3] = {clip_min[0] + kSceneCells, kMaxCellY, clip_min[2] + kSceneCells};
    const BoxFrame frame = make_water_frame(origin, clip_min, clip_max);

    const std::vector<ChunkBox> merged = scene_reset::plan_kept_boxes(
        kept_chunks, frame, native, native_count, [](const auto&) noexcept { return true; },
        stats.kiln_chunks_covered_by_native);
    if (merged.empty()) return;

    // Pre-seed per-8m-chunk overlap counts with all native boxes (never dropped).
    std::array<uint16_t, kSceneWaterChunks * kSceneWaterChunks> counts{};
    const uint32_t base_wx = scene_x * static_cast<uint32_t>(kSceneWaterChunks);
    const uint32_t base_wz = scene_z * static_cast<uint32_t>(kSceneWaterChunks);
    for (size_t i = 0; i < native_count; ++i) {
        int dx0 = 0, dx1 = -1, dz0 = 0, dz1 = -1;
        scene_candidate_chunk_span(native[i], scene_x, scene_z, dx0, dx1, dz0, dz1);
        for (int dx = dx0; dx <= dx1; ++dx) {
            for (int dz = dz0; dz <= dz1; ++dz) {
                if (aabb_overlaps_reset_chunk(native[i], base_wx + static_cast<uint32_t>(dx),
                                              base_wz + static_cast<uint32_t>(dz))) {
                    auto& cnt = counts[static_cast<size_t>(dx * kSceneWaterChunks + dz)];
                    if (cnt < std::numeric_limits<uint16_t>::max()) ++cnt;
                }
            }
        }
    }

    out.reserve(native_count + merged.size());
    for (size_t i = 0; i < native_count; ++i) out.push_back(native[i]);

    for (const ChunkBox& cb : merged) {
        AABB32 box{};
        if (!scene_reset::chunk_box_to_aabb(cb, frame, box)) continue;
        int dx0 = 0, dx1 = -1, dz0 = 0, dz1 = -1;
        scene_candidate_chunk_span(box, scene_x, scene_z, dx0, dx1, dz0, dz1);
        bool fits = true;
        for (int dx = dx0; dx <= dx1 && fits; ++dx) {
            for (int dz = dz0; dz <= dz1; ++dz) {
                if (aabb_overlaps_reset_chunk(box, base_wx + static_cast<uint32_t>(dx),
                                              base_wz + static_cast<uint32_t>(dz)) &&
                    static_cast<size_t>(counts[static_cast<size_t>(dx * kSceneWaterChunks + dz)]) >= max_per_8m_chunk) {
                    fits = false;
                    break;
                }
            }
        }
        if (!fits) {
            ++stats.dropped_boxes;
            stats.dropped_chunks += cb.volume();
            continue;
        }
        for (int dx = dx0; dx <= dx1; ++dx) {
            for (int dz = dz0; dz <= dz1; ++dz) {
                if (aabb_overlaps_reset_chunk(box, base_wx + static_cast<uint32_t>(dx),
                                              base_wz + static_cast<uint32_t>(dz))) {
                    auto& cnt = counts[static_cast<size_t>(dx * kSceneWaterChunks + dz)];
                    if (cnt < std::numeric_limits<uint16_t>::max()) ++cnt;
                }
            }
        }
        out.push_back(box);
        ++stats.kiln_boxes_added;
        stats.kiln_chunks_kept += cb.volume();
    }
    if (stats.kiln_boxes_added == 0) out.clear();
}

// Build the temporary base-box list for WaterReloadChunk(sim, ..., chunk_id) on 8 m water chunk (wx, wz).
// Only native boxes overlapping (wx, wz) are copied first (never dropped), followed by merged Kiln boxes clipped to
// (wx, wz) up to `max_per_8m_chunk` (WaterReloadChunk's fixed 32-entry stack array cap). Leaves `out` empty when
// no Kiln box is added so the caller does not swap game memory.
inline void build_reload_chunk_boxes(uint32_t wx, uint32_t wz, const int32_t origin[3], const AABB32* native,
                                     size_t native_count, const std::vector<std::array<int32_t, 3>>& kept_chunks,
                                     size_t max_per_8m_chunk, std::vector<AABB32>& out, Stats& stats) {
    out.clear();
    stats = {};

    const int64_t clip_min[3] = {static_cast<int64_t>(wx) * kWaterChunkCells, 0,
                                 static_cast<int64_t>(wz) * kWaterChunkCells};
    const int64_t clip_max[3] = {clip_min[0] + kWaterChunkCells, kMaxCellY, clip_min[2] + kWaterChunkCells};
    const BoxFrame frame = make_water_frame(origin, clip_min, clip_max);

    // Collect only native boxes that WaterReloadChunk itself counts as overlapping (wx, wz).
    for (size_t i = 0; i < native_count; ++i) {
        if (aabb_overlaps_reload_chunk(native[i], wx, wz)) out.push_back(native[i]);
    }
    stats.native_boxes = out.size();

    const std::vector<ChunkBox> merged = scene_reset::plan_kept_boxes(
        kept_chunks, frame, out.data(), out.size(), [](const auto&) noexcept { return true; },
        stats.kiln_chunks_covered_by_native);
    if (merged.empty()) {
        out.clear();
        return;
    }

    for (const ChunkBox& cb : merged) {
        AABB32 box{};
        if (!scene_reset::chunk_box_to_aabb(cb, frame, box)) continue;
        if (out.size() >= max_per_8m_chunk) {
            ++stats.dropped_boxes;
            stats.dropped_chunks += cb.volume();
            continue;
        }
        out.push_back(box);
        ++stats.kiln_boxes_added;
        stats.kiln_chunks_kept += cb.volume();
    }
    if (stats.kiln_boxes_added == 0) out.clear();
}

}  // namespace kb::water_reset
