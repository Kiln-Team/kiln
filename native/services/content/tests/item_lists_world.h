// SPDX-License-Identifier: MIT
// Worlds with item and recipe lists as long as the game's, for the host tests of newcontent.cpp: lateref_test.cpp's fake game
// with registries whose two id maps are the engine's HashMap (docs/re/gamedata.md "Item room"): made by its create (2 x
// next_pow2(max(16, n)) slots, half of them usable, keys and values not cleared), freed by its destroy, read by its find
// (linear probing from key & (slots - 1), stops at the first free slot). The registration is the real newcontent.cpp.
// Each case runs in a child process (run_cases).
#pragma once
#define LATEREF_ARENA (96u << 20)
#define main lateref_baseline_main
#include "lateref_test.cpp"
#undef main

#include <ctime>
#include <map>
#include <utility>

namespace lists {
constexpr uint32_t kGameItems = 4213, kGameRecipes = 2546;  // the game's own, Patch #2
constexpr uint32_t kLootMadeFor = 5120;  // what the game asks for when it makes the random-loot map, never enlarged by itself
constexpr uintptr_t kLootMap = 0x40, kLootData = 0x38, kLootSystem = 0x18;
constexpr uintptr_t kItemMap = 0x38, kRecipeMap = 0x48, kWorkshops = 0x100, kResource = 0x200, kLoading = 0x140, kStarted = 0x141;
constexpr uint32_t kWorkshop = 0x0C0F7E11, kHand = 0;
constexpr int64_t kListMax = 12000;  // recipes one workshop's list holds here (the game's 384 is recipe_room.h's to enlarge)

template <class T>
T get(uintptr_t at) {
    T v{};
    std::memcpy(&v, reinterpret_cast<const void*>(at), sizeof v);
    return v;
}
template <class T>
void set(uintptr_t at, T v) {
    std::memcpy(reinterpret_cast<void*>(at), &v, sizeof v);
}
uintptr_t block(size_t n) {
    const auto p = reinterpret_cast<uintptr_t>(fake::alloc(n));
    if (!p) std::printf("the test arena is full\n"), std::exit(3);
    std::memset(reinterpret_cast<void*>(p), 0, n);
    return p;
}

// ---- the engine's HashMap ----
uint32_t creates = 0, destroys = 0;
bool create_fails = false, create_drops = false;  // the next creates fail; ... make a table that loses what is put in it
std::vector<std::pair<uintptr_t, uint64_t>> freed;  // the keys of each freed table and its slots
bool game_create(uintptr_t header, uintptr_t allocator, uint64_t count) {
    ++creates;
    if (create_fails) return false;
    uint64_t n = 16;
    while (n < count) n <<= 1;
    const uint64_t cap = 2 * n;
    const uintptr_t bits = block(cap / 8), keys = block(cap * 4), values = block(cap * 8);
    if (create_drops) std::memset(reinterpret_cast<void*>(bits), 0xff, cap / 8);
    std::memset(reinterpret_cast<void*>(keys), 0xcd, cap * 4);
    std::memset(reinterpret_cast<void*>(values), 0xcd, cap * 8);
    std::memset(reinterpret_cast<void*>(header), 0, 0x58);
    set(header, allocator), set(header + 0x08, bits), set(header + 0x10, cap), set(header + 0x18, allocator);
    set(header + 0x20, allocator), set(header + 0x28, keys), set(header + 0x30, cap * 4);
    set(header + 0x38, allocator), set(header + 0x40, values), set(header + 0x48, cap * 8);
    set(header + 0x50, static_cast<uint32_t>(n)), set(header + 0x54, uint32_t{0});
    return true;
}
bool game_destroy(uintptr_t header) {
    ++destroys;
    const uint64_t cap = get<uint64_t>(header + 0x10);
    const uintptr_t bits = get<uintptr_t>(header + 0x08), keys = get<uintptr_t>(header + 0x28), values = get<uintptr_t>(header + 0x40);
    if (bits) std::memset(reinterpret_cast<void*>(bits), 0xdd, cap / 8);
    if (keys) std::memset(reinterpret_cast<void*>(keys), 0xdd, cap * 4);
    if (values) std::memset(reinterpret_cast<void*>(values), 0xdd, cap * 8);
    freed.emplace_back(keys, cap);
    std::memset(reinterpret_cast<void*>(header), 0, 0x58);
    return true;
}
bool taken(uintptr_t map, uint64_t i) { return (get<uint64_t>(get<uintptr_t>(map + 0x08) + (i >> 6) * 8) >> (i & 63)) & 1; }
uint64_t cap_of(uintptr_t map) { return get<uint64_t>(map + 0x10); }
uint32_t count_of(uintptr_t map) { return get<uint32_t>(map + 0x54); }
uint64_t find(uintptr_t map, uint32_t key) {
    if (!count_of(map)) return 0;
    const uint64_t cap = cap_of(map);
    const uintptr_t keys = get<uintptr_t>(map + 0x28), values = get<uintptr_t>(map + 0x40);
    for (uint64_t i = key & (cap - 1), n = 0; n < cap && taken(map, i); ++n, i = (i + 1) & (cap - 1))
        if (get<uint32_t>(keys + i * 4) == key) return get<uint64_t>(values + i * 8);
    return 0;
}
void insert(uintptr_t map, uint32_t key, uint64_t value) {
    const uint64_t cap = cap_of(map);
    uint64_t i = key & (cap - 1);
    while (taken(map, i)) i = (i + 1) & (cap - 1);
    set(get<uintptr_t>(map + 0x40) + i * 8, value);
    set(get<uintptr_t>(map + 0x28) + i * 4, key);
    const uintptr_t word = get<uintptr_t>(map + 0x08) + (i >> 6) * 8;
    set(word, get<uint64_t>(word) | (uint64_t{1} << (i & 63)));
    set(map + 0x54, count_of(map) + 1);
}

// ---- the game's items and recipes (the archive: one for every world) ----
constexpr uintptr_t kAllocator = 0xA110C000;  // the registries' (never read: the create and the destroy above stand for it)
std::vector<std::pair<uint32_t, uintptr_t>> game_items, game_recipes, game_loot;  // loot: a 36-byte entry per item
constexpr const char* kBaseRecipe = "Recipe_Base_Sword";
void archive() {
    char name[40];
    for (uint32_t i = 0; i < kGameItems; ++i) {
        std::snprintf(name, sizeof name, "Game_Item_%u", i);
        const uint32_t id = i ? 0x9E3779B9u * i : fake::kBaseId;
        game_items.emplace_back(id, fake::make_item(id, static_cast<uint8_t>(i), i ? name : fake::kBase));
        game_loot.emplace_back(id, block(36));
        set(game_loot.back().second, id);
    }
    for (uint32_t i = 0; i < kGameRecipes; ++i) {
        const uintptr_t r = block(0xa8 + 48);
        const uint32_t id = 0x7F4A7C15u * (i + 1), at = i % 2 ? kWorkshop : kHand;
        set(r + 0x10, id), set(r + 0x24, at);
        std::snprintf(name, sizeof name, "Game_Recipe_%u", i);
        const std::string n = i ? name : kBaseRecipe;
        std::memcpy(reinterpret_cast<void*>(r + 0xa8), n.data(), n.size());
        set(r + 0x78, static_cast<int32_t>(0xa8 - 0x78)), set(r + 0x7c, static_cast<uint32_t>(n.size()));
        game_recipes.emplace_back(id, r);
    }
}

struct World {
    uint32_t kind = 0, session = 0;
    uintptr_t at = 0, items = 0, recipes = 0;  // the world and its two registries
    uintptr_t loot = 0;                        // a server world's LootGenerationSystem
    uintptr_t item_map() const { return items + kItemMap; }
    uintptr_t recipe_map() const { return recipes + kRecipeMap; }
    uintptr_t loot_map() const { return get<uintptr_t>(loot + kLootSystem) + kLootMap; }
};
World server{KILN_WORLD_SERVER}, client{KILN_WORLD_CLIENT};

// A registry as the game's loader leaves it: the map for its own entries, then the entries.
uintptr_t item_registry() {
    const uintptr_t reg = block(0x240);
    set(reg, kAllocator);
    game_create(reg + kItemMap, kAllocator, game_items.size());
    for (const auto& [id, info] : game_items) insert(reg + kItemMap, id, info);
    set(reg + kLoading, uint8_t{0}), set(reg + kStarted, uint8_t{1});
    return reg;
}
uintptr_t recipe_registry() {
    const uintptr_t reg = block(0x240);
    set(reg, kAllocator);
    game_create(reg + kRecipeMap, kAllocator, game_recipes.size());
    for (const auto& [id, info] : game_recipes) insert(reg + kRecipeMap, id, info);
    // the workshop map: 32 slots, each a list of kListMax recipes and its count
    const uintptr_t w = reg + kWorkshops;
    set(w + 0x08, block(8)), set(w + 0x10, uint64_t{32}), set(w + 0x28, block(4 * 32)), set(w + 0x40, block(32 * static_cast<size_t>(kc::N.ws_stride)));
    for (const uint32_t shop : {kHand, kWorkshop}) {
        const uint64_t i = shop & 31;
        set(get<uintptr_t>(w + 0x28) + i * 4, shop);
        set(get<uintptr_t>(w + 0x08), get<uint64_t>(get<uintptr_t>(w + 0x08)) | (uint64_t{1} << i));
        set(w + 0x54, count_of(w) + 1);
        const uintptr_t list = get<uintptr_t>(w + 0x40) + i * static_cast<uintptr_t>(kc::N.ws_stride);
        uint16_t n = 0;
        for (const auto& [id, info] : game_recipes)
            if (get<uint32_t>(info + 0x24) == shop) set(list + 8 * n++, static_cast<uint64_t>(info));
        set(list + static_cast<uintptr_t>(kc::N.ws_count), n);
    }
    set(reg + kResource, block(16));
    return reg;
}

// The random-loot system and its registry, whose map the game makes for one size.
uintptr_t loot_system() {
    const uintptr_t reg = block(0xf0), system = block(0x40);
    set(reg, kAllocator);
    game_create(reg + kLootMap, kAllocator, kLootMadeFor);
    set(reg + kLootMap, uintptr_t{0}), set(reg + kLootMap + 0x50, kLootMadeFor);
    for (const auto& [id, entry] : game_loot) insert(reg + kLootMap, id, entry);
    set(reg + kLootData, block(16));
    set(system + kLootSystem, reg);
    return system;
}

uintptr_t KILN_CALL singleton(uintptr_t w, KilnStr name) {
    const std::string n(name.ptr, name.len);
    for (const World& x : {server, client})
        if (w && w == x.at) return n == "g38_items::ItemRegistry" ? x.items : n == "g38_items::RecipeRegistry" ? x.recipes
                                    : n == "g38_loot::LootGenerationSystem" ? x.loot : 0;
    return 0;
}
void start(World& w, uintptr_t at) {  // a world of this kind begins, its registries loaded
    w.at = at, ++w.session;
    w.items = item_registry(), w.recipes = recipe_registry();
    if (w.kind == KILN_WORLD_SERVER && kc::N.loot) w.loot = loot_system();
    (w.kind == KILN_WORLD_SERVER ? fake::server_world : fake::client_world) = at;
    (w.kind == KILN_WORLD_SERVER ? fake::server_session : fake::client_session) = w.session;
}
void end(World& w) {
    stop(w.kind, w.at, w.session);
    (w.kind == KILN_WORLD_SERVER ? fake::server_world : fake::client_world) = 0;
    w.at = w.items = w.recipes = w.loot = 0;
}

void the_game() {
    kc::N.on = true;
    kc::E.items = kc::E.recipes = true;
    kc::E.items_map = kItemMap, kc::E.items_loading = kLoading, kc::E.items_started = kStarted;
    kc::E.recipes_map = kRecipeMap, kc::E.recipes_resource = kResource;
    static kc::RecipeRoomOps ops{};  // the client's crafting menu has room for what a station lists (recipe_room.h's own work)
    ops.admitted_ui_max = [] { return static_cast<uint32_t>(kListMax); };
    kc::g_recipe_room_ops = &ops;
    kc::N.ws_map = kWorkshops, kc::N.ws_max = kListMax, kc::N.ws_count = kListMax * 8, kc::N.ws_stride = kListMax * 8 + 8;
    fake::model_list = static_cast<uint8_t*>(fake::alloc(64));
    fake::api.singleton = &singleton;
    archive();
}

// This game build's lists are what Kiln knows: they can grow.
void lists_grow() {
    kc::idmap::g_game = {&game_create, &game_destroy};
    for (kc::IdListKind* k : {&kc::g_item_kind, &kc::g_recipe_kind, &kc::g_loot_kind}) k->off.clear(), k->frees = true;
    kc::lootroom::g_tried = kc::lootroom::g_on = true;  // and its rolls hold what they can choose from (loot_candidates_test.cpp)
}
// Server worlds from here on have random loot, which a mod's item can be.
void random_loot() {
    kc::E.loot = kc::N.loot = true;
    kc::E.lootgen_lootreg = kLootSystem, kc::E.lootreg_map = kLootMap, kc::N.lootreg_data = kLootData;
    kc::LL.ok = kc::LL.tried = true, kc::LL.size = 36, kc::LL.id = 0;
}

// ---- mods ----
std::string guid(uint32_t space, uint32_t i) {  // one per thing a mod adds
    char g[40];
    std::snprintf(g, sizeof g, "%08x-0000-4000-8000-%012x", 0x1D000000u + i * 977u, space);
    return g;
}
uint32_t id_of(uint32_t space, uint32_t i) { return id_of_text(guid(space, i).c_str()); }
constexpr uint32_t kItems = 1, kRecipes = 2;
bool put(uint32_t kind, const std::string& def, KilnOwner owner = 7) {
    std::string rep;
    const bool ok = kc::nc_define(owner, kind, def, false, "test", &rep) == KILN_OK;
    if (!ok) std::printf("  define: %s\n", rep.c_str());
    return ok;
}
// Items (or recipes) [from, to) of a mod; false: one was refused.
bool add_items(uint32_t from, uint32_t to, const char* more = "") {
    for (uint32_t i = from; i < to; ++i)
        if (!put(KILN_CONTENT_ITEMS, R"({"guid":")" + guid(kItems, i) + R"(","name":"Mod_Item_)" + std::to_string(i) + R"(","base":")" + fake::kBase + "\"" + more + "}"))
            return false;
    return true;
}
bool add_recipes(uint32_t from, uint32_t to) {
    for (uint32_t i = from; i < to; ++i)
        if (!put(KILN_CONTENT_RECIPES, R"({"guid":")" + guid(kRecipes, i) + R"(","name":"Mod_Recipe_)" + std::to_string(i) +
                                           R"(","station":"hand","inputs":[{"item":")" + fake::kBase + R"(","count":1}],"outputs":[{"item":")" + fake::kBase +
                                           R"(","count":1}]})"))
            return false;
    return true;
}
// How many of a mod's [0, n) the game's find gives in `map`, with the record they were registered as.
uint32_t found(uintptr_t map, uint32_t space, uint32_t n) {
    uint32_t have = 0;
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t id = id_of(space, i);
        const uint64_t info = find(map, id);
        have += info && get<uint32_t>(info + (space == kItems ? 0 : 0x10)) == id;
    }
    return have;
}
// Every one of the game's own is still found, with its own record.
bool game_whole(uintptr_t map, const std::vector<std::pair<uint32_t, uintptr_t>>& own) {
    return std::all_of(own.begin(), own.end(), [&](const auto& e) { return find(map, e.first) == e.second; });
}

