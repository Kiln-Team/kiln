// SPDX-License-Identifier: MIT
// kiln#536. A copy of the game's registration and lookup (client 27410447: b4670 and b6c40, docs/re/texture-shapes.md) over the
// same bytes the real adapter writes. Where the game stops with a fatal message, the copy throws it.
#include "../stream_limit.h"
#include "../stream_limit_original.h"

#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <stdexcept>

using namespace ka::limit;

#define CHECK(x) \
    do { if (!(x)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); std::exit(1); } } while (0)

constexpr uint8_t BC1 = 131, BC1S = 132, BC4 = 139, BC5 = 141, BC7 = 145, BC7S = 146, HDR = 143;

template <class T>
T get(const uint8_t* p) {
    T v;
    std::memcpy(&v, p, sizeof v);
    return v;
}
template <class T>
void put(uint8_t* p, T v) { std::memcpy(p, &v, sizeof v); }

constexpr uint32_t kUsable = ka::shapes::usable_textures();

Hash hash_of(uint32_t id) { return {1024u, id * 2654435761u + 1, id, 7u}; }

// ---- the game -----------------------------------------------------------------------------------------------------
struct Game {
    size_t buckets;
    std::vector<uint8_t> renderer = std::vector<uint8_t>(0x1500, 0);
    std::vector<uint64_t> bits;
    std::vector<uint8_t> keys, values;
    std::vector<Hash> records;  // what index holds which content
    std::vector<uint8_t> alive;

    // The constructor: twice the next power of two of buckets, the threshold at the table's size, and one zero key.
    explicit Game(uint32_t places = ka::shapes::kTextures)
        : buckets(2 * std::bit_ceil(size_t{places})), bits(buckets / 64), keys(buckets * 16), values(buckets * 2), records(places), alive(places) {
        uint8_t* m = map();
        put(m + kMapBits, bits.data());
        put(m + kMapCapacity, uint64_t{buckets});
        put(m + kMapKeys, keys.data());
        put(m + kMapValues, values.data());
        put(m + kMapThreshold, places);
        bits[0] = 1;  // the constructor's entry: a zero key with slot 0
        put(m + kMapCount, uint32_t{1});
    }
    uint8_t* map() { return renderer.data() + kMap; }
    uint32_t count() { return get<uint32_t>(map() + kMapCount); }
    bool bit(size_t s) const { return bits[s / 64] >> (s % 64) & 1; }
    Hash key(size_t s) const { return get<Hash>(keys.data() + s * 16); }

    // bc020: the slot of the hash, or an empty one; past the threshold an empty slot is no slot.
    size_t find(const Hash& h) {
        for (size_t i = 0, s = h[1] & (buckets - 1); i < buckets; ++i, s = (s + 1) & (buckets - 1)) {
            if (!bit(s)) return count() >= get<uint32_t>(map() + kMapThreshold) ? buckets : s;
            if (key(s) == h) return s;
        }
        return buckets;
    }
    void add(const uint8_t* d) {  // b4670
        const auto h = get<Hash>(d + 8);
        CHECK(h[0]);
        const uint32_t index = count();
        const size_t s = find(h);
        if (s >= buckets) throw std::runtime_error("too many streamed textures");
        if (bit(s)) return;
        bits[s / 64] |= uint64_t{1} << (s % 64);
        put(map() + kMapCount, index + 1);
        put(keys.data() + s * 16, h);
        put(values.data() + s * 2, static_cast<uint16_t>(index));
        records.at(index) = h;
        alive[index] = 1;
    }
    uint32_t lookup(const uint8_t* d) {  // b6c40
        const auto h = get<Hash>(d + 8);
        if (!h[0]) return 0;
        for (size_t i = 0, s = h[1] & (buckets - 1); i < buckets; ++i, s = (s + 1) & (buckets - 1)) {
            if (!bit(s)) break;
            if (key(s) == h) return 0x10000u | get<uint16_t>(values.data() + s * 2);
        }
        throw std::runtime_error("corrupted streamed texture parameters");
    }
    Hash content(uint32_t handle) const { return records.at(handle & 0xffff); }
    // b8704: every occupied slot releases its index. Release nulls what it frees, so a second time does nothing.
    size_t teardown() {
        size_t freed = 0;
        for (size_t s = 0; s < buckets; ++s) {
            if (!bit(s)) continue;
            const auto index = get<uint16_t>(values.data() + s * 2);
            CHECK(index < count());
            freed += alive[index];
            alive[index] = 0;
        }
        return freed;
    }
};

