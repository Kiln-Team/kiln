/* SPDX-License-Identifier: MIT
 * Kiln-internal (NOT core/abi, NOT kiln-abi, NOT the SDK): checked with the build stamp, never an ABI promise.
 *
 * kiln.internal.assets v1 (0.2.0-dev.32 round 3, review of G12): what kiln.content asks kiln.assets beside the public table
 * (kiln_assets.h registry_json). registry_generation(): the asset registry's generation, which moves with every change of a
 * layer (a registration, a removal, a binding, a revoke); kiln.content reads it from its tick, at most every 2 s, and writes
 * registry.json's "assets" member again when the file has an older one (registry/assets_section.h). Any thread, lock-free.
 * Resolved only through the KilnApi of kiln/services DLLs of this build (the core's kiln.internal. name rule, api.cpp) and the
 * managed host's (Kiln.Audio asks for sound_take).
 *
 * carry_now(data, offset, length) (appended in 0.2.0-dev.32.14; check header.size): when `data` is the start of a served
 * copy kiln.assets keeps in step with the game's own (kiln_assets.h KILN_ASSET_PUT_GAME_LAYOUT), carries the game copy's
 * changes in [offset, offset + length) into it now, as its 250 ms pass would (Kiln's words keep Kiln's value), and answers
 * 1; else 0 and nothing happens. For a reader about to use a range of a resource that another writer may have just changed
 * (kiln.players' 32-bit KnowledgePoints sum asks for the reward table before it adds, so the game's join check sees a value
 * written just before it). Only the numeric scalars kiln.assets carries are carried (kiln_assets.h); the range is read in
 * chunks of at most 64 KiB, each under one short hold of the carry lock (never behind a whole pass); a chunk of at most 4 KiB
 * is read on the stack. 0 also while carrying is paused (a world stopping, the exit). Any thread; never throws.
 *
 * carry_scalars(data, offset, length, stride, count) (appended in 0.2.0-dev.32.14; check header.size): when `data` is the start
 * of such a served copy, declares [offset + i * stride, offset + i * stride + length) for i < count numeric scalars of the
 * resource, kept for the key while the process runs, and answers 1; else 0. They are carried only when kiln.types has no map
 * of the resource's type (no type information for it); with one, only the map's scalars are carried. A Kiln service that
 * knows a resource's layout from its own names declares what it reads (kiln.players: the knowledge rewards' amounts). Any
 * thread; never throws.
 *
 * sound_take(sound_guid) (appended in 0.2.0-dev.33.27; check header.size): what kiln.assets knows of the streamed blob of a
 * SoundResource it serves, KILN_ASSETS_SOUND_*. UNKNOWN: no sound Kiln serves a blob for (a game sound, a take of 1 s or
 * less), a start where Kiln cannot see the game's reads (the content file on disk), or a sound a reload gave other bytes after
 * its earlier ones were read (the game may play those). UNREAD: no read since the start: it cannot have been heard. Any thread.
 *
 * composed_by(key, mods, again) (appended in 0.2.0-dev.33.33; check header.size): a Kiln service that reads a served resource,
 * changes it and puts it back says, right before that put and on its thread, whose changes the copy holds (mod ids, ", "
 * between them): kiln.log names them when the copy goes with the mod's copy it was made from, or a mod's later whole copy
 * covers it. KILN_ASSETS_AGAIN_*: when the service makes the changes again. Unsaid: the owner's mod, else the service. Never throws.
 *
 * serves(owner, key) (appended in 0.2.0-dev.33.33; check header.size): 1 while what the game gets for `key` is the copy this
 * owner put. 0: it put none, a later copy covers it, or it went with the copy it was made from. A service that keeps what it
 * read for its next build asks first: after a 1, its next put on this thread without a new read replaces that copy where it
 * stands. Not a read (kiln_assets.h KILN_ASSET_PUT_GAME_LAYOUT): the next put compares as before.
 * Any thread; takes the store's lock; never throws.
 *
 * registry_entry(key, out, cap, out_len) (appended in 0.2.0-dev.33.33; check header.size): registry_json's entry of one
 * resource alone, built from that key's registrations (registry_json builds, and its reader parses, every entry of every mod).
 * As registry_json: *out_len without the 0 at the end, KILN_ERR_BUFFER_TOO_SMALL when cap is not above it. KILN_ERR_NOT_FOUND:
 * no owner has a layer of the key, the game's own is served. Any thread; takes the store's lock.
 *
 * memory(out, cap, out_len) (appended in 0.2.0-dev.33.35; check header.size): the copies Kiln keeps of what it serves, for the host's
 * memory line, as JSON: {"cooked":N,"effects":N,"mods":[["<mod id>",cooked,effects],...]}, bytes. "effects" are
 * kiln.vfx's, "cooked" everything else; a copy two entries share counts once; Kiln's own count in the totals only. Buffer
 * protocol of registry_entry. Any thread; takes the store's lock; never throws.
 *
 * model_mods(debug_name, out, cap, out_len) (appended in 0.2.0-dev.33.35; check header.size): the mods that registered a RenderModel
 * whose debugName is `debug_name` (what the game's log calls a model), their ids joined with ", "; "" when none did. Buffer
 * protocol of registry_entry. Any thread; takes the store's lock; never throws.
 *
 * blob_for(owner, mod, hash) (appended in 0.2.0-dev.33.35; check header.size): the blob `owner` serves under `hash`
 * (blob_override) was made for `mod`: kiln.vfx says whose effect each of its files is, for memory's account. It changes
 * nothing about what is served. An unknown owner or hash, or an empty mod, does nothing. Any thread; takes the store's
 * lock; never throws.
 *
 * resource_late(key) (appended for 1.0; check header.size): 1 when what `key` serves is an override that was put while the worlds
 * that run now were already running, else 0. The game's registries ask for a resource once per world and keep the pointer, so in
 * this world they hold what was served before it. kiln.content writes a field edit into the served block when this says 0, and
 * serves an edited copy when it says 1 (resource_rules.cpp). Any thread, lock-free; never throws.
 *
 * resource_block(key, data, length) (appended for 1.0; check header.size): whose the block [data, data + length) is,
 * KILN_ASSETS_BLOCK_*. GAME: the game's own copy of `key` lies there now, whatever override is served over it. KILN: it is what
 * Kiln serves for `key`; Kiln never frees such a block, so it stays readable and writable after another one is served. NONE: neither.
 * kiln.content asks before it takes a field edit out of a block that is not the served one any more. Any thread; never throws.
 *
 * on_windy_model(fn, user) (appended in 0.2.0-dev.33.42; check header.size): fn is called once, when a mod has registered a RenderModel with a
 * swinging line that has a wind (../line_wind_format.h): at once when one is there already, else on the thread that registers it, with none of the
 * store's locks held. A null fn takes it back; a call that is running then still ends. Any thread; never throws.
 *
 * vfx_mesh_layers(fn, user) (appended in 0.2.0-dev.33.45; check header.size): enumerates effective keen::VfxMeshResource
 * layers currently registered in kiln.assets in loader order (snapshot delivered with no store lock held).
 *
 * vfx_set_mesh_limit(owner, live_bytes, game_bytes, reserve_bytes, generation, active) (appended in 0.2.0-dev.33.45; check
 * header.size): records the verified live VFX mesh geometry buffer capacity for the current renderer generation so
 * resourcesByType(keen::VfxMeshResource) filters out oversized mod meshes before MeshLoad can abort. At boot and renderer initialization.
 *
 * vfx_curve_layers(fn, user) / vfx_sound_layers(fn, user) / vfx_set_curve_limit(...) / vfx_set_sound_limit(...)
 * (appended in 0.2.0-dev.33.46; check header.size): coordinate effective keen::VfxCurveResource and keen::VfxResource
 * sound layers in loader order and publish verified live curve/sound limits so resourcesByType filters oversized mod
 * curves and sounds before VfxInitResources or CurveUpload can abort.
 *
 * resource_generation() (appended after vfx_after_ready; check header.size): generation that moves only when a non-icon
 * resource layer is registered, removed, bound, served, refused or owner names change; never for a reference, a blob or
 * an icon alone. Any thread, lock-free.
 *
 * resource_owner(bypass_owner, key, out_kind, mod_out, mod_cap, out_len) (appended after resource_generation; check
 * header.size): who owns resource `key` from that key's own registrations, without walking unrelated assets/references
 * or building JSON. When `bypass_owner` is non-zero and its served plain resource layer (empty mod, via "resource") sits
 * on top (e.g. kiln.visuals body-regions composition), looks beneath it to the underlying owner (or GAME when the entry
 * is a game asset). Writes KILN_ASSETS_OWNER_* to *out_kind; for MOD writes the mod id using registry_entry's buffer
 * protocol. Any thread; takes the store's lock; never throws.
 *
 * stream_textures() (appended in 1.0.6; check header.size): the most streamed textures this start can have, the game's own
 * included: 16,383, or 20,479 where Kiln can make the renderer's cache larger when a start needs it (stream_room.cpp). Known from
 * the service's install on, so a cook that runs before the renderer fills no more than that. Any thread, lock-free.
 *
 * materials(kind) (appended in 1.0.6; check header.size): the same for the materials of a kind alive at once, by the renderer's
 * number of it: 1 (PBR) 4,096 or 8,192, 6 (grid) 128 or 1,024, any other kind 128 (material_room.cpp). From the
 * renderer's start on it is what the renderer was made with.
 *
 * resource_source(mod, guid, type, created) (appended in 1.0.6; check header.size): a package of EML or of Kiln's hosted ShroudForge created
 * (1) or changed (0) the keen::RenderModel or keen::RenderMaterialResource (type: its hash) with this GUID (16 bytes) in the game's files before
 * this start. kiln.content supplies this start's
 * journal, package by package, before the game runs. Only for the names in material_notice: nothing is served or changed.
 */
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "kiln_api.h"
#include "services/kiln_assets.h"

