/* SPDX-License-Identifier: MIT
 * kiln.limits v1 (since 0.2.0-dev.33.45): read-only room queries across Kiln's limit catalogue.
 * Reuses KilnCapacityInfo (kiln_capacity.h) so every room query has one shape and exact 64-bit checked accounting.
 * No write path is exposed here; limit owners transact privately through kiln.internal.limits. */
#ifndef KILN_LIMITS_H
#define KILN_LIMITS_H
#include "../kiln_api.h"
#include "kiln_capacity.h"
#ifdef __cplusplus
extern "C" {
#endif

#define KILN_LIMITS_SERVICE "kiln.limits"
#define KILN_LIMITS_VERSION 1u

typedef struct KilnLimitsApi {
    KilnServiceHeader header; /* { sizeof(KilnLimitsApi), KILN_LIMITS_VERSION } */
    /* Observational read of the last committed revision for `name` (lowercase dotted catalogue key).
     * Process-scoped keys require `world_kind == KILN_CAPACITY_NO_WORLD_KIND` (0xFFFFFFFFu).
     * World-scoped keys require `world_kind == KILN_WORLD_SERVER` (0) or `KILN_WORLD_CLIENT` (2).
     * Prediction shares its existing owner and is never a selector here.
     *
     * Returns KILN_OK for every structurally valid reply (including NotFound, NotReady, NoWorld, WorldEnded,
     * UnknownExternalUsage and AccountingMismatch). Returns KILN_ERR_INVALID_ARGUMENT for null/undersized `out`,
     * empty/malformed `name`, or a `world_kind` that does not match the key's scope. Safe from any thread. */
    KilnResult(KILN_CALL* get_room)(KilnStr name, uint32_t world_kind, KilnCapacityInfo* out);
} KilnLimitsApi;

#ifdef __cplusplus
}
#include <cstddef>
static_assert(sizeof(KilnLimitsApi) == 16 && offsetof(KilnLimitsApi, get_room) == 8, "KilnLimitsApi v1 layout");
#endif
#endif /* KILN_LIMITS_H */