// ---- the boot list ------------------------------------------------------------------------------------------------
struct Descriptor {
    uint8_t bytes[0x58]{};
};

struct List {
    std::vector<std::unique_ptr<Descriptor>> all;
    std::vector<const uint8_t*> pointers;
    std::map<const uint8_t*, std::string> mods;  // empty or missing: the game's own, or unknown
    std::set<uint32_t> added;                    // ids whose content a mod brought
    std::map<uint32_t, std::array<uint8_t, 4>> colours;

    const uint8_t* use(uint32_t id, uint8_t format, const std::string& mod = {}, uint16_t side = 1024) {
        auto d = std::make_unique<Descriptor>();
        put(d->bytes, side);
        put(d->bytes + 2, side);
        d->bytes[4] = side == 16 ? 5 : 11;
        d->bytes[5] = format;
        put(d->bytes + 8, id ? hash_of(id) : Hash{});
        const uint8_t* p = d->bytes;
        all.push_back(std::move(d));
        pointers.push_back(p);
        if (!mod.empty()) mods[p] = mod;
        return p;
    }
    // The game's own textures: `plain` constant maps of each kind first, then pictures up to `total` in all.
    void game(uint32_t total) {
        static constexpr struct { uint32_t id; uint8_t format; std::array<uint8_t, 4> c; } kPlain[] = {
            {1, BC5, {128, 128, 0, 255}},   {2, BC5, {255, 128, 0, 255}},     // flat, and one that leans
            {3, BC1, {0, 204, 255, 255}},   {4, BC1, {255, 40, 0, 255}},      // plain surface, and polished metal
            {5, BC4, {0, 0, 0, 255}},       {6, BC4, {255, 255, 255, 255}},   // mask off, mask on
            {7, BC7S, {128, 128, 128, 255}}, {8, BC7S, {0, 0, 0, 255}}, {9, BC7S, {255, 255, 255, 255}},
            {10, HDR, {255, 255, 255, 255}},
        };
        for (const auto& t : kPlain) {
            use(t.id, t.format, {}, 16);
            colours[t.id] = t.c;
        }
        for (uint32_t i = static_cast<uint32_t>(std::size(kPlain)) + 1; i <= total; ++i) use(i, i % 3 == 0 ? BC5 : i % 3 == 1 ? BC1 : BC7S);
    }
    // `n` new textures of a mod, ids from `first`: a third normal maps, a third surface maps, a third colour.
    void mod(const std::string& name, uint32_t first, uint32_t n) {
        for (uint32_t i = 0; i < n; ++i) {
            const uint32_t id = first + i;
            use(id, i % 3 == 0 ? BC5 : i % 3 == 1 ? BC1 : BC7S, name);
            added.insert(id);
            colours[id] = i % 3 == 0 ? std::array<uint8_t, 4>{128, 128, 0, 255} : i % 3 == 1 ? std::array<uint8_t, 4>{0, 180, 250, 255}
                                                                                          : std::array<uint8_t, 4>{110, 90, 70, 255};
        }
    }
};

uint32_t id_of(const uint8_t* d) { return get<Hash>(d + 8)[2]; }

Result run(Game& game, const List& list) {
    return relieve(
        game.renderer.data(), list.pointers.data(), list.pointers.size(),
        [&](const Hash&, const uint8_t* p) {
            const auto it = list.mods.find(p);
            return it == list.mods.end() ? std::string{} : it->second;
        },
        [&](const Hash& h) { return list.added.count(h[2]) > 0; },
        [&](const Hash& h, uint8_t, const uint8_t*, uint8_t rgba[4]) {
            const auto it = list.colours.find(h[2]);
            if (it != list.colours.end()) std::memcpy(rgba, it->second.data(), 4);
            return it != list.colours.end();
        });
}

// The boot loop (c10f0) and then every material's lookups. Returns what each content id shows.
std::map<uint32_t, uint32_t> boot(Game& game, const List& list) {
    for (const uint8_t* d : list.pointers)
        if (get<uint32_t>(d + 8)) game.add(d);
    std::map<uint32_t, uint32_t> shows;
    for (const uint8_t* d : list.pointers) {
        const uint32_t handle = game.lookup(d);
        if (handle) shows[id_of(d)] = game.content(handle)[2];
    }
    return shows;
}

std::set<uint32_t> replaced(const std::map<uint32_t, uint32_t>& shows) {
    std::set<uint32_t> out;
    for (const auto& [asked, got] : shows)
        if (asked != got) out.insert(asked);
    return out;
}

