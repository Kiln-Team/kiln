// SPDX-License-Identifier: MIT
// gate: binder definitions (client difficulty slider step-list backing interface; portable header for boot_bridge/stage/tests)
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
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

// A client build that cannot get the room: every difficultyUi list holds at most the menu's own 32 steps (33.17's refusal).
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
    uint64_t max_steps = 0;  // the longest list of the 27 verified sliders, whoever wrote it
    std::vector<std::pair<std::string, uint64_t>> contributors;  // whose registry edits that list's steps are
    bool external_unknown = false;  // a slider's list could not be read
};

struct PlanOutcome {
    bool ok = false;
    uint64_t capacity = kStockMaxSteps;
    uint32_t refusal_code = 0;
    std::string why;
};

using ExpandFn = std::function<PlanOutcome(const PlanRequest&)>;

// Installed once on the main thread before the restart stage. Cleared at
// publication. The menu hook only uses the committed allocator, never this bridge.
inline ExpandFn& expander() {
    static ExpandFn fn;
    return fn;
}

inline bool qualified() { return static_cast<bool>(expander()); }

// Check the measured build at service ready. Defer all code reads, limits
// calls, storage and hook installation until an actual list exceeds 32.
void arm(const KilnApi* api, KilnOwner owner);

// Marks that the resources-ready pass has finished exposing resources to game readers.
// After this point, late callbacks cannot authorize a previously exposed long resource.
void mark_published();

}  // namespace kc::registry::difficulty_steps
