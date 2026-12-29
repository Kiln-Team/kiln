// SPDX-License-Identifier: MIT
// gate: binder worldState (kiln.build: kept water survives the game's 30-minute SceneChunk reset and static-water reload)
// The game removes water outside Flame Altar bases 30 minutes after everybody left a 256 m SceneChunk (docs/re/world.md
// "The 30-minute SceneChunk reset"). WaterSceneReset deletes flows and 8 m chunks outside the passed simulation-local
// base-box span, then queues the scene for static-water reload; WaterReloadChunk reads [sim + sim_world] + base_boxes
// and overwrites any chunk with 0 overlapping boxes back to baked static water (or merges when >=1 overlap).
//
// Kiln hooks only those two calls:
//   - build/WaterSceneReset (Before): replaces the r8 Span<AABB32>* with a thread-local span containing the game's
//     boxes plus Kiln's kept 16 m chunks overlapping that scene. The game never retains r8 or r8->data after return.
//   - build/WaterReloadChunk (Before + After): when a Kiln kept chunk overlaps chunk_id, temporarily substitutes
//     {data, count} at [sim + sim_world] + base_boxes for the duration of that single call and unconditionally restores
//     the original {data, count} in After (including on unwind or cancel). No other reader of base_boxes sees Kiln's
//     boxes, and Kiln's kept chunks never become base zones.
//
// Runs on the water simulation's own step thread (both dedicated server and hosting player's game; a joined client
// creates no WaterSimulation and keeps no regions). g_mu is never held across a game call. No per-frame or per-tick
// work: hooks run only when a SceneChunk actually resets or reloads baked static water. Off with one log line at start
// when sigdb feature build.water_reset_keep is missing; nothing else in kiln.build turns off with it.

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
#include "water_reset.h"

