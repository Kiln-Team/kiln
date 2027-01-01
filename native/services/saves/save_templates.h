// SPDX-License-Identifier: MIT
// gate: binder saves (how many different templates a container of the world save holds, and where a group of things goes; save_templates.cpp installs it)
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>

// More than 8,192 different templates standing in one world (saves.many_templates; docs/re/saves.md "Different templates in one save").
// A save gives every template it meets a number. The map of those numbers has room for 8,192 and cannot grow: with one more the game
// reads address 0 and ends before it opens the world file. The file itself has room: up to 16 containers, each with a table of its
// own, and the game's loader takes at most 8,192 in one of them. So the map may grow (let_grow), and no container gets more than the
// loader takes (choose). What is written is the game's own format, byte for byte as the game would write such containers, and the
// game reads it without Kiln.
//
// Memory and function pointers in, no Kiln API: tests/save_templates_test.cpp runs it against a small save.
namespace ksaves::templates {

template <class T>
T load(const uint8_t* p, size_t at) {
    T v;
    std::memcpy(&v, p + at, sizeof v);
    return v;
}
template <class T>
void store(uint8_t* p, size_t at, T v) {
    std::memcpy(p + at, &v, sizeof v);
}

// kiln-game-value: kept: the game multiplies a group's place by 5 and 8, part of the pattern of saves/ContainerChoice
inline constexpr size_t kGroupSize = 0x28;
// kiln-game-value: kept: the game shifts a family by 4, part of the pattern of @saves/LayOutContainers.family
inline constexpr size_t kFamilySize = 0x10;
// kiln-game-value: not a game value: as many numbers as a u16 has
inline constexpr size_t kNumbers = 0x10000;

// Where things are on the running build (sigdb saves.many_templates_layout). The map's first word is the allocator it may grow with.
struct Layout {
    uint32_t tables_map = 0, tables_guids = 0;      // the save's tables: its map, and the count of its list of GUIDs
    uint32_t room = 0;                              // what the game makes that map for
    uint32_t map_limit = 0, map_count = 0, map_keys_allocator = 0, map_values_allocator = 0;
    uint32_t families = 0, family_first = 0, family_groups = 0;
    uint32_t groups = 0, groups_count = 0, groups_cap = 0, groups_grow = 0;
    uint32_t group_bytes = 0, group_records = 0, group_count = 0;
    uint32_t record_number = 0, record_size = 0;    // the number + 1, 0 for a thing without a template
    uint32_t container_used = 0, container_slots = 0, container_numbers = 0, container_count = 0;
    uint32_t templates = 0;                         // what the game's loader takes in one container

