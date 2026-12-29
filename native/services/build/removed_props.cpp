// SPDX-License-Identifier: MIT
// gate: binder worldState (kiln.build: mod-removed baked world props stay gone across 30-minute SceneChunk resets)
// Natural trees and baked world props removed through Kiln with default flags (neither GameSave nor Transient) are
// recorded per world in kiln/data/kiln.build/regions/<world GUID>.removed-props.bin (versioned, CRC-checked, capped at
// 131,072 entries).
//
// Hook: Before build/SceneChunkLoadStep (single caller S:0x6cc582 / C:0xa32d62, server storage).
// A single atomic publishes the server storage while this world has removals. No save lookup in the hook.
//   - Snapshots the cell's entries under g_mu and releases g_mu before touching any game memory.
//   - On first load after boot when the game has not allocated destroyed_bits yet (bits_count != entities_count),
//     swaps *budget to a zero thread-local uint32_t for one step so SceneChunkLoadStep allocates the bitset and returns
//     without spawning; on the next step (~33 ms) cursor is still 0 with the bitset ready (DeferTracker guards OOM).
//   - Verifies each recorded placement's index, 16-byte template GUID, and exact fixed-point position against
//     SceneEntityChunkResource before setting its bit in destroyed_bits and incrementing destroyed_set / destroyed_ver,
//     so shifted indices after a game update or map mod never delete the wrong tree or prop.
//   - If build.prop_reset_keep is missing on a game build, logs one info line at start and behaves as before.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

#include "game_functions/build.g.h"
#include "include/kiln_build_removed_props_internal.h"
#include "internal.h"
#include "removed_props.h"