struct State {
    std::vector<uint8_t> renderer, keys, values;
    std::vector<uint64_t> bits;
    explicit State(const Game& g) : renderer(g.renderer), keys(g.keys), values(g.values), bits(g.bits) {}
    bool untouched(const Game& g) const { return renderer == g.renderer && keys == g.keys && values == g.values && bits == g.bits; }
};

// The lines Doctor reads (crates/kiln-manage/src/doctor/streamed_textures.rs tests read the same file).
std::string written(size_t n) {
    std::string path = __FILE__;
    std::ifstream in(path.substr(0, path.find_last_of('/') + 1) + "stream_limit_warnings.txt");
    std::string line;
    for (size_t i = 0; i <= n; ++i) CHECK(std::getline(in, line));
    return line;
}

// ---- the cases ----------------------------------------------------------------------------------------------------
void below_the_limit_nothing_changes() {
    for (const uint32_t game_textures : {5000u, kUsable - 300}) {  // far below, and exactly at the limit
        List list;
        list.game(game_textures);
        list.mod("a.mod", 20000, 300);
        Game plain, hooked;
        const State before(hooked);
        const Result r = run(hooked, list);
        CHECK(r.aliases.empty() && !r.over && !r.written && r.warning.empty());
        CHECK(before.renderer.size() == hooked.renderer.size() && hooked.count() == 1);
        CHECK(std::equal(before.bits.begin(), before.bits.end(), hooked.bits.begin()));
        const auto without = boot(plain, list), with = boot(hooked, list);
        CHECK(with == without && plain.records == hooked.records && plain.count() == hooked.count());
        CHECK(replaced(with).empty());
    }
}

void over_by_one() {
    List list;
    list.game(kUsable - 299);
    list.mod("a.mod", 20000, 300);
    {
        Game plain;
        bool stopped = false;
        try { boot(plain, list); } catch (const std::runtime_error& e) { stopped = std::string(e.what()) == "too many streamed textures"; }
        CHECK(stopped);  // the game alone stops
    }
    Game game;
    const Result r = run(game, list);
    CHECK(r.over == 1 && r.total == kUsable + 1 && r.written && r.aliases.size() == 1);
    CHECK(game.count() == 1);  // the aliases take no slot
    const auto shows = boot(game, list);
    CHECK(game.count() == kUsable + 1);
    const auto lost = replaced(shows);
    CHECK(lost.size() == 1 && *lost.begin() >= 20000 && shows.at(*lost.begin()) == 1);  // a mod's normal map, now the flat one
    CHECK(r.warning.find("1 more than the game's 16,383 (16,384 in all)") != std::string::npos);
    CHECK(r.warning.find("a.mod 1 of 300") != std::string::npos);
    CHECK(r.warning.find("switch off some mods with many textures") != std::string::npos);
    CHECK(game.teardown() == kUsable);  // each texture once
}

void over_by_200_from_the_biggest_mod() {
    List list;
    list.game(kUsable - 1150);
    list.mod("c.small", 30000, 50);
    list.mod("a.big", 20000, 1000);
    list.mod("b.middle", 25000, 300);
    Game game;
    const Result r = run(game, list);
    CHECK(r.over == 200 && r.aliases.size() == 200 && r.written);
    const auto shows = boot(game, list);
    const auto lost = replaced(shows);
    CHECK(lost.size() == 200 && game.count() == kUsable + 1);
    for (const uint32_t id : lost) CHECK(id >= 20000 && id < 21000 && (id - 20000) % 3 == 0);  // normal maps of one mod
    for (const uint32_t id : lost) CHECK(shows.at(id) == 1);
    CHECK(r.warning.find("a.big 200 of 1,000") != std::string::npos);
    CHECK(r.warning.find("b.middle") == std::string::npos && r.warning.find("c.small") == std::string::npos);
    CHECK(r.fill.find("16,583 of 16,383") != std::string::npos);
    CHECK(r.fill.find("game or unknown 15,233") != std::string::npos && r.fill.find("a.big 1,000, b.middle 300, c.small 50") != std::string::npos);
    CHECK(r.warning == written(0) && r.fill == written(2));
}

