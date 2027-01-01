// SPDX-License-Identifier: MIT
// The game's room for materials, without the game: what one call of its MaterialPlaceTake left behind, and what is said
// about it (docs/re/vfx.md 5.1). Nothing here writes what it reads.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace ka::places {

// The material system and one of its materials. material_places.cpp compares every one of these with sigdb before it hooks.
// kiln-game-value: sigdb assets/material.textures, .tables, .places and .free. The tables' distance is fixed bytes of @assets/MaterialPlaceTake.place.
inline constexpr size_t kTextures = 0x130, kTables = 0x148, kTableBytes = 0x50, kPlaces = 0x168, kFree = 0x170;
// kiln-game-value: sigdb assets/material.state, .guid, .place, .type, .lists and .list_count.
inline constexpr size_t kState = 6, kGuid = 8, kPlace = 0x30, kType = 0x34, kLists = 0x78, kListCount = 0x80;
// kiln-game-value: sigdb assets/material.indexes, .array_count and .array_capacity.
inline constexpr size_t kIndexes = 0x20, kArrayCount = 8, kArrayCapacity = 0x10;
// kiln-game-value: sigdb assets/feedback.lists, .free, .pool and .peak.
inline constexpr size_t kFeedbackLists = 0x418, kFeedbackFree = 0x420, kFeedbackPool = 0x1030, kPoolPeak = 0x60;
static_assert(kPlaces == kTables + kIndexes && kFree == kPlaces + kArrayCount && kFeedbackFree == kFeedbackLists + kArrayCount);

inline constexpr uint8_t kNew = 0, kFailed = 4;  // states; 1 to 3 in between have their place and their lists
inline constexpr uint32_t kPbr = 1;
// A room is a material type's table (RenderEffectId, 0 to 10) or the texture feedback lists.
inline constexpr uint32_t kTypes = 11, kFeedback = kTypes, kRooms = kTypes + 1;

using Guid = std::array<uint8_t, 16>;

template <class T>
T get(const uint8_t* at) {
    T out;
    std::memcpy(&out, at, sizeof out);
    return out;
}

struct Room {
    uint64_t used = 0, capacity = 0;  // capacity 0: not looked at
    uint64_t peak = 0;                // the most at once until now, where the game keeps it
};

struct Look {
    bool odd = false;      // these are not the fields Kiln knows: say nothing any more
    uint32_t type = 0;     // 0: the material still waits for its data
    bool refused = false;  // no place: its models are not drawn
    bool blurry = false;   // a place, but a feedback list is missing: textures stay at their smallest levels
    Room places, lists;
};

// Right after the call, on its thread, for a material that was new before it.
inline Look look(const uint8_t* system, const uint8_t* material) {
    Look out;
    const uint8_t state = material[kState];
    const uint32_t type = material[kType];
    if (state == kNew || !type) return out;  // waits for its data, or has the wrong kind: no place was asked for
    const auto room = [&](const uint8_t* array, Room& r) {
        const auto free = get<uint64_t>(array + kArrayCount), capacity = get<uint64_t>(array + kArrayCapacity);
        if (!capacity || capacity > 0xffff || free > capacity) return false;
        r = {capacity - free, capacity, 0};
        return true;
    };
    const auto* textures = get<const uint8_t*>(system + kTextures);
    if (state > kFailed || type >= kTypes || !textures || !room(system + kPlaces + type * kTableBytes, out.places) ||
        !room(textures + kFeedbackLists, out.lists)) {
        out.odd = true;
        return out;
    }
    // The lists' own count: distant trees, ground, building materials and decals take some between two materials.
    out.lists.peak = get<uint64_t>(textures + kFeedbackPool + kPoolPeak);
    if (out.lists.peak > 0xffff) {
        out.odd = true;
        return out;
    }
    out.type = type;
    const auto place = get<uint32_t>(material + kPlace);
    if (!place) {  // only a full table leaves a typed material without one
        out.refused = state == kFailed && out.places.used == out.places.capacity;
        out.odd = !out.refused;
        return out;
    }
    if (place > out.places.capacity) out.odd = true;
    if (state == kFailed || out.odd) return out;
    const auto count = get<uint64_t>(material + kListCount);
    const auto* lists = get<const uint8_t*>(material + kLists);
    if (count > out.lists.capacity || (count && !lists)) {
        out.odd = true;
        return out;
    }
    for (uint64_t i = 0; i < count && !out.blurry; ++i) out.blurry = !get<uint32_t>(lists + i * 4);
    return out;
}

