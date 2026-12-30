// SPDX-License-Identifier: MIT
// gate: binder definitions (runtime coordinator for ItemKnowledgeDatabase+0x40 growth, LIMITS.md row 127 knowledge.items)
// gate: raw-function ItemKnowledgeMapInitSite lookup and PatchGroup write via kiln.internal.hooks (never invoked as a function)
// kiln.knowledge's item-knowledge growth coordinator (LIMITS.md row 127, knowledge.items):
//  - ItemKnowledgeDatabase+0x40 holds at most 5,000 items in an unmodded game (request 5,000, allowGrow=0).
//  - When total ItemKnowledgeResource rows fit 5,000, this coordinator does nothing: zero patches, zero limits prepares,
//    and zero extra bytes.
//  - Only when mods push total rows past 5,000 does auto_item_rows ask item_row_max(): we coordinate with
//    kiln.internal.limits ("knowledge.items"), flip xor r9d,r9d -> mov r9b,1 at quests/ItemKnowledgeMapInitSite via
//    PatchGroup, commit the expanded capacity, and only THEN return the lifted cap (up to 16,384) to auto_item_rows.
//  - Any refusal, foreign modification, missing qualification, late world start, or commit failure restores the stock
//    bytes and returns 5,000 so stock rows are never displaced by an uncapped ItemKnowledgeResource.
#include <windows.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "../../core/src/hooks_protect_internal.h"
#include "../../core/src/limits_internal.h"
#include "item_knowledge_room.h"
#include "kiln_hook.hpp"
#include "knowledge_internal.h"

