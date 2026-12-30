// SPDX-License-Identifier: MIT
// gate: exempt kiln record (pure live knowledge-map warning thresholds, mod attribution and message formatting; touches no game memory)
// One warning per severity per world, based on occupied keys in the live maps.
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace kiln::knowledge_pressure {

inline constexpr uint32_t kWorldReserved = 6050u;
inline constexpr uint32_t kPlayerReserved = 11000u;
inline constexpr uint32_t kWarnPercent = 85u;
inline constexpr uint32_t kWorldWarnThreshold = (kWorldReserved * kWarnPercent + 99u) / 100u;    // 5,143 (85%)
inline constexpr uint32_t kPlayerWarnThreshold = (kPlayerReserved * kWarnPercent + 99u) / 100u;  // 9,350 (85%)
inline constexpr size_t kMaxTopMods = 5u;

enum class Level : uint8_t {
    Ok = 0,
    Near = 1,
    Full = 2,
};

inline constexpr Level classify(uint32_t live_count, uint32_t capacity, uint32_t warn_threshold) noexcept {
    if (live_count >= capacity) return Level::Full;
    if (live_count >= warn_threshold) return Level::Near;
    return Level::Ok;
}

// Only successfully published definitions with a known owner. An ID can exist in just one scope.
struct Owners {
    std::unordered_map<uint32_t, std::string> world, player;

    void add(uint32_t id, const std::string& name, bool in_world, bool in_player) {
        const auto colon = name.find(':');
        if (!id || !colon || colon == std::string::npos) return;
        const auto mod = name.substr(0, colon);
        if (in_world) world.emplace(id, mod);
        if (in_player) player.emplace(id, mod);
    }
};

struct ModShare {
    std::string mod;
    uint32_t count = 0;
};

struct Attribution {
    std::vector<ModShare> top;
    uint32_t mod_total = 0;
    uint32_t other_total = 0;
    size_t omitted_mods = 0;
};

inline Attribution attribute_live_ids(const std::vector<uint32_t>& live_ids,
                                      const std::unordered_map<uint32_t, std::string>& owners,
                                      size_t max_mods = kMaxTopMods) {
    Attribution out{};
    std::unordered_map<std::string, uint32_t> counts;
    for (const uint32_t id : live_ids) {
        const auto it = owners.find(id);
        if (it != owners.end() && !it->second.empty()) {
            ++counts[it->second];
            ++out.mod_total;
        } else {
            ++out.other_total;
        }
    }
    std::vector<ModShare> all;
    all.reserve(counts.size());
    for (auto& [mod, count] : counts) all.push_back({mod, count});
    std::sort(all.begin(), all.end(), [](const ModShare& a, const ModShare& b) {
        return a.count != b.count ? a.count > b.count : a.mod < b.mod;
    });
    if (all.size() > max_mods) {
        out.omitted_mods = all.size() - max_mods;
        all.resize(max_mods);
    }
    out.top = std::move(all);
    return out;
}

inline std::string format_warning(bool is_world, uint32_t player_slot_1based, uint32_t live_count, uint32_t capacity,
                                  Level level, const Attribution& attr) {
    const uint64_t pct = capacity ? (uint64_t{live_count} * 100u) / capacity : 0u;
    std::string msg = is_world ? "live world knowledge map "
                               : ("live player knowledge map (slot " + std::to_string(player_slot_1based) + ") ");
    msg += level == Level::Full ? "reached capacity at " : "is near capacity at ";
    msg += std::to_string(live_count) + " / " + std::to_string(capacity) + " entries (" + std::to_string(pct) + "%)";

    if (!attr.top.empty()) {
        msg += ". Largest identified contributors include ";
        for (size_t i = 0; i < attr.top.size(); ++i) {
            if (i) msg += ", ";
            msg += attr.top[i].mod + " (" + std::to_string(attr.top[i].count) + ")";
        }
        if (attr.omitted_mods > 0) msg += ", and " + std::to_string(attr.omitted_mods) + " more";
        msg += " (unattributed " + std::to_string(attr.other_total) + ")";
    } else if (attr.other_total > 0) {
        msg += ". Entries without a known mod (" + std::to_string(attr.other_total) + ")";
    }
    return msg;
}

struct Tracker {
    Level warned = Level::Ok;
    void reset() noexcept { warned = Level::Ok; }

    // Compare the world with the fullest valid player. A dip, leave or slot change cannot re-arm a warning.
    Level next(uint32_t world, uint32_t player) noexcept {
        const Level level = std::max(classify(world, kWorldReserved, kWorldWarnThreshold),
                                     classify(player, kPlayerReserved, kPlayerWarnThreshold));
        if (level <= warned) return Level::Ok;
        warned = level;
        return level;
    }
};

}  // namespace kiln::knowledge_pressure
