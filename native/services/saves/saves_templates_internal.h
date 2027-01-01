/* SPDX-License-Identifier: MIT
 * Kiln-internal (NOT core/abi, NOT kiln-abi, NOT the SDK): checked with its layout_size, never an ABI promise.
 *
 * kiln.internal.saves.templates v1 (since 1.1.2): how many different templates a world save held, when they were more than
 * the game's own save code has room for (save_templates.h). Kiln.Saves keeps it beside the world, so a launcher can ask
 * before somebody goes back to a Kiln that can't save such a world. kiln.saves hands the table over through its
 * gate_table member (kiln_saves.h) by this name; nobody publishes it.
 *  - needed(save_seq, count): 1 the world write of that save is done and *count is set: 0 when the game's own room was
 *    enough, else how many there were. 0 that save is not one of the last written ones: nothing is known. Any thread.
 */
#pragma once
#include <cstddef>
#include <cstdint>

#include "kiln_api.h"

#define KILN_SAVES_TEMPLATES_INTERNAL_SERVICE "kiln.internal.saves.templates"
#define KILN_SAVES_TEMPLATES_INTERNAL_VERSION 1u

extern "C" {

typedef struct KilnSavesTemplatesInternalApi {
    KilnServiceHeader header; /* { sizeof(KilnSavesTemplatesInternalApi), KILN_SAVES_TEMPLATES_INTERNAL_VERSION } */
    uint32_t layout_size;     /* sizeof(KilnSavesTemplatesInternalApi) of the build that made it */
    uint32_t reserved;
    int32_t(KILN_CALL* needed)(uint64_t save_seq, uint32_t* count);
} KilnSavesTemplatesInternalApi;

}  // extern "C"

static_assert(sizeof(KilnSavesTemplatesInternalApi) == 24 && offsetof(KilnSavesTemplatesInternalApi, needed) == 16,
              "kiln.internal.saves.templates v1 (Kiln-internal; checked with layout_size, not an ABI promise)");
