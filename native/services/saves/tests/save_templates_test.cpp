// SPDX-License-Identifier: MIT
// More than 8,192 different templates in one save (save_templates.h), against a small copy of the game's own layout of the containers:
// the same loop, with Kiln asked at the same place. What comes out is read back the way the game's loader reads it.
#include "../save_templates.h"
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <map>
#include <random>
#include <set>
#include <string>
#include <tuple>
#include <vector>

using namespace ksaves::templates;

namespace {
int g_ok = 0, g_bad = 0;
void check(bool ok, const std::string& what) {
    ok ? ++g_ok : ++g_bad;
    if (!ok) std::fprintf(stderr, "FAIL %s\n", what.c_str());
}

// The numbers of server 27410843 and client 27410447 (save_templates_sigdb_test.py).
Layout game_layout() {
    Layout l;
    l.tables_map = 0x28, l.tables_guids = 8, l.room = 0x2000;
    l.map_limit = 0x50, l.map_count = 0x54, l.map_keys_allocator = 0x20, l.map_values_allocator = 0x38;
    l.families = 15, l.family_first = 0x14, l.family_groups = 0x16;
    l.groups = 0x150, l.groups_count = 0x158, l.groups_cap = 0x160, l.groups_grow = 0x168;
    l.group_bytes = 8, l.group_records = 0x10, l.group_count = 0x18;
    l.record_number = 8, l.record_size = 12;
    l.container_used = 0x10, l.container_slots = 0x18, l.container_numbers = 0x30, l.container_count = 0x5C;
    l.templates = 0x2000;
    return l;
}
constexpr uint32_t kContainers = 0xA50, kOverflow = 0xA58, kFirst = 0x1D0, kStride = 0x88, kGroupContainer = 0x20, kMost = 16, kFull = 0x100000;

struct Group {
    uint8_t family;
    uint32_t key;
    uint32_t bytes;
    std::vector<uint16_t> numbers;  // a template's number + 1; 0: none
};

bool g_no_room = false;
std::vector<std::vector<uint8_t>*> g_lists;  // the list of groups that may move

bool grow_list(void* list, int64_t minus_want, uint64_t zero) {
    auto* a = static_cast<uint8_t*>(list);
    if (g_no_room || minus_want >= 0 || zero) return false;
    const auto count = load<uint64_t>(a, 8);
    auto* next = new std::vector<uint8_t>((static_cast<size_t>(-minus_want) + 3) * kGroupSize, 0xEE);
    std::memcpy(next->data(), load<uint8_t*>(a, 0), count * kGroupSize);
    std::fill(g_lists.back()->begin(), g_lists.back()->end(), uint8_t{0xDD});  // whoever still reads the old place shows
    g_lists.push_back(next);
    store<uint8_t*>(a, 0, next->data());
    store<uint64_t>(a, 0x10, next->size() / kGroupSize);
    return true;
}

// The game's layout of one save.
struct Save {
    Layout l;
    std::vector<uint8_t> at = std::vector<uint8_t>(0x1000);
    std::vector<uint8_t> records;
    std::vector<std::vector<uint64_t>> used;
    std::vector<std::vector<uint16_t>> numbers;
    std::vector<uint8_t> order{2, 1, 3, 4, 6, 7, 5, 10, 11, 12, 13, 14, 8, 9};  // the game's order of the families
    size_t slots;
    int asked = 0, changed = 0, moved = 0;
    Fails why = Fails::No;  // what Kiln said of a save that failed

