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
            {11, BC1, {128, 128, 128, 255}}, {12, BC7S, {128, 128, 128, 0}},  // grey: a surface map, and a see-through colour
            {13, BC7S, {26, 26, 26, 255}},   {14, BC1, {0, 128, 255, 255}},
        };
        for (const auto& t : kPlain) {
            use(t.id, t.format, {}, 16);
            colours[t.id] = t.c;
        }
        for (uint32_t i = static_cast<uint32_t>(std::size(kPlain)) + 1; i <= total; ++i) use(i, i % 3 == 0 ? BC5 : i % 3 == 1 ? BC1 : BC7S);
        use(12, BC7S, {}, 16);  // the see-through grey is named more than the solid one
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

// A start within the limit: nothing that could read a file is asked.
Result run_within(Game& game, const List& list) {
    return relieve(
        game.renderer.data(), list.pointers.data(), list.pointers.size(),
        [&](const Hash&, const uint8_t* p) { return list.mods.count(p) ? list.mods.at(p) : std::string{}; },
        [](const Hash&) -> bool { CHECK(false && "the game's files are asked"); return false; },
        [](const Hash&, uint8_t, const uint8_t*, uint8_t*) -> bool { CHECK(false && "a texture is read"); return false; });
}

std::vector<uint8_t> bytes_of(const List& list) {
    std::vector<uint8_t> out;
    for (const auto& d : list.all) out.insert(out.end(), d->bytes, d->bytes + sizeof d->bytes);
    return out;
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
void within_the_limit_nothing_changes() {
    for (const uint32_t game_textures : {5000u, kUsable - 700, kUsable - 300}) {  // far below, near, and exactly at the limit
        List list;
        list.game(game_textures);
        list.mod("a.mod", 20000, 300);
        Game plain, hooked;
        const State before(hooked);
        const auto descriptors = bytes_of(list);
        const auto pointers = list.pointers;
        const Result r = run_within(hooked, list);
        CHECK(r.aliases.empty() && !r.over && !r.written && r.warning.empty());
        CHECK(r.fill.empty() == (game_textures == 5000));
        CHECK(before.untouched(hooked) && bytes_of(list) == descriptors && list.pointers == pointers);
        const auto without = boot(plain, list), with = boot(hooked, list);
        CHECK(with == without && plain.records == hooked.records && plain.count() == hooked.count());
        CHECK(plain.keys == hooked.keys && plain.values == hooked.values && plain.bits == hooked.bits);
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
    // The normal and surface maps of the biggest, then of the two equal ones those of the first by name. No colour yet.
    CHECK(std::count_if(a.begin(), a.end(), [](uint32_t id) { return id < 21000; }) == 400);
    CHECK(std::count_if(a.begin(), a.end(), [](uint32_t id) { return id >= 25000 && id < 26000; }) == 300);
    for (const uint32_t id : a) CHECK(id < 30000 && (id - (id < 25000 ? 20000 : 25000)) % 3 != 2);

    // Past the biggest mod's normal maps come its surface maps, before a second mod is touched.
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

    // Colour maps only when no other map of any mod is left, and then the biggest mod's first.
    List far;
    far.game(kUsable - 200);
    far.mod("a.one", 20000, 600);
    far.mod("b.two", 25000, 300);
    Game full;
    CHECK(run(full, far).over == 700);
    const auto most = replaced(boot(full, far));
    const auto colours = [&](uint32_t from, uint32_t n) {
        return std::count_if(most.begin(), most.end(), [&](uint32_t id) { return id >= from && id < from + n && (id - from) % 3 == 2; });
    };
    CHECK(most.size() == 700 && colours(20000, 600) == 100 && colours(25000, 300) == 0);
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
    CHECK(r2.warning.find("and Kiln can leave out only 10 of them (only textures that mods added), so the game stops at start") != std::string::npos);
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
    add(20002, BC7, {115, 128, 250, 255});  // a normal map kept as BC7: no likeness, and the grey one at least does not lean
    add(20003, BC7, {0, 190, 240, 200});    // a surface map
    add(20004, BC4, {40, 40, 40, 255});
    add(20005, BC7S, {4, 2, 0, 255});  // nearly black: a glow map, which must stay dark
    add(20006, BC7S, {180, 150, 120, 255});
    add(20007, BC4, {200, 200, 200, 255});  // mostly on, as a cut-out or roughness mask: never the mask that is off
    for (uint32_t id = 40000; id < 40006; ++id) list.use(id, BC1);  // over by 7: every one of the mod's must go
    Game game;
    const Result r = run(game, list);
    CHECK(r.over == 7 && r.aliases.size() == 7);
    const auto shows = boot(game, list);
    CHECK(shows.at(20001) == 1 && shows.at(20002) == 11 && shows.at(20003) == 3);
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
    CHECK(none.warning.find("and Kiln cannot leave any out on this game build, so the game stops") != std::string::npos);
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
    CHECK(census.saturated() && census.line({true, places}).find("at least 20,480 texture hashes of 20,479 usable") != std::string::npos);
}

// stream_room.h: the device gave no range for 20,480, so the map, made for 20,480, stops at 16,384. And a map that can't be read
// in a start whose renderer was made for 20,480.
void the_number_of_this_start_counts() {
    List over;
    over.game(kUsable - 300);
    over.mod("a.big", 50000, 301);
    Game short_range(20480);
    put(short_range.map() + kMapThreshold, uint32_t{16384});
    CHECK(table_of(short_range.renderer.data()).ok && short_range.buckets == 65536);
    const Result r = run(short_range, over);
    CHECK(r.usable == kUsable && r.over == 1 && r.written && replaced(boot(short_range, over)).size() == 1 && short_range.count() == 16384);

    const auto& list = over.pointers;
    const auto nobody = [](const Hash&, const uint8_t*) { return std::string(); };
    const auto no = [](const Hash&) { return false; };
    const auto unread = [](const Hash&, uint8_t, const uint8_t*, uint8_t*) { return false; };
    const Result large = relieve(nullptr, list.data(), list.size(), nobody, no, unread, 20480);
    CHECK(large.usable == 20479 && !large.over && large.warning.empty() && !large.written);
    CHECK(relieve(nullptr, list.data(), list.size(), nobody, no, unread).over == 1);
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

// A foliage card's four maps (keen::CardClusterResource): right behind each other in one block.
struct Cards {
    alignas(8) uint8_t bytes[4 * 0x58]{};
};
void a_foliage_cards_maps_always_stay() {
    List list;
    list.game(kUsable - 2);
    Cards cards;
    static constexpr uint8_t kFormats[] = {BC4, BC1S, BC7, BC1};  // shape, colour, surface, and a normal map in BC1
    for (uint32_t i = 0; i < 4; ++i) {
        uint8_t* d = cards.bytes + i * 0x58;
        put(d, uint16_t{1024});
        put(d + 2, uint16_t{1024});
        d[5] = kFormats[i];
        put(d + 8, hash_of(20000 + i));
        list.pointers.push_back(d);
        list.mods[d] = "a.trees";
        list.added.insert(20000 + i);
        list.colours[20000 + i] = {100, 30, 40, 255};
    }
    list.mod("b.small", 25000, 2);  // a normal and a surface map
    Game game;
    const Result r = run(game, list);
    CHECK(r.over == 4 && r.eligible == 2 && !r.written && r.warning.find("only 2 of them") != std::string::npos);

    List one;  // and a card's shape that a model of the mod uses too
    one.game(kUsable - 5);
    for (uint32_t i = 0; i < 4; ++i) {
        const uint8_t* d = cards.bytes + i * 0x58;
        one.pointers.push_back(d);
        one.mods[d] = "a.trees";
        one.added.insert(20000 + i);
    }
    one.use(20000, BC4, "a.trees");
    one.mod("b.small", 25000, 2);
    Game other;
    CHECK(run(other, one).over == 1);
    CHECK(replaced(boot(other, one)) == std::set<uint32_t>{25000});
}

// What a stand-in may not do: hide a model, light it up, or turn a surface into something else. Textures without a good likeness
// stay as long as any other can go.
void a_poor_likeness_goes_last_and_hides_nothing() {
    const auto make = [](uint32_t room) {
        auto list = std::make_unique<List>();
        list->game(kUsable - room);
        const auto add = [&](uint32_t id, uint8_t format, std::array<uint8_t, 4> c, const char* mod = "a.mod") {
            list->use(id, format, mod);
            list->added.insert(id);
            list->colours[id] = c;
        };
        add(20001, BC7S, {110, 90, 70, 127});   // leaves: cut out where alpha is low
        add(20002, BC7S, {250, 128, 20, 255});  // orange: no plain one is near it
        add(20003, BC7, {138, 112, 226, 255});  // half metal, which is no normal map
        add(20004, BC7S, {30, 12, 2, 255});     // a dim glow map: the grey one would light the whole model
        add(20005, BC7S, {120, 110, 100, 255}, "b.mod");
        add(20006, BC4, {120, 120, 120, 255}, "b.mod");
        list->use(20007, BC7S, "a.mod");        // one that cannot be read
        list->added.insert(20007);
        return list;
    };
    Game few;
    const auto list = make(5);  // over by 2
    CHECK(run(few, *list).over == 2);
    auto shows = boot(few, *list);
    CHECK(replaced(shows) == (std::set<uint32_t>{20004, 20005}));  // the mask is 120 from off and 135 from on: no likeness here
    CHECK(shows.at(20004) == 8 && shows.at(20005) == 7);

    Game all;
    const auto whole = make(0);  // over by 7: every one
    CHECK(run(all, *whole).written);
    shows = boot(all, *whole);
    CHECK(replaced(shows).size() == 7);
    CHECK(shows.at(20001) == 7);   // the solid grey, never the see-through one
    CHECK(shows.at(20003) == 11);  // stays half a metal, and its shade is not black
    CHECK(shows.at(20004) == 8 && shows.at(20006) == 5 && shows.at(20007) == 8);
    for (const auto& [id, got] : shows) CHECK(got != 12 || id == 12);
}

// A mod that brings a texture the game ships too, its own flat normal map say: the name goes by the bytes, but it is the game's.
void the_games_bytes_from_a_mod_stay_the_games() {
    List list;
    list.game(kUsable - 99);
    list.mods[list.pointers[0]] = "a.mod";   // the flat normal map, every descriptor of it
    list.mods[list.pointers[99]] = "a.mod";  // and a picture
    list.mod("a.mod", 20000, 100);
    Game game;
    const Result r = run(game, list);
    CHECK(r.over == 1 && r.written && r.warning.find("a.mod 1 of 100") != std::string::npos);
    CHECK(r.fill.find("game or unknown 16,284, a.mod 100") != std::string::npos);
    const auto shows = boot(game, list);
    CHECK(replaced(shows).size() == 1 && shows.at(*replaced(shows).begin()) == 1);
}

void the_lines_name_ten_mods_and_say_why() {
    List list;
    list.game(kUsable - 24);
    for (uint32_t m = 0; m < 12; ++m) list.mod("mod" + std::to_string(10 + m), 20000 + m * 100, 3);
    Game game;
    const Result r = run(game, list);
    CHECK(r.over == 12 && r.written);
    CHECK(r.warning.find("mod10 2 of 3, mod11 2 of 3") != std::string::npos && r.warning.find("and 2 more mods") == std::string::npos);
    List more;
    more.game(kUsable - 12);
    for (uint32_t m = 0; m < 12; ++m) more.mod("mod" + std::to_string(10 + m), 20000 + m * 100, 3);
    Game full;
    const Result all = run(full, more);
    CHECK(all.over == 24 && all.written);
    CHECK(all.warning.find(": mod10 2 of 3,") != std::string::npos && all.warning.find("mod19 2 of 3, and 2 more mods. To get them all back") != std::string::npos);

    // More than the map has room for, and every normal map too much for the one flat one: two reasons, neither is the game's build.
    List huge;
    huge.game(8000);
    huge.mod("a.big", 50000, 21000);
    Game small;
    const State before(small);
    const Result no = run(small, huge);
    CHECK(no.over == 12617 && !no.written && before.untouched(small));
    CHECK(no.warning.find("and Kiln cannot leave out that many, so the game stops") != std::string::npos);
}

// Any mixture: the game starts, its own textures and the cards show themselves, a stand-in is the game's and of the same kind, and
// the order of the list changes nothing.
void any_mixture_starts_with_the_games_own_untouched() {
    std::mt19937 random(536);
    const auto upto = [&](uint32_t n) { return static_cast<uint32_t>(random() % n); };
    static constexpr uint8_t kFormats[] = {BC1, BC1S, BC4, BC5, BC7, BC7S, HDR};
    for (int round = 0; round < 12; ++round) {
        List list;
        list.game(kUsable - 600 + upto(200));
        std::map<uint32_t, uint8_t> format;
        for (const uint8_t* d : list.pointers) format[id_of(d)] = d[5];
        const uint32_t mods = 1 + upto(14);
        for (uint32_t i = 0; i < 1500; ++i) {
            const uint32_t id = 20000 + i, mod = upto(mods);
            format[id] = kFormats[upto(7)];
            list.use(id, format[id], "mod" + std::to_string(mod));
            if (!upto(9)) list.use(id, format[id], "mod" + std::to_string(upto(mods)));  // another mod's model uses it
            if (!upto(40)) list.use(id, format[id]);                                     // and somebody unknown
            list.added.insert(id);
            if (upto(20)) list.colours[id] = {uint8_t(upto(256)), uint8_t(upto(256)), uint8_t(upto(256)), uint8_t(upto(4) ? 255 : upto(256))};
        }
        Game game, again;
        const Result r = run(game, list);
        CHECK(r.over >= 900 && r.written && r.aliases.size() == r.over);
        const auto shows = boot(game, list);
        CHECK(game.count() == kUsable + 1 && game.teardown() == kUsable);
        for (const uint32_t id : replaced(shows)) {
            CHECK(id >= 20000 && shows.at(id) <= 14 && shows.at(id) != 12 && shows.at(id) != 2);
            CHECK(kind_of(format.at(id)) == kind_of(format.at(shows.at(id))) && format.at(id) != HDR);
        }
        std::shuffle(list.pointers.begin(), list.pointers.end(), random);
        const Result other = run(again, list);
        CHECK(other.warning == r.warning && other.fill == r.fill && boot(again, list) == shows);
    }
}

// A mod's name goes by the bytes, also when the game has them already (its own flat normal map): a loader's journal lists them.
// What the game ships is read from its archive as it was before the loader; such a content is the game's.
void what_the_game_ships_is_never_a_mods() {
    const auto dir = std::filesystem::temp_directory_path() / ("kiln-originals-" + std::to_string(std::random_device{}()));
    std::filesystem::create_directory(dir);
    const Hash shipped = hash_of(1), also = hash_of(3), made = hash_of(20000);
    const auto kfc = [&](const char* name, const std::string& tag, uint32_t count, const std::vector<Hash>& keys) {
        std::vector<uint8_t> bytes(0x50 + keys.size() * sizeof(Hash) + tag.size(), 0);
        std::memcpy(bytes.data(), "KFC4", 4);
        put(bytes.data() + 0x10, static_cast<uint32_t>(0x50 - 0x10 + keys.size() * sizeof(Hash)));  // the tag follows the keys
        put(bytes.data() + 0x14, static_cast<uint32_t>(tag.size()));
        put(bytes.data() + 0x48, uint32_t{8});  // the keys follow the offset and the count
        put(bytes.data() + 0x4c, count);
        std::memcpy(bytes.data() + 0x50, keys.data(), keys.size() * sizeof(Hash));
        std::memcpy(bytes.data() + 0x50 + keys.size() * sizeof(Hash), tag.data(), tag.size());
        std::ofstream(dir / name, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        return dir / name;
    };
    const auto none = dir / "none.kfc";
    const auto patched = kfc("game.kfc", "build-2", 3, {also, shipped, made}), copy = kfc("game.kfc.bak", "build-2", 2, {also, shipped});
    Originals game(copy, patched);
    CHECK(game.has(shipped) && game.has(also) && !game.has(made) && !game.failed() && game.from_copy());

    const auto here = [] { return 1; };
    const auto missing = [] { return 0; };
    const auto unknown = [] { return -1; };
    CHECK(added_content(made, true, here, game));      // written into the game's files, and new
    CHECK(!added_content(shipped, true, here, game));  // brought again by a mod: the game's
    CHECK(added_content(made, true, missing, game) && added_content(made, false, missing, game));  // served by Kiln
    CHECK(added_content(made, true, unknown, game) && !added_content(shipped, true, unknown, game));
    Originals unasked(none, none);
    CHECK(!added_content(made, false, here, unasked) && !added_content(made, false, unknown, unasked));  // named by no mod
    CHECK(added_content(made, true, missing, unasked) && !unasked.failed());                             // no file is read for these

    // A copy from before a game update does not know what the new game ships: the installed file answers.
    Originals updated(kfc("old.kfc.bak", "build-1", 1, {also}), patched);
    CHECK(updated.has(shipped) && updated.has(made) && !updated.from_copy() && !updated.failed());
    Originals unpatched(none, kfc("plain.kfc", "build-2", 2, {shipped, also}));
    CHECK(unpatched.has(shipped) && !unpatched.has(made) && !unpatched.from_copy());

    // A file that cannot be read answers yes, so nothing it should have vouched for is left out.
    std::ofstream(dir / "junk.kfc") << "not an archive";
    for (const auto& file : {dir / "junk.kfc", none, kfc("short.kfc", "build-2", 100, {shipped})}) {
        Originals unread(none, file);
        CHECK(!unread.failed());  // not looked at before it is asked
        CHECK(unread.has(made) && unread.failed() && !added_content(made, true, here, unread));
    }
    Originals bad_copy(dir / "junk.kfc", patched);
    CHECK(bad_copy.has(made) && bad_copy.failed() && bad_copy.from_copy());
    std::filesystem::remove_all(dir);
}

int main() {
    within_the_limit_nothing_changes();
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
    the_number_of_this_start_counts();
    the_games_reference_count_is_not_overrun();
    the_lines_below_the_limit();
    a_foliage_cards_maps_always_stay();
    a_poor_likeness_goes_last_and_hides_nothing();
    the_games_bytes_from_a_mod_stay_the_games();
    the_lines_name_ten_mods_and_say_why();
    any_mixture_starts_with_the_games_own_untouched();
    what_the_game_ships_is_never_a_mods();
    std::puts("PASS assets.stream_limit: within the limit unchanged, over by 1, 200 and several mods, shared and game-only textures, stand-ins");
}
