// SPDX-License-Identifier: MIT
// kiln.build.materials on the production callbacks of presentation.cpp and, for lists with pages, of worldtables'
// pool_pager.cpp. The game's side (tools/MaterialSelector and Sample Material) is played by Game below, after the
// disassembly of client 27410447: which lists a pass empties, what a row's bytes hold, and what a full list does.
#define main presentation_fixture
#include "presentation_api.cpp"
#undef main
#define KWT_PAGER_HOST_TEST
#include "../../worldtables/pool_pager.cpp"
#include "../ammo_runtime.h"
#include "../build_materials.h"

#include <cstdlib>
#include <cstring>
#include <iostream>
#include <new>
#include <numeric>
#include <vector>

namespace {
size_t allocations{};
}
void* operator new(size_t n) {
    ++allocations;
    if (void* p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, size_t) noexcept { std::free(p); }

namespace {
KilnClientState g_client_state{};
KilnResult KILN_CALL fake_client_state(KilnClientState* out) {
    *out = g_client_state;
    return KILN_OK;
}
bool KILN_CALL fake_client_thread() { return true; }

std::unordered_set<KilnOwner> g_live_owners{10, 20, 30, 88};
KilnResult KILN_CALL live_tick(KilnOwner owner, int32_t, KilnTickFn, void*, KilnHandle* out) {
    if (!g_live_owners.contains(owner)) return KILN_ERR_REVOKED;
    *out = 1;
    return KILN_OK;
}
std::vector<std::string> g_log;
void KILN_CALL fake_log(KilnOwner, int32_t, KilnStr line) { g_log.emplace_back(line.ptr, line.len); }

uint32_t g_held_item = 0;
uint32_t KILN_CALL fake_held() { return g_held_item; }

constexpr uint32_t kWall = 3, kRoof = 4, kTerrain = 2;
namespace pager = kwt::pool_pager;

// One play data's seven lists and what the game does with them.
struct Game {
    size_t cap, stride, selected, valid, mode, active;
    std::vector<uint8_t> bytes;
    struct Stock { uint32_t group, item; uint64_t stock; };
    std::vector<Stock> bag;
    uint32_t chosen[7]{};   // the item the server says is in use, per list
    bool paged{};           // the pager's taps run too: its first and last call around tools', as their order asks
    uint8_t garbage{0xa5};  // the game leaves three bytes behind the slot unwritten

    explicit Game(bool legacy, uint8_t active_group = kWall)
        : cap(legacy ? 64 : 105), stride(legacy ? 0x648 : 0xa20), selected(stride - 0x20), valid(stride - 0x18),
          mode(stride - 0x10), active(stride * 7), bytes(stride * 7 + 16) {
        for (uint32_t g = 0; g < 7; ++g) {
            auto& l = list(g);
            l.data = own(g);
            l.capacity = cap;
        }
        bytes[active] = active_group;
        ammo::layout = {stride, selected, valid, active, 0x78};
    }
    SelectorGroup& list(uint32_t g) { return *reinterpret_cast<SelectorGroup*>(bytes.data() + g * stride); }
    SelectorRow* own(uint32_t g) { return reinterpret_cast<SelectorRow*>(bytes.data() + g * stride + 0x28); }
    uint64_t& sel(uint32_t g) { return *reinterpret_cast<uint64_t*>(bytes.data() + g * stride + selected); }
    uint8_t& has_sel(uint32_t g) { return bytes[g * stride + valid]; }
    uint8_t& sort(uint32_t g) { return bytes[g * stride + mode]; }
    int64_t find(uint32_t g, uint32_t item) {
        for (uint64_t i = 0; i < list(g).count; ++i) if (list(g).data[i].item == item) return static_cast<int64_t>(i);
        return -1;
    }
    std::vector<uint32_t> items(uint32_t g) {
        std::vector<uint32_t> out;
        for (uint64_t i = 0; i < list(g).count; ++i) out.push_back(list(g).data[i].item);
        return out;
    }
    uint32_t selected_item(uint32_t g) { return has_sel(g) && sel(g) < list(g).count ? list(g).data[sel(g)].item : 0; }
    // A new row: item, then eight bytes of source (three of them garbage from the stack), stock. Bytes +0xc..+0xf stay.
    void append(uint32_t g, uint32_t item, uint32_t key, uint64_t stock, uint8_t left) {
        auto& l = list(g);
        CHECK(l.count < l.capacity);  // else the game calls its grow callback without an allocator, and stops
        auto& r = l.data[l.count++];
        r.item = item;
        std::memcpy(r.source.data(), &key, 4);
        r.source[4] = 0;
        std::memset(r.source.data() + 5, left, 3);
        r.count = stock;
    }
    void finalize(uint32_t g) {  // ui/AmmoFinalizer: finds the chosen item; never clears a selection
        if (const auto i = find(g, chosen[g]); chosen[g] && i >= 0) {
            sel(g) = static_cast<uint64_t>(i);
            has_sel(g) = 1;
        }
    }
    void body(uint8_t current_only) {  // tools/MaterialSelector between Kiln's two taps
        for (uint32_t g = 0; g < 7; ++g) {
            if (current_only && bytes[active] != g) continue;
            auto& l = list(g);
            const uint8_t m = sort(g);
            if (current_only || m == 1 || m == 2 || m == 4 || (m == 0 && bytes[active] != g)) l.count = 0;
            for (uint64_t i = 0; i < l.count; ++i) l.data[i].count = 0;
            for (const auto& b : bag) {
                if (b.group != g) continue;
                if (const auto i = find(g, b.item); i >= 0) l.data[i].count += b.stock;
                else append(g, b.item, 0x55, b.stock, garbage);
            }
            finalize(g);
        }
    }
    void pass(uint8_t current_only = 0) {  // and the caller's second finalizer
        uint32_t held = g_held_item ? g_held_item : 100;
        const uint32_t* access[16]{};
        access[15] = &held;
        auto* rsp = reinterpret_cast<void*>(uintptr_t(0x7000));
        auto* groups = reinterpret_cast<SelectorGroup*>(bytes.data());
        if (paged) pager::on_selector_body({groups, access, current_only, rsp, 0});
        selector_enter(groups, access, current_only, reinterpret_cast<uintptr_t>(rsp));
        body(current_only);
        if (paged) pager::on_selector_done({rsp, groups, 0});
        selector_leave(reinterpret_cast<uintptr_t>(rsp), groups);
        for (uint32_t g = 0; g < 7; ++g) if (!current_only || bytes[active] == g) finalize(g);
    }
    void sample(uint32_t item) {  // Sample Material (0x3b4791): a list without the item gets a row, stock and source 0
        const uint32_t g = bytes[active];
        if (find(g, item) < 0) append(g, item, 0, 0, 0);
        sel(g) = static_cast<uint64_t>(find(g, item));
        has_sel(g) = 1;
        chosen[g] = item;
    }
};

void test_portable_registry() {
    BuildMaterialRegistry reg;
    CHECK(!reg.has_any());
    CHECK(reg.add(0, KILN_BUILD_SHAPE_WALL, 100) == KILN_ERR_INVALID_ARGUMENT);
    CHECK(reg.add(10, KILN_BUILD_SHAPE_WALL, 0) == KILN_ERR_INVALID_ARGUMENT);
    CHECK(reg.add(10, KILN_BUILD_SHAPE_COUNT, 100) == KILN_ERR_INVALID_ARGUMENT);
    CHECK(reg.remove(0, KILN_BUILD_SHAPE_WALL, 100) == KILN_ERR_INVALID_ARGUMENT);
    CHECK(reg.remove(10, KILN_BUILD_SHAPE_COUNT, 100) == KILN_ERR_INVALID_ARGUMENT);
    CHECK(reg.remove(10, KILN_BUILD_SHAPE_WALL, 100) == KILN_ERR_NOT_FOUND);

    uint32_t count = 99;
    CHECK(reg.get(0, KILN_BUILD_SHAPE_WALL, nullptr, 0, &count) == KILN_OK && count == 0);
    CHECK(reg.get(0, KILN_BUILD_SHAPE_WALL, nullptr, 1, &count) == KILN_ERR_INVALID_ARGUMENT);
    CHECK(reg.get(0, KILN_BUILD_SHAPE_WALL, nullptr, 0, nullptr) == KILN_ERR_INVALID_ARGUMENT);

    // Per-owner add, idempotency, deduplicated union order.
    CHECK(reg.add(10, KILN_BUILD_SHAPE_WALL, 1001) == KILN_OK);
    CHECK(reg.add(10, KILN_BUILD_SHAPE_WALL, 1001) == KILN_OK);  // idempotent
    CHECK(reg.add(10, KILN_BUILD_SHAPE_WALL, 1002) == KILN_OK);
    CHECK(reg.add(20, KILN_BUILD_SHAPE_WALL, 1002) == KILN_OK);  // shared with owner 10
    CHECK(reg.add(20, KILN_BUILD_SHAPE_WALL, 1003) == KILN_OK);
    CHECK(reg.has_any());

    uint32_t buf[8]{};
    CHECK(reg.get(10, KILN_BUILD_SHAPE_WALL, buf, 8, &count) == KILN_OK && count == 2 && buf[0] == 1001 && buf[1] == 1002);
    CHECK(reg.get(20, KILN_BUILD_SHAPE_WALL, buf, 8, &count) == KILN_OK && count == 2 && buf[0] == 1002 && buf[1] == 1003);
    CHECK(reg.get(0, KILN_BUILD_SHAPE_WALL, buf, 2, &count) == KILN_ERR_BUFFER_TOO_SMALL && count == 3 && buf[0] == 1001 && buf[1] == 1002);
    CHECK(reg.get(0, KILN_BUILD_SHAPE_WALL, buf, 8, &count) == KILN_OK && count == 3 && buf[0] == 1001 && buf[1] == 1002 && buf[2] == 1003);

    // Cross-owner remove isolation.
    CHECK(reg.remove(10, KILN_BUILD_SHAPE_WALL, 1003) == KILN_ERR_NOT_FOUND);
    CHECK(reg.remove(10, KILN_BUILD_SHAPE_WALL, 1002) == KILN_OK);
    // 1002 stays in union because owner 20 still lists it.
    CHECK(reg.contains(KILN_BUILD_SHAPE_WALL, 1002));
    CHECK(reg.get(0, KILN_BUILD_SHAPE_WALL, buf, 8, &count) == KILN_OK && count == 3 && buf[0] == 1001 && buf[1] == 1002 && buf[2] == 1003);

    // Retire owner 20: 1002 and 1003 go, 1001 remains.
    reg.retire(20);
    CHECK(!reg.contains(KILN_BUILD_SHAPE_WALL, 1002));
    CHECK(!reg.contains(KILN_BUILD_SHAPE_WALL, 1003));
    CHECK(reg.get(0, KILN_BUILD_SHAPE_WALL, buf, 8, &count) == KILN_OK && count == 1 && buf[0] == 1001);

    // Clear (item == 0).
    CHECK(reg.remove(10, KILN_BUILD_SHAPE_WALL, 0) == KILN_OK);
    CHECK(reg.remove(10, KILN_BUILD_SHAPE_WALL, 0) == KILN_ERR_NOT_FOUND);
    CHECK(!reg.has_any());

    // No limit: a mod lists as many as it likes, and the list keeps the order.
    for (uint32_t i = 1; i <= 5000; ++i) CHECK(reg.add(10, KILN_BUILD_SHAPE_ROOF, 5000 + i) == KILN_OK);
    CHECK(reg.merged_count(KILN_BUILD_SHAPE_ROOF) == 5000 && reg.snapshot(KILN_BUILD_SHAPE_ROOF)->back() == 10000);
    reg.clear();
    CHECK(!reg.has_any());
}

const KilnBuildMaterialsApi* bm;
void add(KilnOwner owner, uint32_t shape, uint32_t item) { CHECK(bm->add(owner, shape, item) == KILN_OK); }
void remove(KilnOwner owner, uint32_t shape, uint32_t item) { CHECK(bm->remove(owner, shape, item) == KILN_OK); }
void clear_all() { build_materials::registry.clear(); }
using Items = std::vector<uint32_t>;

// No mod lists anything: a pass changes no byte the game did not change, and takes no memory.
void test_clean_game() {
    Game plain(false), hooked(false);
    for (auto* g : {&plain, &hooked}) {
        g->bag = {{kWall, 1, 5}, {kWall, 2, 0}, {kTerrain, 3, 9}, {0, 4, 1}};
        g->sort(kWall) = 3;
        g->chosen[kWall] = 2;
        g->sample(77);
    }
    build_materials::Frame frame;
    for (int i = 0; i < 3; ++i) {
        const size_t was = allocations;
        build_materials::before(frame, reinterpret_cast<SelectorGroup*>(hooked.bytes.data()), 0);
        CHECK(allocations == was);
        hooked.body(0);
        const size_t body = allocations;
        CHECK(build_materials::apply(frame, reinterpret_cast<SelectorGroup*>(hooked.bytes.data())));
        CHECK(allocations == body);
        plain.body(0);
        // The two differ only in where each list's own rows are.
        for (uint32_t g = 0; g < 7; ++g) plain.list(g).data = hooked.list(g).data;
        CHECK(plain.bytes == hooked.bytes);
        for (uint32_t g = 0; g < 7; ++g) plain.list(g).data = plain.own(g);
        frame = {};
    }
    CHECK(!build_materials::rows_out.load());
}

void test_rows(bool legacy) {
    Game game(legacy);
    game.bag = {{0, 500, 10}, {kTerrain, 4000, 25}, {kWall, 2001, 42}, {kRoof, 3000, 7}};
    game.chosen[kWall] = 2001;
    add(10, KILN_BUILD_SHAPE_WALL, 2001);     // the player has it
    add(10, KILN_BUILD_SHAPE_WALL, 2002);
    add(20, KILN_BUILD_SHAPE_WALL, 2003);
    add(20, KILN_BUILD_SHAPE_WALL, 2002);     // both mods list it
    add(10, KILN_BUILD_SHAPE_ROOF, 3001);
    add(10, KILN_BUILD_SHAPE_TERRAIN, 4001);
    for (uint8_t mode = 0; mode <= 4; ++mode) {  // every tab of the list, over and over
        game.sort(kWall) = game.sort(kRoof) = game.sort(kTerrain) = mode;
        for (int i = 0; i < 3; ++i) game.pass();
        CHECK(game.items(0) == Items{500});
        CHECK((game.items(kWall) == Items{2001, 2002, 2003}));
        CHECK((game.items(kRoof) == Items{3000, 3001}) && (game.items(kTerrain) == Items{4000, 4001}));
        const auto* wall = game.list(kWall).data;
        CHECK(wall[0].count == 42 && wall[0].source[0] == 0x55 && !added_row(wall[0]));
        CHECK(wall[1].count == 0 && added_row(wall[1]) && added_row(wall[2]));
        uint32_t key = 1;
        std::memcpy(&key, wall[1].source.data(), 4);
        CHECK(key == 0 && wall[1].source[4] == 0);  // no container, slot 0: as the game's own row without stock
        CHECK(game.selected_item(kWall) == 2001);
    }
    // What the player's list shows is what kiln.ui.ammo's list reads.
    KilnUiAmmoList listed{};
    listed.size = sizeof listed;
    CHECK(kiln_tools_ammo_api()->list(KUA_STOCK_BLUEPRINT, &listed) == KILN_OK);
    CHECK(listed.count == 3 && listed.rows[1].item == 2002 && listed.rows[1].count == 0 && listed.rows[2].item == 2003);

    // The player picks an added one: it stays selected, also while rows before it come and go.
    game.sort(kWall) = 3;
    game.pass();
    game.chosen[kWall] = 2003;
    game.finalize(kWall);
    for (int i = 0; i < 2; ++i) {
        game.pass();
        CHECK(game.selected_item(kWall) == 2003 && game.sel(kWall) == 2);
    }
    remove(10, KILN_BUILD_SHAPE_WALL, 2002);
    game.pass();
    CHECK((game.items(kWall) == Items{2001, 2002, 2003}));  // mod 20 still lists it
    remove(20, KILN_BUILD_SHAPE_WALL, 2002);
    game.pass();
    CHECK((game.items(kWall) == Items{2001, 2003}) && game.selected_item(kWall) == 2003);
    // Its own mod unloads: the row goes, and nothing is selected until the game selects something.
    g_live_owners.erase(20);
    owner_retiring(20, nullptr);
    game.pass();
    CHECK(game.items(kWall) == Items{2001} && !game.has_sel(kWall));
    CHECK(bm->add(20, KILN_BUILD_SHAPE_WALL, 2003) == KILN_ERR_REVOKED);
    g_live_owners.insert(20);
    add(20, KILN_BUILD_SHAPE_WALL, 2003);  // the mod is loaded again
    game.pass();
    CHECK((game.items(kWall) == Items{2001, 2003}) && game.selected_item(kWall) == 2003);

    // The player gets the added one: the game's row takes its place, with its stock.
    game.bag.push_back({kWall, 2003, 9});
    game.pass();
    CHECK((game.items(kWall) == Items{2001, 2003}) && game.list(kWall).data[1].count == 9 && game.selected_item(kWall) == 2003);
    clear_all();
    game.pass();
    CHECK((game.items(kWall) == Items{2001, 2003}));
    CHECK(!build_materials::rows_out.load());
}

// The rows the game makes itself with neither stock nor container: Kiln once took them for its own.
void test_sampled_row(bool legacy) {
    Game game(legacy);
    game.bag = {{kWall, 1, 5}};
    game.sort(kWall) = 3;
    add(10, KILN_BUILD_SHAPE_WALL, 50);
    game.pass();
    remove(10, KILN_BUILD_SHAPE_WALL, 50);
    game.pass();
    CHECK(game.items(kWall) == Items{1});
    game.sample(50);  // the same material, sampled later: this row is the game's
    game.pass();
    add(10, KILN_BUILD_SHAPE_WALL, 60);
    game.pass();
    CHECK((game.items(kWall) == Items{1, 50, 60}));
    remove(10, KILN_BUILD_SHAPE_WALL, 60);
    game.pass();
    CHECK((game.items(kWall) == Items{1, 50}) && game.selected_item(kWall) == 50);
    // A sampled row behind added ones: they are taken out before it, the selection stays on it.
    add(10, KILN_BUILD_SHAPE_WALL, 61);
    add(10, KILN_BUILD_SHAPE_WALL, 62);
    game.pass();
    game.sample(70);
    CHECK((game.items(kWall) == Items{1, 50, 61, 62, 70}) && game.sel(kWall) == 4);
    game.chosen[kWall] = 0;  // the server has not answered yet
    game.pass();
    CHECK((game.items(kWall) == Items{1, 50, 70, 61, 62}) && game.selected_item(kWall) == 70);
    clear_all();
    game.pass();
    CHECK((game.items(kWall) == Items{1, 50, 70}) && game.selected_item(kWall) == 70);
}

// The game puts a row of its own into the list. A list Kiln filled to the brim stopped the game there.
void test_room_for_the_game(bool legacy) {
    Game game(legacy);
    for (uint32_t i = 0; i < 40; ++i) game.bag.push_back({kWall, 6000 + i, 1});
    for (uint32_t i = 0; i < 600; ++i) add(10, KILN_BUILD_SHAPE_WALL, 7000 + i);
    game.sort(kWall) = 3;
    for (int i = 0; i < 2; ++i) game.pass();
    const uint32_t full = static_cast<uint32_t>(game.cap) - kRowsLeftForGame;
    CHECK(game.list(kWall).count == full && game.items(kWall).back() == 7000 + full - 40 - 1);
    for (uint32_t i = 0; i < 100; ++i) {  // a player who samples one new material after the other
        game.sample(9000 + i % 30);
        game.pass();
        CHECK(game.selected_item(kWall) == 9000 + i % 30 && game.find(kWall, 6039) == 39);
        CHECK(game.list(kWall).count <= std::max<uint64_t>(full, 40 + 30));
        if (legacy && i == 15) break;  // 40 + 20 rows of the game's own fill the older clients' 64
    }
    clear_all();
    game.pass();
    CHECK(game.items(kWall).size() == 40u + (legacy ? 16u : 30u));
    // Said once, from the tick, in plain words.
    g_log.clear();
    build_materials::report_left_out();
    CHECK(g_log.size() == 1 && g_log[0].find("the build menu's wall list is full: ") != std::string::npos);
    build_materials::report_left_out();
    CHECK(g_log.size() == 1);
    build_materials::start();  // for the other layout
}

// The second list set: the caller copies the first one's list, or has it built alone, emptied first.
void test_current_only(bool legacy) {
    Game first(legacy);
    first.bag = {{kWall, 1, 5}};
    add(10, KILN_BUILD_SHAPE_WALL, 50);
    add(10, KILN_BUILD_SHAPE_ROOF, 51);
    first.pass();
    Game second(legacy);
    second.bag = first.bag;
    second.list(kWall).count = 2;
    std::memcpy(second.list(kWall).data, first.list(kWall).data, 2 * sizeof(SelectorRow));
    remove(10, KILN_BUILD_SHAPE_WALL, 50);
    add(10, KILN_BUILD_SHAPE_WALL, 52);
    second.pass(1);
    CHECK((second.items(kWall) == Items{1, 52}) && second.items(kRoof).empty());
    clear_all();
    second.pass(1);
    CHECK(second.items(kWall) == Items{1});
}

// Lists with pages (worldtables): the pager holds the whole list, tools puts its rows into that and takes them out.
void test_pages(bool legacy) {
    Game game(legacy);
    game.paged = true;
    const uint32_t n = static_cast<uint32_t>(game.cap), page = n - kRowsLeftForGame;
    Items pool(n + 20);
    std::iota(pool.begin(), pool.end(), 1000u);
    pager::g_layout.selector_stride = static_cast<int64_t>(game.stride);
    pager::g_layout.selector_mode = static_cast<int64_t>(game.mode);
    pager::g_layout.selector_selected = static_cast<int64_t>(game.selected);
    pager::g_layout.selector_valid = static_cast<int64_t>(game.valid);
    pager::g_group_active_off = static_cast<int64_t>(game.active);
    pager::g_native_width = n;
    pager::g_bases = {};
    CHECK(pager::g_pager.configure(n, n, {{1, 3, "walls", pool}}, kRowsLeftForGame));
    pager::g_current = pager::g_pager;
    pager::g_tools = material_paging_api();
    pager::g_armed = true;
    auto pick = [&](uint32_t item) {
        KilnCallFrame frame{};
        KilnGameFuncCall call{};
        frame.gpr[0] = reinterpret_cast<uintptr_t>(game.bytes.data());
        frame.gpr[2] = kWall;
        frame.gpr[3] = item;
        call.frame = &frame;
        pager::on_pick_observe(pager::gf::ui::ammoPick::Event(&call));
    };
    game.sort(kWall) = 3;
    for (uint32_t item : pool) game.bag.push_back({kWall, item, 1});
    game.pass();
    CHECK(pager::g_pager.page_size() == page && game.list(kWall).count == page && game.list(kWall).data == game.own(kWall));
    // Sample Material on something from another page: the row fits, and the menu goes to that page.
    game.sample(pool.back());
    pick(pool.back());
    CHECK(game.selected_item(kWall) == pool.back() && game.list(kWall).count == pool.size() - page);
    game.pass();
    CHECK(game.selected_item(kWall) == pool.back());

    // Added ones come last, on the last page, in every tab.
    const Items extra{50, 51, 52};
    for (uint32_t item : extra) add(10, KILN_BUILD_SHAPE_WALL, item);
    for (uint8_t mode : {uint8_t(3), uint8_t(0), uint8_t(2), uint8_t(3)}) {
        game.sort(kWall) = mode;
        for (int i = 0; i < 3; ++i) game.pass();
        const auto& all = pager::g_pager.group(kWall).backing;
        CHECK(all.size() == pool.size() + 3 && all.back().item == 52 && all.back().stock == 0);
        CHECK(std::count_if(all.begin(), all.end(), [](const auto& r) { return r.item == 51; }) == 1);
        CHECK(game.selected_item(kWall) == pool.back());
    }
    pick(52);
    game.chosen[kWall] = 52;
    for (int i = 0; i < 2; ++i) game.pass();
    CHECK(game.selected_item(kWall) == 52 && game.items(kWall).back() == 52);
    // The player had some of it and used it up: it stays, without stock, in the tab that shows the bag.
    auto stock = [&](uint32_t item) -> int64_t {
        for (const auto& r : pager::g_pager.group(kWall).backing) if (r.item == item) return static_cast<int64_t>(r.stock);
        return -1;
    };
    game.sort(kWall) = 0;
    game.bag.push_back({kWall, 52, 4});
    game.pass();
    CHECK(game.selected_item(kWall) == 52 && stock(52) == 4 && stock(51) == 0);
    game.bag.pop_back();
    for (int i = 0; i < 2; ++i) game.pass();
    CHECK(game.selected_item(kWall) == 52 && stock(52) == 0 && stock(51) == 0);
    game.chosen[kWall] = 0;
    clear_all();
    game.pass();
    CHECK(pager::g_pager.group(kWall).backing.size() == pool.size() && game.find(kWall, 52) < 0);
    CHECK(game.list(kWall).data == game.own(kWall) && game.list(kWall).capacity == n);
    pager::g_armed = false;
    pager::g_tools = nullptr;
    pager::g_pager.clear();
    pager::g_current.clear();
}

// A mod's digging tool brings its own materials: its list is not extended.
void test_mod_tool() {
    Game game(true, kTerrain);
    for (uint32_t i = 0; i < KILN_TOOL_HOOK_COUNT; ++i) kiln_tools_report_hook(i, 1);
    auto tool = definition();
    KilnHandle handle = 0;
    CHECK(kiln_tools_define_family(10, &tool, &handle) == KILN_OK);
    g_held_item = tool.tool;
    kiln_tools_presentation_set_held_provider(&fake_held);
    add(10, KILN_BUILD_SHAPE_TERRAIN, 4001);
    game.bag = {{kTerrain, 1257792166u, 5}, {kTerrain, 4000, 3}};
    game.pass();
    CHECK(game.items(kTerrain) == Items{1257792166u});
    CHECK(kiln_tools_remove_family(10, handle) == KILN_OK);
    g_held_item = 0;
    clear_all();
}
}  // namespace

int main() {
    presentation_fixture();
    test_portable_registry();

    KilnClientApi client_table{};
    client_table.state = &fake_client_state;
    client_table.on_client_thread = &fake_client_thread;
    KilnApi fake{};
    fake.size = sizeof fake;
    fake.abi_version = KILN_ABI_VERSION;
    fake.subscribe_tick = &live_tick;
    fake.unsubscribe = &unsubscribe;
    fake.service = &service;
    fake.constant = &catalog_fixture_constant;
    fake.feature = &catalog_fixture_feature;
    fake.log = &fake_log;
    api = &fake;
    hooks = &fake_hooks;
    child = 88;
    retiring = 99;
    ammo::load_readers();
    ammo::client = &client_table;
    ammo::ready.store(true);
    g_client_state.size = sizeof g_client_state;
    g_client_state.side = KILN_SIDE_CLIENT;
    g_client_state.session = KILN_SESSION_HOST;
    g_client_state.generation = 1;
    g_client_state.client_session = 4;
    g_client_state.local_player = 50;
    g_client_state.client_steps = 100;

    bm = kiln_tools_build_materials_api();
    CHECK(bm && bm->header.size == sizeof(KilnBuildMaterialsApi) && bm->header.version == KILN_BUILD_MATERIALS_VERSION);
    build_materials::stop();
    CHECK(!build_materials::available());
    CHECK(bm->add(10, KILN_BUILD_SHAPE_WALL, 2001) == KILN_ERR_UNAVAILABLE);
    build_materials::start();
    CHECK(build_materials::available());
    CHECK(bm->add(999, KILN_BUILD_SHAPE_WALL, 2001) == KILN_ERR_REVOKED);

    test_clean_game();
    for (bool legacy : {false, true}) {
        test_rows(legacy);
        test_sampled_row(legacy);
        test_room_for_the_game(legacy);
        test_current_only(legacy);
        test_pages(legacy);
    }
    test_mod_tool();

    add(10, KILN_BUILD_SHAPE_WALL, 2001);
    build_materials::stop();
    CHECK(!build_materials::available() && !build_materials::registry.has_any());
    std::cout << "build_materials_test: " << checks << " checks passed\n";
    return 0;
}