void several_mods_in_a_fixed_order_and_kind_order() {
    auto make = [](bool reversed) {
        auto list = std::make_unique<List>();
        list->game(kUsable - 800);
        if (reversed) { list->mod("b.two", 25000, 450); list->mod("a.one", 20000, 600); list->mod("c.three", 30000, 450); }
        else { list->mod("c.three", 30000, 450); list->mod("a.one", 20000, 600); list->mod("b.two", 25000, 450); }
        return list;
    };
    const auto one = make(false), two = make(true);
    Game first, second;
    const Result r = run(first, *one);
    run(second, *two);
    CHECK(r.over == 700 && r.aliases.size() == 700);
    const auto a = replaced(boot(first, *one)), b = replaced(boot(second, *two));
    CHECK(a == b && a.size() == 700);  // the same mods, the same choice
    // All of the biggest, then of the two equal ones the first by name.
    CHECK(std::count_if(a.begin(), a.end(), [](uint32_t id) { return id < 21000; }) == 600);
    CHECK(std::count_if(a.begin(), a.end(), [](uint32_t id) { return id >= 25000 && id < 26000; }) == 100);
    for (const uint32_t id : a) CHECK(id < 30000);

    // Past the biggest mod's normal maps come its surface maps, then its colour, before a second mod is touched.
    List list;
    list.game(kUsable - 500);
    list.mod("a.one", 20000, 600);
    list.mod("b.two", 25000, 300);
    Game game;
    const Result big = run(game, list);
    CHECK(big.over == 400);
    const auto lost = replaced(boot(game, list));
    CHECK(std::count_if(lost.begin(), lost.end(), [](uint32_t id) { return (id - 20000) % 3 == 0; }) == 200);
    CHECK(std::count_if(lost.begin(), lost.end(), [](uint32_t id) { return (id - 20000) % 3 == 1; }) == 200);
    for (const uint32_t id : lost) CHECK(id < 20600);
}

void only_the_games_textures_over_the_limit() {
    List list;
    list.game(kUsable + 20);
    Game game;
    const State before(game);
    const Result r = run(game, list);
    CHECK(r.over == 20 && !r.written && r.aliases.empty() && r.eligible == 0);
    CHECK(before.untouched(game));
    CHECK(r.warning.find("20 more than the game's 16,383") != std::string::npos);
    CHECK(r.warning.find("too many streamed textures") != std::string::npos);
    CHECK(r.warning == written(1));

    List few;  // mods bring some, but not enough: nothing is changed then either
    few.game(kUsable + 20);
    few.mod("a.mod", 20000, 10);
    Game other;
    const State untouched(other);
    const Result r2 = run(other, few);
    CHECK(r2.over == 30 && !r2.written && r2.aliases.empty() && r2.eligible == 10 && untouched.untouched(other));
}

void what_the_game_shares_stays() {
    List list;
    list.game(kUsable - 100);
    list.mod("a.mod", 20000, 110);
    // A mod material naming the game's textures (by where it lies), a mod's new pixels for a game texture (same hash, not new
    // content), and a texture the game and a mod both name.
    for (uint32_t id = 100; id < 400; ++id) list.use(id, BC5, "z.reuses");
    for (uint32_t id = 400; id < 700; ++id) list.mods[list.pointers[id - 1]] = "y.retexture";
    for (uint32_t id = 50000; id < 50005; ++id) list.use(id, BC5, "z.reuses");  // the game's, named by no material of its own
    list.use(20000, BC5);  // now the game names a.mod's first one too
    Game game;
    const Result r = run(game, list);
    CHECK(r.over == 15 && r.aliases.size() == 15);
    const auto lost = replaced(boot(game, list));
    CHECK(lost.size() == 15 && !lost.count(20000));
    for (const uint32_t id : lost) CHECK(id > 20000 && id < 20110);
}

void a_texture_of_two_mods_counts_once_for_the_first() {
    List list;
    list.game(kUsable - 99);
    list.mod("b.mod", 20000, 100);
    for (uint32_t i = 0; i < 100; ++i) list.use(20000 + i, i % 3 == 0 ? BC5 : i % 3 == 1 ? BC1 : BC7S, "a.mod");
    Game game;
    const Result r = run(game, list);
    CHECK(r.over == 1 && r.warning.find("a.mod 1 of 100") != std::string::npos && r.warning.find("b.mod") == std::string::npos);
    boot(game, list);
}

