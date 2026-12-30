// SPDX-License-Identifier: MIT
// gate: binder definitions (ItemKnowledgeDatabase+0x40 allowGrow planning and PatchGroup code patching for LIMITS.md row 127 knowledge.items)
// gate: raw-function ItemKnowledgeMapInitSite instruction site (read/patched via kiln::limits_util::PatchGroup; never invoked as a function)
// Pure portable logic for LIMITS.md row 127 (knowledge.items):
//  - ItemKnowledgeDatabase+0x40 is constructed with request 5,000 (16,384 buckets) and allowGrow=0 (xor r9d, r9d).
//  - When total ItemKnowledgeResource rows fit 5,000, Kiln writes zero bytes, touches no hooks, and uses zero extra memory.
//  - When mods push total rows past 5,000 (up to kMaxItemRowCap = 16,384), flipping allowGrow from 0 (45 33 C9) to 1
//    (41 B1 01) before world creation makes ItemKnowledgeMapCreate store the long-lived ItemKnowledgeDatabase allocator
//    and raise the half-load threshold from 5,000 to 8,192 (0 extra bytes up to 8,192 rows) and rehash natively to
//    65,536 buckets (+251,904 B) past 8,192 rows.
// Zero Windows headers, zero hardcoded build addresses; runs directly in host tests under ASan/UBSan.
#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

#include "kiln_api.h"
#include "services/kiln_limits_util.hpp"

