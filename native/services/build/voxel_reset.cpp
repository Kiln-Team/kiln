// SPDX-License-Identifier: MIT
// gate: binder worldState (kiln.build: kept terrain and blocks survive the game's 30-minute SceneChunk reset)
// gate: raw-function resolves return-address anchor build/RetVoxelWorldResetScene for caller classification; build/VoxelWorldReset is hooked via kiln.gate.functions
// The server resets an unused 256 m SceneChunk 30 minutes after the last player left it (docs/re/build.md;
// docs/re/world.md "The 30-minute SceneChunk reset"). SceneChunkReset calls build/VoxelWorldReset(solid_vw,
// &scene_aabb, &exclude_boxes) -> build/VoxelStoreReset, which clears every modified 4 m block inside scene_aabb
// except those overlapping exclude_boxes (normally Flame Altar base boxes and player-hammer snapping boxes).
//
// Kiln hooks only build/VoxelWorldReset (Before) and qualifies the caller by its return address
// build/RetVoxelWorldResetScene (with a bounded stack walk only when the direct return address lies outside the game
// exe, e.g. another mod's detour):
//   - Both Fog VoxelWorld callers and the Solid world-load caller sit inside the game exe at other return addresses
//     and return immediately untouched (zero stack walk, exact vanilla behavior).
//   - For SceneChunkReset, Kiln snapshots kept 16 m chunks overlapping scene_aabb, merges uncovered chunks via the
//     shared scene_reset_boxes.h helper, and replaces ev.excludeBoxes with a thread-local Span<AABB32> containing the
//     game's boxes followed by Kiln's merged inset boxes. VoxelWorldReset copies {data, count} by value on entry and
//     never retains r8 or r8->data after return.
//
// Runs on the server simulation thread / job worker (dedicated server and hosting player's game; a joined client runs
// no SceneChunk resets). g_mu is never held across a game call. No per-frame or per-tick work. Separate sigdb feature
// build.voxel_reset_keep so water and terrain repairs fail independently: if missing on a game build, only this part
// turns off with one log line at start.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <vector>

#include "game_functions/build.g.h"
#include "internal.h"
#include "voxel_reset.h"