void each_kind_gets_a_plain_one_like_itself() {
    List list;
    list.game(kUsable - 6);
    const auto add = [&](uint32_t id, uint8_t format, std::array<uint8_t, 4> c) {
        list.use(id, format, "a.mod");
        list.added.insert(id);
        list.colours[id] = c;
    };
    add(20001, BC5, {129, 127, 0, 255});
    add(20002, BC7, {128, 130, 250, 255});  // a normal map kept as BC7
    add(20003, BC7, {0, 150, 240, 200});    // a surface map
    add(20004, BC4, {40, 40, 40, 255});
    add(20005, BC7S, {4, 2, 0, 255});  // nearly black: a glow map, which must stay dark
    add(20006, BC7S, {180, 150, 120, 255});
    add(20007, BC4, {200, 200, 200, 255});  // mostly on, as a cut-out or roughness mask: never the mask that is off
    for (uint32_t id = 40000; id < 40006; ++id) list.use(id, BC1);  // over by 7: every one of the mod's must go
    Game game;
    const Result r = run(game, list);
    CHECK(r.over == 7 && r.aliases.size() == 7);
    const auto shows = boot(game, list);
    CHECK(shows.at(20001) == 1 && shows.at(20002) == 1 && shows.at(20003) == 3);
    CHECK(shows.at(20004) == 5 && shows.at(20005) == 8 && shows.at(20006) == 7 && shows.at(20007) == 6);
}

// Nothing reads an HDR texture's colour, so none of the game's is known to be dark: a mod's stays as it is.
void an_hdr_texture_is_never_left_out() {
    List list;
    list.game(kUsable - 100);
    list.mod("a.mod", 20000, 99);
    list.use(31000, HDR, "a.mod");
    list.added.insert(31000);
    list.use(40000, BC1);
    Game game;
    const Result r = run(game, list);
    CHECK(r.over == 1 && r.eligible == 99);
    CHECK(!replaced(boot(game, list)).count(31000));
}

void a_map_that_reads_differently_is_left_alone() {
    List list;
    list.game(kUsable - 299);
    list.mod("a.mod", 20000, 300);
    const auto refused = [&](auto change) {
        Game game;
        change(game);
        const State before(game);
        const Result r = run(game, list);
        CHECK(!r.written && before.untouched(game) && !r.warning.empty());
    };
    refused([](Game& g) { put(g.map() + kMapCount, uint32_t{2}); });
    refused([](Game& g) { put(g.map() + kMapCapacity, uint64_t{g.buckets / 2}); });  // fewer than two buckets a place
    refused([](Game& g) { put(g.map() + kMapThreshold, uint32_t{30000}); });
    refused([](Game& g) { put(g.map() + kMapBits, static_cast<uint64_t*>(nullptr)); });
    refused([](Game& g) { g.bits[5] = 4; });
    // A build Kiln does not know: no renderer is handed in, and the lines still say what fills the table.
    const Result none = relieve(
        nullptr, list.pointers.data(), list.pointers.size(),
        [&](const Hash&, const uint8_t* p) { return list.mods.count(p) ? list.mods.at(p) : std::string{}; },
        [&](const Hash& h) { return list.added.count(h[2]) > 0; }, [](const Hash&, uint8_t, const uint8_t*, uint8_t*) { return false; });
    CHECK(!none.written && none.aliases.empty() && none.over == 1 && !none.fill.empty());
    CHECK(none.warning.find("cannot make room on this game build") != std::string::npos);
}

// The limit comes from the renderer's own map: a bigger table (another repair) moves it, and the lines with it.
void a_bigger_table_moves_the_limit() {
    constexpr uint32_t places = 20480;
    List fits;
    fits.game(places - 1 - 300);
    fits.mod("a.mod", 30000, 300);
    Game roomy(places);
    const Result r = run(roomy, fits);
    CHECK(r.usable == places - 1 && !r.over && r.warning.empty() && roomy.count() == 1);
    CHECK(r.fill.find("20,479 of 20,479, 0 free") != std::string::npos);
    CHECK(replaced(boot(roomy, fits)).empty());

    List over;
    over.game(places - 300);
    over.mod("a.mod", 30000, 300);
    Game game(places);
    const Result one = run(game, over);
    CHECK(one.over == 1 && one.written && one.warning.find("1 more than the game's 20,479 (20,480 in all)") != std::string::npos);
    CHECK(replaced(boot(game, over)).size() == 1 && game.count() == places);

    ka::shapes::Census census(places);
    for (const uint8_t* d : over.pointers) census.note(d, [](const Hash&, const uint8_t*) { return std::string{}; });
    CHECK(census.saturated() && census.line(true).find("at least 20,480 texture hashes of 20,479 usable") != std::string::npos);
}