    Save(const Layout& layout, std::vector<Group> groups, size_t spare = 0) : l(layout), slots(std::max<size_t>(64, 2 * size_t{layout.templates})) {
        std::stable_sort(groups.begin(), groups.end(), [](const Group& a, const Group& b) { return a.family < b.family; });
        size_t n = 0;
        for (const auto& g : groups) n += g.numbers.size();
        records.resize(n * l.record_size + 1);
        auto* list = new std::vector<uint8_t>((groups.size() + spare) * kGroupSize, 0xEE);
        g_lists.push_back(list);
        size_t r = 0;
        for (size_t i = 0; i < groups.size(); ++i) {
            const auto& g = groups[i];
            uint8_t* row = at.data() + g.family * kFamilySize;
            if (!load<uint16_t>(row, l.family_groups)) store<uint16_t>(row, l.family_first, static_cast<uint16_t>(i));
            store<uint16_t>(row, l.family_groups, static_cast<uint16_t>(load<uint16_t>(row, l.family_groups) + 1));
            uint8_t* to = list->data() + i * kGroupSize;
            store<uint32_t>(to, 0, g.key);
            store<uint32_t>(to, 4, static_cast<uint32_t>(g.numbers.size()));
            store<uint32_t>(to, l.group_bytes, g.bytes);
            store<uint8_t*>(to, l.group_records, records.data() + r * l.record_size);
            store<uint64_t>(to, l.group_count, g.numbers.size());
            store<uint64_t>(to, kGroupContainer, 0);
            for (const uint16_t number : g.numbers) {
                store<uint32_t>(records.data() + r * l.record_size, 0, static_cast<uint32_t>(r));
                store<uint16_t>(records.data() + r * l.record_size, l.record_number, number);
                ++r;
            }
        }
        store<uint8_t*>(at.data(), l.groups, list->data());
        store<uint64_t>(at.data(), l.groups_count, groups.size());
        store<uint64_t>(at.data(), l.groups_cap, list->size() / kGroupSize);
        store<GrowList>(at.data(), l.groups_grow, &grow_list);
        used.assign(kMost, std::vector<uint64_t>(slots / 64));
        numbers.assign(kMost, std::vector<uint16_t>(slots, 0xBBBB));
        for (uint32_t c = 0; c < kMost; ++c) {
            uint8_t* box = at.data() + kFirst + c * kStride;
            store<uint64_t*>(box, l.container_used, used[c].data());
            store<uint64_t>(box, l.container_slots, slots);
            store<uint16_t*>(box, l.container_numbers, numbers[c].data());
        }
    }

    // The game's loop (server 27410843 0x716430 to 0x7165f5), Kiln's question where the hook is. False: no container left.
    bool lay_out(bool kiln = true) {
        uint8_t* rsi = at.data();
        store<uint32_t>(rsi, kContainers, 1);
        for (const uint8_t family : order) {
            uint8_t* row = rsi + family * kFamilySize;
            for (uint32_t i = 0; i < load<uint16_t>(row, l.family_groups); ++i) {
                uint32_t edx = load<uint32_t>(rsi, kContainers);
                uint8_t* r8 = load<uint8_t*>(rsi, l.groups) + (load<uint16_t>(row, l.family_first) + i) * kGroupSize;
                uint32_t eax = load<uint32_t>(r8, l.group_bytes);
                uint8_t* r14 = rsi + kFirst + (edx - 1) * kStride;
                if (kiln) {
                    ++asked;
                    const uint8_t* before = r8;
                    const Answer a = answer(choose(l, rsi, r8, r14), edx, kMost, kFull);
                    changed += a.change;
                    if (a.group != before) ++moved;
                    if (!a.change) check(a.group == before && a.bytes == eax && a.containers == edx, "the game's choice stands as it was");
                    if (a.why != Fails::No) why = a.why;
                    r8 = a.group;
                    eax = a.bytes;
                    edx = a.containers;
                }
                if (eax + load<uint32_t>(r14, 0) > kFull) {
                    if (edx >= kMost) {
                        store<uint8_t>(rsi, kOverflow, 1);
                        break;
                    }
                    store<uint32_t>(rsi, kContainers, ++edx);
                    r14 += kStride;
                }
                store<uint32_t>(r8, kGroupContainer, edx - 1);
                store<uint32_t>(r14, 0, load<uint32_t>(r14, 0) + load<uint32_t>(r8, l.group_bytes));
                const uint8_t* list = load<uint8_t*>(r8, l.group_records);
                for (uint64_t k = 0; k < load<uint64_t>(r8, l.group_count); ++k)
                    if (const auto n = load<uint16_t>(list, k * l.record_size + l.record_number)) hold(r14, static_cast<uint16_t>(n - 1));
            }
        }
        return !load<uint8_t>(rsi, kOverflow);
    }