namespace kb {
namespace {
namespace gf = kiln::gate::functions;
namespace rp = removed_props;

std::mutex g_mu;
rp::Store g_store;
rp::DeferTracker g_defer;
rp::ChunkLayout g_layout;

std::atomic<bool> g_on{false};
int64_t g_storage_offset = 0;
std::atomic<uintptr_t> g_target{0};  // server storage, or zero for an empty store or stopped world
std::atomic<bool> g_bound{false};
std::atomic<bool> g_dirty{false};
std::atomic<bool> g_defer_warned{false};
std::atomic<bool> g_flush_warned{false};
std::atomic<bool> g_mismatch_logged{false};
std::atomic<uint64_t> g_chunks_applied{0};
std::atomic<uint64_t> g_bits_set{0};
std::atomic<uint64_t> g_already_set{0};
std::atomic<uint64_t> g_mismatches{0};
std::atomic<uint64_t> g_defers{0};

thread_local std::vector<rp::Entry> t_entries;
thread_local uint32_t t_zero_budget = 0;

void disable_with_warning(const char* why) noexcept {
    g_target.store(0, std::memory_order_release);
    if (g_on.exchange(false, std::memory_order_acq_rel))
        KB_W("removed props: keeping mod-removed world props across 30-minute area resets is off until restart (%s); "
             "removed world props outside bases may come back at the next area reset",
             why);
}

void bind_world_locked(std::string& warn, std::string& info) {
    // Dedicated servers can report a provisional GUID from the newest header before the load succeeds.
    if (!g_store.world().empty() || !regions_save_running()) return;
    g_store.bind_world(regions_world(), &warn, &info);
    // A new world may still have no GUID. Its first edit or dirty flush retries the bind.
    g_bound.store(true, std::memory_order_release);
}

void publish_locked() {
    const uintptr_t world = server_world();
    const uintptr_t target = world && g_store.total_count() && g_on.load(std::memory_order_relaxed)
                                 ? world + static_cast<uintptr_t>(g_storage_offset) : 0;
    g_target.store(target, std::memory_order_release);
    g_dirty.store(g_store.dirty(), std::memory_order_release);
}

void log_bind_messages(const std::string& warn, const std::string& info) noexcept {
    if (!warn.empty())
        KB_W("removed props: ignoring damaged or unsupported file (%s); previously removed world props may come back "
             "at the next 30-minute area reset",
             warn.c_str());
    if (!info.empty()) KB_I("removed props: %s", info.c_str());
}

void on_scene_chunk_load_step(gf::build::sceneChunkLoadStep::BeforeEvent& ev) noexcept {
    const uintptr_t target = g_target.load(std::memory_order_acquire);
    if (!target || target != reinterpret_cast<uintptr_t>(ev.worldCtx)) return;
    if (!g_on.load(std::memory_order_acquire) || ev.cancelled() || !ev.sceneChunk || !ev.sceneAsset || !ev.budget) return;
    try {
        const auto chunk_addr = reinterpret_cast<uintptr_t>(ev.sceneChunk);
        const auto asset_addr = reinterpret_cast<uintptr_t>(ev.sceneAsset);

        // Fast exit: only run at the start of a chunk load (cursor == 0).
        uint32_t cursor = 0;
        if (!seh_copy(&cursor, reinterpret_cast<const void*>(chunk_addr + static_cast<uintptr_t>(g_layout.cursor)),
                      sizeof(cursor))) {
            disable_with_warning("could not read SceneChunk load cursor");
            return;
        }
        if (cursor != 0u) return;

        uint32_t cell = 0;
        if (!seh_copy(&cell, reinterpret_cast<const void*>(chunk_addr + static_cast<uintptr_t>(g_layout.cell)),
                      sizeof(cell))) {
            disable_with_warning("could not read SceneChunk cell id");
            return;
        }
        if (cell >= rp::kMaxCells) return;

        {
            std::lock_guard lock(g_mu);
            if (target != g_target.load(std::memory_order_relaxed)) return;
            g_store.snapshot_cell(cell, t_entries);
        }
        if (t_entries.empty()) return;

        auto read_mem = [](void* dst, uintptr_t src, size_t n) noexcept {
            return seh_copy(dst, reinterpret_cast<const void*>(src), n);
        };
        auto write_mem = [](uintptr_t dst, const void* src, size_t n) noexcept {
            return seh_copy(reinterpret_cast<void*>(dst), src, n);
        };

        rp::ApplyStats st{};
        const rp::ApplyStatus status = rp::apply_to_chunk(chunk_addr, asset_addr, g_layout, t_entries.data(),
                                                          t_entries.size(), read_mem, write_mem, st);
        if (status == rp::ApplyStatus::Faulted) {
            disable_with_warning("reading or updating SceneChunk destroyed bits faulted");
            return;
        }
        if (status == rp::ApplyStatus::NeedsBitsetAlloc) {
            bool do_defer = false;
            {
                std::lock_guard lock(g_mu);
                do_defer = g_defer.try_defer(cell);
            }
            if (do_defer) {
                t_zero_budget = 0u;
                ev.budget = &t_zero_budget;
                g_defers.fetch_add(1, std::memory_order_relaxed);
            } else if (!g_defer_warned.exchange(true, std::memory_order_acq_rel)) {
                KB_W("removed props: SceneChunk %u bitset still unallocated after deferral; letting chunk load normally",
                     cell);
            }
            return;
        }
        if (status == rp::ApplyStatus::Ok) {
            {
                std::lock_guard lock(g_mu);
                g_defer.clear_cell(cell);
            }
            if (st.bits_set > 0u) {
                g_chunks_applied.fetch_add(1, std::memory_order_relaxed);
                g_bits_set.fetch_add(st.bits_set, std::memory_order_relaxed);
            }
            if (st.already_set > 0u) g_already_set.fetch_add(st.already_set, std::memory_order_relaxed);
            if (st.mismatches_skipped > 0u) {
                g_mismatches.fetch_add(st.mismatches_skipped, std::memory_order_relaxed);
                if (!g_mismatch_logged.exchange(true, std::memory_order_acq_rel))
                    KB_I("removed props: skipped %u recorded placement(s) in SceneChunk %u whose template or position "
                         "changed (map update or content mod); those placements load normally",
                         st.mismatches_skipped, cell);
            }
        }
    } catch (...) {
        disable_with_warning("unexpected exception in SceneChunkLoadStep hook");
    }
}

void on_sub_disabled(KilnHandle) noexcept { disable_with_warning("its hook faulted and was switched off"); }

// ---- Kiln-internal service table (kiln.internal.build.removed_props v1) ----
KilnResult KILN_CALL i_prop_remove_flags(KilnOwner owner, KilnEntity entity, uint32_t build_flags) {
    try {
        return prop_remove_owned(owner, entity, build_flags,
                                 owner ? "Build.RemoveProp" : "kiln.build prop_remove (a caller without an owner)");
    } catch (...) {
        return KILN_ERR_INTERNAL;
    }
}

KilnResult KILN_CALL i_forget(KilnOwner, KilnEntity entity) {
    try {
        if (!tick_thread()) return KILN_ERR_WRONG_THREAD;
        if (!g_on.load(std::memory_order_acquire) || !rp::is_scene_entity(entity)) return KILN_OK;
        removed_props_forget(entity);
        return KILN_OK;
    } catch (...) {
        return KILN_ERR_INTERNAL;
    }
}

KilnResult KILN_CALL i_remember(KilnOwner, KilnEntity entity, const KilnGuid* template_guid, KilnVec3 position) {
    try {
        if (!tick_thread()) return KILN_ERR_WRONG_THREAD;
        if (!template_guid) return KILN_ERR_INVALID_ARGUMENT;
        if (!g_on.load(std::memory_order_acquire) || !rp::is_scene_entity(entity)) return KILN_OK;
        removed_props_record(entity, template_guid->b, position);
        return KILN_OK;
    } catch (...) {
        return KILN_ERR_INTERNAL;
    }
}

const KilnBuildRemovedPropsApi kInternalTable = {
    {sizeof(KilnBuildRemovedPropsApi), KILN_BUILD_REMOVED_PROPS_INTERNAL_VERSION},
    &i_prop_remove_flags,
    &i_forget,
    &i_remember,
};

bool resolve_layout(rp::ChunkLayout& out) {
    auto cst = [](const char* name, int64_t* dst) {
        return g_api->constant(kstr(name), dst) == KILN_OK;
    };
    return cst("build/scene_chunk.cell", &out.cell) &&
           cst("build/scene_chunk.destroyed_bits", &out.destroyed_bits) &&
           cst("build/scene_chunk.destroyed_bits_count", &out.destroyed_bits_count) &&
           cst("build/scene_chunk.destroyed_set", &out.destroyed_set) &&
           cst("build/scene_chunk.destroyed_ver", &out.destroyed_ver) &&
           cst("build/scene_chunk.cursor", &out.cursor) &&
           cst("build/scene_asset.entities", &out.asset_entities) &&
           cst("build/scene_asset.entities_count", &out.asset_entities_count) && out.valid();
}

}  // namespace

void removed_props_publish() noexcept {
    if (g_api && g_api->register_service) {
        if (g_api->register_service(g_owner, kstr(KILN_BUILD_REMOVED_PROPS_INTERNAL_SERVICE), &kInternalTable) != KILN_OK)
            KB_W("removed props: could not publish %s; GameSave/Transient flags and Undo on prop removal will fall back",
                 KILN_BUILD_REMOVED_PROPS_INTERNAL_SERVICE);
    }
}

void removed_props_install() noexcept {
    try {
        rp::ChunkLayout layout{};
        if (!g_api || !g_api->feature || !g_api->constant || !g_api->feature(kstr("build.prop_reset_keep")) ||
            !gf::build::sceneChunkLoadStep::is_resolved() || !resolve_layout(layout) ||
            g_api->constant(kstr("world.storage"), &g_storage_offset) != KILN_OK || g_storage_offset <= 0) {
            KB_I("removed props: keeping mod-removed world props across 30-minute area resets is off on this game "
                 "build (sigdb feature build.prop_reset_keep unavailable); removed world props outside bases come "
                 "back at the area reset as before");
            return;
        }

        char buf[1024];
        size_t len = 0;
        std::filesystem::path dir;
        if (g_api->path && g_api->path(KILN_PATH_DATA, buf, sizeof buf, &len) == KILN_OK && len && len < sizeof buf) {
            dir = std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(buf), len)) / "kiln.build" /
                  "regions";
        } else {
            KB_W("removed props: Kiln's data folder is unavailable; mod-removed world props will only stay gone for "
                 "this session");
        }
        {
            std::lock_guard lock(g_mu);
            g_store.set_dir(std::move(dir));
        }