namespace kiln::item_knowledge_room {

// kiln-game-value: sigdb quests/item_knowledge.init_req (verified against live build before patching)
inline constexpr uint32_t kStockItemRowCap = 5000u;
// not a game value: half-load threshold of stock 16,384 buckets once allowGrow=1 is enabled
inline constexpr uint32_t kInitialGrowThreshold = 8192u;
// not a game value: expanded row cap matching kAutoPlayerCap and limits.def row 127 max_value
inline constexpr uint32_t kMaxItemRowCap = 16384u;
// not a game value: 2 * next_pow2(5000) physical buckets allocated by stock ItemKnowledgeMapCreate
inline constexpr uint64_t kStockBuckets = 16384u;
// not a game value: 4x engine rehash target below 0x20000 buckets
inline constexpr uint64_t kFirstRehashBuckets = 65536u;
// not a game value: (65536 - 16384) * (4 key + 1 val + 1/8 bit) bytes added only past 8,192 rows
inline constexpr uint64_t kFirstRehashExtraBytes = 251904u;

// kiln-game-value: sigdb quests/ItemKnowledgeMapInitSite stock xor r9d,r9d (allowGrow=0)
inline constexpr uint8_t kXorR9dR9d[3] = {0x45u, 0x33u, 0xC9u};
// not a game value: x86-64 mov r9b, 1 (allowGrow=1)
inline constexpr uint8_t kMovR9b1[3] = {0x41u, 0xB1u, 0x01u};
// kiln-game-value: sigdb quests/ItemKnowledgeMapInitSite lea rcx,[rdi+0x40]; mov r8d,imm32
inline constexpr uint8_t kInitMiddle[6] = {0x48u, 0x8Du, 0x4Fu, 0x40u, 0x41u, 0xB8u};
// kiln-game-value: sigdb quests/ItemKnowledgeMapInitSite mov edx,[rax]; mov [rdi+0x10],edx; mov rdx,[rdi]; call rel32
inline constexpr uint8_t kInitTail[9] = {0x8Bu, 0x10u, 0x89u, 0x57u, 0x10u, 0x48u, 0x8Bu, 0x17u, 0xE8u};
// not a game value: total length of the verified ItemKnowledgeMapInitSite instruction sequence
inline constexpr size_t kInitSiteLength = 26u;
// kiln-game-value: sigdb @quests/ItemKnowledgeMapCreate.grow at +338 on all 13 qualified images.
inline constexpr size_t kGrowOffset = 338;
// kiln-game-value: sigdb @quests/ItemKnowledgeMapCreate.grow
inline constexpr uint8_t kGrowBranch[] = {0x45,0x84,0xff,0x74,0x0a,0xd1,0xed,0x89,0x6f,0x50,0x48,0x89,0x37,0xeb,0x04,0x44,0x89,0x77,0x50};

struct PlanInput {
    uint32_t game_rows = 0;
    uint32_t mod_add = 0;
    uint32_t current_capacity = kStockItemRowCap;
    bool qualified = false;
    bool foreign = false;
    bool already_started = false;
    bool already_expanded = false;
};

enum class PlanStatus : uint8_t {
    Stock = 0,       // fits <= 5,000 (or already-committed expanded capacity): zero patches, zero extra bytes
    Expand = 1,      // enable allowGrow=1 (or raise committed accounting from 8,192 to 16,384)
    Unqualified = 2, // build lacks qualified quests.item_knowledge symbols/constants
    Foreign = 3,     // live ItemKnowledgeMapInitSite bytes already modified by another loader
    Late = 4,        // world creation already started before expansion was requested
    ExceedsMax = 5,  // requested total exceeds kMaxItemRowCap (16,384)
    Overflow = 6,
};

struct PlanResult {
    PlanStatus status = PlanStatus::Stock;
    uint64_t demand = 0;
    uint32_t target_capacity = kStockItemRowCap;
    uint64_t buckets = kStockBuckets;
    uint64_t estimated_extra_bytes = 0;
    bool needs_patch = false;
    std::string reason;
};

inline PlanResult plan_item_knowledge(const PlanInput& in) {
    PlanResult out{};
    uint64_t demand = 0;
    if (!kiln::limits_util::checked_add(in.game_rows, in.mod_add, &demand)) {
        out.status = PlanStatus::Overflow;
        out.reason = "item knowledge row count arithmetic overflow";
        return out;
    }
    out.demand = demand;
    const uint32_t baseline =
        in.already_expanded ? std::max(in.current_capacity, kStockItemRowCap) : kStockItemRowCap;
    out.target_capacity = baseline;

    if (demand <= baseline) {
        out.status = PlanStatus::Stock;
        out.reason = in.already_expanded ? "fits already-expanded item knowledge capacity"
                                         : "fits stock 5,000-row item knowledge table";
        return out;
    }
    if (demand > kMaxItemRowCap) {
        out.status = PlanStatus::ExceedsMax;
        out.reason = "requested " + std::to_string(demand) + " item knowledge rows exceeds maximum " +
                     std::to_string(kMaxItemRowCap);
        return out;
    }
    if (!in.qualified) {
        out.status = PlanStatus::Unqualified;
        out.reason = "feature quests.item_knowledge is not qualified on this build";
        return out;
    }
    if (!in.already_expanded && in.already_started) {
        out.status = PlanStatus::Late;
        out.reason = "a world has already started and its item table may already exist";
        return out;
    }
    if (!in.already_expanded && in.foreign) {
        out.status = PlanStatus::Foreign;
        out.reason = "ItemKnowledgeMapInitSite bytes differ from stock (another loader modified the site)";
        return out;
    }

    kiln::limits_util::SizePolicy pol{};
    pol.stock = kStockItemRowCap;
    pol.current = baseline;
    pol.floor = baseline;
    pol.max_representable = kMaxItemRowCap;
    pol.changed = true;

    kiln::limits_util::HashMapRule rule{};
    rule.load_num = 1;
    rule.load_den = 2;
    rule.request_is_half_buckets = true;

    const auto hr = kiln::limits_util::compute_hash_size(demand, 0, pol, rule);
    if (hr.status != kiln::limits_util::SizeStatus::Ok) {
        out.status = hr.status == kiln::limits_util::SizeStatus::Overflow ? PlanStatus::Overflow : PlanStatus::ExceedsMax;
        out.reason = "could not size item knowledge table for " + std::to_string(demand) + " rows";
        return out;
    }

    out.status = PlanStatus::Expand;
    // The flag keeps the initial bucket count. Only an insert above half load triggers the 4x rehash.
    out.target_capacity = demand <= kInitialGrowThreshold ? kInitialGrowThreshold : kMaxItemRowCap;
    out.buckets = demand <= kInitialGrowThreshold ? kStockBuckets : kFirstRehashBuckets;
    out.estimated_extra_bytes = demand > kInitialGrowThreshold ? kFirstRehashExtraBytes : 0u;
    out.needs_patch = !in.already_expanded;
    out.reason = "expand item knowledge capacity to " + std::to_string(out.target_capacity) + " for " +
                 std::to_string(demand) + " rows";
    return out;
}

class Code : public kiln::limits_util::PatchTarget {
public:
    virtual bool symbol(const char* name, uintptr_t* address) = 0;
    virtual bool constant(const char* name, int64_t* value) = 0;

protected:
    ~Code() = default;
};

struct ProbeResult {
    bool resolved = false;
    bool foreign_req = false;
    bool foreign_grow = false;
    bool already_patched = false;
    uintptr_t site_addr = 0;
    const char* what = nullptr;
    bool stock() const noexcept { return resolved && !foreign_req && !foreign_grow; }
};

inline ProbeResult probe_item_knowledge_code(Code& code) {
    ProbeResult out{};
    int64_t init_req = 0;
    if (!code.constant("quests/item_knowledge.init_req", &init_req) ||
        init_req != static_cast<int64_t>(kStockItemRowCap)) {
        out.what = "quests/item_knowledge.init_req";
        return out;
    }
    uintptr_t site = 0, ctor = 0;
    if (!code.symbol("quests/ItemKnowledgeMapInitSite", &site) || !site) {
        out.what = "quests/ItemKnowledgeMapInitSite";
        return out;
    }
    if (!code.symbol("quests/ItemKnowledgeMapCreate", &ctor) || !ctor) {
        out.what = "quests/ItemKnowledgeMapCreate";
        return out;
    }
    uint8_t bytes[kInitSiteLength]{};
    if (!code.read_bytes(site, bytes, sizeof bytes)) {
        out.what = "quests/ItemKnowledgeMapInitSite";
        return out;
    }
    // Verify structural bytes: lea rcx,[rdi+0x40]; mov r8d,imm32; mov edx,[rax]; mov [rdi+0x10],edx; mov rdx,[rdi]; call ctor.
    if (std::memcmp(bytes + 3, kInitMiddle, sizeof kInitMiddle) != 0 ||
        std::memcmp(bytes + 13, kInitTail, sizeof kInitTail) != 0) {
        out.what = "quests/ItemKnowledgeMapInitSite";
        return out;
    }
    int32_t rel32 = 0;
    std::memcpy(&rel32, bytes + 22, 4);
    const uintptr_t target = static_cast<uintptr_t>(static_cast<int64_t>(site + kInitSiteLength) + static_cast<int64_t>(rel32));
    uint8_t grow[sizeof kGrowBranch]{};
    if (target != ctor || !code.read_bytes(ctor + kGrowOffset, grow, sizeof grow) ||
        std::memcmp(grow, kGrowBranch, sizeof grow) != 0) {
        out.what = "quests/ItemKnowledgeMapCreate";
        return out;
    }

    uint32_t live_req = 0;
    std::memcpy(&live_req, bytes + 9, 4);
    out.foreign_req = (live_req != kStockItemRowCap);
    out.already_patched = (std::memcmp(bytes, kMovR9b1, sizeof kMovR9b1) == 0);
    out.foreign_grow = (std::memcmp(bytes, kXorR9dR9d, sizeof kXorR9dR9d) != 0);
    out.site_addr = site;
    out.resolved = true;
    return out;
}

enum class PatchStatus : uint8_t {
    Installed = 0,
    Late = 1,
    Differs = 2,
    Foreign = 3,
    WriteFailed = 4,
    RollbackFailed = 5,
};

struct PatchOutcome {
    PatchStatus status = PatchStatus::Installed;
    const char* what = nullptr;
};

struct PatchState {
    kiln::limits_util::PatchSite site{};
    KilnHandle handle = 0;
    bool installed = false;
};

inline PatchOutcome apply_item_knowledge_growth(Code& code, bool already_started, PatchState* out_state) {
    if (already_started) return {PatchStatus::Late, "world_started"};
    const ProbeResult probe = probe_item_knowledge_code(code);
    if (!probe.resolved) return {PatchStatus::Differs, probe.what ? probe.what : "quests/ItemKnowledgeMapInitSite"};
    if (probe.foreign_req) return {PatchStatus::Foreign, "quests/ItemKnowledgeMapInitSite.req"};
    if (probe.foreign_grow) return {PatchStatus::Foreign, "quests/ItemKnowledgeMapInitSite.grow"};

    const auto site = kiln::limits_util::PatchSite::bytes("quests/ItemKnowledgeMapInitSite.grow", probe.site_addr,
                                                          kXorR9dR9d, kMovR9b1, sizeof kXorR9dR9d);
    KilnHandle handle = 0;
    const auto res = kiln::limits_util::PatchGroup::apply(code, &site, 1, &handle, already_started);
    switch (res.status) {
        case kiln::limits_util::PatchStatus::Installed:
            if (out_state) {
                out_state->site = site;
                out_state->handle = handle;
                out_state->installed = true;
            }
            return {PatchStatus::Installed, nullptr};
        case kiln::limits_util::PatchStatus::Late:
            return {PatchStatus::Late, res.site_name};
        case kiln::limits_util::PatchStatus::InvalidSite:
        case kiln::limits_util::PatchStatus::ReadFailed:
            return {PatchStatus::Differs, res.site_name};
        case kiln::limits_util::PatchStatus::ForeignOrDiffers:
            return {PatchStatus::Foreign, res.site_name};
        case kiln::limits_util::PatchStatus::WriteFailed:
            return {PatchStatus::WriteFailed, res.site_name};
        case kiln::limits_util::PatchStatus::RollbackFailed:
            return {PatchStatus::RollbackFailed, res.site_name};
    }
    return {PatchStatus::WriteFailed, res.site_name};
}

inline bool restore_item_knowledge_growth(Code& code, PatchState& state) {
    if (!state.installed) return true;
    const bool ok = kiln::limits_util::PatchGroup::restore(code, &state.site, 1, &state.handle);
    if (ok) state.installed = false;
    return ok;
}

}  // namespace kiln::item_knowledge_room