inline const char* room_name(uint32_t room) {
    constexpr const char* names[kRooms] = {"Billboard materials", "PBR materials", "terrain materials", "building materials",
                                           "roof materials", "gizmo materials", "grid materials", "effect grid materials",
                                           "transparent materials", "terraforming cursor materials", "sky materials",
                                           "texture feedback lists"};
    return room < kRooms ? names[room] : "materials";
}

// What the player is told about one room: first who is hit, later who else is.
struct Notice {
    uint32_t room = 0;
    uint64_t capacity = 0;
    bool first = true;
    std::vector<std::string> mods;  // the mods named for the first time
    bool others = false;            // and models nobody can name a mod for

    bool textures() const { return room == kFeedback; }

    std::string line() const {
        std::string who;
        for (const auto& mod : mods) who += (who.empty() ? "" : ", ") + mod;
        if (others) who += (who.empty() ? "" : ", and ") + std::string("models of the game or of a mod that changes the game's files");
        char text[192];
        if (first)
            std::snprintf(text, sizeof text, "materials: the game's room for %llu %s is full, so some %s",
                          static_cast<unsigned long long>(capacity), room_name(room),
                          textures() ? "textures stay blurry" : "models are not drawn");
        else
            std::snprintf(text, sizeof text, "materials: the game's room for %s is still too small", room_name(room));
        return text + (who.empty() ? std::string() : (first ? ". Hit: " : ". Also hit: ") + who);
    }
    // For Kiln.Ui (kiln_assets_internal.h material_notice).
    std::string wire() const {
        std::string out = textures() ? "textures" : "models";
        out += first ? "\nfirst\n" : "\nmore\n";
        out += others ? "others" : "";
        for (const auto& mod : mods) out += "\n" + mod;
        return out;
    }
};

// What was refused in this session. One thread.
class Ledger {
public:
    static constexpr uint64_t kGather = 2000;   // the first notice waits this long for the others of the same moment
    static constexpr uint64_t kAgain = 60'000;  // later mods of a room come together, at most once a minute
    static constexpr size_t kMost = 1 << 14;    // refused materials remembered in a room

    // True when this material is refused for the first time in this room.
    bool fresh(uint32_t room, const Guid& material) {
        auto& r = rooms_.at(room);
        return r.seen.size() < kMost && r.seen.insert(material).second;
    }
    uint64_t refused(uint32_t room) const { return rooms_.at(room).seen.size(); }

    void hit(uint32_t room, uint64_t capacity, const std::set<std::string>& mods, bool others, uint64_t now_ms) {
        auto& r = rooms_.at(room);
        r.capacity = capacity;
        bool news = !r.said && !r.waits;
        for (const auto& mod : mods)
            if (r.named.insert(mod).second) r.next.push_back(mod), news = true;
        if (others && !r.others) r.others = r.next_others = news = true;
        if (!news || r.waits) return;
        r.waits = true;
        r.due = r.said ? std::max(now_ms + kGather, r.last + kAgain) : now_ms + kGather;
    }

    std::vector<Notice> due(uint64_t now_ms) {
        std::vector<Notice> out;
        for (uint32_t i = 0; i < kRooms; ++i) {
            auto& r = rooms_[i];
            if (!r.waits || now_ms < r.due) continue;
            out.push_back({i, r.capacity, !r.said, std::exchange(r.next, {}), std::exchange(r.next_others, false)});
            r.said = true, r.waits = false, r.last = now_ms;
        }
        return out;
    }
    bool waits() const {
        return std::any_of(rooms_.begin(), rooms_.end(), [](const auto& r) { return r.waits; });
    }

private:
    struct State {
        std::set<Guid> seen;
        std::set<std::string> named;
        std::vector<std::string> next;
        bool others = false, next_others = false, said = false, waits = false;
        uint64_t capacity = 0, due = 0, last = 0;
    };
    std::array<State, kRooms> rooms_{};
};

}  // namespace ka::places