namespace kb {
namespace {
namespace gf = kiln::gate::functions;

water_reset::Layout g_layout{};
std::atomic<bool> g_on{false};
std::atomic<bool> g_drop_warned{false};
// Initial loading also calls WaterReloadChunk. Only a simulation that received kept boxes at a live reset
// can have preserved water awaiting reload. Reload can span many steps and move between workers.
std::atomic<void*> g_reset_sim{nullptr};
std::atomic<uint64_t> g_resets_helped{0};
std::atomic<uint64_t> g_reloads_helped{0};
std::atomic<uint64_t> g_boxes_passed{0};
std::atomic<uint64_t> g_boxes_dropped{0};

// Reused thread-local buffers so steady-state resets and reloads avoid repeat heap allocations.
thread_local std::vector<std::array<int32_t, 3>> t_kept;
thread_local std::vector<water_reset::AABB32> t_native;
thread_local scene_reset::CallFrames<> t_resets;
thread_local std::vector<water_reset::AABB32> t_reload_boxes;

struct ReloadSwap {
    uintptr_t world = 0;
    water_reset::Span saved{};
    bool active = false;
};
thread_local ReloadSwap t_reload_swap{};

void disable_with_warning(const char* why) noexcept {
    if (g_on.exchange(false, std::memory_order_acq_rel))
        KB_W("water: keeping water across 30-minute area resets is off until restart (%s); kept water outside bases "
             "may be removed on reset",
             why);
}

void warn_dropped_once(const char* stage, const water_reset::Stats& st, int64_t limit) noexcept {
    if (st.dropped_boxes == 0) return;
    g_boxes_dropped.fetch_add(st.dropped_boxes, std::memory_order_relaxed);
    if (!g_drop_warned.exchange(true, std::memory_order_acq_rel))
        KB_W("water: %s dropped %zu Kiln kept box(es) (%zu kept chunk(s)) because one 8 m water chunk already reached "
             "the game's %lld-box limit; native base boxes and the largest merged kept regions (ties by lowest x,y,z) "
             "were kept (said once per world)",
             stage, st.dropped_boxes, st.dropped_chunks, static_cast<long long>(limit));
}

bool read_native_boxes(const water_reset::Span& span, std::vector<water_reset::AABB32>& out) {
    out.clear();
    if (span.count == 0) return true;
    if (!span.data || span.count > water_reset::kMaxNativeBoxes) return false;
    out.resize(static_cast<size_t>(span.count));
    return seh_copy(out.data(), span.data, out.size() * sizeof(water_reset::AABB32));
}

void on_scene_reset_before(gf::build::waterSceneReset::BeforeEvent& ev) noexcept {
    t_resets.enter();
    if (!g_on.load(std::memory_order_acquire) || ev.cancelled() || !ev.simulation || !ev.boxes) return;
    try {
        int32_t origin[3]{};
        water_reset::Span in_span{};
        const auto* sim = static_cast<const uint8_t*>(ev.simulation);
        if (!seh_copy(origin, sim + g_layout.sim_origin, sizeof(origin)) ||
            !seh_copy(&in_span, ev.boxes, sizeof(in_span))) {
            disable_with_warning("could not read water simulation origin or box span");
            return;
        }
        const uint32_t scene_x = static_cast<uint32_t>(ev.sceneXZ & 0xffffffffu);
        const uint32_t scene_z = static_cast<uint32_t>(ev.sceneXZ >> 32);
        const water_reset::ChunkRangeXZ range = water_reset::scene_chunk_range_xz(scene_x, scene_z, origin);
        if (!range.valid()) return;

        regions_kept_chunks_in_xz(range.min_kx, range.max_kx, range.min_kz, range.max_kz, t_kept);
        if (t_kept.empty()) return;

        if (!read_native_boxes(in_span, t_native)) {
            disable_with_warning("native base-box span unreadable or implausible");
            return;
        }

        water_reset::Stats st{};
        auto& frame = t_resets.current();
        water_reset::build_scene_reset_boxes(scene_x, scene_z, origin, t_native.data(), t_native.size(), t_kept,
                                             static_cast<size_t>(g_layout.reset_box_limit), frame.boxes, st);
        warn_dropped_once("area reset", st, g_layout.reset_box_limit);
        if (st.kiln_boxes_added == 0 || frame.boxes.empty()) return;
        ev.boxes = frame.publish();
        g_reset_sim.store(ev.simulation, std::memory_order_release);
        g_resets_helped.fetch_add(1, std::memory_order_relaxed);
        g_boxes_passed.fetch_add(st.kiln_boxes_added, std::memory_order_relaxed);
    } catch (...) {
        disable_with_warning("unexpected exception in scene reset hook");
    }
}

void on_scene_reset_after(gf::build::waterSceneReset::AfterEvent&) noexcept {
    t_resets.leave();
}

void on_reload_chunk_before(gf::build::waterReloadChunk::BeforeEvent& ev) noexcept {
    if (!g_on.load(std::memory_order_acquire) || ev.cancelled() || !ev.simulation || t_reload_swap.active) return;
    if (g_reset_sim.load(std::memory_order_acquire) != ev.simulation) return;
    try {
        const auto* sim = static_cast<const uint8_t*>(ev.simulation);
        uintptr_t world = 0;
        uint32_t chunks_z = 0;
        int32_t origin[3]{};
        if (!seh_copy(&world, sim + g_layout.sim_world, sizeof(world)) ||
            !seh_copy(&chunks_z, sim + g_layout.sim_chunks_z, sizeof(chunks_z)) ||
            !seh_copy(origin, sim + g_layout.sim_origin, sizeof(origin))) {
            disable_with_warning("could not read water simulation state during static-water reload");
            return;
        }
        if (!world) return;
        if (chunks_z == 0 || chunks_z > water_reset::kMaxChunksZ) {
            disable_with_warning("water simulation chunk stride unexpected");
            return;
        }
        const uint32_t wx = ev.chunkId / chunks_z;
        const uint32_t wz = ev.chunkId % chunks_z;
        const water_reset::ChunkRangeXZ range = water_reset::water_chunk_range_xz(wx, wz, origin);
        if (!range.valid()) return;

        regions_kept_chunks_in_xz(range.min_kx, range.max_kx, range.min_kz, range.max_kz, t_kept);
        if (t_kept.empty()) return;

        auto* boxes_field = reinterpret_cast<void*>(world + static_cast<uintptr_t>(g_layout.base_boxes));
        water_reset::Span orig_span{};
        if (!seh_copy(&orig_span, boxes_field, sizeof(orig_span))) {
            disable_with_warning("could not read simulation base-box array during static-water reload");
            return;
        }
        if (!read_native_boxes(orig_span, t_native)) {
            disable_with_warning("simulation base-box array unreadable or implausible during static-water reload");
            return;
        }

        water_reset::Stats st{};
        water_reset::build_reload_chunk_boxes(wx, wz, origin, t_native.data(), t_native.size(), t_kept,
                                              static_cast<size_t>(g_layout.reload_box_limit), t_reload_boxes, st);
        warn_dropped_once("static-water reload", st, g_layout.reload_box_limit);
        if (st.kiln_boxes_added == 0 || t_reload_boxes.empty()) return;

        const water_reset::Span temp{t_reload_boxes.data(), static_cast<uint64_t>(t_reload_boxes.size())};
        if (!seh_copy(boxes_field, &temp, sizeof(temp))) {
            (void)seh_copy(boxes_field, &orig_span, sizeof(orig_span));
            disable_with_warning("could not swap simulation base-box array during static-water reload");
            return;
        }
        t_reload_swap = {world, orig_span, true};
        g_reloads_helped.fetch_add(1, std::memory_order_relaxed);
        g_boxes_passed.fetch_add(st.kiln_boxes_added, std::memory_order_relaxed);
    } catch (...) {
        disable_with_warning("unexpected exception in static-water reload hook");
    }
}

void on_reload_chunk_after(gf::build::waterReloadChunk::AfterEvent&) noexcept {
    if (!t_reload_swap.active) return;
    const ReloadSwap s = t_reload_swap;
    t_reload_swap = {};
    auto* boxes_field = reinterpret_cast<void*>(s.world + static_cast<uintptr_t>(g_layout.base_boxes));
    if (!seh_copy(boxes_field, &s.saved, sizeof(s.saved)))
        disable_with_warning("could not restore simulation base-box array after static-water reload");
}

void on_sub_disabled(KilnHandle) noexcept {
    disable_with_warning("its hook faulted and was switched off");
}

bool resolve(water_reset::Layout& l) noexcept {
    auto cst = [](const char* name, int64_t& v) noexcept {
        return g_api && g_api->constant && g_api->constant(kstr(name), &v) == KILN_OK;
    };
    return cst("build/water.sim_world", l.sim_world) && cst("build/water.sim_chunks_z", l.sim_chunks_z) &&
           cst("build/water.sim_origin", l.sim_origin) && cst("build/water.sim_origin_z", l.sim_origin_z) &&
           cst("build/water.base_boxes", l.base_boxes) && cst("build/water.base_boxes_count", l.base_boxes_count) &&
           cst("build/water.reset_box_limit", l.reset_box_limit) &&
           cst("build/water.reload_box_limit", l.reload_box_limit) && l.valid();
}

}  // namespace

void water_reset_install() noexcept {
    try {
        if (!g_api || !g_api->feature || !g_api->feature(kstr("build.water_reset_keep")) || !resolve(g_layout) ||
            !gf::build::waterSceneReset::is_resolved() || !gf::build::waterReloadChunk::is_resolved()) {
            KB_I("water: keeping water across 30-minute area resets is off on this game build (sigdb feature "
                 "build.water_reset_keep unavailable); kept water outside bases resets as without Kiln");
            return;
        }
        // Subscribe reload After before reload Before so a partial failure never leaves a swapping Before without After.
        auto sub_reload_after = gf::build::waterReloadChunk::after<&on_reload_chunk_after>(
            g_owner, 0, KILN_GF_SUB_NO_CALLER, "build/WaterReloadChunk.after", &on_sub_disabled);
        auto sub_reload_before =
            sub_reload_after ? gf::build::waterReloadChunk::before<&on_reload_chunk_before>(
                                   g_owner, 0, KILN_GF_SUB_NO_CALLER, "build/WaterReloadChunk.before", &on_sub_disabled)
                             : gf::Subscription{};
        auto sub_reset_after =
            sub_reload_before ? gf::build::waterSceneReset::after<&on_scene_reset_after>(
                                    g_owner, 0, KILN_GF_SUB_NO_CALLER, "build/WaterSceneReset.after", &on_sub_disabled)
                              : gf::Subscription{};
        auto sub_reset_before =
            sub_reset_after ? gf::build::waterSceneReset::before<&on_scene_reset_before>(
                                    g_owner, 0, KILN_GF_SUB_NO_CALLER, "build/WaterSceneReset", &on_sub_disabled)
                              : gf::Subscription{};
        if (!sub_reload_after || !sub_reload_before || !sub_reset_before) {
            KB_W("water: keeping water across 30-minute area resets is off (could not hook build/WaterSceneReset or "
                 "build/WaterReloadChunk)");
            return;
        }
        (void)sub_reload_after.detach();
        (void)sub_reload_before.detach();
        (void)sub_reset_after.detach();
        (void)sub_reset_before.detach();
        g_on.store(true, std::memory_order_release);
    } catch (...) {
        KB_W("water: keeping water across 30-minute area resets is off (unexpected exception during install)");
    }
}

void water_reset_world_closed() noexcept {
    g_reset_sim.store(nullptr, std::memory_order_release);
    g_drop_warned.store(false, std::memory_order_relaxed);
}

void water_reset_debug() {
    KB_I("build debug: water reset keep %s: %llu scene reset(s), %llu static reload(s), %llu Kiln box(es) passed, "
         "%llu dropped (caps %lld / %lld)",
         g_on.load(std::memory_order_acquire) ? "on" : "off",
         static_cast<unsigned long long>(g_resets_helped.load(std::memory_order_relaxed)),
         static_cast<unsigned long long>(g_reloads_helped.load(std::memory_order_relaxed)),
         static_cast<unsigned long long>(g_boxes_passed.load(std::memory_order_relaxed)),
         static_cast<unsigned long long>(g_boxes_dropped.load(std::memory_order_relaxed)),
         static_cast<long long>(g_layout.reset_box_limit), static_cast<long long>(g_layout.reload_box_limit));
}

}  // namespace kb