namespace kiln::knowledge {
namespace {

namespace ikr = kiln::item_knowledge_room;

constexpr char kFeatItemKnowledge[] = "quests.item_knowledge";
constexpr char kKeyKnowledgeItems[] = "knowledge.items";

KilnStr ks(const char* s) { return KilnStr{s, std::strlen(s)}; }
KilnStr ks(const std::string& s) { return KilnStr{s.data(), s.size()}; }

template <class T>
const T* get_service(const KilnApi* api, const char* name, uint32_t version, size_t min_size) {
    if (!api || !api->service) return nullptr;
    const auto* t = static_cast<const T*>(api->service(ks(name), version));
    return t && t->header.size >= min_size ? t : nullptr;
}

const KilnLimitsInternalApi* limits_api(const KilnApi* api) {
    return get_service<KilnLimitsInternalApi>(api, KILN_LIMITS_INTERNAL_SERVICE, KILN_LIMITS_INTERNAL_VERSION,
                                              sizeof(KilnLimitsInternalApi));
}

KilnLimitScope process_scope() {
    return KilnLimitScope{KILN_LIMIT_SCOPE_PROCESS, KILN_CAPACITY_NO_WORLD_KIND, 0u, 0u};
}

class LiveCode final : public ikr::Code {
public:
    LiveCode(const KilnApi* api, KilnOwner owner)
        : api_(api),
          owner_(owner),
          hooks_(kiln::hooks_v2(api)),
          own_(get_service<KilnHooksInternalApi>(api, KILN_HOOKS_INTERNAL_SERVICE, 2,
                                                 offsetof(KilnHooksInternalApi, unpatch_code) + sizeof(void*))) {
        if (own_ && (!own_->patch_code || !own_->unpatch_code)) own_ = nullptr;
    }
    bool symbol(const char* name, uintptr_t* out) override {
        return api_ && api_->symbol && api_->symbol(ks(name), out) == KILN_OK && *out;
    }
    bool constant(const char* name, int64_t* out) override {
        return api_ && api_->constant && api_->constant(ks(name), out) == KILN_OK;
    }
    bool read_bytes(uintptr_t at, void* out, size_t n) override {
        if (hooks_ && hooks_->read) return hooks_->read(at, out, n) == KILN_OK;
        return copy_guarded(out, reinterpret_cast<const void*>(at), n);
    }
    bool apply_patch(uintptr_t at, const void* bytes, size_t n, KilnHandle* out) override {
        if (own_) return own_->patch_code(owner_, at, bytes, n, out) == KILN_OK;
        return hooks_ && hooks_->patch && hooks_->patch(owner_, at, bytes, n, out) == KILN_OK;
    }
    bool revert_patch(KilnHandle h) override {
        if (own_) return own_->unpatch_code(h) == KILN_OK;
        return hooks_ && hooks_->unpatch && hooks_->unpatch(h) == KILN_OK;
    }
    bool fallback_restore(uintptr_t at, const void* bytes, size_t n) override {
        return hooks_ && hooks_->write && hooks_->write(at, bytes, n) == KILN_OK;
    }

private:
    const KilnApi* api_;
    KilnOwner owner_;
    const KilnHooksApi* hooks_;
    const KilnHooksInternalApi* own_;
};

std::mutex g_mu;
bool g_qualified = false;
std::string g_unqualified_why;
std::atomic<bool> g_world_started{false};
bool g_expanded = false;
uint32_t g_capacity = ikr::kStockItemRowCap;
ikr::PatchState g_patch{};

std::vector<KilnLimitContribution> build_contributions(const std::vector<std::pair<std::string, uint32_t>>& mod_rows,
                                                       uint32_t kind) {
    std::vector<KilnLimitContribution> out;
    out.reserve(mod_rows.size());
    for (const auto& [mod, count] : mod_rows) {
        if (!count) continue;
        KilnLimitContribution c{};
        c.contributor = ks(mod);
        c.quantity = count;
        c.flags = kind;
        out.push_back(c);
    }
    return out;
}

void observe_rows(const KilnLimitsInternalApi* lim, uint32_t game_rows, uint32_t mod_add,
                   const std::vector<std::pair<std::string, uint32_t>>& mod_rows, uint32_t refusal,
                   const std::string& reason, bool known, uint32_t capacity = ikr::kStockItemRowCap) {
    if (!lim || !lim->observe) return;
    const auto list = build_contributions(mod_rows, KILN_LIMIT_CONTRIB_MOD);
    KilnLimitObserve obs{};
    obs.size = sizeof obs;
    if (!known) obs.flags |= KILN_LIMIT_OBSERVE_EXTERNAL_UNKNOWN;
    if (refusal) obs.flags |= KILN_LIMIT_OBSERVE_REFUSAL;
    obs.owner = g_owner;
    obs.key = ks(kKeyKnowledgeItems);
    obs.scope = process_scope();
    obs.readiness = known ? KILN_CAPACITY_VALID : KILN_CAPACITY_UNKNOWN_EXTERNAL;
    obs.refusal_code = refusal;
    obs.stock_capacity = ikr::kStockItemRowCap;
    obs.effective_capacity = capacity;
    obs.game_used = game_rows;
    obs.kiln_used = mod_add;
    obs.contributions = list.data();
    obs.contribution_count = list.size();
    obs.phase = ks("boot_pack");
    obs.reason = ks(reason);
    lim->observe(&obs, nullptr);
}

}  // namespace

void item_knowledge_room_main() {
    std::lock_guard lock(g_mu);
    g_qualified = false;
    g_unqualified_why.clear();
    if (!g_api) {
        g_unqualified_why = "Kiln API unavailable";
        return;
    }
    if (!g_api->feature || !g_api->feature(ks(kFeatItemKnowledge)) ||
        !g_api->feature(ks("qualified/quests.item_knowledge"))) {
        g_unqualified_why = "feature quests.item_knowledge is unavailable or unqualified on this build";
        return;
    }
    LiveCode code(g_api, g_owner);
    const ikr::ProbeResult probe = ikr::probe_item_knowledge_code(code);
    if (!probe.resolved) {
        g_unqualified_why = std::string("quests.item_knowledge site verification failed at ") +
                            (probe.what ? probe.what : "quests/ItemKnowledgeMapInitSite");
        return;
    }
    g_qualified = true;
}

void item_knowledge_note_world_started() {
    g_world_started.store(true, std::memory_order_release);
}

uint32_t item_row_max(uint32_t game_rows, const std::vector<std::pair<std::string, uint32_t>>& mod_rows,
                      std::string* why) {
    uint64_t mod_sum = 0;
    for (const auto& [mod, count] : mod_rows) {
        (void)mod;
        mod_sum += count;
    }
    const uint32_t mod_add = mod_sum > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(mod_sum);
    if (uint64_t{game_rows} + mod_add <= ikr::kStockItemRowCap) return ikr::kStockItemRowCap;

    std::lock_guard lock(g_mu);
    const uint32_t fallback_cap = g_expanded ? g_capacity : ikr::kStockItemRowCap;
    const auto* lim = limits_api(g_api);
    LiveCode code(g_api, g_owner);

    bool foreign = false;
    if (g_qualified) {
        const ikr::ProbeResult probe = ikr::probe_item_knowledge_code(code);
        if (!probe.resolved || (g_expanded && (!probe.already_patched || probe.foreign_req ||
                                               probe.site_addr != g_patch.site.address))) {
            const std::string reason = std::string("quests.item_knowledge site differs at ") +
                                       (probe.what ? probe.what : "quests/ItemKnowledgeMapInitSite");
            if (why) *why = reason;
            observe_rows(lim, game_rows, mod_add, mod_rows, KILN_LIMIT_REFUSAL_UNQUALIFIED, reason, false);
            KW("item knowledge room: %s; keeping stock %u-row cap", reason.c_str(), ikr::kStockItemRowCap);
            return ikr::kStockItemRowCap;
        }
        if (g_expanded && uint64_t{game_rows} + mod_add <= g_capacity) {
            observe_rows(lim, game_rows, mod_add, mod_rows, KILN_LIMIT_REFUSAL_NONE, "", true, g_capacity);
            return g_capacity;
        }
        foreign = probe.foreign_req || probe.foreign_grow;
    }

    ikr::PlanInput in{};
    in.game_rows = game_rows;
    in.mod_add = mod_add;
    in.current_capacity = fallback_cap;
    in.qualified = g_qualified;
    in.foreign = foreign;
    in.already_started = g_world_started.load(std::memory_order_acquire);
    in.already_expanded = g_expanded;

    const ikr::PlanResult plan = ikr::plan_item_knowledge(in);
    if (plan.status != ikr::PlanStatus::Expand) {
        if (plan.status == ikr::PlanStatus::Stock) return fallback_cap;
        const std::string reason =
            (plan.status == ikr::PlanStatus::Unqualified && !g_unqualified_why.empty()) ? g_unqualified_why : plan.reason;
        uint32_t refusal = KILN_LIMIT_REFUSAL_UNQUALIFIED;
        if (plan.status == ikr::PlanStatus::ExceedsMax) refusal = KILN_LIMIT_REFUSAL_EXCEEDS_MAX;
        else if (plan.status == ikr::PlanStatus::Overflow) refusal = KILN_LIMIT_REFUSAL_OVERFLOW;
        else if (plan.status == ikr::PlanStatus::Late) refusal = KILN_LIMIT_REFUSAL_BACKING_FAILED;
        if (why) *why = reason;
        if (!g_expanded) observe_rows(lim, game_rows, mod_add, mod_rows, refusal, reason, plan.status != ikr::PlanStatus::Foreign);
        KW("item knowledge room: %s; keeping %u-row cap", reason.c_str(), fallback_cap);
        return fallback_cap;
    }

    if (!lim || !lim->prepare || !lim->commit || !lim->cancel || !lim->observe) {
        const std::string reason = "kiln.internal.limits service unavailable";
        if (why) *why = reason;
        KW("item knowledge room: %s; keeping %u-row cap", reason.c_str(), fallback_cap);
        return fallback_cap;
    }

    const auto list = build_contributions(mod_rows, KILN_LIMIT_CONTRIB_CANDIDATE);
    KilnLimitPrepareRequest req{};
    req.size = sizeof req;
    req.owner = g_owner;
    req.key = ks(kKeyKnowledgeItems);
    req.scope = process_scope();
    req.stock_capacity = ikr::kStockItemRowCap;
    req.current_capacity = fallback_cap;
    req.floor_capacity = fallback_cap;
    req.max_capacity = plan.target_capacity;
    req.game_used = game_rows;
    req.requested_add = mod_add;
    req.contributions = list.data();
    req.contribution_count = list.size();
    req.phase = ks("boot_pack");

    KilnLimitPrepareReply reply{};
    reply.size = sizeof reply;
    const KilnResult prep_rc = lim->prepare(&req, &reply);
    if (prep_rc != KILN_OK || !reply.admitted || !reply.ticket || reply.proposed_capacity > plan.target_capacity ||
        reply.proposed_capacity < plan.demand) {
        const std::string reason =
            reply.reason[0] ? std::string(reply.reason) : "kiln.internal.limits refused knowledge.items expansion";
        if (reply.ticket) lim->cancel(g_owner, reply.ticket, KILN_LIMIT_REFUSAL_BACKING_FAILED, ks(reason));
        if (why) *why = reason;
        KW("item knowledge room: %s; keeping %u-row cap", reason.c_str(), fallback_cap);
        return fallback_cap;
    }

    ikr::PatchState staged{};
    if (plan.needs_patch) {
        const ikr::PatchOutcome po =
            ikr::apply_item_knowledge_growth(code, g_world_started.load(std::memory_order_acquire), &staged);
        if (po.status != ikr::PatchStatus::Installed) {
            const std::string reason = std::string("ItemKnowledgeMapInitSite patch failed at ") +
                                       (po.what ? po.what : "quests/ItemKnowledgeMapInitSite");
            const uint32_t code_ref = KILN_LIMIT_REFUSAL_BACKING_FAILED;
            lim->cancel(g_owner, reply.ticket, code_ref, ks(reason));
            if (why) *why = reason;
            if (po.status == ikr::PatchStatus::RollbackFailed) {
                KE("item knowledge room: %s and rollback failed", reason.c_str());
            } else {
                KW("item knowledge room: %s; keeping stock %u-row cap", reason.c_str(), ikr::kStockItemRowCap);
            }
            return ikr::kStockItemRowCap;
        }
    }

    KilnLimitCommit cm{};
    cm.size = sizeof cm;
    cm.flags = KILN_LIMIT_COMMIT_EXPANDED;
    cm.owner = g_owner;
    cm.ticket = reply.ticket;
    cm.actual_capacity = plan.target_capacity;
    cm.actual_game_used = game_rows;
    cm.actual_kiln_used = mod_add;
    cm.actual_reserved = KILN_LIMIT_KEEP_PREPARED;
    cm.phase = ks("boot_pack");
    if (lim->commit(&cm, nullptr) != KILN_OK) {
        const bool restored = !plan.needs_patch || ikr::restore_item_knowledge_growth(code, staged);
        const std::string reason = "could not commit knowledge.items";
        lim->cancel(g_owner, reply.ticket, KILN_LIMIT_REFUSAL_BACKING_FAILED, ks(reason));
        if (!g_expanded) observe_rows(lim, game_rows, mod_add, mod_rows, KILN_LIMIT_REFUSAL_BACKING_FAILED, reason, restored);
        if (why) *why = reason;
        KE("item knowledge room: %s; code restoration %s", reason.c_str(), restored ? "succeeded" : "failed");
        return fallback_cap;
    }

    if (plan.needs_patch) {
        g_patch = staged;
        g_expanded = true;
    }
    g_capacity = plan.target_capacity;
    KI("item knowledge room: enabled growth for the item knowledge constructor (%u game + %u mod = %llu rows, "
       "capacity %u, est +%llu B)",
       game_rows, mod_add, static_cast<unsigned long long>(plan.demand), g_capacity,
       static_cast<unsigned long long>(plan.estimated_extra_bytes));
    return g_capacity;
}

}  // namespace kiln::knowledge
