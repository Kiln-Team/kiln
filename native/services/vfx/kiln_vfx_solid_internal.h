/* SPDX-License-Identifier: MIT
 * Kiln-internal (NOT core/abi, NOT kiln-abi, NOT the SDK): checked with header.version and header.size, never an ABI promise.
 *
 * kiln.internal.vfx.solid v1 (Kiln 1.1, solid surface shaders; docs/kiln/modding/materials.md, docs/re/shaders.md 8): this start's
 * solid surface module, from kiln.vfx to kiln.ui. kiln.vfx builds it at boot (cook/spvlink.cpp link_solid_module: every solid material
 * whose hook passed, one switch over the start's tags). kiln.ui asks for the graft when the game creates a Model_GBuffer_*GpuCulling2*
 * fragment shader, hands the driver the grafted shader, and says how that went: kiln.vfx keeps the row vfx.surface_solid from it.
 * Published by kiln-vfx.dll in the game client only; resolved through the KilnApi of kiln/services DLLs only (the core's kiln.internal.
 * rule). A consumer takes the table only with header.version == KILN_VFX_SOLID_INTERNAL_VERSION and header.size covering what it calls;
 * without it the game's shader stays as it is (solid materials draw with the game's own shaders and their own textures).
 *  - status(out): what the module holds now. Any thread.
 *  - graft(fs, words, out, cap, out_words, why, why_cap): the game's (or pre-patched) G-buffer fragment shader fs with
 *    kiln_solid_dispatch grafted in (cook/solid_graft.cpp graft_solid_surface). KILN_OK: out holds *out_words words.
 *    KILN_ERR_NOT_FOUND: fs is another shader. KILN_ERR_UNAVAILABLE: no solid surface module this start.
 *    KILN_ERR_INVALID_ARGUMENT: fs is a Model_GBuffer shader and the graft refused it, or a NULL argument; why says which.
 *    KILN_ERR_BUFFER_TOO_SMALL: *out_words is what it needs. Any thread; pure (reads only its arguments and the module, never game memory).
 *  - report(state, reason, why): kiln.ui's outcome, for the row (KILN_VFX_SOLID_*). With OFF, reason KILN_CAP_REASON_POLICY when a switch
 *    turned the graft off; any other reason is kept as KILN_CAP_REASON_FAULTED (refused by the graft or the driver, a crash marker). The
 *    first OFF stays for the session (some G-buffer variant then draws stock PBR even if another variant runs the hooks). Any thread.
 */
#pragma once
#include <cstddef>
#include <cstdint>

#include "kiln_api.h"

#define KILN_VFX_SOLID_INTERNAL_SERVICE "kiln.internal.vfx.solid"
#define KILN_VFX_SOLID_INTERNAL_VERSION 1u

extern "C" {

/* report() states */
enum {
    KILN_VFX_SOLID_GRAFTED = 1, /* the grafted shader went to the driver; its pipeline isn't made yet */
    KILN_VFX_SOLID_RUNS = 2,    /* a pipeline with the grafted shader was made: the hooks run in the game's Model_GBuffer pass */
    KILN_VFX_SOLID_OFF = 3,     /* the game's shader stays (switched off, refused by the graft or the driver): why and reason say */
};

typedef struct KilnVfxSolidStatus {
    uint32_t size;   /* set by the caller: sizeof(KilnVfxSolidStatus) */
    uint32_t cases;  /* solid materials whose hooks the module holds */
    uint32_t hooks;  /* distinct hook modules among them */
    uint32_t reserved;
    uint64_t bytes;  /* the module's size; 0: no module this start */
} KilnVfxSolidStatus;

typedef struct KilnVfxSolidInternalApi {
    KilnServiceHeader header; /* { sizeof(KilnVfxSolidInternalApi), KILN_VFX_SOLID_INTERNAL_VERSION } */
    KilnResult(KILN_CALL* status)(KilnVfxSolidStatus* out);
    KilnResult(KILN_CALL* graft)(const uint32_t* fs, size_t fs_words, uint32_t* out, size_t cap_words, size_t* out_words, char* why,
                                 size_t why_cap);
    void(KILN_CALL* report)(uint32_t state, uint32_t reason, const char* why);
} KilnVfxSolidInternalApi;

}  // extern "C"

static_assert(sizeof(KilnVfxSolidStatus) == 24 && offsetof(KilnVfxSolidStatus, bytes) == 16,
              "kiln.internal.vfx.solid v1 status (Kiln-internal; checked with its size)");
static_assert(sizeof(KilnVfxSolidInternalApi) == 32 && offsetof(KilnVfxSolidInternalApi, report) == 24,
              "kiln.internal.vfx.solid v1 (Kiln-internal; checked with header.size, not an ABI promise)");