namespace kb {
namespace {
namespace gf = kiln::gate::functions;

uintptr_t g_ret_scene = 0;
void* g_game_module = nullptr;
std::atomic<bool> g_on{false};
std::atomic<uint64_t> g_resets_helped{0};
std::atomic<uint64_t> g_boxes_passed{0};
std::atomic<uint64_t> g_chunks_kept{0};
std::atomic<uint64_t> g_non_scene_skipped{0};

// Reused thread-local buffers so steady-state resets avoid repeat heap allocations.
thread_local std::vector<std::array<int32_t, 3>> t_kept;
thread_local std::vector<voxel_reset::AABB32> t_native;
thread_local std::vector<voxel_reset::AABB32> t_boxes;
thread_local voxel_reset::Span t_span{};

void disable_with_warning(const char* why) noexcept {
    if (g_on.exchange(false, std::memory_order_acq_rel))
        KB_W("terrain: keeping terrain and blocks across 30-minute area resets is off until restart (%s); kept "
             "terrain and blocks outside bases may reset as without Kiln",
             why);
}

bool read_native_boxes(const voxel_reset::Span& span, std::vector<voxel_reset::AABB32>& out) {
    out.clear();
    if (span.count == 0) return true;
    if (!span.data || span.count > voxel_reset::kMaxNativeBoxes) return false;
    out.resize(static_cast<size_t>(span.count));
    return seh_copy(out.data(), span.data, out.size() * sizeof(voxel_reset::AABB32));
}

bool caller_is_scene_reset(uintptr_t ret) noexcept {
    if (ret == g_ret_scene) return g_ret_scene != 0;
    void* base = nullptr;
    const bool in_game = ret != 0 && g_game_module != nullptr &&
                         RtlPcToFileHeader(reinterpret_cast<void*>(ret), &base) != nullptr && base == g_game_module;
    if (in_game) return false;
    // Direct return address is outside the game exe (e.g. another mod's detour on VoxelWorldReset): look deeper for
    // the exact SceneChunkReset return anchor without ever fallback-accepting an unknown caller.
    void* raw[20]{};
    const USHORT captured = RtlCaptureStackBackTrace(0, 20, raw, nullptr);
    USHORT start = captured > 1 ? 1 : 0;
    for (USHORT i = 0; i < captured; ++i) {
        if (reinterpret_cast<uintptr_t>(raw[i]) == ret) {
            start = i;
            break;
        }
    }
    uintptr_t frames[voxel_reset::kCallerWalkFrames]{};
    size_t n = 0;
    for (USHORT i = start; i < captured && n < voxel_reset::kCallerWalkFrames; ++i)
        frames[n++] = reinterpret_cast<uintptr_t>(raw[i]);
    return voxel_reset::is_scene_reset_caller(ret, g_ret_scene, false, frames, n);
}

void on_voxel_world_reset_before(gf::build::voxelWorldReset::BeforeEvent& ev) noexcept {
    if (!g_on.load(std::memory_order_acquire) || ev.cancelled() || !ev.voxelWorld || !ev.box || !ev.excludeBoxes)
        return;
    if (!caller_is_scene_reset(ev.caller())) {
        g_non_scene_skipped.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    try {
        voxel_reset::AABB32 scene_aabb{};
        voxel_reset::Span in_span{};
        if (!seh_copy(&scene_aabb, ev.box, sizeof(scene_aabb)) ||
            !seh_copy(&in_span, ev.excludeBoxes, sizeof(in_span))) {
            disable_with_warning("could not read scene bounds or exclude-box span");
            return;
        }
        const voxel_reset::ChunkRangeXZ range = voxel_reset::scene_chunk_range_xz(scene_aabb);
        if (!range.valid()) return;

        regions_kept_chunks_in_xz(range.min_kx, range.max_kx, range.min_kz, range.max_kz, t_kept);
        if (t_kept.empty()) return;

        if (!read_native_boxes(in_span, t_native)) {
            disable_with_warning("native exclude-box span unreadable or implausible");
            return;
        }

        voxel_reset::Stats st{};
        voxel_reset::build_voxel_reset_boxes(scene_aabb, t_native.data(), t_native.size(), t_kept, t_boxes, st);
        if (st.kiln_boxes_added == 0 || t_boxes.empty()) return;

        t_span.data = t_boxes.data();
        t_span.count = static_cast<uint64_t>(t_boxes.size());
        ev.excludeBoxes = &t_span;
        g_resets_helped.fetch_add(1, std::memory_order_relaxed);
        g_boxes_passed.fetch_add(st.kiln_boxes_added, std::memory_order_relaxed);
        g_chunks_kept.fetch_add(st.kiln_chunks_kept, std::memory_order_relaxed);
    } catch (...) {
        disable_with_warning("unexpected exception in voxel reset hook");
    }
}

void on_sub_disabled(KilnHandle) noexcept {
    disable_with_warning("its hook faulted and was switched off");
}

}  // namespace

void voxel_reset_install() noexcept {
    try {
        uintptr_t ret_scene = 0;
        if (!g_api || !g_api->feature || !g_api->symbol || !g_api->feature(kstr("build.voxel_reset_keep")) ||
            !gf::build::voxelWorldReset::is_resolved() ||
            g_api->symbol(kstr("build/RetVoxelWorldResetScene"), &ret_scene) != KILN_OK || ret_scene == 0) {
            KB_I("terrain: keeping terrain and blocks across 30-minute area resets is off on this game build (sigdb "
                 "feature build.voxel_reset_keep unavailable); kept terrain and blocks outside bases reset as without "
                 "Kiln");
            return;
        }
        g_ret_scene = ret_scene;
        g_game_module = reinterpret_cast<void*>(GetModuleHandleW(nullptr));
        // Flags = 0 (NOT KILN_GF_SUB_NO_CALLER): ev.caller() must be populated to distinguish SceneChunkReset from
        // the Fog callers and the world-load caller.
        auto sub = gf::build::voxelWorldReset::before<&on_voxel_world_reset_before>(
            g_owner, 0, 0, "build/VoxelWorldReset", &on_sub_disabled);
        if (!sub) {
            KB_W("terrain: keeping terrain and blocks across 30-minute area resets is off (could not hook "
                 "build/VoxelWorldReset)");
            return;
        }
        (void)sub.detach();
        g_on.store(true, std::memory_order_release);
    } catch (...) {
        KB_W("terrain: keeping terrain and blocks across 30-minute area resets is off (unexpected exception during "
             "install)");
    }
}

void voxel_reset_world_closed() noexcept {}

void voxel_reset_debug() {
    KB_I("build debug: voxel reset keep %s: %llu scene reset(s), %llu Kiln box(es) passed (%llu kept chunk(s)), "
         "%llu non-scene call(s) skipped",
         g_on.load(std::memory_order_acquire) ? "on" : "off",
         static_cast<unsigned long long>(g_resets_helped.load(std::memory_order_relaxed)),
         static_cast<unsigned long long>(g_boxes_passed.load(std::memory_order_relaxed)),
         static_cast<unsigned long long>(g_chunks_kept.load(std::memory_order_relaxed)),
         static_cast<unsigned long long>(g_non_scene_skipped.load(std::memory_order_relaxed)));
}

}  // namespace kb
