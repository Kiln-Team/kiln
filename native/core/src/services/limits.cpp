// SPDX-License-Identifier: MIT
// gate: exempt kiln record (in-core kiln.limits and kiln.internal.limits service glue; writes kiln/state/limits.json via state_report.h)
#include "limits.h"

#include <windows.h>

#include "../core_version.h"
#include "../image.h"
#include "../log.h"
#include "../registry.h"
#include "../state_report.h"
#include "service.h"

namespace kiln::limits {
namespace {

// Never destroyed during process teardown (matches caps.cpp / state_report.h lifetime rule).
LimitsEngine& engine() {
    static auto* instance = new LimitsEngine(
        [](KilnOwner owner) { return reg::owner_alive(owner); },
        [](KilnOwner owner) { return reg::owner_name(owner); },
        [](std::string json_text) { queue_report(paths().state / L"limits.json", std::move(json_text)); },
        []() { return utc_now(); });
    return *instance;
}

KilnResult KILN_CALL api_get_room(KilnStr name, uint32_t world_kind, KilnCapacityInfo* out) {
    try {
        return engine().get_room(name, world_kind, out);
    } catch (...) {
        return KILN_ERR_INTERNAL;
    }
}

KilnResult KILN_CALL internal_lookup(KilnStr key, KilnLimitDescriptor* out) {
    try {
        return engine().lookup(key, out);
    } catch (...) {
        return KILN_ERR_INTERNAL;
    }
}

KilnResult KILN_CALL internal_prepare(const KilnLimitPrepareRequest* req, KilnLimitPrepareReply* out) {
    try {
        return engine().prepare(req, out);
    } catch (...) {
        return KILN_ERR_INTERNAL;
    }
}

KilnResult KILN_CALL internal_commit(const KilnLimitCommit* req, uint64_t* out_revision) {
    try {
        return engine().commit(req, out_revision);
    } catch (...) {
        return KILN_ERR_INTERNAL;
    }
}

KilnResult KILN_CALL internal_cancel(KilnOwner owner, uint64_t ticket, uint32_t refusal_code, KilnStr reason) {
    try {
        return engine().cancel(owner, ticket, refusal_code, reason);
    } catch (...) {
        return KILN_ERR_INTERNAL;
    }
}

KilnResult KILN_CALL internal_observe(const KilnLimitObserve* req, uint64_t* out_revision) {
    try {
        return engine().observe(req, out_revision);
    } catch (...) {
        return KILN_ERR_INTERNAL;
    }
}

KilnResult KILN_CALL internal_end(KilnOwner owner, KilnStr key, const KilnLimitScope* scope) {
    try {
        return engine().end(owner, key, scope);
    } catch (...) {
        return KILN_ERR_INTERNAL;
    }
}

const KilnLimitsApi kPublicTable = {
    {sizeof(KilnLimitsApi), KILN_LIMITS_VERSION},
    &api_get_room,
};

const KilnLimitsInternalApi kInternalTable = {
    {sizeof(KilnLimitsInternalApi), KILN_LIMITS_INTERNAL_VERSION},
    &internal_lookup,
    &internal_prepare,
    &internal_commit,
    &internal_cancel,
    &internal_observe,
    &internal_end,
};

}  // namespace

const KilnLimitsApi* table() { return &kPublicTable; }
const KilnLimitsInternalApi* internal_table() { return &kInternalTable; }

void owner_gone(KilnOwner owner) {
    try {
        engine().owner_gone(owner);
    } catch (...) {
    }
}

void set_boot(const std::string& id, const std::string& started) {
    try {
        engine().set_boot(id, started);
    } catch (...) {
    }
}

void boot_complete(bool hooks, bool verified) {
    try {
        engine().set_runtime(std::string(kVersion), GetCurrentProcessId(), image().side, image().sha256, verified,
                             hooks);
        engine().enable_reporting();
    } catch (...) {
    }
}

void shutdown() {
    try {
        engine().shutdown();
    } catch (...) {
    }
}

}  // namespace kiln::limits

KILN_SERVICE(limits, KILN_LIMITS_SERVICE, KILN_LIMITS_VERSION, &kiln::limits::kPublicTable, nullptr);
