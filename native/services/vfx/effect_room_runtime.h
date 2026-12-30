// SPDX-License-Identifier: MIT
// Runtime controller for vfx.sounds, vfx.curves, and vfx.curve.bytes (LIMITS.md rows 7 & 8):
// - Zero patches and zero hooks on a clean game or when installed mods fit stock (16 sounds, 16 curves, 8,192 B curve data).
// - Coordinates with kiln.internal.limits v1 (lookup/prepare/commit/cancel when active writer, observe/end always) and
//   degrades cleanly to stock when kiln.internal.limits is absent or refuses.
// - Patches sound (3 sites) and curve+bytes (2..10 sites) constructor groups independently during the safe pre-construction
//   window only; installs backing guards only for expanded tables:
//     * vfx/GpuBufferCreate (CurveBufferReturn only): retries stock 0x2000 on GPU refusal.
//     * vfx/OffsetAllocatorInit (CurveAllocatorReturn only): initializes curve records 16..N-1 to exact defaults,
//       zeroes pending bitset words (including partial last word), clamps allocator if GPU failed, and checks live
//       allocator backing pointers after init to detect independent OffsetAllocator failure.
//     * caps/VfxInitResources (state 0 only): re-verifies every renderer instance (including second renderer and
//       same-address reuse) and retracts oversized mod sounds/curves before enumeration.
// - Portable: all game memory and hooks go through KilnApi / KilnHooksApi, so host tests exercise the full runtime.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "effect_room.h"
#include "kiln_api.h"

namespace kvx::effect_room {

struct Contributor {
    std::string mod;
    uint64_t quantity = 0;
};

struct RuntimeStart {
    const KilnApi* api = nullptr;
    KilnOwner owner = 0;
    // Called at VfxInitResources state 0 BEFORE resource enumeration if live sound capacity fell short of staged demand.
    void (*on_retract_sounds)(uint32_t live_sounds, uint32_t target_sounds, const char* why, void* user) = nullptr;
    // Called at VfxInitResources state 0 BEFORE resource enumeration if live curve slots or bytes fell short of staged demand.
    void (*on_retract_curves)(uint32_t live_curves, uint64_t live_bytes, uint32_t target_curves, uint64_t target_bytes,
                              const char* why, void* user) = nullptr;
    void* retract_user = nullptr;
    uint32_t max_sounds_override = 0;      // 0 in production; tests may cap below kMaxSounds
    uint32_t max_curves_override = 0;      // 0 in production; tests may cap below kMaxCurves
    uint64_t max_curve_bytes_override = 0; // 0 in production; tests may cap below kMaxCurveBytes
};

struct RoomRequest {
    uint32_t game_sounds = 0;
    uint32_t mod_added_sounds = 0;
    bool sounds_archive_known = true;
    std::vector<Contributor> sound_contributors;

    uint32_t game_curves = 0;
    uint32_t mod_added_curves = 0;
    uint64_t game_curve_bytes = 0;
    uint64_t mod_added_curve_bytes = 0;
    uint32_t max_curve_slack = 0;
    bool curves_archive_known = true;
    bool curve_bytes_archive_known = true;
    std::vector<Contributor> curve_contributors;
    std::vector<Contributor> curve_byte_contributors;
};

struct RoomAnswer {
    bool sounds_ok = false;
    bool sounds_expanded = false;
    uint32_t sounds_capacity = kStockSounds;
    std::string sounds_why;

    bool curves_ok = false;
    bool curves_expanded = false;
    bool curve_bytes_expanded = false;
    uint32_t curves_capacity = kStockCurves;
    uint32_t curve_bytes_capacity = kStockCurveBytes;
    std::string curves_why;
};

struct ActiveState {
    uint32_t committed_sounds = kStockSounds;
    uint32_t game_sounds = 0;
    uint32_t committed_mod_sounds = 0;
    uint32_t max_next_sounds = kMaxSounds;
    bool sounds_archive_known = true;
    bool sounds_next_start_growable = false;

    uint32_t committed_curves = kStockCurves;
    uint32_t game_curves = 0;
    uint32_t committed_mod_curves = 0;
    uint32_t max_next_curves = kMaxCurves;
    bool curves_archive_known = true;

    uint32_t committed_curve_bytes = kStockCurveBytes;
    uint64_t game_curve_bytes = 0;
    uint64_t committed_mod_curve_bytes = 0;
    uint32_t committed_max_curve_slack = 0;
    uint64_t max_next_curve_bytes = kMaxCurveBytes;
    bool curve_bytes_archive_known = true;
    bool curves_next_start_growable = false;

    bool renderer_verified = false;
    uint32_t renderer_generation = 0;
};

// Client only, once per process. Installs ZERO hooks and writes ZERO bytes on clean startup.
void start(const RuntimeStart& s);
// Retries watching kiln.assets when_resources_ready if kiln.assets was not loaded during start().
bool watch_resources();
// Computes, coordinates with kiln.internal.limits, installs backing guards and checked patch groups when mods exceed stock.
// Clean / fitting inputs stay stock with zero patches and zero hooks.
RoomAnswer request_room(const RoomRequest& req);
// Records committed mod counts/bytes after boot cook completes (for late definition checks and renderer verification).
void note_committed_mods(uint32_t game_sounds, uint32_t mod_sounds, bool sounds_known, uint32_t game_curves,
                         uint32_t mod_curves, uint64_t game_curve_bytes, uint64_t mod_curve_bytes,
                         uint32_t max_curve_slack, bool curves_known, bool curve_bytes_known);
// Current active/committed sound and curve room state for late definitions.
ActiveState active_state();
// Cancels any uncommitted tickets, restores uncommitted patches if resources have not started, and clears staged state.
void forget();

#ifdef KILN_VFX_EFFECT_ROOM_TEST
void reset_for_test();
#endif

}  // namespace kvx::effect_room