        g_layout = layout;
        // Single direct caller across all pinned builds; caller address is not needed.
        auto sub = gf::build::sceneChunkLoadStep::before<&on_scene_chunk_load_step>(
            g_owner, 0, KILN_GF_SUB_NO_CALLER, "build/SceneChunkLoadStep", &on_sub_disabled);
        if (!sub) {
            KB_W("removed props: keeping mod-removed world props across 30-minute area resets is off (could not hook "
                 "build/SceneChunkLoadStep)");
            return;
        }
        (void)sub.detach();
        g_on.store(true, std::memory_order_release);
    } catch (...) {
        KB_W("removed props: keeping mod-removed world props across 30-minute area resets is off (unexpected "
             "exception during install)");
    }
}

// The first server Pre after a successful load binds the file before the scene update, including on a host.
// A new world has no identity until its first save. STOPPING discards its pending entries if it never saves.
void removed_props_pre() noexcept {
    if (g_bound.load(std::memory_order_acquire) || !g_on.load(std::memory_order_acquire) ||
        !regions_lifecycle_safe() || !regions_save_running()) return;
    try {
        std::string warn, info;
        {
            std::lock_guard lock(g_mu);
            bind_world_locked(warn, info);
            publish_locked();
        }
        log_bind_messages(warn, info);
    } catch (...) {
    }
}

bool removed_props_active() noexcept { return g_target.load(std::memory_order_acquire) != 0; }

