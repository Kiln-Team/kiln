/* SPDX-License-Identifier: MIT
 * Kiln-internal (NOT core/abi, NOT kiln-abi, NOT the SDK): checked with the build stamp and layout_size, never an ABI promise.
 *
 * kiln.internal.skills v1 (since 0.2.0-dev.33.45): what kiln-skills.dll answers to managed Kiln.Skills alone. */
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "kiln_api.h"

#define KILN_SKILLS_INTERNAL_SERVICE "kiln.internal.skills"
#define KILN_SKILLS_INTERNAL_VERSION 1u

#ifdef __cplusplus
extern "C" {
#endif

/* A joining player's tree cost more than their skill points, and the login guard gave this many levels back (trim_afford.h). */
typedef struct KilnSkillsTrim {
    KilnEntity entity;
    uint32_t levels;
} KilnSkillsTrim;

typedef struct KilnSkillsInternalApi {
    KilnServiceHeader header; /* { sizeof(KilnSkillsInternalApi), KILN_SKILLS_INTERNAL_VERSION } */
    uint32_t layout_size;     /* sizeof(KilnSkillsInternalApi) (24) */
    uint32_t reserved;
    /* Takes the oldest `capacity` of the trims nobody has taken yet; answers how many it wrote. */
    uint32_t(KILN_CALL* take_trims)(KilnSkillsTrim* out, uint32_t capacity);
} KilnSkillsInternalApi;

#ifdef __cplusplus
}  // extern "C"

static_assert(sizeof(KilnSkillsTrim) == 8 && sizeof(KilnSkillsInternalApi) == 24 && offsetof(KilnSkillsInternalApi, take_trims) == 16,
              "KilnSkillsInternalApi v1 (Kiln-internal)");
#endif