    void hold(uint8_t* box, uint16_t number) {
        auto* bits = load<uint64_t*>(box, l.container_used);
        auto* keys = load<uint16_t*>(box, l.container_numbers);
        size_t s = (number * 0x9E3779B1u >> 7) % slots;
        while (bits[s >> 6] >> (s & 63) & 1) {
            if (keys[s] == number) return;
            s = (s + 1) % slots;
        }
        if (load<uint32_t>(box, l.container_count) >= l.templates) return;  // the game leaves it out without a word
        bits[s >> 6] |= uint64_t{1} << (s & 63);
        keys[s] = number;
        store<uint32_t>(box, l.container_count, load<uint32_t>(box, l.container_count) + 1);
    }
    bool holds(const uint8_t* box, uint16_t number) const {
        const auto* bits = load<uint64_t*>(box, l.container_used);
        const auto* keys = load<uint16_t*>(box, l.container_numbers);
        for (size_t s = 0; s < slots; ++s)
            if (bits[s >> 6] >> (s & 63) & 1 && keys[s] == number) return true;
        return false;
    }
    uint32_t containers() const { return load<uint32_t>(at.data(), kContainers); }
    uint64_t groups() const { return load<uint64_t>(at.data(), l.groups_count); }

    using Thing = std::tuple<uint8_t, uint32_t, uint32_t, uint16_t>;  // family, cube, which record, number + 1

