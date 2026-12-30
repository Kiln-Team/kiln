/* SPDX-License-Identifier: MIT
 * kiln.build.materials v1 (since 0.2.0-dev.33.45, mod API 0.2.85; registered by kiln-tools on the client):
 * lets a mod add and remove item ids in the build menu's material list for a shape kind (terrain, wall or roof), per
 * mod, with a read beside it.
 *
 *  - Client only: adds rows (at stock 0 when the player does not already own them) into the game client's material
 *    selector (tools/MaterialSelector, groups 2..4) through kiln-tools' existing checked mid-function taps. Owned rows
 *    from backpack, base stock and linked storage keep their real stock and position.
 *  - Mechanism only: Kiln does not filter which non-zero item ids a mod adds. Cost, owned stock, entitlement and the
 *    server's own placement checks stay the game's (ResolveSelectedMaterial still requires a wall or roof shape's
 *    VoxelBlueprintMaterialPool to contain the selected item on both client preview and server placement).
 *  - Per owner: each mod owns its own additions. Removing an item (or retiring the owner) removes only that owner's
 *    entry; an item another live owner still lists stays. Deduplicated in registration order when merged.
 *  - Bounded: at most KILN_BUILD_MATERIALS_MAX_PER_OWNER items per owner per shape kind. When the game's selector is
 *    not paged past native width (64 on older clients, 105 on newer clients), appended rows stop at the group's inline
 *    capacity and never overflow it.
 *  - Capability row: client.build_materials. Any thread for every member.
 */
#ifndef KILN_BUILD_MATERIALS_H
#define KILN_BUILD_MATERIALS_H
#include "../kiln_api.h"
#ifdef __cplusplus
extern "C" {
#endif

#define KILN_BUILD_MATERIALS_SERVICE "kiln.build.materials"
#define KILN_BUILD_MATERIALS_VERSION 1u
#define KILN_BUILD_MATERIALS_MAX_PER_OWNER 512u

/* Shape kind whose build-menu material list is extended (matches selector groups 2..4). */
enum {
    KILN_BUILD_SHAPE_TERRAIN = 0, /* terrain shapes (selector group 2) */
    KILN_BUILD_SHAPE_WALL = 1,    /* wall and general building shapes (selector group 3) */
    KILN_BUILD_SHAPE_ROOF = 2,    /* roof shapes (selector group 4) */
    KILN_BUILD_SHAPE_COUNT = 3,
};

typedef struct KilnBuildMaterialsApi {
    KilnServiceHeader header; /* { sizeof(KilnBuildMaterialsApi), KILN_BUILD_MATERIALS_VERSION } */
    /* Adds `item` (nonzero) to `shape` (KILN_BUILD_SHAPE_*) for `owner`. Idempotent if `owner` already added `item`
     * for `shape`. Any thread.
     * KILN_ERR_INVALID_ARGUMENT: owner 0, item 0, or shape >= KILN_BUILD_SHAPE_COUNT;
     * KILN_ERR_REVOKED: owner retired;
     * KILN_ERR_UNAVAILABLE: client.build_materials is off (server, unqualified build, hooks off, or faulted);
     * KILN_ERR_BUFFER_TOO_SMALL: owner already lists KILN_BUILD_MATERIALS_MAX_PER_OWNER items for `shape`. */
    KilnResult(KILN_CALL* add)(KilnOwner owner, uint32_t shape, uint32_t item);
    /* Removes `item` from `shape` for `owner` (`item == 0`: removes every material `owner` added for `shape`).
     * Any thread.
     * KILN_ERR_INVALID_ARGUMENT: owner 0 or shape >= KILN_BUILD_SHAPE_COUNT;
     * KILN_ERR_NOT_FOUND: `owner` had no matching entry for `shape`. */
    KilnResult(KILN_CALL* remove)(KilnOwner owner, uint32_t shape, uint32_t item);
    /* Copies the items added for `shape`: `owner != 0` reads only that owner's additions in its add order;
     * `owner == 0` reads the deduplicated union across all owners in registration order. Writes up to `capacity`
     * entries into `out_items` (may be NULL when `capacity == 0`) and always sets `*out_count` to the total count.
     * Any thread.
     * KILN_ERR_INVALID_ARGUMENT: shape >= KILN_BUILD_SHAPE_COUNT, out_count NULL, or (capacity > 0 && !out_items);
     * KILN_ERR_BUFFER_TOO_SMALL: `*out_count > capacity` (the first `capacity` entries are still written). */
    KilnResult(KILN_CALL* get)(KilnOwner owner, uint32_t shape, uint32_t* out_items, uint32_t capacity,
                               uint32_t* out_count);
} KilnBuildMaterialsApi;

#ifdef __cplusplus
}
#endif
#ifdef __cplusplus
static_assert(sizeof(KilnBuildMaterialsApi) == 32, "KilnBuildMaterialsApi is 32 bytes");
static_assert(offsetof(KilnBuildMaterialsApi, add) == 8, "add at 8");
static_assert(offsetof(KilnBuildMaterialsApi, remove) == 16, "remove at 16");
static_assert(offsetof(KilnBuildMaterialsApi, get) == 24, "get at 24");
#else
_Static_assert(sizeof(KilnBuildMaterialsApi) == 32, "KilnBuildMaterialsApi is 32 bytes");
_Static_assert(offsetof(KilnBuildMaterialsApi, add) == 8, "add at 8");
_Static_assert(offsetof(KilnBuildMaterialsApi, remove) == 16, "remove at 16");
_Static_assert(offsetof(KilnBuildMaterialsApi, get) == 24, "get at 24");
#endif
#endif