    bool valid() const {
        return tables_map && room && templates && templates < kNumbers && families && families <= 0x40 && map_count != map_limit &&
               map_keys_allocator && map_values_allocator && groups && groups_grow && record_size >= record_number + sizeof(uint16_t) &&
               group_bytes + sizeof(uint32_t) <= kGroupSize && group_records + sizeof(uint64_t) <= kGroupSize &&
               group_count + sizeof(uint64_t) <= kGroupSize && groups >= family_groups + families * kFamilySize;
    }
};

// Before the game grows a map of GUIDs: one that is full. True: it is the map of a save's numbers, which the game made without an
// allocator to grow with, and now has the one its keys and values came from, as the game gives the maps it lets grow. Nothing else
// is touched, and no other map: the client shares this code between all its maps of this kind.
inline bool let_grow(const Layout& l, uint8_t* map) {
    if (!map || load<uint64_t>(map, 0)) return false;
    const auto limit = load<uint32_t>(map, l.map_limit), count = load<uint32_t>(map, l.map_count);
    if (limit != l.room || count != limit) return false;
    const auto keys = load<uint64_t>(map, l.map_keys_allocator), values = load<uint64_t>(map, l.map_values_allocator);
    if (!keys || keys != values) return false;
    if (load<uint64_t>(map - l.tables_map, l.tables_guids) != count) return false;  // the save's list of GUIDs, one for each number
    store<uint64_t>(map, 0, keys);
    return true;
}

// How many templates the save with this map has by now. The list of GUIDs beside the map has one for each number.
// Fewer than the map had when it grew, or more than there are numbers: not the save's any more, so what is known stays.
inline uint32_t counted(const Layout& l, const uint8_t* map, uint32_t known) {
    const auto n = load<uint64_t>(map - l.tables_map, l.tables_guids);
    return n > known && n < kNumbers ? static_cast<uint32_t>(n) : known;
}

// What the last written saves needed, by the number of the save: written on the game's save thread, read when Kiln.Saves hears
// of the write, which may be after the next save began.
class Needed {
public:
    void put(uint64_t save, uint32_t count) {
        std::lock_guard lk(mu_);
        last_[at_++ % last_.size()] = {save, count};
    }
    bool get(uint64_t save, uint32_t* count) const {
        std::lock_guard lk(mu_);
        for (size_t i = 1; save && i <= last_.size(); ++i) {  // the newest first: a retry has its save's number
            const auto& r = last_[(at_ + last_.size() - i) % last_.size()];
            if (r.save != save) continue;
            *count = r.count;
            return true;
        }
        return false;
    }

private:
    struct Row {
        uint64_t save = 0;
        uint32_t count = 0;
    };
    mutable std::mutex mu_;
    std::array<Row, 4> last_{};
    size_t at_ = 0;
};

enum class Choice : uint8_t {
    Game,  // the game's own choice stands
    Next,  // a new container
    None,  // no container can take it: the save has to fail, as it does when the game runs out of containers
};
struct Placed {
    Choice choice = Choice::Game;
    uint8_t* group = nullptr;  // where the group is now: the list may have moved
    uint32_t bytes = 0;        // its size now
    bool cut = false;          // it was cut in two: the rest is the next group of its family
};

// Which numbers were seen.
class Seen {
public:
    bool add(uint16_t n) {  // true: a new one
        uint64_t& w = bits_[n >> 6];
        const uint64_t bit = uint64_t{1} << (n & 63);
        if (w & bit) return false;
        w |= bit;
        return true;
    }

private:
    std::array<uint64_t, kNumbers / 64> bits_{};
};

// A group of things (one family in one 128 m cube) cut after `at` of its records: the rest becomes a group of its own behind it, with
// the same key. The file holds such a pair as it holds any two groups: each has its key, its count and its records. False: nothing changed.
using GrowList = bool (*)(void* list, int64_t minus_want, uint64_t zero);
inline bool cut(const Layout& l, uint8_t* layout, uint8_t*& group, uint64_t at) {
    auto* list = load<uint8_t*>(layout, l.groups);
    const auto count = load<uint64_t>(layout, l.groups_count);
    if (!list || group < list || static_cast<size_t>(group - list) % kGroupSize || count >= UINT16_MAX) return false;
    const size_t index = static_cast<size_t>(group - list) / kGroupSize;
    const auto records = load<uint64_t>(group, l.group_count);
    if (index >= count || !at || at >= records) return false;
    uint32_t own = l.families;
    for (uint32_t f = 0; f < l.families; ++f) {
        const uint8_t* row = layout + f * kFamilySize;
        const uint32_t first = load<uint16_t>(row, l.family_first), groups = load<uint16_t>(row, l.family_groups);
        if (index >= first && index < first + groups) own = f;
    }
    if (own == l.families) return false;
    if (count + 1 > load<uint64_t>(layout, l.groups_cap)) {
        const auto grow = load<GrowList>(layout, l.groups_grow);
        if (!grow || !grow(layout + l.groups, -static_cast<int64_t>(count + 1), 0)) return false;
        list = load<uint8_t*>(layout, l.groups);
        if (!list || load<uint64_t>(layout, l.groups_cap) < count + 1) return false;
        group = list + index * kGroupSize;
    }
    uint8_t* rest = group + kGroupSize;
    std::memmove(rest + kGroupSize, rest, (static_cast<size_t>(count) - index - 1) * kGroupSize);
    std::memcpy(rest, group, kGroupSize);
    // The size is only what the game goes by when it fills a container up to 1 MiB: a share of it is as good as its own estimate.
    const auto bytes = load<uint32_t>(group, l.group_bytes);
    const auto part = static_cast<uint32_t>(uint64_t{bytes} * at / records);
    store<uint32_t>(group, l.group_bytes, part);
    store<uint64_t>(group, l.group_count, at);
    store<uint32_t>(rest, l.group_bytes, bytes - part);
    store<uint64_t>(rest, l.group_count, records - at);
    store<uint64_t>(rest, l.group_records, load<uint64_t>(group, l.group_records) + at * l.record_size);
    store<uint64_t>(layout, l.groups_count, count + 1);
    for (uint32_t f = 0; f < l.families; ++f) {
        uint8_t* row = layout + f * kFamilySize;
        const auto first = load<uint16_t>(row, l.family_first);
        if (f == own) store<uint16_t>(row, l.family_groups, static_cast<uint16_t>(load<uint16_t>(row, l.family_groups) + 1));
        else if (first > index) store<uint16_t>(row, l.family_first, static_cast<uint16_t>(first + 1));
    }
    return true;
}

// Before the game gives `group` the container in use. The game looks at sizes only. With as many things as the loader takes templates,
// or fewer, there is nothing to count, and that is every world the game's own map had room for, but for a few thousand of one piece.
inline Placed choose(const Layout& l, uint8_t* layout, uint8_t* group, const uint8_t* container) {
    const Placed game{Choice::Game, group, load<uint32_t>(group, l.group_bytes), false};
    const auto records = load<uint64_t>(group, l.group_count);
    const auto held = load<uint32_t>(container, l.container_count);
    if (held + records <= l.templates) return game;
    const auto* list = load<const uint8_t*>(group, l.group_records);
    if (!list) return game;
    const auto number = [&](uint64_t i) { return load<uint16_t>(list, static_cast<size_t>(i) * l.record_size + l.record_number); };

    {
        Seen seen;
        const auto slots = load<uint64_t>(container, l.container_slots);
        const auto* used = load<const uint8_t*>(container, l.container_used);
        const auto* numbers = load<const uint8_t*>(container, l.container_numbers);
        if (held && used && numbers)
            for (uint64_t s = 0; s < slots; ++s)
                if (load<uint64_t>(used, static_cast<size_t>(s >> 6) * 8) >> (s & 63) & 1) seen.add(load<uint16_t>(numbers, static_cast<size_t>(s) * 2));
        uint64_t all = held;
        for (uint64_t i = 0; i < records && all <= l.templates; ++i)
            if (const uint16_t n = number(i); n && seen.add(static_cast<uint16_t>(n - 1))) ++all;
        if (all <= l.templates) return game;
    }
    // Too many for this container. A new one takes the whole group, or as much of it as one can hold.
    Seen seen;
    uint64_t own = 0;
    for (uint64_t i = 0; i < records; ++i) {
        const uint16_t n = number(i);
        if (!n || !seen.add(static_cast<uint16_t>(n - 1)) || ++own <= l.templates) continue;
        if (!cut(l, layout, group, i)) return {Choice::None, group, game.bytes, false};
        return {held ? Choice::Next : Choice::Game, group, load<uint32_t>(group, l.group_bytes), true};
    }
    return {Choice::Next, group, game.bytes, false};
}

enum class Fails : uint8_t {
    No,
    Parts,  // every container a world file can have is in use
    Kiln,   // a group could not be cut: no memory for a longer list, or a fault
};
// What the game goes on with. It adds `bytes` to the size of the container in use and starts a new one when that is too much, or
// fails the save when `containers` says that there is none left.
struct Answer {
    bool change = false;
    uint8_t* group = nullptr;
    uint32_t bytes = 0, containers = 0;
    Fails why = Fails::No;
};
inline Answer answer(const Placed& p, uint32_t in_use, uint32_t most, uint32_t full) {
    if (p.choice == Choice::Game) return {p.cut, p.group, p.bytes, in_use, Fails::No};
    const uint32_t containers = p.choice == Choice::None ? most : in_use;
    return {true, p.group, full + 1, containers, p.choice == Choice::None ? Fails::Kiln : in_use < most ? Fails::No : Fails::Parts};
}

// The line in kiln.log, once a run, when a save's map grows. docs/kiln/services/saves.md has it word for word.
inline std::string laid_out(uint32_t room) {
    return "saves: more than " + std::to_string(room) + " different things stand in this world. Its save is laid out in more parts for that; the game reads it with or without Kiln, but a Kiln older than 1.0.6 can't save this world";
}

// The line in kiln.log for a save that fails at this place. The game's next tries fail the same way within seconds (docs/re/saves.md
// "Failed saves"), so what a player can do comes after the session.
inline std::string refusal(Fails why, uint32_t most) {
    const std::string next = " The world file keeps the save before this one. The game tries a few more times, then ends the session without saving. ";
    if (why == Fails::Parts)
        return "saves: this world can't be saved: what stands in it needs more than the " + std::to_string(most) + " parts a world file can have." + next +
               "Start the world again from that save, and take down what you no longer need before you build more";
    return "saves: this save failed: Kiln could not lay out the many different things of this world in more parts. Memory may be short." + next +
           "Please report this with the log";
}

}  // namespace ksaves::templates
