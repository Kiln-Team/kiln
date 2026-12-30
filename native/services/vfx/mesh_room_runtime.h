// SPDX-License-Identifier: MIT
// Runtime controller for vfx.mesh.bytes (LIMITS.md row 1):
// - Zero patches and zero hooks on a clean game or when installed mods fit stock 17 MiB.
// - Coordinates with kiln.internal.limits v1 (lookup/observe/prepare/commit/cancel/end) and degrades gracefully to stock
//   when kiln.internal.limits is absent or refuses.
// - Patches the paired GPU buffer and MeshStore byte immediates during the safe pre-construction window only, installs
//   backing guards on vfx/GpuBufferCreate (MeshBufferReturn), vfx/MeshStoreInit (MeshStoreReturn), and caps/VfxInitResources
//   (state 0) so GPU allocation failure retries stock 17 MiB and retracts oversized mod meshes cleanly (never crashing).
// - Re-verifies every renderer instance (including a second renderer), never feeding an enlarged set into an unchanged
//   second renderer.
// Portable: all game memory and hooks go through KilnApi / KilnHooksApi, so host tests exercise the full runtime.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "kiln_api.h"
#include "mesh_room.h"

namespace kvx::mesh_room {

struct Contributor {
    std::string mod;
    uint64_t bytes = 0;
};

struct RuntimeStart {
    const KilnApi* api = nullptr;
    KilnOwner owner = 0;
    // Called at VfxInitResources state 0 if GPU backing failed or a renderer stayed below the staged mesh byte demand,
    // BEFORE the game enumerates VfxResource or VfxMeshResource.
    void (*on_retract)(uint64_t live_capacity, uint64_t target_bytes, const char* why, void* user) = nullptr;
    void* retract_user = nullptr;
    uint64_t max_override_bytes = 0;  // 0 in production; tests may cap below kMaxMeshBytes
};

struct RoomRequest {
    uint64_t game_bytes = 0;
    uint64_t mod_added_bytes = 0;
    uint32_t game_meshes = 0;
    uint32_t mod_new_meshes = 0;
    bool archive_known = true;
    std::vector<Contributor> contributors;
};

struct RoomAnswer {
    bool ok = false;
    bool expanded = false;
    uint32_t capacity = kStockMeshBytes;
    std::string why;
};

struct ActiveState {
    uint32_t committed_capacity = kStockMeshBytes;
    uint64_t game_bytes = 0;
    uint64_t committed_mod_bytes = 0;
    uint64_t max_next_start_bytes = kMaxMeshBytes;
    bool archive_known = true;
    bool next_start_growable = false;
    bool renderer_verified = false;
    uint32_t renderer_generation = 0;
};

// Client only, once per process. Installs ZERO hooks and writes ZERO bytes on clean startup.
void start(const RuntimeStart& s);
// Retries watching kiln.assets when_resources_ready if kiln.assets was not loaded during start().
bool watch_resources();
// Computes, prepares with kiln.internal.limits, installs backing guards and paired patch when mods need > stock.
// Clean / fitting inputs stay stock with zero patches and zero hooks.
RoomAnswer request_room(const RoomRequest& req);
// Records committed mod mesh bytes after boot cook completes (for late definition checks and second-renderer rechecks).
void note_committed_mods(uint64_t game_bytes, uint64_t mod_added_bytes, bool archive_known);
// Current active/committed mesh room state for late definitions (build_define_json / build_define_vfx_result).
ActiveState active_state();
// Cancels any uncommitted ticket, restores uncommitted patches if resources have not started, and clears staged state.
void forget();

#ifdef KILN_VFX_MESH_ROOM_TEST
void reset_for_test();
#endif

}  // namespace kvx::mesh_room
