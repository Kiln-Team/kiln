// SPDX-License-Identifier: MIT
// The mods' shapes in the building menu (shape_menu.cpp, kiln#541): the production wrapper around a copy of the game's own fill,
// with the menu's drawer before and after it (client 27410447: fill 0xd2c7f0, sort 0xb10c80, drawer 0xc4d353, page resize 0xda0b30).
// Without the wrapper the copy stops at a page's 17th shape as the game does.
#include "../shape_menu.cpp"
#include "../merge.h"

#include <cassert>
#include <map>
#include <random>
#include <set>

namespace kwt::shape_menu {
namespace {

struct GameStopped {};  // "No allocator set in BaseDynamicArray"

Guid16 guid(const char* text) {
    Guid g;
    assert(Guid::parse(text, &g));
    return g.b;
}
const Guid16 kWalls = guid("81b28452-7dd2-4c55-bdf1-e1b807026e2e"), kRoofs = guid("362935bc-2730-43eb-9b5c-3dca9071125f"),
             kTerrain = guid("256c43ba-dd20-4369-b3bf-f49c671a59ec"), kNoPool{};
const Guid16 kSingle = guid("9106f01c-48a2-4cb5-9509-77e94668f456"), kTwo = guid("8e92d645-6a00-45d1-9d7c-8dbcd1ea5c4c"),
             kFour = guid("9a3c676c-008e-4aa4-acde-af2a9a986b75"), kGround = guid("98ee23e9-c001-4b0f-b97b-23feab653d30"),
             kHammer = guid("f2b2d255-1a38-4cde-ad84-7b9cfefe4788");

// An item as the fill sees it: a clone of Kiln's has its base's tags, and its base's pool unless the mod gave it one of its own.
struct Item {
    Guid16 pool, tag;
    uint32_t nominator, denominator;
    bool hammer = false;
};
std::map<uint32_t, Item> g_items;
std::vector<uint32_t> g_list;  // ItemRegistryResource.blueprints as served
int g_lines = 0, g_fills = 0;
bool g_feature = true, g_gate = true;
void* g_hook = nullptr;

// The page as the drawer makes it, with what lies behind it on the stack.
struct Drawn {
    Page page;
    uint64_t guard[9];
    void open() {
        std::memset(static_cast<void*>(&page), 0xcd, sizeof page);
        page.rows = page.own, page.count = 0, page.capacity = kPlaces, page.grow = &g_fills, page.allocator = 0;
        for (uint64_t& g : guard) g = 0xfeedbeeffeedbeef;
    }
    // BaseDynamicArray::resize(page, 0, false)
    void close() {
        if (page.capacity > kPlaces) throw GameStopped{};  // it frees the rows through the allocator it does not have
        page.count = 0, page.capacity = 0, page.rows = nullptr;
    }
    void check() const {
        for (uint64_t g : guard) assert(g == 0xfeedbeeffeedbeef);
    }
    std::vector<uint32_t> ids() const {
        std::vector<uint32_t> v;
        for (uint64_t i = 0; i < page.count; ++i) v.push_back(page.rows[i].item);
        return v;
    }
};
static_assert(sizeof(Drawn) == 0x4b0 + 0x40 && offsetof(Drawn, guard) == 0x28 + 16 * 72);

bool smaller(const Row& a, const Row& b) { return uint64_t{a.nominator} * b.denominator < uint64_t{b.nominator} * a.denominator; }
// The game's sort: a stable insertion sort up to 16 rows, a quicksort past them. The quicksort keeps no order among equal sizes; here it is turned around.
void game_sort(Row* rows, uint64_t n) {
    std::stable_sort(rows, rows + n, smaller);
    if (n <= 16) return;
    for (uint64_t i = 0; i < n;) {
        uint64_t j = i;
        while (j < n && !smaller(rows[i], rows[j])) ++j;
        std::reverse(rows + i, rows + j);
        i = j;
    }
}
void __fastcall game_fill(Page* page, const Guid16* pool, const Guid16* tag) {
    ++g_fills;
    for (uint32_t id : g_list) {
        const auto it = g_items.find(id);
        if (it == g_items.end() || it->second.hammer) continue;
        if (*pool != kNoPool && it->second.pool != *pool) continue;
        if (it->second.tag != *tag) continue;
        if (page->count + 1 > page->capacity) throw GameStopped{};
        Row row{};
        row.head = 0xc0de, row.item = id, row.rest[7] = id ^ 0x5a5a5a5a, row.nominator = it->second.nominator, row.denominator = it->second.denominator;
        page->rows[page->count++] = row;
    }
    game_sort(page->rows, page->count);
}

using Lists = std::array<std::vector<uint32_t>, 6>;
// One frame of the menu: blocks (walls, roofs, terrain), walls 2 m, walls 4 m, roofs 2 m, roofs 4 m, terrain.
enum { kBlocks, kWall2, kWall4, kRoof2, kRoof4, kEarth };
Lists draw(bool hooked = true) {
    const Fill fill = hooked && g_hook ? reinterpret_cast<Fill>(g_hook) : &game_fill;
    Drawn pages[6];
    for (Drawn& p : pages) p.open();
    const std::tuple<int, const Guid16*, const Guid16*> calls[] = {{kBlocks, &kWalls, &kSingle}, {kBlocks, &kRoofs, &kSingle}, {kBlocks, &kTerrain, &kSingle},
                                                                  {kWall2, &kWalls, &kTwo},     {kWall4, &kWalls, &kFour},    {kRoof2, &kRoofs, &kTwo},
                                                                  {kRoof4, &kRoofs, &kFour},    {kEarth, &kTerrain, &kGround}};
    for (const auto& [p, pool, tag] : calls) fill(&pages[p].page, pool, tag);
    Lists out;
    for (int p = 0; p < 6; ++p) {
        const Page& page = pages[p].page;
        pages[p].check();
        assert(page.capacity == kPlaces && page.count <= kPageRows && (page.count > kPlaces || page.rows == page.own));
        out[p] = pages[p].ids();
        for (uint64_t i = 0; i < page.count; ++i) assert(page.rows[i].head == 0xc0de && page.rows[i].rest[7] == (page.rows[i].item ^ 0x5a5a5a5a));
    }
    for (Drawn& p : pages) p.close(), p.check();
    return out;
}

// The game's 52 listed shapes, by page, as its data has them: 5 single blocks, 10 walls of 2 m and of 4 m, 7 roofs of each, 8 terrain shapes, and hammers.
std::vector<uint32_t> game_shapes() {
    g_items.clear();
    std::vector<uint32_t> ids;
    uint32_t next = 1000;
    const auto some = [&](int n, const Guid16& pool, const Guid16& tag, bool hammer = false) {
        for (int i = 0; i < n; ++i, next += 7) {
            g_items[next] = {pool, tag, static_cast<uint32_t>(1 + (i * 5) % 4), static_cast<uint32_t>(1 + i % 2), hammer};
            ids.push_back(next);
        }
    };
    some(10, kWalls, kFour), some(7, kRoofs, kFour), some(3, kWalls, kSingle), some(10, kWalls, kTwo), some(8, kTerrain, kGround);
    some(1, kRoofs, kSingle), some(7, kRoofs, kTwo), some(1, kTerrain, kSingle), some(5, kNoPool, kHammer, true);
    assert(ids.size() == 52);
    return ids;
}
std::vector<uint32_t> add_shapes(int n, uint32_t from, const Guid16& pool, const Guid16& tag) {
    std::vector<uint32_t> ids;
    for (int i = 0; i < n; ++i) {
        const uint32_t id = from + (static_cast<uint32_t>(i) * 617053u) % 1000003;  // ids are hashes: their order says nothing
        assert(g_items.emplace(id, Item{pool, tag, 2, 1}).second);
        ids.push_back(id);
    }
    return ids;
}

KilnApi fake_api() {
    KilnApi api{};
    api.service = +[](KilnStr, uint32_t) -> const void* { return nullptr; };
    api.log = +[](KilnOwner, int32_t level, KilnStr line) {
        assert(level == KILN_LOG_WARN && line.len > 40);
        ++g_lines;
    };
    api.feature = +[](KilnStr name) -> bool {
        assert(std::string(name.ptr, name.len) == "ui.shape_menu");
        return g_feature;
    };
    return api;
}
const KilnApi g_fake = fake_api();

// What worldtables.cpp does at a start: the served list, and the wrapper when a mod has a shape.
void start(const std::vector<uint32_t>& game, const std::vector<uint32_t>& mods, std::vector<OwnPool> pools = {}) {
    disarm();
    g_list = game;
    g_list.insert(g_list.end(), mods.begin(), mods.end());
    g_lines = 0, g_told_long = g_told_odd = false;
    std::string why;
    if (!mods.empty()) assert(arm(&g_fake, 1, Menu{g_list, game.size(), std::move(pools)}, &why) && armed());
}
bool stops(auto&& what) {
    try {
        what();
        return false;
    } catch (GameStopped) {
        return true;
    }
}
bool starts_with(const std::vector<uint32_t>& v, const std::vector<uint32_t>& head) { return v.size() >= head.size() && std::equal(head.begin(), head.end(), v.begin()); }
std::vector<uint32_t> behind(const std::vector<uint32_t>& v, size_t n) { return {v.begin() + static_cast<std::ptrdiff_t>(n), v.end()}; }

void no_shape() {
    start(game_shapes(), {});
    assert(!g_hook && !armed());  // nothing hooked, the list is the game's
    const Lists l = draw();
    assert(l[kBlocks].size() == 5 && l[kWall2].size() == 10 && l[kWall4].size() == 10 && l[kRoof2].size() == 7 && l[kRoof4].size() == 7 && l[kEarth].size() == 8);
}

void one_shape() {
    const auto game = game_shapes();
    start(game, {});
    const Lists before = draw();
    const auto wall = add_shapes(1, 50000, kWalls, kFour), roof = add_shapes(1, 3000000, kRoofs, kFour);
    for (const auto& [mine, page] : {std::pair{wall, kWall4}, {roof, kRoof4}}) {
        start(game, mine);
        const Lists l = draw();
        for (int p = 0; p < 6; ++p) {
            assert(starts_with(l[p], before[p]));  // the game's shapes keep their places and number keys
            assert(behind(l[p], before[p].size()) == (p == page ? mine : std::vector<uint32_t>{}));
        }
        assert(draw() == l && g_lines == 0);
    }
}

// The reporter's five shapes, of both kinds, and a scaled copy of a terrain shape: each on the page of the shape it is made from.
void roof_and_wall_shapes() {
    const auto game = game_shapes();
    start(game, {});
    const Lists before = draw();
    const auto walls = add_shapes(3, 50000, kWalls, kFour), roofs = add_shapes(2, 3000000, kRoofs, kFour), earth = add_shapes(1, 6000000, kTerrain, kGround);
    std::vector<uint32_t> mods{roofs[0], walls[0], earth[0], walls[1], roofs[1], walls[2]};
    start(game, mods);
    const Lists l = draw();
    assert(behind(l[kRoof4], before[kRoof4].size()) == roofs && behind(l[kWall4], before[kWall4].size()) == walls && behind(l[kEarth], before[kEarth].size()) == earth);
    assert(l[kBlocks] == before[kBlocks] && l[kWall2] == before[kWall2] && l[kRoof2] == before[kRoof2]);
}

// The list alone is not enough: the 17th shape of a page stops the game.
void seventeenth() {
    const auto game = game_shapes();
    const auto six = add_shapes(6, 50000, kWalls, kFour), seventh = add_shapes(1, 3000000, kWalls, kFour);
    auto mods = six;
    start(game, mods);
    assert(!stops([] { draw(false); }));
    assert(draw()[kWall4].size() == 16);
    mods.push_back(seventh[0]);
    start(game, mods);
    assert(stops([] { draw(false); }));
    const Lists l = draw();
    assert(l[kWall4].size() == 17 && behind(l[kWall4], 10) == mods);
}

// A start that fails after the longer list went to the game: taking the wrapper off then would stop the game at the 17th shape.
void served_list() {
    const auto game = game_shapes();
    const auto mods = add_shapes(7, 50000, kWalls, kFour);
    start(game, mods);
    served();
    disarm();
    assert(armed() && g_hook && draw()[kWall4].size() == 17);
    g_served = false;
    disarm();
    assert(!armed() && !g_hook && stops([] { draw(false); }));
}

void very_many() {
    const auto game = game_shapes();
    start(game, {});
    const Lists before = draw();
    const auto walls = add_shapes(2000, 50000, kWalls, kFour), roofs = add_shapes(117, 3000000, kRoofs, kFour), blocks = add_shapes(60, 6000000, kRoofs, kSingle),
               more = add_shapes(60, 9000000, kWalls, kSingle);
    std::vector<uint32_t> mods;
    for (size_t i = 0; i < 2000; ++i) {
        mods.push_back(walls[i]);
        if (i < roofs.size()) mods.push_back(roofs[i]);
        if (i < 60) mods.push_back(blocks[i]), mods.push_back(more[i]);
    }
    start(game, mods);
    const Lists l = draw();
    // What fits is there, from the first on; what does not is said once.
    assert(l[kWall4].size() == kPageRows && starts_with(l[kWall4], before[kWall4]) && starts_with(walls, behind(l[kWall4], 10)) && g_lines == 1);
    assert(l[kRoof4].size() == 124 && behind(l[kRoof4], 7) == roofs);
    // Three fills on one page: the game's in the game's order, then the mods' in the list's.
    std::vector<uint32_t> mixed;
    for (size_t i = 0; i < 60; ++i) mixed.push_back(blocks[i]), mixed.push_back(more[i]);
    assert(l[kBlocks].size() == 125 && starts_with(l[kBlocks], before[kBlocks]) && behind(l[kBlocks], 5) == mixed);
    for (int i = 0; i < 50; ++i) assert(draw() == l);
    assert(g_lines == 1);
}

// A shape with a material pool of the mod's own: the game never asks for that pool, its page is the one of the pool it was made with.
void own_pools() {
    const auto game = game_shapes();
    start(game, {});
    const Lists before = draw();
    const Guid16 glass = guid("11111111-2222-3333-4444-555555555555"), thatch = guid("99999999-2222-3333-4444-555555555555");
    const auto a = add_shapes(2, 50000, glass, kFour), b = add_shapes(1, 3000000, thatch, kFour), c = add_shapes(9, 6000000, kWalls, kFour);
    std::vector<uint32_t> mods{c[0], a[0], b[0], c[1], a[1]};
    mods.insert(mods.end(), c.begin() + 2, c.end());
    start(game, mods, {{glass, kWalls}, {thatch, kRoofs}});
    const Lists l = draw();
    std::vector<uint32_t> walls{c[0], a[0], c[1], a[1]};
    walls.insert(walls.end(), c.begin() + 2, c.end());
    assert(behind(l[kWall4], before[kWall4].size()) == walls && behind(l[kRoof4], before[kRoof4].size()) == b);
}

// Random lists: each shape once, on its page, the game's shapes where they were, the mods' in the order of the list.
void random_lists() {
    std::mt19937 random(541);
    for (int round = 0; round < 300; ++round) {
        const auto game = game_shapes();
        start(game, {});
        const Lists before = draw();
        std::vector<uint32_t> mods;
        Lists want;
        const int n = 1 + static_cast<int>(random() % 90);
        for (int i = 0; i < n; ++i) {
            const int page = static_cast<int>(random() % 6);
            const Guid16& pool = page == kRoof2 || page == kRoof4 ? kRoofs : page == kEarth ? kTerrain : page == kBlocks ? (random() % 2 ? kWalls : kTerrain) : kWalls;
            const Guid16& tag = page == kBlocks ? kSingle : page == kWall2 || page == kRoof2 ? kTwo : page == kEarth ? kGround : kFour;
            const uint32_t id = 100000 + random() % 4000000000u;
            if (!g_items.emplace(id, Item{pool, tag, static_cast<uint32_t>(1 + random() % 4), static_cast<uint32_t>(1 + random() % 3)}).second) continue;
            mods.push_back(id);
            want[page].push_back(id);
        }
        start(game, mods);
        const Lists l = draw();
        for (int p = 0; p < 6; ++p) assert(starts_with(l[p], before[p]) && behind(l[p], before[p].size()) == want[p]);
    }
}

// A page that can grow by itself, and one whose rows are somewhere Kiln does not know.
void other_pages() {
    const auto game = game_shapes();
    start(game, add_shapes(7, 50000, kWalls, kFour));
    const Fill fill = reinterpret_cast<Fill>(g_hook);
    std::vector<Row> far(200);
    Drawn grows;
    grows.open();
    grows.page.allocator = 1, grows.page.rows = far.data(), grows.page.capacity = far.size();
    fill(&grows.page, &kWalls, &kFour);
    assert(grows.page.count == 17 && grows.page.rows == far.data() && grows.page.capacity == far.size() && g_lines == 0);
    Drawn odd;
    odd.open();
    odd.page.rows = far.data();
    fill(&odd.page, &kWalls, &kFour);  // 16 places for 59 shapes: left empty, the game does not stop
    assert(odd.page.count == 0 && odd.page.rows == far.data() && g_lines == 1);
    odd.page.capacity = far.size();
    fill(&odd.page, &kWalls, &kFour);
    assert(odd.page.count == 17 && g_lines == 1);
}

void run() {
    KilnGateFunctionsApi gate{};
    gate.header = {sizeof gate, KILN_GATE_FUNCTIONS_VERSION};
    gate.wrap = +[](KilnOwner, uint32_t id, const KilnHookOrder* order, void* fn, void** original, KilnHandle* out) -> KilnResult {
        assert(id == gf::ui::shapePageFill::kStableId && !order && !g_hook);
        if (!g_gate) return KILN_ERR_UNAVAILABLE;
        *original = reinterpret_cast<void*>(&game_fill);
        g_hook = fn, *out = 9;
        return KILN_OK;
    };
    gate.unsubscribe = +[](KilnHandle h) -> KilnResult {
        assert(h == 9);
        g_hook = nullptr;
        return KILN_OK;
    };
    std::string why;
    const Menu menu{{1, 2}, 1, {}};
    assert(!arm(&g_fake, 1, menu, &why) && why.find("kiln.gate.functions") != std::string::npos);
    gf::bind(&gate);
    g_feature = false;
    assert(!supported(&g_fake) && !arm(&g_fake, 1, menu, &why) && why.find("not recognized") != std::string::npos);
    g_feature = true, g_gate = false;
    assert(!arm(&g_fake, 1, menu, &why) && why.find("could not be set") != std::string::npos && !armed());
    g_gate = true;
    no_shape();
    one_shape();
    roof_and_wall_shapes();
    seventeenth();
    served_list();
    very_many();
    own_pools();
    random_lists();
    other_pages();
    disarm();
    assert(!g_hook && !armed());
    gf::bind(nullptr);
    std::puts("shape menu: no shape, one, roofs and walls, the 17th, very many, own pools and random lists passed");
}
}  // namespace
}  // namespace kwt::shape_menu

int main() { kwt::shape_menu::run(); }