void removed_props_record(KilnEntity entity, const uint8_t template_guid[16], KilnVec3 position) noexcept {
    if (!rp::is_scene_entity(entity) || !g_on.load(std::memory_order_acquire) || !regions_lifecycle_safe()) return;
    try {
        const double pos[3] = {position.x, position.y, position.z};
        rp::Entry e{};
        if (!rp::make_entry(entity, template_guid, pos, e)) return;
        bool limit_warn = false;
        uint32_t cap = 0;
        std::string bind_warn, bind_info;
        {
            std::lock_guard lock(g_mu);
            bind_world_locked(bind_warn, bind_info);
            (void)g_store.record(e, &limit_warn);
            cap = g_store.max_entries();
            publish_locked();
        }
        log_bind_messages(bind_warn, bind_info);
        if (limit_warn) {
            KB_W("removed props: world limit reached (%u mod-removed world props); further removed world props will "
                 "come back at the next 30-minute area reset until older ones are released (Build.Release)",
                 cap);
        }
    } catch (...) {
    }
}

void removed_props_forget(KilnEntity entity) noexcept {
    if (!g_on.load(std::memory_order_acquire) || !regions_lifecycle_safe() || !rp::is_scene_entity(entity)) return;
    try {
        std::string bind_warn, bind_info;
        {
            std::lock_guard lock(g_mu);
            bind_world_locked(bind_warn, bind_info);
            (void)g_store.forget(rp::scene_cell(entity), rp::scene_index(entity));
            publish_locked();
        }
        log_bind_messages(bind_warn, bind_info);
    } catch (...) {
    }
}

size_t removed_props_release(const double lo[3], const double hi[3]) noexcept {
    if (!g_on.load(std::memory_order_acquire) || !regions_lifecycle_safe()) return 0;
    try {
        std::string bind_warn, bind_info;
        size_t n = 0;
        {
            std::lock_guard lock(g_mu);
            bind_world_locked(bind_warn, bind_info);
            n = g_store.release_box(lo, hi);
            publish_locked();
        }
        log_bind_messages(bind_warn, bind_info);
        return n;
    } catch (...) {
        return 0;
    }
}

void removed_props_flush(bool checkpoint) noexcept {
    if (!g_dirty.load(std::memory_order_acquire)) return;
    if (!g_on.load(std::memory_order_acquire) || !regions_lifecycle_safe()) return;
    try {
        std::string bind_warn, bind_info, err;
        bool ok = true;
        {
            std::lock_guard lock(g_mu);
            bind_world_locked(bind_warn, bind_info);
            ok = g_store.flush(&err, checkpoint);
            publish_locked();
        }
        log_bind_messages(bind_warn, bind_info);
        if (ok) {
            g_flush_warned.store(false, std::memory_order_relaxed);
        } else if (!err.empty() && !g_flush_warned.exchange(true, std::memory_order_acq_rel)) {
            KB_W("removed props: save failed (%s); will retry", err.c_str());
        }
    } catch (...) {
    }
}

void removed_props_world_closed() noexcept {
    try {
        std::unique_lock lock(g_mu);
        g_target.store(0, std::memory_order_release);
        g_bound.store(false, std::memory_order_release);
        g_dirty.store(false, std::memory_order_release);
        const bool saved = g_store.close();
        g_defer.reset();
        g_defer_warned.store(false, std::memory_order_relaxed);
        g_flush_warned.store(false, std::memory_order_relaxed);
        g_mismatch_logged.store(false, std::memory_order_relaxed);
        lock.unlock();
        if (!saved) KB_W("removed props: the world closed with unsaved changes to its removed props");
    } catch (...) {
    }
}

void removed_props_debug() {
    size_t count = 0, cells = 0;
    std::string world;
    {
        std::lock_guard lock(g_mu);
        count = g_store.total_count();
        cells = g_store.cell_count();
        world = g_store.world();
    }
    KB_I("build debug: removed props %s: %zu entries across %zu cell(s) (world %s), %llu chunk load(s) applied "
         "(%llu bit(s) set, %llu already set, %llu mismatch(es) skipped, %llu first-load defer(s))",
         g_on.load(std::memory_order_acquire) ? "on" : "off", count, cells, world.empty() ? "none" : world.c_str(),
         static_cast<unsigned long long>(g_chunks_applied.load(std::memory_order_relaxed)),
         static_cast<unsigned long long>(g_bits_set.load(std::memory_order_relaxed)),
         static_cast<unsigned long long>(g_already_set.load(std::memory_order_relaxed)),
         static_cast<unsigned long long>(g_mismatches.load(std::memory_order_relaxed)),
         static_cast<unsigned long long>(g_defers.load(std::memory_order_relaxed)));
}

}  // namespace kb