// A step of each world: its Pre, the clock moving on past what is done once a second.
void step(World& w) {
    fake_ms += 2000;
    if (w.kind == KILN_WORLD_SERVER) server_pre();
    else client_pre();
}

// Each case in a process of its own, up to eight at once; what they print comes in their order.
using Case = std::pair<const char*, void (*)()>;
template <size_t N>
int run_cases(const Case (&cases)[N], const char* title) {
    pid_t pids[N]{};
    FILE* out[N]{};
    int status[N]{};
    bool over[N]{};
    time_t began[N]{}, ended[N]{};
    const auto collect = [&] {
        int st = 0;
        const pid_t pid = waitpid(-1, &st, 0);
        for (size_t i = 0; i < N; ++i)
            if (pids[i] == pid && !over[i]) status[i] = st, over[i] = true, ended[i] = std::time(nullptr);
    };
    std::fflush(stdout);
    for (size_t i = 0; i < N; ++i) {
        if (i >= 8) collect();
        out[i] = std::tmpfile();
        if (!out[i]) std::perror("tmpfile"), std::exit(3);
        began[i] = std::time(nullptr);
        pids[i] = fork();
        if (pids[i] == 0) {
            dup2(fileno(out[i]), 1), dup2(fileno(out[i]), 2);
            cases[i].second();
            if (failures) {  // what kiln.log ends with
                const auto lines = fake::log_now();
                for (size_t n = lines.size() > 12 ? lines.size() - 12 : 0; n < lines.size(); ++n) std::printf("  log: %s\n", lines[n].c_str());
            }
            std::fflush(stdout);
            _exit(failures ? 1 : 0);
        }
    }
    while (std::find(std::begin(over), std::end(over), false) != std::end(over)) collect();
    std::string failed;
    for (size_t i = 0; i < N; ++i) {
        std::printf("== %s (%ld s)\n", cases[i].first, static_cast<long>(ended[i] - began[i]));
        std::rewind(out[i]);
        char b[4096];
        while (const size_t n = std::fread(b, 1, sizeof b, out[i])) std::fwrite(b, 1, n, stdout);
        if (!WIFEXITED(status[i]) || WEXITSTATUS(status[i]) != 0) failed += std::string(failed.empty() ? "" : ", ") + cases[i].first;
    }
    std::printf("%s: %s\n", title, failed.empty() ? "all cases passed" : ("FAILED: " + failed).c_str());
    return failed.empty() ? 0 : 1;
}
}  // namespace lists
