// SPDX-License-Identifier: MIT
// gate: exempt kiln record (pure live knowledge-map warning thresholds, mod attribution and message formatting; touches no game memory)
// Live-count pressure tracking for Enshrouded's runtime world and player knowledge maps (6,050 world / 11,000 player):
//  - Static GameKnowledgeResource definition counts do not fill the runtime maps; only entries actually unlocked in a
//    loaded world or player block occupy slots (e.g. a modded start with 5,950/11,077 static definitions held 1,211
//    live world entries at first update).
//  - Warns once per world/player when live entries reach 85% of the game's map reservation (5,143 / 6,050 world;
//    9,350 / 11,000 player) and escalates once if full capacity is reached, naming the mods contributing the most
//    live entries. Never refuses anything.
// Zero Windows headers; runs directly in host tests under ASan/UBSan.
#pragma once
#include <algorithm>
#include <array>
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
inline constexpr size_t kMaxPlayers = 64u;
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
    msg += level == Level::Full ? "reached capacity: " : "is near capacity: ";
    msg += std::to_string(live_count) + " / " + std::to_string(capacity) + " entries (" + std::to_string(pct) + "%)";

    if (!attr.top.empty()) {
        msg += "; mods bringing most live entries: ";
        for (size_t i = 0; i < attr.top.size(); ++i) {
            if (i) msg += ", ";
            msg += attr.top[i].mod + " (" + std::to_string(attr.top[i].count) + ")";
        }
        if (attr.omitted_mods > 0) msg += ", and " + std::to_string(attr.omitted_mods) + " more";
        msg += " (game/other: " + std::to_string(attr.other_total) + ")";
    } else if (attr.other_total > 0) {
        msg += "; no mod entries active (game/other: " + std::to_string(attr.other_total) + ")";
    }
    return msg;
}

struct Tracker {
    Level world_warned = Level::Ok;
    std::array<Level, kMaxPlayers> player_warned{};

    void reset() noexcept {
        world_warned = Level::Ok;
        player_warned.fill(Level::Ok);
    }

    void note_player_gone(uint32_t slot_index) noexcept {
        if (slot_index < kMaxPlayers) player_warned[slot_index] = Level::Ok;
    }

    bool should_warn_world(uint32_t live_count, Level* out_level = nullptr) noexcept {
        const Level lvl = classify(live_count, kWorldReserved, kWorldWarnThreshold);
        if (lvl == Level::Ok) {
            world_warned = Level::Ok;
            return false;
        }
        if (static_cast<uint8_t>(lvl) <= static_cast<uint8_t>(world_warned)) return false;
        world_warned = lvl;
        if (out_level) *out_level = lvl;
        return true;
    }

    bool should_warn_player(uint32_t slot_index, uint32_t live_count, Level* out_level = nullptr) noexcept {
        if (slot_index >= kMaxPlayers) return false;
        const Level lvl = classify(live_count, kPlayerReserved, kPlayerWarnThreshold);
        if (lvl == Level::Ok) {
            player_warned[slot_index] = Level::Ok;
            return false;
        }
        if (static_cast<uint8_t>(lvl) <= static_cast<uint8_t>(player_warned[slot_index])) return false;
        player_warned[slot_index] = lvl;
        if (out_level) *out_level = lvl;
        return true;
    }
};

}  // namespace kiln::knowledge_pressure
