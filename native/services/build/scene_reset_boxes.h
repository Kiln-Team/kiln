// SPDX-License-Identifier: MIT
// gate: binder worldState (shared kept-box geometry for SceneChunk water and voxel reset hooks)
// Common helper for turning Kiln's kept 16 m chunks (Build.Keep / default edits outside Flame Altar bases) into
// merged, inset game AABB32 boxes for a resetting SceneChunk. Used by both water_reset.h (simulation-local cells,
// non-negative clamped, per-8m-chunk budget) and voxel_reset.h (signed world metres, uncapped span).
// Header-only and free of Windows and game dependencies: the host tests run it.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <vector>

namespace kb::scene_reset {

// kiln-game-value: kept: voxel store chunk edge in 0.5 m cells (16 m), matching regions.cpp kChunk.
inline constexpr int32_t kKilnChunkCells = 32;
// kiln-game-value: kept: water simulation chunk edge in 0.5 m cells (8 m; S:0x8f48c0 shl 4 / mul 8.0f).
inline constexpr int32_t kWaterChunkCells = 16;
// kiln-game-value: kept: 256 m SceneChunk = 32x32 water chunks of 8 m (S:0x8f48c0 shl 9 = 512 cells).
inline constexpr int32_t kSceneWaterChunks = 32;
inline constexpr int32_t kSceneCells = kSceneWaterChunks * kWaterChunkCells;
// kiln-game-value: kept: water simulation vertical cell range [0, 0x2000) = [0, 4096 m) (S:0x8ccfc0 / S:0x8f48c0).
inline constexpr int32_t kMaxWaterCellY = 8192;
// kiln-game-value: kept: one voxel / water cell is 0.5 m (S:0x8532a0 / S:0x917e20 / S:0x8f6f00 / S:0x8f48c0).
inline constexpr float kCellMetres = 0.5f;
// Exact binary fraction 2^-4 m (1/8 cell = 0.0625 m):
//   - Keeps closed-interval overlap strictly off adjacent 4 m voxel blocks and adjacent 8 m water chunks.
//   - Preserves every 4 m block inside each kept 16 m chunk (VoxelStoreReset closed test) and recovers exact
//     half-metre cells under floorf(min*2) / ceilf(max*2) (WaterSceneReset / WaterReloadChunk).
inline constexpr float kDefaultInsetMetres = 0.0625f;
// Sanity cap when reading a game Span<AABB32> in the hooks (a real game has at most ~256 bases).
inline constexpr uint64_t kMaxNativeBoxes = 65536;

// Game AABB32: 16-byte aligned (movaps loads in VoxelStoreReset S:0x853334 and WaterReloadChunk S:0x8cd0a9).
struct alignas(16) AABB32 {
    float min[3]{};
    float pad0 = 0.0f;
    float max[3]{};
    float pad1 = 0.0f;
};
// kiln-game-value: kept: keen AABB32 layout is two 16-byte SSE vectors (min+pad, max+pad = 32 bytes; movaps in S:0x853334 / S:0x8cd0a9, stride 0x20 in @build/VoxelStoreReset.span).
static_assert(sizeof(AABB32) == 32 && alignof(AABB32) == 16);

// Game Span<AABB32> (passed in r8 to VoxelWorldReset / WaterSceneReset and matching the {data, count} prefix of Array).
struct Span {
    const AABB32* data = nullptr;
    uint64_t count = 0;
};
// kiln-game-value: kept: keen Span<T> is {const T* data, u64 count} (16 bytes; loaded at [r8] and [r8+8] in @build/VoxelWorldReset.body).
static_assert(sizeof(Span) == 16);

// A second dispatch on the same thread can run while the game still has the outer data pointer. Count every
// Before, even a no-op, until its matching After. Allocate only for calls that actually need storage and keep
// the frames themselves stable when a deeper call grows the table.
struct BoxFrameStorage {
    std::vector<AABB32> boxes;
    Span span{};
    const Span* publish() noexcept {
        span = {boxes.data(), static_cast<uint64_t>(boxes.size())};
        return &span;
    }
};

template <class Frame = BoxFrameStorage>
struct CallFrames {
    std::vector<std::unique_ptr<Frame>> slots;
    size_t depth = 0;

