/* SPDX-License-Identifier: MIT
 * Kiln-internal (NOT core/abi, NOT kiln-abi, NOT the SDK): checked with header.version and header.size, never an ABI promise.
 *
 * kiln.internal.vfx.solid v2 (Kiln 1.1, solid surface shaders; docs/kiln/modding/materials.md, docs/re/shaders.md 8): this start's two
 * modules for solid materials, from kiln.vfx to kiln.ui. kiln.vfx builds them at boot (cook/spvlink.cpp):
 *   - the look (link_solid_module: every solid material whose hook passed, one switch over the start's tags), for the fragment shaders
 *     Model_GBuffer_*GpuCulling2*. Its row is vfx.surface_solid.
 *   - the cut (v2, since 1.1.1; link_cut_module: those of them whose shader says where nothing is, KILN_CUT), for the depth and shadow
 *     passes' shaders of models with holes (docs/re/shader-cut-and-pictures.md). Its row is vfx.surface_cut.
 * kiln.ui asks for the graft when the game creates such a shader, hands the driver the grafted shader, and says how that went: kiln.vfx
 * keeps the two rows from it. One going off leaves the other alone.
 * Published by kiln-vfx.dll in the game client only; resolved through the KilnApi of kiln/services DLLs only (the core's kiln.internal.
 * rule). A consumer takes the table only with header.version == KILN_VFX_SOLID_INTERNAL_VERSION and header.size covering what it calls;
 * without it the game's shader stays as it is (solid materials draw with the game's own shaders and their own textures).
 *  - status(out): what the modules hold now. Any thread.
 *  - graft(code, words, out, cap, out_words, part, pass, why, why_cap): the game's (or pre-patched) shader with Kiln's in it: a G-buffer
 *    fragment shader with the look (cook/solid_graft.cpp graft_solid_surface), a shader of the depth or shadow pass with the cut
 *    (cook/cut_graft.cpp graft_cut); *part says which of the two (KILN_VFX_SOLID_LOOK, _CUT) and *pass where the cut goes
 *    (KILN_VFX_SOLID_DEPTH, _SHADOW, _SHADOW_GEOMETRY; 0 for the look), for a refusal too. KILN_OK: out holds *out_words words. KILN_ERR_NOT_FOUND: another shader, or one for the cut and nothing cuts. KILN_ERR_UNAVAILABLE: no solid surface
 *    module this start. KILN_ERR_INVALID_ARGUMENT: the graft refused the shader, or a NULL argument; why says which.
 *    KILN_ERR_BUFFER_TOO_SMALL: *out_words is what it needs. Any thread; pure (reads only its arguments and the modules, never game memory).
 *  - report(part, state, reason, why): kiln.ui's outcome, for that part's row (KILN_VFX_SOLID_*). With OFF, reason KILN_CAP_REASON_POLICY
 *    when a switch turned the graft off; any other reason is kept as KILN_CAP_REASON_FAULTED (refused by the graft or the driver, a crash
 *    marker). The first OFF of a part stays for the session (some variant then draws as the game made it even if another has the graft).
 *    Any thread.
 */
#pragma once
#include <cstddef>
#include <cstdint>

#include "kiln_api.h"

#define KILN_VFX_SOLID_INTERNAL_SERVICE "kiln.internal.vfx.solid"
#define KILN_VFX_SOLID_INTERNAL_VERSION 2u

extern "C" {

/* the two parts */
enum {
    KILN_VFX_SOLID_LOOK = 0, /* what the hooks change in the G-buffer pass: vfx.surface_solid */
    KILN_VFX_SOLID_CUT = 1,  /* where they leave nothing, in the depth and shadow passes: vfx.surface_cut */
};

/* where the cut goes: a hole needs all three */
enum {
    KILN_VFX_SOLID_DEPTH = 1,           /* the depth pass's fragment shaders */
    KILN_VFX_SOLID_SHADOW = 2,          /* the shadow pass's fragment shader */
    KILN_VFX_SOLID_SHADOW_GEOMETRY = 4, /* its vertex, emulation and mesh shader, which hand the bind position on */
    KILN_VFX_SOLID_PASSES = 7,
};

/* report() states */
enum {
    KILN_VFX_SOLID_GRAFTED = 1, /* the grafted shader went to the driver; its pipeline isn't made yet */
    KILN_VFX_SOLID_RUNS = 2,    /* a pipeline with the grafted shader was made (the cut: one in each of its three places): it runs in the game's pass */
    KILN_VFX_SOLID_OFF = 3,     /* the game's shader stays (switched off, refused by the graft or the driver): why and reason say */
};

typedef struct KilnVfxSolidStatus {
    uint32_t size;   /* set by the caller: sizeof(KilnVfxSolidStatus) */
    uint32_t cases;  /* solid materials whose hooks the module holds */
    uint32_t hooks;  /* distinct hook modules among them */
    uint32_t cuts;   /* solid materials the cut module holds: 0, and no shader of the depth and shadow passes needs a look */
    uint64_t bytes;  /* the look module's size; 0: no module this start */
    uint64_t cut_bytes; /* the cut module's; 0: nothing cuts */
    uint64_t cut_hash;  /* names the cut module, the graft that takes it and the game's build: with another one, a refused cut is worth another try */
} KilnVfxSolidStatus;

typedef struct KilnVfxSolidInternalApi {
    KilnServiceHeader header; /* { sizeof(KilnVfxSolidInternalApi), KILN_VFX_SOLID_INTERNAL_VERSION } */
    KilnResult(KILN_CALL* status)(KilnVfxSolidStatus* out);
    KilnResult(KILN_CALL* graft)(const uint32_t* code, size_t words, uint32_t* out, size_t cap_words, size_t* out_words, uint32_t* part,
                                 uint32_t* pass, char* why, size_t why_cap);
    void(KILN_CALL* report)(uint32_t part, uint32_t state, uint32_t reason, const char* why);
} KilnVfxSolidInternalApi;

}  // extern "C"

static_assert(sizeof(KilnVfxSolidStatus) == 40 && offsetof(KilnVfxSolidStatus, cut_hash) == 32,
              "kiln.internal.vfx.solid v2 status (Kiln-internal; checked with its size)");
static_assert(sizeof(KilnVfxSolidInternalApi) == 32 && offsetof(KilnVfxSolidInternalApi, report) == 24,
              "kiln.internal.vfx.solid v2 (Kiln-internal; checked with header.size, not an ABI promise)");
