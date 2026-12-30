// SPDX-License-Identifier: MIT
// gate: binder definitions (client difficulty slider step-list backing interface; portable header for boot_bridge/stage/tests)
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ir.h"
#include "kiln_api.h"

namespace kc::registry::difficulty_steps {

inline constexpr size_t kStockMaxSteps = 32;
inline constexpr size_t kCandidateMaxSteps = 4096;

// The 27 difficultyUi sliders whose exact call sites, copy/assign/destroy paths, presets and widgets were
// statically verified across all 7 client builds (PROOF-menus.md). durability and worldRefreshTime have no
// located reader and keep maxItems == 32 permanently.
inline constexpr std::array<std::string_view, 27> kVerifiedFields = {
    "bodyHeat",
    "bossDamage",
    "bossHealth",
    "combatXp",
    "dayTime",
    "dropAmount",
    "enemyAttackFrequency",
    "enemyDamage",
    "enemyHealth",
    "enemyPerceptionRange",
    "enemyStamina",
    "flameLevelFogRemoval",
    "foodDuration",
    "miningDamage",
    "miningXp",
    "nightTime",
    "perkUpgradeRecyclingFactor",
    "plantGrowTime",
    "playerDivingTime",
    "playerHealth",
    "playerMana",
    "playerStamina",
    "productionTime",
    "questXp",
    "shroudTime",
    "starvingTime",
    "weaponUpgradeCost",
};

inline bool is_verified_field(std::string_view field) noexcept {
    return std::binary_search(kVerifiedFields.begin(), kVerifiedFields.end(), field);
}

inline bool is_untraced_field(std::string_view field) noexcept {
    return field == "durability" || field == "worldRefreshTime";
}

// Clamps every difficultyUi list field in `schema` to the stock 32-step ceiling (used on unqualified builds,
// servers, and failure replay so 33.17's refusal applies without touching unrelated registries).
inline void clamp_to_stock(Schema* schema) {
    if (!schema) return;
    const auto it = schema->registries.find("difficultyUi");
    if (it == schema->registries.end()) return;
    for (auto& [name, spec] : it->second.fields) {
        (void)name;
        if (spec.type == FieldType::List && (!spec.max_items || spec.max_items > kStockMaxSteps))
            spec.max_items = kStockMaxSteps;
    }
}

struct PlanRequest {
    uint64_t max_steps = 0;  // largest effective list length across the 27 verified sliders (once per winner)
    std::vector<std::pair<std::string, uint64_t>> contributors;  // winning mod -> max step count contributed
    bool external_unknown = false;  // true if an external override on another slider could not be counted
};

struct PlanOutcome {
    bool ok = false;
    uint64_t capacity = kStockMaxSteps;
    uint32_t refusal_code = 0;
    std::string why;
};

using ExpandFn = std::function<PlanOutcome(const PlanRequest&)>;

namespace detail {
struct HookState {
    std::mutex mu;
    bool qualified = false;
    ExpandFn expand;
};
inline HookState& hook_state() {
    static auto* s = new HookState;
    return *s;
}
}  // namespace detail

// Set by difficulty_steps.cpp when the running client image qualifies (and by host tests).
inline void set_runtime(bool is_qualified, ExpandFn fn) {
    auto& st = detail::hook_state();
    std::lock_guard lk(st.mu);
    st.qualified = is_qualified;
    st.expand = std::move(fn);
}

inline bool qualified() {
    auto& st = detail::hook_state();
    std::lock_guard lk(st.mu);
    return st.qualified;
}

inline ExpandFn expander() {
    auto& st = detail::hook_state();
    std::lock_guard lk(st.mu);
    return st.expand;
}

// Qualifies the running client image at service ready (before resources-ready). Installs ZERO hooks and
// allocates ZERO bytes: backing and entry interception are staged only if composed sliders exceed 32 steps.
void arm(const KilnApi* api, KilnOwner owner);

// Marks that the resources-ready pass has finished exposing resources to game readers.
// After this point, late callbacks cannot authorize a previously exposed long resource.
void mark_published();

}  // namespace kc::registry::difficulty_steps