    // What the file would hold, in the writer's order: a container, its families, their groups, the records. `why`: what the loader would not take.
    std::vector<Thing> file(std::string* why) const {
        std::vector<Thing> out;
        for (uint32_t c = 0; c < containers(); ++c) {
            const uint8_t* box = at.data() + kFirst + c * kStride;
            if (load<uint32_t>(box, l.container_count) > l.templates) *why = "a container's table is longer than the loader takes";
            std::set<uint16_t> here;
            for (const uint8_t family : order) {
                const uint8_t* row = at.data() + family * kFamilySize;
                for (uint32_t i = 0; i < load<uint16_t>(row, l.family_groups); ++i) {
                    const uint8_t* g = load<uint8_t*>(at.data(), l.groups) + (load<uint16_t>(row, l.family_first) + i) * kGroupSize;
                    if (load<uint32_t>(g, kGroupContainer) != c) continue;
                    const uint8_t* list = load<uint8_t*>(g, l.group_records);
                    for (uint64_t k = 0; k < load<uint64_t>(g, l.group_count); ++k) {
                        const auto n = load<uint16_t>(list, k * l.record_size + l.record_number);
                        if (n) here.insert(static_cast<uint16_t>(n - 1));
                        out.emplace_back(family, load<uint32_t>(g, 0), load<uint32_t>(list, k * l.record_size), n);
                    }
                }
            }
            for (const uint16_t n : here)
                if (here.size() != load<uint32_t>(box, l.container_count) || (here.size() < 64 && !holds(box, n))) *why = "a container's table misses a template";
        }
        return out;
    }
};

void free_lists() {
    for (auto* l : g_lists) delete l;
    g_lists.clear();
}

std::vector<Save::Thing> things(std::vector<Group> groups) {
    std::stable_sort(groups.begin(), groups.end(), [](const Group& a, const Group& b) { return a.family < b.family; });
    std::vector<Save::Thing> out;
    uint32_t r = 0;
    for (const auto& g : groups)
        for (const uint16_t n : g.numbers) out.emplace_back(g.family, g.key, r++, n);
    std::sort(out.begin(), out.end());
    return out;
}

std::vector<uint16_t> run(uint32_t from, uint32_t count) {
    std::vector<uint16_t> out(count);
    for (uint32_t i = 0; i < count; ++i) out[i] = static_cast<uint16_t>(from + i + 1);
    return out;
}

// Everything once, each in its own family and cube, and no table longer than the loader takes.
void saved(const std::string& what, Save& s, const std::vector<Group>& groups, uint32_t containers) {
    check(s.lay_out(), what + ": there is room in the file");
    std::string why;
    auto got = s.file(&why);
    std::sort(got.begin(), got.end());
    check(why.empty(), what + ": " + why);
    check(got == things(groups), what + ": every thing is in the file once");
    check(!containers || s.containers() == containers, what + ": " + std::to_string(s.containers()) + " containers");
}

// As the game would without Kiln, down to the byte.
void untouched(const std::string& what, const std::vector<Group>& groups, const Layout& l) {
    Save with(l, groups), without(l, groups);
    with.lay_out(true);
    without.lay_out(false);
    check(!with.changed && with.groups() == groups.size(), what + ": Kiln changes nothing");
    std::string a, b;
    check(with.file(&a) == without.file(&b) && a == b && with.containers() == without.containers(), what + ": the file is the game's own");
    const auto* x = load<uint8_t*>(with.at.data(), l.groups);
    const auto* y = load<uint8_t*>(without.at.data(), l.groups);
    bool same = true;
    for (size_t i = 0; i < groups.size() * kGroupSize; ++i) {
        const size_t f = i % kGroupSize;
        if (f < l.group_records || f >= l.group_count) same = same && x[i] == y[i];  // but for the address of the records
    }
    check(same, what + ": the list of groups too");
}

void the_containers() {
    const Layout l = game_layout();
    check(l.valid(), "the layout of the running builds");

    untouched("an empty world", {}, l);
    untouched("a small world", {{1, 7, 900, run(0, 30)}, {1, 8, 200, run(20, 9)}, {3, 7, 5000, run(40, 3)}}, l);
    untouched("8,191", {{9, 1, 9000, run(0, 4000)}, {9, 2, 9000, run(4000, 4191)}}, l);
    untouched("8,192", {{9, 1, 9000, run(0, 4000)}, {9, 2, 9000, run(4000, 4192)}}, l);
    untouched("8,192 in one cube", {{9, 1, 9000, run(0, 8192)}}, l);
    untouched("20,000 of one piece", {{9, 1, 90000, std::vector<uint16_t>(20000, 5)}, {9, 2, 90000, std::vector<uint16_t>(20000, 5)}}, l);
    untouched("things without a template", {{9, 1, 90000, std::vector<uint16_t>(20000, 0)}}, l);
    untouched("more than 1 MiB", {{9, 1, 700000, run(0, 100)}, {9, 2, 700000, run(0, 100)}, {9, 3, 900000, run(0, 100)}}, l);

    {
        const std::vector<Group> g{{9, 1, 9000, run(0, 4000)}, {9, 2, 9000, run(4000, 4193)}};
        Save s(l, g);
        saved("8,193", s, g, 2);
        check(s.groups() == 2 && s.changed == 1, "8,193: the second cube in a container of its own, whole");
    }
    {
        const std::vector<Group> g{{9, 1, 9000, run(0, 8193)}};
        Save s(l, g, 1);
        saved("8,193 in one cube", s, g, 2);
        check(s.groups() == 2 && s.moved == 0, "8,193 in one cube: cut in two");
        check(load<uint32_t>(s.at.data(), kFirst) + load<uint32_t>(s.at.data(), kFirst + kStride) == 9000, "8,193 in one cube: the sizes add up");
    }
    {
        const std::vector<Group> g{{2, 5, 100, run(9000, 3)}, {3, 1, 50, run(5, 2)}, {9, 1, 400000, run(0, 30000)}, {9, 4, 60, run(100, 4)}, {10, 1, 70, run(200, 4)}, {14, 1, 70, {}}};
        Save s(l, g);
        saved("30,000 in one cube among others", s, g, 0);
        check(s.moved >= 1, "the list of groups was full and moved");
    }
    {
        Save s(l, {{9, 1, 9000, run(0, 8193)}});
        g_no_room = true;
        check(!s.lay_out() && s.groups() == 1, "no memory for the list: the save fails as it does when the file is full, and nothing was cut");
        check(s.why == Fails::Kiln, "no memory for the list: the log doesn't blame the size of the world");
        g_no_room = false;
    }
    {
        std::vector<Group> g;
        for (uint32_t c = 0; c < 20; ++c) g.push_back({9, c, 100, run((c % 8) * 8192, 8190)});
        Save s(l, g);
        check(!s.lay_out() && s.why == Fails::Parts, "more than 16 containers: the save fails as the game's own does, and the log says so");
    }
    {
        std::vector<Group> g;
        for (uint32_t c = 0; c < 65; ++c) g.push_back({static_cast<uint8_t>(1 + c % 14), c, 3000, run(c * 1000, 1000)});
        Save s(l, g);
        saved("65,000 different ones", s, g, 9);
    }
}

// An older Kiln ends at the next save of such a world (docs/re/saves.md), so the line says it, and the docs have the line.
void the_line(const char* docs) {
    const std::string line = laid_out(0x2000);
    check(line.find("a Kiln older than 1.1.2 can't save this world") != std::string::npos, "the line names the way back: " + line);
    if (!docs) return;
    std::ifstream in(docs, std::ios::binary);
    const std::string text{std::istreambuf_iterator<char>(in), {}};
    check(text.find("`" + line + "`") != std::string::npos, std::string(docs) + " has the line word for word");
}

// A failed save: the game tries five more times and then ends the session (docs/re/saves.md "Failed saves"), so nobody can take anything down in it.
void the_lines() {
    const std::string parts = refusal(Fails::Parts, kMost), kiln = refusal(Fails::Kiln, kMost);
    check(parts.find("16 parts") != std::string::npos && kiln.find("16 parts") == std::string::npos, "only a world that is too large is said to be");
    for (const auto& line : {parts, kiln}) check(line.find("then ends the session without saving") != std::string::npos, "what comes next is in the line: " + line);
}

// Small tables, so that every border is met often.
void any_world() {
    std::mt19937 r(20270101);
    uint64_t cuts = 0, nexts = 0, fits = 0, fails = 0;
    for (int round = 0; round < 20000; ++round) {
        Layout l = game_layout();
        l.templates = 1 + r() % 9;
        const uint32_t kinds = 1 + r() % 40;
        std::vector<Group> g;
        for (uint32_t i = 0, n = r() % 9; i < n; ++i) {
            Group one{static_cast<uint8_t>(1 + r() % 14), i, static_cast<uint32_t>(r() % 4 ? r() % 2000 : r() % 1200000), {}};
            for (uint32_t k = 0, m = 1 + r() % 30; k < m; ++k) one.numbers.push_back(static_cast<uint16_t>(r() % (kinds + 1)));
            g.push_back(one);
        }
        Save s(l, g, r() % 3);
        const bool fit = s.lay_out();
        cuts += s.groups() - g.size();
        nexts += s.changed;
        ++(fit ? fits : fails);
        if (!fit) {
            if (s.containers() != kMost) check(false, "round " + std::to_string(round) + ": it failed with containers left");
        } else {
            std::string why;
            auto got = s.file(&why);
            std::sort(got.begin(), got.end());
            if (!why.empty() || got != things(g)) check(false, "round " + std::to_string(round) + ": " + (why.empty() ? "things are missing" : why));
        }
        free_lists();
    }
    check(cuts > 1000 && nexts > 1000 && fits > 10000 && fails > 10, "the rounds met every case: " + std::to_string(cuts) + " cuts, " + std::to_string(nexts) + " changes, " + std::to_string(fits) + " saved, " + std::to_string(fails) + " refused");
}

// ---- the map of the numbers ----

struct Tables {
    Layout l = game_layout();
    std::vector<uint8_t> at = std::vector<uint8_t>(0x100, 0x5A);
    uint8_t* map() { return at.data() + l.tables_map; }
    Tables() {
        store<uint64_t>(at.data(), l.tables_guids, l.room);
        store<uint64_t>(map(), 0, 0);
        store<uint32_t>(map(), l.map_limit, l.room);
        store<uint32_t>(map(), l.map_count, l.room);
        store<uint64_t>(map(), l.map_keys_allocator, 0xA110C);
        store<uint64_t>(map(), l.map_values_allocator, 0xA110C);
    }
    bool grows() {
        const auto before = at;
        const bool yes = let_grow(l, map());
        auto want = before;
        if (yes) store<uint64_t>(want.data() + l.tables_map, 0, 0xA110C);
        check(at == want, "only the map's first word is written, and only when it may grow");
        return yes;
    }
};

void the_numbers() {
    { Tables t; check(t.grows() && !t.grows(), "the full map of a save may grow, and is left alone once it can"); }
    { Tables t; store<uint32_t>(t.map(), t.l.map_count, t.l.room - 1); store<uint64_t>(t.at.data(), t.l.tables_guids, t.l.room - 1); check(!t.grows(), "a map with room stays"); }
    { Tables t; store<uint32_t>(t.map(), t.l.map_limit, 0x1000); store<uint32_t>(t.map(), t.l.map_count, 0x1000); check(!t.grows(), "a map of another size stays"); }
    { Tables t; store<uint64_t>(t.at.data(), t.l.tables_guids, 12); check(!t.grows(), "a full map that is not a save's stays"); }
    { Tables t; store<uint64_t>(t.map(), t.l.map_keys_allocator, 0); check(!t.grows(), "no allocator: it stays"); }
    { Tables t; store<uint64_t>(t.map(), t.l.map_values_allocator, 0xBAD); check(!t.grows(), "two allocators: it stays"); }
    check(!let_grow(game_layout(), nullptr), "no map");
    Layout l = game_layout();
    l.templates = 0;
    check(!l.valid(), "a layout with a hole is not used");
}

// ---- how many a save needed ----

void the_count() {
    Tables t;
    const auto now = [&](uint64_t guids, uint32_t known) { store<uint64_t>(t.at.data(), t.l.tables_guids, guids); return counted(t.l, t.map(), known); };
    check(now(8490, 8193) == 8490, "the save's list says how many there are");
    check(now(8193, 8193) == 8193 && now(12, 8193) == 8193 && now(0, 8193) == 8193, "a shorter list is not the save's any more");
    check(now(kNumbers, 8193) == 8193 && now(~uint64_t{0}, 8193) == 8193, "nor is one with more than there are numbers");

    Needed n;
    uint32_t c = 77;
    check(!n.get(1, &c) && !n.get(0, &c) && c == 77, "no save yet: nothing is known");
    n.put(1, 8193);
    n.put(2, 0);
    check(n.get(1, &c) && c == 8193 && n.get(2, &c) && c == 0, "two saves, each with its own count");
    n.put(2, 9000);
    check(n.get(2, &c) && c == 9000, "a save written again has the newer count");
    for (uint64_t s = 3; s < 7; ++s) n.put(s, static_cast<uint32_t>(s));
    check(!n.get(1, &c) && !n.get(2, &c) && n.get(3, &c) && c == 3 && n.get(6, &c) && c == 6, "the last four are kept");
    n.put(0, 5);
    check(!n.get(0, &c), "a write without a save's number is nobody's");
}
}  // namespace

int main(int argc, char** argv) {
    the_containers();
    free_lists();
    the_lines();
    the_line(argc > 1 ? argv[1] : nullptr);
    any_world();
    the_numbers();
    the_count();
    std::printf("save_templates_test: %d ok, %d failed\n", g_ok, g_bad);
    return g_bad ? 1 : 0;
}