    void enter() noexcept { ++depth; }
    Frame& current() {
        if (slots.size() < depth) slots.resize(depth);
        auto& frame = slots[depth - 1];
        if (!frame) frame = std::make_unique<Frame>();
        return *frame;
    }
    Frame* leave() noexcept {
        if (!depth) return nullptr;
        --depth;
        return depth < slots.size() ? slots[depth].get() : nullptr;
    }
};

// Inclusive 16 m Kiln chunk box.
struct ChunkBox {
    int32_t lo[3]{};
    int32_t hi[3]{};

    uint64_t volume() const noexcept {
        const uint64_t dx = static_cast<uint64_t>(static_cast<int64_t>(hi[0]) - lo[0] + 1);
        const uint64_t dy = static_cast<uint64_t>(static_cast<int64_t>(hi[1]) - lo[1] + 1);
        const uint64_t dz = static_cast<uint64_t>(static_cast<int64_t>(hi[2]) - lo[2] + 1);
        return dx * dy * dz;
    }
};

struct ChunkRangeXZ {
    int32_t min_kx = 0, max_kx = -1;
    int32_t min_kz = 0, max_kz = -1;
    bool valid() const noexcept { return min_kx <= max_kx && min_kz <= max_kz; }
};

struct Stats {
    size_t native_boxes = 0;
    size_t kiln_boxes_added = 0;
    size_t kiln_chunks_kept = 0;
    size_t kiln_chunks_covered_by_native = 0;
    size_t dropped_boxes = 0;
    size_t dropped_chunks = 0;
};

// Coordinate frame, clipping window, and inset supplied per caller (water simulation-local vs Solid world metres).
struct BoxFrame {
    int32_t origin_cells[3]{0, 0, 0};  // frame_cell = world_cell + origin_cells
    float inset_metres = kDefaultInsetMetres;
    bool clamp_nonneg = false;            // true for water (unsigned sim cells [0, max_y_cell))
    int32_t max_y_cell = kMaxWaterCellY;  // applied on Y only when clamp_nonneg is true
    bool has_clip = false;                // true: clip chunk cells to [clip_min, clip_max)
    int64_t clip_min[3]{0, 0, 0};
    int64_t clip_max[3]{0, 0, 0};
    bool require_nonneg_native = false;  // true for water (WaterReloadChunk ignores negative mins)
};

inline int64_t floor_div(int64_t a, int64_t d) noexcept {
    return a >= 0 ? a / d : -((-a + d - 1) / d);
}

inline int32_t clamp_i32(int64_t v) noexcept {
    if (v < std::numeric_limits<int32_t>::min()) return std::numeric_limits<int32_t>::min();
    if (v > std::numeric_limits<int32_t>::max()) return std::numeric_limits<int32_t>::max();
    return static_cast<int32_t>(v);
}

inline bool aabb_valid(const AABB32& b) noexcept {
    for (int a = 0; a < 3; ++a)
        if (!std::isfinite(b.min[a]) || !std::isfinite(b.max[a]) || b.min[a] > b.max[a]) return false;
    return true;
}

// Half-metre cell bounds [lo_out, hi_out) of one 16 m chunk in `frame` (clipped/clamped per frame). False if empty.
inline bool chunk_frame_cells(const std::array<int32_t, 3>& chunk, const BoxFrame& frame, int64_t lo_out[3],
                              int64_t hi_out[3]) noexcept {
    for (int a = 0; a < 3; ++a) {
        int64_t lo = static_cast<int64_t>(chunk[a]) * kKilnChunkCells + frame.origin_cells[a];
        int64_t hi = (static_cast<int64_t>(chunk[a]) + 1) * kKilnChunkCells + frame.origin_cells[a];
        if (frame.has_clip) {
            lo = std::max<int64_t>(lo, frame.clip_min[a]);
            hi = std::min<int64_t>(hi, frame.clip_max[a]);
        }
        if (frame.clamp_nonneg) {
            lo = std::max<int64_t>(int64_t{0}, lo);
            if (a == 1) hi = std::min<int64_t>(hi, frame.max_y_cell);
        }
        if (lo >= hi) return false;
        lo_out[a] = lo;
        hi_out[a] = hi;
    }
    return true;
}

// Convert inclusive 16 m ChunkBox `box` to an inset AABB32 in `frame`. Returns false if clipped empty or if float
// precision cannot preserve `frame.inset_metres` cleanly at that coordinate.
inline bool chunk_box_to_aabb(const ChunkBox& box, const BoxFrame& frame, AABB32& out) noexcept {
    out = {};
    if (!std::isfinite(frame.inset_metres) || frame.inset_metres < 0.0f || frame.inset_metres >= kCellMetres)
        return false;
    for (int a = 0; a < 3; ++a) {
        int64_t lo = static_cast<int64_t>(box.lo[a]) * kKilnChunkCells + frame.origin_cells[a];
        int64_t hi = (static_cast<int64_t>(box.hi[a]) + 1) * kKilnChunkCells + frame.origin_cells[a];
        if (frame.has_clip) {
            lo = std::max<int64_t>(lo, frame.clip_min[a]);
            hi = std::min<int64_t>(hi, frame.clip_max[a]);
        }
        if (frame.clamp_nonneg) {
            lo = std::max<int64_t>(int64_t{0}, lo);
            if (a == 1) hi = std::min<int64_t>(hi, frame.max_y_cell);
        }
        if (lo >= hi) return false;
        const float raw_min = static_cast<float>(lo) * kCellMetres;
        const float raw_max = static_cast<float>(hi) * kCellMetres;
        const float fmin = raw_min + frame.inset_metres;
        const float fmax = raw_max - frame.inset_metres;
        if (!std::isfinite(fmin) || !std::isfinite(fmax) || !(fmin < fmax)) return false;
        // Guard extreme coordinates where float precision swallows the inset or drifts across a half-metre cell edge.
        if (frame.inset_metres > 0.0f && !(fmin > raw_min && fmax < raw_max)) return false;
        if (static_cast<int64_t>(std::floor(fmin * 2.0f)) != lo || static_cast<int64_t>(std::ceil(fmax * 2.0f)) != hi)
            return false;
        out.min[a] = fmin;
        out.max[a] = fmax;
    }
    return true;
}

// True when a single valid native box wholly covers frame-local cell bounds [lo, hi).
inline bool cells_covered_by_native(const int64_t lo[3], const int64_t hi[3], const AABB32* native, size_t native_count,
                                    bool require_nonneg_native) noexcept {
    if (!native || native_count == 0) return false;
    const float need_min[3] = {static_cast<float>(lo[0]) * kCellMetres, static_cast<float>(lo[1]) * kCellMetres,
                               static_cast<float>(lo[2]) * kCellMetres};
    const float need_max[3] = {static_cast<float>(hi[0]) * kCellMetres, static_cast<float>(hi[1]) * kCellMetres,
                               static_cast<float>(hi[2]) * kCellMetres};
    for (size_t i = 0; i < native_count; ++i) {
        const AABB32& nb = native[i];
        if (!aabb_valid(nb)) continue;
        bool covers = true;
        for (int a = 0; a < 3; ++a) {
            if ((require_nonneg_native && nb.min[a] < 0.0f) || nb.min[a] > need_min[a] || nb.max[a] < need_max[a]) {
                covers = false;
                break;
            }
        }
        if (covers) return true;
    }
    return false;
}

// Exact 3D greedy cuboid merge in Y -> X -> Z order. Merging Y first collapses vertical stacks in the same (kx, kz)
// column into one box (directly minimizing overlaps per 8 m water chunk, which spans all Y), and then merges along X
// and Z to collapse contiguous builds into a handful of boxes for VoxelStoreReset. Exact union: contains only input
// chunks, no gaps, no overlapping output boxes.
inline std::vector<ChunkBox> merge_chunks_yxz(std::vector<std::array<int32_t, 3>>& chunks) {
    if (chunks.empty()) return {};
    std::sort(chunks.begin(), chunks.end(), [](const auto& a, const auto& b) noexcept {
        if (a[0] != b[0]) return a[0] < b[0];
        if (a[2] != b[2]) return a[2] < b[2];
        return a[1] < b[1];
    });
    chunks.erase(std::unique(chunks.begin(), chunks.end()), chunks.end());

    // Pass 1: merge contiguous Y runs at each (kx, kz).
    std::vector<ChunkBox> boxes;
    boxes.reserve(chunks.size());
    for (const auto& c : chunks) {
        if (!boxes.empty()) {
            ChunkBox& prev = boxes.back();
            if (prev.lo[0] == c[0] && prev.lo[2] == c[2] && static_cast<int64_t>(prev.hi[1]) + 1 == c[1]) {
                prev.hi[1] = c[1];
                continue;
            }
        }
        boxes.push_back(ChunkBox{{c[0], c[1], c[2]}, {c[0], c[1], c[2]}});
    }

    auto merge_axis = [](std::vector<ChunkBox>& in, int axis) {
        std::sort(in.begin(), in.end(), [axis](const ChunkBox& a, const ChunkBox& b) noexcept {
            for (int k = 0; k < 3; ++k) {
                if (k == axis) continue;
                if (a.lo[k] != b.lo[k]) return a.lo[k] < b.lo[k];
                if (a.hi[k] != b.hi[k]) return a.hi[k] < b.hi[k];
            }
            return a.lo[axis] < b.lo[axis];
        });
        std::vector<ChunkBox> out;
        out.reserve(in.size());
        for (const ChunkBox& b : in) {
            if (!out.empty()) {
                ChunkBox& prev = out.back();
                bool match = true;
                for (int k = 0; k < 3; ++k)
                    if (k != axis && (prev.lo[k] != b.lo[k] || prev.hi[k] != b.hi[k])) match = false;
                if (match && static_cast<int64_t>(prev.hi[axis]) + 1 == b.lo[axis]) {
                    prev.hi[axis] = b.hi[axis];
                    continue;
                }
            }
            out.push_back(b);
        }
        in.swap(out);
    };

    // Pass 2: merge along X, then Pass 3: merge along Z.
    merge_axis(boxes, 0);
    merge_axis(boxes, 2);
    return boxes;
}

inline void sort_boxes_for_priority(std::vector<ChunkBox>& boxes) noexcept {
    std::sort(boxes.begin(), boxes.end(), [](const ChunkBox& a, const ChunkBox& b) noexcept {
        const uint64_t va = a.volume();
        const uint64_t vb = b.volume();
        if (va != vb) return va > vb;
        for (int k = 0; k < 3; ++k)
            if (a.lo[k] != b.lo[k]) return a.lo[k] < b.lo[k];
        for (int k = 0; k < 3; ++k)
            if (a.hi[k] != b.hi[k]) return a.hi[k] < b.hi[k];
        return false;
    });
}

// Common kept-box planner shared by water and voxel SceneChunk resets:
//   1. Filters `kept_chunks` by `keep_chunk(c)` and non-empty bounds in `frame`.
//   2. Drops chunks wholly covered by any single valid native box (counted in `covered_out`).
//   3. Merges the remaining chunks Y -> X -> Z into exact disjoint cuboids and sorts largest volume first.
template <typename Pred>
inline std::vector<ChunkBox> plan_kept_boxes(const std::vector<std::array<int32_t, 3>>& kept_chunks,
                                             const BoxFrame& frame, const AABB32* native, size_t native_count,
                                             Pred&& keep_chunk, size_t& covered_out,
                                             std::vector<std::array<int32_t, 3>>* points = nullptr) {
    covered_out = 0;
    std::vector<std::array<int32_t, 3>> uncovered;
    uncovered.reserve(kept_chunks.size());
    for (const auto& c : kept_chunks) {
        if (!keep_chunk(c)) continue;
        int64_t lo[3], hi[3];
        if (!chunk_frame_cells(c, frame, lo, hi)) continue;
        if (cells_covered_by_native(lo, hi, native, native_count, frame.require_nonneg_native)) {
            ++covered_out;
            continue;
        }
        uncovered.push_back(c);
    }
    if (uncovered.empty()) return {};
    std::vector<ChunkBox> merged = merge_chunks_yxz(uncovered);
    if (points) *points = std::move(uncovered);
    sort_boxes_for_priority(merged);
    return merged;
}

}  // namespace kb::scene_reset