#define KILN_ASSETS_INTERNAL_SERVICE "kiln.internal.assets"
#define KILN_ASSETS_INTERNAL_VERSION 1u

#define KILN_ASSETS_SOUND_UNKNOWN 0u
#define KILN_ASSETS_SOUND_UNREAD 1u
#define KILN_ASSETS_SOUND_READ 2u
#define KILN_ASSETS_SOUND_REFUSED 3u /* the game will refuse its bytes (kiln.log says why) */

#define KILN_ASSETS_BLOCK_NONE 0u
#define KILN_ASSETS_BLOCK_GAME 1u
#define KILN_ASSETS_BLOCK_KILN 2u

#define KILN_ASSETS_AGAIN_NEXT_START 0u
#define KILN_ASSETS_AGAIN_NEXT_WORLD 1u

#define KILN_ASSETS_OWNER_UNKNOWN 0u
#define KILN_ASSETS_OWNER_GAME 1u
#define KILN_ASSETS_OWNER_MOD 2u

#ifdef __cplusplus
extern "C" {
#endif

typedef struct KilnAssetsMeshLayer {
    uint8_t guid[16];
    uint64_t mesh_bytes;
    uint32_t is_override;
    uint32_t replaced_bytes; /* measured original for this GUID, zero for additions */
    KilnOwner owner;
    KilnStr mod;
    uint64_t game_bytes;     /* unswapped original bytes, zero before the game binds handles */
    uint32_t game_count;
} KilnAssetsMeshLayer;

typedef struct KilnAssetsCurveLayer {
    uint8_t guid[16];
    uint32_t curve_bytes;    /* sampleCount * 4 */
    uint32_t is_override;
    uint32_t replaced_bytes; /* measured original for this GUID, zero for additions */
    uint32_t game_count;     /* unswapped original curve count, zero before the game binds handles */
    uint32_t game_max_slack; /* max OffsetAllocator minifloat overshoot across unreplaced curves */
    uint64_t game_bytes;     /* unswapped original curve bytes, zero before the game binds handles */
    KilnOwner owner;
    KilnStr mod;
    uint32_t game_known; /* a measured zero is valid */
} KilnAssetsCurveLayer;

typedef struct KilnAssetsSoundLayer {
    uint8_t sound_guid[16];
    uint8_t vfx_guid[16];
    uint32_t is_override;      /* VFX resource overrides a game VFX */
    uint32_t in_game_baseline; /* sound GUID already present in vanilla VFX sound set */
    uint32_t game_sound_count; /* distinct sounds in unreplaced game effects */
    KilnOwner owner;
    KilnStr mod;
    uint32_t game_known; /* a measured zero is valid */
} KilnAssetsSoundLayer;

typedef int32_t(KILN_CALL* KilnResourceAdmitFn)(const KilnAssetKey* key, KilnStr mod, const void* data, size_t len,
                                                uint32_t flags, void* user);

typedef struct KilnAssetsInternalApi {
    KilnServiceHeader header;                       /* { sizeof(KilnAssetsInternalApi), KILN_ASSETS_INTERNAL_VERSION } */
    uint64_t(KILN_CALL* registry_generation)(void); /* 0: no registry */
    uint32_t(KILN_CALL* carry_now)(const void* data, size_t offset, size_t length); /* 0.2.0-dev.32.14 */
    uint32_t(KILN_CALL* carry_scalars)(const void* data, size_t offset, size_t length, size_t stride, size_t count); /* 0.2.0-dev.32.14 */
    uint32_t(KILN_CALL* sound_take)(const uint8_t* sound_guid); /* 16 bytes; 0.2.0-dev.33.27 */
    void(KILN_CALL* composed_by)(const KilnAssetKey* key, KilnStr mods, uint32_t again); /* KILN_ASSETS_AGAIN_*; 0.2.0-dev.33.33 */
    uint32_t(KILN_CALL* serves)(KilnOwner owner, const KilnAssetKey* key); /* 0.2.0-dev.33.33 */
    KilnResult(KILN_CALL* registry_entry)(const KilnAssetKey* key, char* out, size_t cap, size_t* out_len); /* 0.2.0-dev.33.33 */
    KilnResult(KILN_CALL* memory)(char* out, size_t cap, size_t* out_len);                     /* 0.2.0-dev.33.35 */
    KilnResult(KILN_CALL* model_mods)(KilnStr debug_name, char* out, size_t cap, size_t* out_len); /* 0.2.0-dev.33.35 */
    void(KILN_CALL* blob_for)(KilnOwner owner, KilnStr mod, const KilnContentHash* hash);      /* 0.2.0-dev.33.35 */
    uint32_t(KILN_CALL* resource_late)(const KilnAssetKey* key); /* 1.0 */
    uint32_t(KILN_CALL* resource_block)(const KilnAssetKey* key, const void* data, size_t length); /* 1.0 */
    /* 1.0 (resource copies): reserve VFX table room for `extra_vfx` boot-copied keen::VfxResources before resources-ready
     * starts (calls kiln.vfx's room request if held + extra_vfx exceeds capacity). Returns capacity in force. */
    uint32_t(KILN_CALL* vfx_need_room)(uint32_t extra_vfx);
    /* 1.0 (resource copies): report a served boot-copied keen::VfxResource's gpuResourceData size to kiln.vfx's effect data
     * store (buffered until kiln.vfx registers its sink, or delivered immediately). */
    void(KILN_CALL* vfx_data_notify)(KilnStr mod, KilnStr id, uint32_t bytes);
    void(KILN_CALL* vfx_set_data_sink)(void(KILN_CALL* fn)(KilnStr mod, KilnStr id, uint32_t bytes, void* user), void* user);
    void(KILN_CALL* on_windy_model)(void(KILN_CALL* fn)(void* user), void* user); /* 0.2.0-dev.33.42 */
    /* Boot diagnostics only. kiln.content supplies this start's journal and kiln.surfaces its
     * texture chains, before renderer registration. Neither serves nor changes a blob. */
    void(KILN_CALL* texture_source)(KilnStr mod, const KilnContentHash* hash);                    /* 0.2.0-dev.33.45 */
    /* VFX mesh memory coordination (0.2.0-dev.33.45; check header.size): enumerate effective keen::VfxMeshResource layers
     * in loader order, and publish the verified live mesh byte limit for the active renderer generation. */
    void(KILN_CALL* vfx_mesh_layers)(void(KILN_CALL* fn)(const KilnAssetsMeshLayer* layer, void* user), void* user);
    void(KILN_CALL* vfx_set_mesh_limit)(KilnOwner owner, uint64_t live_bytes, uint64_t game_bytes, uint64_t reserve_bytes,
                                        uint32_t generation, uint32_t active);
    /* Pre-reachability resource admission (0.2.0-dev.33.45, pose-stack limit 1c):
     * - game_resource_read: reads the unmodified game resource copy for `key`, bypassing Kiln overrides.
     * - reject_resource_layer: marks non-Kiln served layer(s) of `key` skipped with `reason` and rebuilds the view
     *   (an override falls back to the game's unmodified copy; a new mod resource is omitted before worlds load).
     * - set_resource_admit: registers a pre-admission validator for `type_hash` called on late puts (after resources
     *   are ready, outside the store lock, before mutating the store); returning 0 rejects the put (KILN_ERR_UNAVAILABLE)
     *   and retains any previously served resource. */
    KilnResult(KILN_CALL* game_resource_read)(const KilnAssetKey* key, void* buf, size_t cap, size_t* out_len);
    KilnResult(KILN_CALL* reject_resource_layer)(KilnOwner caller, const KilnAssetKey* key, KilnStr reason);
    KilnResult(KILN_CALL* set_resource_admit)(KilnOwner owner, uint32_t type_hash, KilnResourceAdmitFn fn, void* user);
    /* VFX sound and curve coordination (0.2.0-dev.33.46; check header.size). */
    void(KILN_CALL* vfx_curve_layers)(void(KILN_CALL* fn)(const KilnAssetsCurveLayer* layer, void* user), void* user);
    void(KILN_CALL* vfx_sound_layers)(void(KILN_CALL* fn)(const KilnAssetsSoundLayer* layer, void* user), void* user);
    void(KILN_CALL* vfx_set_curve_limit)(KilnOwner owner, uint32_t live_curves, uint64_t live_bytes, uint32_t game_curves,
                                         uint64_t game_bytes, uint32_t generation, uint32_t active);
    void(KILN_CALL* vfx_set_sound_limit)(KilnOwner owner, uint32_t live_sounds, uint32_t game_sounds, uint32_t generation,
                                         uint32_t active);
    /* Once after all resource-ready registrations, before the renderer constructs its tables.
     * A late subscriber gets no replay because construction may already have started. */
    KilnResult(KILN_CALL* vfx_after_ready)(void(KILN_CALL* fn)(void*), void* user);
    /* Resource-only layer generation and direct resource owner lookup (check header.size). */
    uint64_t(KILN_CALL* resource_generation)(void);
    KilnResult(KILN_CALL* resource_owner)(KilnOwner bypass_owner, const KilnAssetKey* key, uint32_t* out_kind,
                                          char* mod_out, size_t mod_cap, size_t* out_len);
    /* 1.0.5 (check header.size): what Kiln.Ui tells the player once the game refused a material for want of room, one notice
     * a call, each given once. Lines: "models" (not drawn) or "textures" (blurry); "first" or "more" (mods hit later);
     * "others" or "" (models nobody can name a mod for); then one mod id each, "eml:<id>" or "shroudforge:<id>" for those packages. *out_len 0: nothing to say. */
    KilnResult(KILN_CALL* material_notice)(char* out, size_t cap, size_t* out_len);
    uint32_t(KILN_CALL* stream_textures)(void); /* 1.0.6 */
    uint32_t(KILN_CALL* materials)(uint32_t kind); /* 1.0.6 */
    void(KILN_CALL* resource_source)(KilnStr mod, const uint8_t* guid, uint32_t type, uint32_t created); /* 1.0.6 */
} KilnAssetsInternalApi;

#ifdef __cplusplus
}
inline const KilnAssetsInternalApi* kiln_assets_internal(const KilnApi* api) {
    return api && api->service ? static_cast<const KilnAssetsInternalApi*>(api->service(
                                     KilnStr{KILN_ASSETS_INTERNAL_SERVICE, sizeof(KILN_ASSETS_INTERNAL_SERVICE) - 1}, KILN_ASSETS_INTERNAL_VERSION))
                               : nullptr;
}
/* stream_textures() of the kiln.assets that is there, else `known`. */
inline uint32_t kiln_assets_stream_textures(const KilnApi* api, uint32_t known) {
    const auto* a = kiln_assets_internal(api);
    return a && a->header.size >= offsetof(KilnAssetsInternalApi, stream_textures) + sizeof a->stream_textures && a->stream_textures
               ? a->stream_textures()
               : known;
}
/* materials(kind), the same way. */
inline uint32_t kiln_assets_materials(const KilnApi* api, uint32_t kind, uint32_t known) {
    const auto* a = kiln_assets_internal(api);
    return a && a->header.size >= offsetof(KilnAssetsInternalApi, materials) + sizeof a->materials && a->materials ? a->materials(kind) : known;
}
#endif