void the_games_reference_count_is_not_overrun() {
    List list;
    list.game(kUsable - 99);
    list.mod("a.mod", 20000, 100);
    for (uint32_t i = 0; i < 70000; ++i) list.use(1, BC5, {}, 16);  // the flat normal map is named by very many materials
    Game game;
    const Result r = run(game, list);
    CHECK(r.over == 1 && r.aliases.size() == 1);
    const auto shows = boot(game, list);
    const auto lost = replaced(shows);
    // The one other plain normal map leans: rather a surface map goes, and gets the plain surface.
    CHECK(lost.size() == 1 && shows.at(*lost.begin()) == 3);
}

void the_lines_below_the_limit() {
    List list;
    list.game(kUsable - 800);
    for (uint32_t m = 0; m < 12; ++m) list.mod("mod" + std::to_string(10 + m), 20000 + m * 100, 20 + m);
    const uint32_t total = kUsable - 800 + 306;  // 20 + 21 + ... + 31
    Game game;
    const Result r = run(game, list);
    CHECK(r.total == total && r.warning.empty());
    CHECK(r.fill.find("streamed textures: 15,889 of 16,383, 494 free") == 0);
    CHECK(r.fill.find("mod21 31, mod20 30") != std::string::npos && r.fill.find("mod12 22, and 2 more mods") != std::string::npos);
    CHECK(r.fill.find("mod11 ") == std::string::npos);

    List roomy;
    roomy.game(kUsable - 500);
    Game other;
    CHECK(run(other, roomy).fill.empty());
}

// A loader's journal also names a content a mod made whose bytes the game already has (its own flat normal map). What
// the game ships is read from its archive as it was before the loader; such a content is the game's.
void what_the_game_ships_is_never_a_mods() {
    const auto dir = std::filesystem::temp_directory_path() / ("kiln-originals-" + std::to_string(std::random_device{}()));
    std::filesystem::create_directory(dir);
    const Hash shipped = hash_of(1), also = hash_of(3), made = hash_of(20000);
    const auto kfc = [&](const char* name, uint32_t count, const std::vector<Hash>& keys) {
        std::vector<uint8_t> bytes(0x50 + keys.size() * sizeof(Hash), 0);
        std::memcpy(bytes.data(), "KFC4", 4);
        put(bytes.data() + 0x48, uint32_t{8});  // the keys follow the offset and the count
        put(bytes.data() + 0x4c, count);
        std::memcpy(bytes.data() + 0x50, keys.data(), keys.size() * sizeof(Hash));
        std::ofstream(dir / name, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        return dir / name;
    };
    Originals game(kfc("game.kfc", 2, {also, shipped}));
    CHECK(game.has(shipped) && game.has(also) && !game.has(made) && !game.failed());

    const auto not_asked = [] { CHECK(false); return 0; };
    CHECK(brought(made, false, not_asked, true, game));      // written into the game's files, and new
    CHECK(!brought(shipped, false, not_asked, true, game));  // written again by a mod: the game's
    CHECK(!brought(made, false, not_asked, false, game));    // named by no mod
    CHECK(brought(made, true, [] { return 0; }, false, game));
    CHECK(!brought(shipped, true, [] { return 1; }, true, game));
    CHECK(!brought(made, true, [] { return -1; }, true, game));

    // A file that cannot be read answers yes, so nothing it should have vouched for is left out.
    std::ofstream(dir / "junk.kfc") << "not an archive";
    for (const auto& file : {dir / "junk.kfc", dir / "missing.kfc", kfc("short.kfc", 100, {shipped})}) {
        Originals unread(file);
        CHECK(!unread.failed());  // not looked at before it is asked
        CHECK(unread.has(made) && unread.failed() && !brought(made, false, not_asked, true, unread));
    }
    std::filesystem::remove_all(dir);
}

int main() {
    below_the_limit_nothing_changes();
    over_by_one();
    over_by_200_from_the_biggest_mod();
    several_mods_in_a_fixed_order_and_kind_order();
    only_the_games_textures_over_the_limit();
    what_the_game_shares_stays();
    a_texture_of_two_mods_counts_once_for_the_first();
    each_kind_gets_a_plain_one_like_itself();
    an_hdr_texture_is_never_left_out();
    a_map_that_reads_differently_is_left_alone();
    a_bigger_table_moves_the_limit();
    the_games_reference_count_is_not_overrun();
    the_lines_below_the_limit();
    what_the_game_ships_is_never_a_mods();
    std::puts("PASS assets.stream_limit: below the limit unchanged, over by 1, 200 and several mods, shared and game-only textures, stand-ins");
}
