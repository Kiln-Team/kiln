// SPDX-License-Identifier: MIT
// kiln.internal.build.removed_props (since 0.2.0-dev.33.43): Kiln-internal control channel between managed Kiln.Build
// and native kiln.build's removed-prop list (natural trees and baked world props removed with default flags stay gone
// across 30-minute SceneChunk resets). Same build only; not in the public ABI or SDK.
#pragma once
#include <cstddef>
#include <cstdint>

#include "services/kiln_build.h"

#define KILN_BUILD_REMOVED_PROPS_INTERNAL_SERVICE "kiln.internal.build.removed_props"
constexpr uint32_t KILN_BUILD_REMOVED_PROPS_INTERNAL_VERSION = 1;

struct KilnBuildRemovedPropsApi {
    KilnServiceHeader header;
    // Same as KilnBuildApi::prop_remove_by, carrying the caller's BuildFlags (KILN_BUILD_F_*). When neither
    // KILN_BUILD_F_GAME_SAVE nor KILN_BUILD_F_TRANSIENT is set and `entity` is a baked scene placement (bit 31 set),
    // records (cell, index, template_guid, position) on the world's removed-props list after a successful destroy.
    KilnResult(KILN_CALL* prop_remove_flags)(KilnOwner owner, KilnEntity entity, uint32_t build_flags);
    // Undo of a removed baked prop: takes (cell, index) off the world's removed-props list so it returns at the next
    // area reset. No-op (KILN_OK) when not a baked entity, not on the list, or prop_reset_keep is off.
    KilnResult(KILN_CALL* forget)(KilnOwner owner, KilnEntity entity);
    // Redo of a removed baked prop (whose undo spawned a new dynamic entity): puts (cell, index, template_guid,
    // position) back onto the world's removed-props list. No-op (KILN_OK) when not a baked entity or prop_reset_keep
    // is off.
    KilnResult(KILN_CALL* remember)(KilnOwner owner, KilnEntity entity, const KilnGuid* template_guid,
                                    KilnVec3 position);
    // Optional v1 tail. Current copy incarnation and, if present, the original in any scene generation.
    KilnResult(KILN_CALL* probe_copy)(KilnEntity copy, KilnEntity original, uint32_t* incarnation, KilnEntity* live);
};
static_assert(sizeof(KilnBuildRemovedPropsApi) == 40 && offsetof(KilnBuildRemovedPropsApi, prop_remove_flags) == 8 &&
              offsetof(KilnBuildRemovedPropsApi, forget) == 16 && offsetof(KilnBuildRemovedPropsApi, remember) == 24 &&
              offsetof(KilnBuildRemovedPropsApi, probe_copy) == 32);
