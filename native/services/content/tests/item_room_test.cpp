// SPDX-License-Identifier: MIT
// kiln.content, host test: a world's item list and recipe list grow with the mods (docs/re/gamedata.md "Item room"; id_map_room.h,
// newcontent.cpp id_list_room). The registration is the real one, over lists of the game's size (item_lists_world.h: the engine's
// HashMap, its create, find and destroy). Covers: 8,191, 8,192, 8,193 and 16,213 items, 4,095 to 4,097 and 10,546 recipes; nothing
// of the list but the new entries is written while it fits, and nothing is logged; one growth for all that is still to come; the old
// table whole for a step, then freed once; where a list may not grow now, what comes after waits for the world's next Pre without a
// word; any handler of that Pre; the client world before its first step, also while a hosted server runs; the main menu; a joined player whose game cannot; a create that fails, a copy that
// does not check out, a list another loader rewrote, a build Kiln does not know: today's room, the reason once; the world's end, a
// second world, one with fewer mods, hot reload; the server world's random-loot list, which the game makes for one size.
#include "item_lists_world.h"

#include "../../../core/src/services/limits_engine.h"

namespace {
using namespace lists;
constexpr uint32_t kItemRoom = 8192, kRecipeRoom = 4096;                                        // the game's own room
constexpr uint32_t kFullItems = kItemRoom - kGameItems, kFullRecipes = kRecipeRoom - kGameRecipes;  // what it leaves for mods

struct Bytes {  // a map's header and its three arrays
    std::vector<uint8_t> header, bits, keys, values;
};
std::vector<uint8_t> bytes_at(uintptr_t p, size_t n) { return {reinterpret_cast<const uint8_t*>(p), reinterpret_cast<const uint8_t*>(p) + n}; }
Bytes snapshot(uintptr_t map) {
    const uint64_t cap = cap_of(map);
    return {bytes_at(map, 0x58), bytes_at(get<uintptr_t>(map + 0x08), cap / 8), bytes_at(get<uintptr_t>(map + 0x28), cap * 4),
            bytes_at(get<uintptr_t>(map + 0x40), cap * 8)};
}
// Only the count and the free slots taken since differ.
bool only_new_entries(const Bytes& was, uintptr_t map) {
    Bytes now = snapshot(map);
    std::memcpy(now.header.data() + 0x54, was.header.data() + 0x54, 4);
    if (now.header != was.header) return false;
    for (size_t i = 0; i < was.bits.size() * 8; ++i) {
        const bool before = (was.bits[i / 8] >> (i % 8)) & 1, after = (now.bits[i / 8] >> (i % 8)) & 1;
        if (before && !after) return false;
        if ((before || !after) && (std::memcmp(&was.keys[i * 4], &now.keys[i * 4], 4) || std::memcmp(&was.values[i * 8], &now.values[i * 8], 8))) return false;
    }
    return true;
}
// A map the game could have made and filled itself: its allocator everywhere, half its slots usable, never more taken.
bool well_made(uintptr_t map, uint64_t room, uintptr_t grows = kAllocator) {
    const uint64_t cap = cap_of(map);
    uint32_t n = 0;
    for (uint64_t i = 0; i < cap; ++i) n += taken(map, i);
    return cap == room * 2 && get<uint32_t>(map + 0x50) == room && n == count_of(map) && n <= room && get<uintptr_t>(map) == grows &&
           get<uintptr_t>(map + 0x18) == kAllocator && get<uintptr_t>(map + 0x20) == kAllocator && get<uintptr_t>(map + 0x38) == kAllocator &&
           get<uint64_t>(map + 0x30) == cap * 4 && get<uint64_t>(map + 0x48) == cap * 8;
}
size_t lines(const char* part) { return fake::logged(part); }
size_t words_about_room() { return lines("grew from room") + lines("could not make it longer") + lines("no room left") + lines("list is full") + lines("stays allocated") + lines("make a backup"); }
void kiln_pre(World& w) {  // kiln.content's own Pre of the world is on the stack: its ready check
    fake::quiet_world = w.at;
    kc::nc_world_ready(w.at, w.kind);
    fake::quiet_world = 0;
}

constexpr const char* kDrops = R"(,"loot":true)";

// What fits stays in the game's own table: not one byte of it changes but the entries that are new.
void fits(uint32_t items, uint32_t recipes) {
    the_game(), lists_grow();
    start(server, 0x40000);
    const Bytes i = snapshot(server.item_map()), r = snapshot(server.recipe_map());
    const uint32_t made = creates;
    check(add_items(0, items) && add_recipes(0, recipes), "a mod's items and recipes");
    for (int n = 0; n < 3; ++n) step(server);
    check(count_of(server.item_map()) == kGameItems + items && count_of(server.recipe_map()) == kGameRecipes + recipes,
          std::to_string(count_of(server.item_map())) + " items, " + std::to_string(count_of(server.recipe_map())) + " recipes");
    check(found(server.item_map(), kItems, items) == items && found(server.recipe_map(), kRecipes, recipes) == recipes, "the game finds every one");
    check(only_new_entries(i, server.item_map()) && only_new_entries(r, server.recipe_map()), "nothing but the new entries is written");
    check(creates == made && destroys == 0 && words_about_room() == 0, "no table is made or freed, and nothing is said");
}
void case_one_left() { fits(kFullItems - 1, kFullRecipes - 1); }
void case_just_full() { fits(kFullItems, kFullRecipes); }

void grows(uint32_t items, uint32_t recipes, uint64_t item_room, uint64_t recipe_room) {
    the_game(), lists_grow();
    start(server, 0x40000);
    const uint32_t made = creates;
    const uintptr_t old_items = get<uintptr_t>(server.item_map() + 0x28), old_recipes = get<uintptr_t>(server.recipe_map() + 0x28);
    check(add_items(0, items) && add_recipes(0, recipes), "a mod's items and recipes");
    step(server);
    check(count_of(server.item_map()) == kGameItems + items && count_of(server.recipe_map()) == kGameRecipes + recipes,
          std::to_string(count_of(server.item_map())) + " items, " + std::to_string(count_of(server.recipe_map())) + " recipes");
    check(found(server.item_map(), kItems, items) == items && found(server.recipe_map(), kRecipes, recipes) == recipes, "the game finds every one");
    check(game_whole(server.item_map(), game_items) && game_whole(server.recipe_map(), game_recipes), "and every one of its own, each with its own record");
    check(well_made(server.item_map(), item_room) && well_made(server.recipe_map(), recipe_room), "both tables are as the game makes them");
    check(creates == made + 2 && lines("grew from room") == 2, "each list grew once, for all that was to come, and says so once");
    check(lines("before you go back to a Kiln older than 1.1.2, make a backup: it has no room for the items past the first 8192") == 1,
          "once, what an older Kiln would do to them");
    check(destroys == 0 && get<uint32_t>(old_items) != 0xddddddddu, "the old tables stay whole through the Pre");
    step(server);
    check(destroys == 0, "and through the step after it");
    step(server);
    check(destroys == 2 && freed.size() == 2 && freed[0] == std::pair(old_items, uint64_t{16384}) && freed[1] == std::pair(old_recipes, uint64_t{8192}),
          "then the game frees both, once");
    for (int n = 0; n < 5; ++n) step(server);
    check(destroys == 2 && creates == made + 2 && lines("stays allocated") == 0, "and nothing more happens");
    check(found(server.item_map(), kItems, items) == items && game_whole(server.item_map(), game_items), "everything is still found");
}
void case_one_more() { grows(kFullItems + 1, kFullRecipes + 1, 16384, 8192); }
void case_many() { grows(12000, 8000, 16384, 16384); }

// During play: a mod adds one at a time, past the room twice.
void case_during_play() {
    the_game(), lists_grow();
    start(server, 0x40000);
    add_items(0, kFullItems), add_recipes(0, kFullRecipes);
    step(server);
    check(words_about_room() == 0, "full, and not a word");
    const uint32_t made = creates;
    for (uint32_t i = 0; i < 6; ++i) add_items(kFullItems + i, kFullItems + i + 1), add_recipes(kFullRecipes + i, kFullRecipes + i + 1), step(server);
    check(creates == made + 2 && destroys == 2, "one growth each for six more");
    check(found(server.item_map(), kItems, kFullItems + 6) == kFullItems + 6 && found(server.recipe_map(), kRecipes, kFullRecipes + 6) == kFullRecipes + 6,
          "all of them are in");
    add_items(kFullItems + 6, 16384 - kGameItems), step(server);
    check(creates == made + 2, "up to the new room nothing grows");
    add_items(16384 - kGameItems, 16384 - kGameItems + 1), step(server);
    check(creates == made + 3 && well_made(server.item_map(), 32768) && found(server.item_map(), kItems, 16384 - kGameItems + 1) == 16384 - kGameItems + 1,
          "then once more");
    check(lines("make a backup") == 1, "what an older Kiln would do is said with the first growth only");
}

// Away from the world's Pre (an event in the middle of a step) what fits goes in; the rest waits a step, and nobody calls it an error.
void case_waits() {
    the_game(), lists_grow();
    start(server, 0x40000);
    step(server);
    fake::lines.clear();
    add_items(0, kFullItems + 2);
    const std::string last = guid(kItems, kFullItems + 1);
    check(put(KILN_CONTENT_RECIPES, R"({"guid":")" + guid(kRecipes, 0) + R"(","name":"Of_The_Last","station":"hand","inputs":[{"item":")" + fake::kBase +
                                        R"(","count":1}],"outputs":[{"item":")" + last + R"(","count":1}]})") &&
              put(KILN_CONTENT_ITEMS, R"({"guid":")" + guid(3, 0) + R"(","name":"On_The_Last","base":")" + last + "\"}"),
          "a recipe and an item that name the last one");
    kc::sync_world(KILN_WORLD_SERVER, server.at);
    check(count_of(server.item_map()) == kItemRoom && count_of(server.recipe_map()) == kGameRecipes, "the game's own room is filled, the rest waits");
    check(lines("not registered") == 0 && words_about_room() == 0, "without a word");
    step(server);
    check(found(server.item_map(), kItems, kFullItems + 2) == kFullItems + 2 && find(server.item_map(), lists::id_of(3, 0)) && find(server.recipe_map(), lists::id_of(kRecipes, 0)),
          "the world's next Pre has them all");
    check(lines("not registered") == 0 && lines("grew from room") == 1, "one line: the list grew");
}

// Another handler of the world's Pre, on its thread: a mod's tick, or the server's content as a player joins, whose changed values
// come right after the items. There the list may grow too, so they are all in with the last one.
void case_other_handlers() {
    the_game(), lists_grow();
    start(server, 0x40000);
    step(server);
    const auto add = [](uint32_t i, bool more) { return add_items(i, i + 1, more ? R"(,"more":true)" : ""); };
    kc::ready_world = server.at, fake::its_thread = true;
    static uint32_t pre = 0;  // kiln.hooks' typed_install_ready: 0 in the middle of a step, 1 in the world's Pre
    kc::g_in_world_pre = [] { return pre; };
    for (uint32_t i = 0; i < kFullItems + 1; ++i) add(i, i < kFullItems);
    check(count_of(server.item_map()) == kItemRoom && words_about_room() == 0, "in the middle of a step the list stays as it is");
    pre = 1, fake::its_thread = false;
    kc::sync_world(KILN_WORLD_SERVER, server.at);
    check(count_of(server.item_map()) == kItemRoom, "on another thread too");
    fake::its_thread = true;
    const uint32_t made = creates;
    for (uint32_t i = kFullItems + 1; i < 5000; ++i) add(i, i + 1 < 5000);
    check(found(server.item_map(), kItems, 5000) == 5000 && creates == made + 1 && well_made(server.item_map(), 16384), "in its Pre all are in with the last one");
    step(server), check(destroys == 0, "the old table stays through that step");
    step(server), check(destroys == 1, "and is freed after it");
    // hosting: it is the server world's Pre, the client world has its own thread
    add_items(5000, 5001);
    start(client, 0x80000);
    kc::sync_world(KILN_WORLD_CLIENT, client.at);
    check(count_of(client.item_map()) == kItemRoom && cap_of(client.item_map()) == 16384 && lines("client world's item list") == 0, "a hosting player's client world waits for its own");
    step(client);
    check(found(client.item_map(), kItems, 5001) == 5001, "and has them all then");
    kc::ready_world = 0, fake::its_thread = false, kc::g_in_world_pre = nullptr;
}

// kiln.content's ready check runs in its own Pre of the world, before mods' OnReady: everything is in by then.
void case_ready_check() {
    the_game(), lists_grow();
    add_items(0, 5000);
    start(server, 0x40000);
    kiln_pre(server);
    check(found(server.item_map(), kItems, 5000) == 5000, "all are in when the world is called ready");
    step(server);  // newcontent's own Pre of the same step
    check(destroys == 0, "the old table stays through that step");
    step(server);
    check(destroys == 1, "and is freed after it");
}

// The client world's registry loads before its first step: on the thread that ran the game's update.
void client_loads() {
    kc::g_early_kind = KILN_WORLD_CLIENT;
    start(client, 0x80000);
    fake::client_world = 0;  // it does not run yet
    ++client.session, kc::g_early_world = client.at, kc::g_early_ireg = client.items;
    kc::reset_ws(KILN_WORLD_CLIENT, client.at, client.session);
    kc::g_ws[KILN_WORLD_CLIENT].early = true;
    kc::early_sync();  // what the hook on the game's update of this registry does
}
void case_client_load() {
    the_game(), lists_grow();
    add_items(0, 5000), add_recipes(0, 3000);
    client_loads();
    check(found(client.item_map(), kItems, 5000) == 5000 && found(client.recipe_map(), kRecipes, 3000) == 3000, "all are in before its first step");
    check(well_made(client.item_map(), 16384) && game_whole(client.item_map(), game_items), "the list is as the game makes it");
    fake::client_world = client.at, fake::client_session = client.session;
    step(client);
    check(destroys == 0, "the old tables stay through its first step");
    step(client);
    check(destroys == 2, "and are freed after it");
    check(lines("make a backup") == 0, "what an older Kiln would do to the world is said where the world is kept");
}

// The main menu shows characters in mods' gear: a registry of its own, no world.
void case_menu() {
    the_game(), lists_grow();
    fake::model_served = true;
    add_items(0, 5000);
    const uintptr_t reg = item_registry(), map = reg + kItemMap;
    kc::sync_pregame_items(reg, kc::g_pregame.begin_sync());
    check(found(map, kItems, 5000) == 5000 && game_whole(map, game_items) && well_made(map, 16384), "every item, the game's and the mods'");
    check(destroys == 0 && lines("the main menu's item list grew") == 1, "said once");
    for (int i = 0; i < 4; ++i) kc::free_pregame_old(reg);
    check(destroys == 1 && !kc::g_pregame_old, "the old table is freed in a later frame, once");
    // the menu opens again: the game makes a new registry, here at the same place
    kc::g_pregame.clear_pregame();
    game_create(map, kAllocator, game_items.size());
    for (const auto& [id, info] : game_items) insert(map, id, info);
    kc::sync_pregame_items(reg, kc::g_pregame.begin_sync());
    check(found(map, kItems, 5000) == 5000, "the next menu has them too");
    game_create(map, kAllocator, game_items.size());  // gone before the old table was freed
    for (const auto& [id, info] : game_items) insert(map, id, info);
    for (int i = 0; i < 4; ++i) kc::free_pregame_old(reg);
    check(destroys == 1 && lines("the registry has another table now") == 1, "a table of a registry that is gone is not touched");
}

// A player with no mods joins: the server's items come while their world runs.
void case_joins() {
    the_game(), lists_grow();
    start(client, 0x80000);
    step(client), step(client);
    fake::lines.clear();
    for (uint32_t i = 0; i < 12000; ++i)
        if (!put(KILN_CONTENT_ITEMS, R"({"guid":")" + guid(kItems, i) + R"(","name":"Mod_Item_)" + std::to_string(i) + R"(","base":")" + fake::kBase + "\"}", 9)) break;
    const uint32_t made = creates;
    step(client);
    check(found(client.item_map(), kItems, 12000) == 12000 && game_whole(client.item_map(), game_items), "the player's game gets all 12,000");
    check(creates == made + 1 && well_made(client.item_map(), 16384), "in one growth");
    step(client), step(client);
    check(destroys == 1, "the old table is freed");
    end(client);
    start(client, 0x90000);
    step(client);
    check(found(client.item_map(), kItems, 12000) == 12000, "and the next world has them again");
}

// Hosting: the two worlds' lists grow on their own.
void case_hosting() {
    the_game(), lists_grow();
    add_items(0, 5000), add_recipes(0, 2000);
    start(server, 0x40000), start(client, 0x80000);
    step(server);
    check(cap_of(server.item_map()) == 32768 && cap_of(client.item_map()) == 16384, "the server world's first");
    step(client);
    check(found(client.item_map(), kItems, 5000) == 5000 && found(client.recipe_map(), kRecipes, 2000) == 2000 && found(server.item_map(), kItems, 5000) == 5000,
          "then the client world's");
    step(server), step(server);
    check(destroys == 2, "each world frees its own");
    step(client), step(client);
    check(destroys == 4, "in its own steps");
    check(lines("make a backup") == 1, "and what an older Kiln would do to the world is said once");
}

// Hosting, and a mod defines on the server's thread while the client world's registry loads on the other: that moment is quiet
// for the client world alone, the server's list is read by the server's programs.
bool create_as_the_server_defines(uintptr_t header, uintptr_t allocator, uint64_t count) {
    kc::idmap::g_game.create = &game_create;
    std::thread([] { kc::sync_world(KILN_WORLD_SERVER, server.at); }).join();
    return game_create(header, allocator, count);
}
void case_hosting_loads() {
    the_game(), lists_grow();
    start(server, 0x40000);
    add_items(0, kFullItems);
    step(server);
    add_items(kFullItems, kFullItems + 3);
    const uintptr_t keys = get<uintptr_t>(server.item_map() + 0x28);
    kc::idmap::g_game.create = &create_as_the_server_defines;
    client_loads();
    check(kc::idmap::g_game.create == &game_create && found(client.item_map(), kItems, kFullItems + 3) == kFullItems + 3, "the client world's list grew as it loaded");
    check(get<uintptr_t>(server.item_map() + 0x28) == keys && count_of(server.item_map()) == kItemRoom, "the server's stays as it is in the middle of its step");
    step(server);
    check(found(server.item_map(), kItems, kFullItems + 3) == kFullItems + 3 && well_made(server.item_map(), 16384), "and grows at its next Pre");
}

// Whatever does not check out: the game's own room stays as it was and as full as it gets, the reason is said once.
void refused(const char* reason, uint32_t tries) {
    const uintptr_t keys = get<uintptr_t>(server.item_map() + 0x28);
    const Bytes was = snapshot(server.item_map());
    const uint32_t made = creates;
    fake::lines.clear();
    add_items(0, kFullItems + 3);
    for (int i = 0; i < 4; ++i) step(server);
    const Bytes now = snapshot(server.item_map());
    check(get<uintptr_t>(server.item_map() + 0x28) == keys && cap_of(server.item_map()) == 16384 && only_new_entries(was, server.item_map()),
          "the game's own table stays where it was");
    check(found(server.item_map(), kItems, kFullItems) == kFullItems && count_of(server.item_map()) == kItemRoom && game_whole(server.item_map(), game_items),
          "and holds what fits");
    check(creates == made + tries && destroys == 0, "tried " + std::to_string(creates - made) + " time(s), nothing freed");
    check(lines("could not make it longer") == 1 && lines(reason) == 1 && lines("3 more items of mods do not fit") == 1, std::string("the reason once: ") + reason);
    check(lines("not registered in the server world: the game's item list is full (8192 of 8192)") == 3, "and each of the three that has no place");
    std::string why;
    for (const auto& d : kc::g_defs)
        if (!d->error.empty()) why = d->error;
    check(why.find("kiln.log says why") != std::string::npos, "what the mod is told: " + why);
}
void case_create_fails() {
    the_game(), lists_grow();
    start(server, 0x40000);
    create_fails = true;
    refused("the game could not allocate a bigger one (32768 slots)", 1);
    // the world ends; the next one tries again
    create_fails = false;
    end(server), start(server, 0x50000);
    step(server);
    check(found(server.item_map(), kItems, kFullItems + 3) == kFullItems + 3, "the next world has room for all");
}
void case_bad_copy() {
    the_game(), lists_grow();
    start(server, 0x40000);
    create_drops = true;
    refused("the bigger copy did not check out (0 of 8192 entries)", 1);
}
void case_other_loader() {
    the_game(), lists_grow();
    start(server, 0x40000);
    set(server.item_map() + 0x20, uintptr_t{0xBAD0000});  // the keys are someone else's memory
    refused("it is not as the game makes it (another mod loader?)", 0);
}
void case_unknown_build() {
    the_game(), lists_grow();
    kc::g_item_kind.off = "Kiln has not checked how this game build keeps its item list";
    start(server, 0x40000);
    refused("Kiln has not checked how this game build keeps its item list", 0);
}
void case_recipes_refused() {
    the_game(), lists_grow();
    kc::g_recipe_kind.off = "Kiln has not checked how this game build keeps its recipe list";
    start(server, 0x40000);
    const uint16_t listed = get<uint16_t>(get<uintptr_t>(server.recipes + kWorkshops + 0x40) + static_cast<uintptr_t>(kc::N.ws_count));
    fake::lines.clear();
    add_recipes(0, kFullRecipes + 2);
    for (int i = 0; i < 3; ++i) step(server);
    check(count_of(server.recipe_map()) == kRecipeRoom && found(server.recipe_map(), kRecipes, kFullRecipes) == kFullRecipes, "what fits is in");
    check(get<uint16_t>(get<uintptr_t>(server.recipes + kWorkshops + 0x40) + static_cast<uintptr_t>(kc::N.ws_count)) == listed + kFullRecipes,
          "a recipe that has no place is at no station either");
    check(lines("could not make it longer") == 1 && lines("not registered") == 2, "the reason once, and the two");
}
// A player whose game cannot joins a server that could.
void case_join_unknown_build() {
    the_game(), lists_grow();
    kc::g_item_kind.off = "Kiln has not checked how this game build keeps its item list";
    start(client, 0x80000);
    step(client);
    add_items(0, kFullItems + 100);
    for (int i = 0; i < 3; ++i) step(client);
    check(count_of(client.item_map()) == kItemRoom && game_whole(client.item_map(), game_items), "their game keeps its own room, full");
    check(lines("could not make it longer") == 1 && lines("100 more items of mods do not fit") == 1, "and the log says how many are missing and why");
}
// Items that are random loot too: the server world's loot list takes 8,192 as the game makes it, then it grows like the others.
void case_loot() {
    the_game(), lists_grow(), random_loot();
    start(server, 0x40000);
    const Bytes was = snapshot(server.loot_map());
    add_items(0, kFullItems, kDrops), step(server), step(server);
    check(count_of(server.loot_map()) == kItemRoom && only_new_entries(was, server.loot_map()) && words_about_room() == 0,
          "8,192 in the game's own table, and not a word");
    const uint32_t made = creates;
    const uintptr_t old = get<uintptr_t>(server.loot_map() + 0x28);
    kiln_pre(server);
    add_items(kFullItems, 12000, kDrops);  // from a mod's own code: what follows waits for the world's Pre
    check(creates == made && count_of(server.loot_map()) == kItemRoom && lines("not registered") == 0, "away from the Pre both wait, which is no error");
    step(server);
    check(creates == made + 2 && lines("random-loot list grew from room for 8192 to room for 16384: 8192 in it, 8021 more to come") == 1,
          "the items' list and the loot list grew once each");
    check(well_made(server.loot_map(), 16384, 0) && found(server.loot_map(), kItems, 12000) == 12000 && game_whole(server.loot_map(), game_loot),
          "every item of the mod's and the game's drops, and the map still does not grow by itself");
    check(kc::g_loot_extra.size() == 12000, "the rolls see them all");
    step(server), step(server), step(server);
    check(destroys == 2 && std::count(freed.begin(), freed.end(), std::pair(old, uint64_t{16384})) == 1 && lines("stays allocated") == 0, "both old tables are freed once");
}
void case_loot_unknown_build() {
    the_game(), lists_grow(), random_loot();
    kc::g_loot_kind.off = "Kiln has not checked how this game build keeps its random-loot list";
    start(server, 0x40000);
    add_items(0, kFullItems + 3, kDrops);
    for (int i = 0; i < 3; ++i) step(server);
    check(found(server.item_map(), kItems, kFullItems + 3) == kFullItems + 3, "the items are all in");
    check(count_of(server.loot_map()) == kItemRoom && kc::g_loot_extra.size() == kFullItems && lines("3 more random-loot entries of mods do not fit") == 1,
          "three of them are no random loot, and the log says why once");
}
// A build whose rolls stop at 1,024 candidates (loot_candidates.h is not ready): the loot list stays at the game's own room.
void case_loot_unknown_rolls() {
    the_game(), lists_grow(), random_loot();
    kc::lootroom::g_on = false, kc::lootroom::g_why = "Kiln has not checked how this game build rolls random loot";
    start(server, 0x510000);
    check(add_items(0, kFullItems + 3, kDrops), "three random-loot items more than the game has room for");
    step(server);
    check(found(server.item_map(), kItems, kFullItems + 3) == kFullItems + 3, "all of them are items");
    check(count_of(server.loot_map()) == kItemRoom && kc::g_loot_extra.size() == kFullItems && lines("how this game build rolls random loot") == 1,
          "the last three are no random loot, and the log says why once");
}
void case_loot_other_loader() {
    the_game(), lists_grow(), random_loot();
    start(server, 0x40000);
    set(server.loot_map() + 0x50, uint32_t{4000});  // a limit those slots are not for
    const uint32_t made = creates;
    add_items(0, kFullItems + 1, kDrops);
    for (int i = 0; i < 3; ++i) step(server);
    check(creates == made + 1 && count_of(server.loot_map()) == kItemRoom && lines("it is not as the game makes it (another mod loader?)") == 1,
          "a loot list someone else made is left alone");
}
// The pictures of 12,000 items whose GUIDs count up in the last digits: each new one copies its shard, so no shard is long.
void case_pictures() {
    uint8_t base[16];
    kc::guid_parse("0d1b2c3d-0000-4000-8000-00000000abcd", base);
    const auto key = [](uint32_t i) {
        char text[40];
        uint8_t g[16];
        std::snprintf(text, sizeof text, "17e3b00b-0001-4000-8000-%012x", i);
        kc::guid_parse(text, g);
        return kc::gk(g);
    };
    for (uint32_t i = 0; i < 12000; ++i) {
        const kc::GuidKey k = key(i);
        kc::set_alias(reinterpret_cast<const uint8_t*>(&k), base);
    }
    size_t longest = 0, have = 0;
    for (const auto& shard : kc::g_alias)
        if (const auto* m = shard.load()) longest = std::max(longest, m->size());
    for (uint32_t i = 0; i < 12000; ++i) {
        const auto* m = kc::alias_shard(key(i)).load();
        const auto it = m ? m->find(key(i)) : kc::AliasMap::const_iterator{};
        have += m && it != m->end() && it->second.to == kc::gk(base);
    }
    check(have == 12000 && longest <= 200, "all are found, at most " + std::to_string(longest) + " in a shard");
}
// Without the checked destroy the old table stays.
void case_no_destroy() {
    the_game(), lists_grow();
    kc::g_item_kind.frees = false;
    start(server, 0x40000);
    add_items(0, 5000);
    for (int i = 0; i < 4; ++i) step(server);
    check(found(server.item_map(), kItems, 5000) == 5000 && destroys == 0 && lines("stays allocated") == 1, "the list grows, the old table is the game's");
}

// Worlds come and go in one run; mods come and go between them.
void case_worlds() {
    the_game(), lists_grow();
    add_items(0, kFullItems);
    for (uint32_t i = kFullItems; i < 6000; ++i)
        put(KILN_CONTENT_ITEMS, R"({"guid":")" + guid(kItems, i) + R"(","name":"Mod_Item_)" + std::to_string(i) + R"(","base":")" + fake::kBase + "\"}", 8);
    start(server, 0x40000);
    step(server);
    check(found(server.item_map(), kItems, 6000) == 6000, "two mods' 6,000 items");
    end(server);  // before the old table was freed: it goes with the world
    check(destroys == 0, "a world that ends is left alone");
    start(server, 0x40000);  // at the same place
    step(server), step(server), step(server);
    check(found(server.item_map(), kItems, 6000) == 6000 && destroys == 1, "the second world grows its own list and frees its own table");
    end(server);
    // one mod is gone: as after a restart without it
    std::erase_if(kc::g_defs, [](const auto& d) { return d->owner == 8; });
    kc::g_version.fetch_add(1);
    fake::lines.clear();
    start(server, 0x60000);
    const Bytes was = snapshot(server.item_map());
    step(server), step(server);
    check(found(server.item_map(), kItems, kFullItems) == kFullItems && only_new_entries(was, server.item_map()) && words_about_room() == 0,
          "fewer mods: the game's own list, not a byte more");
}

// A world whose mods are gone, as its stand-ins are made (MissingContent.cs): all but the last say that more follow. A pass looks
// at every definition there is, so one for each was minutes at a server's start.
void case_stand_ins() {
    the_game(), lists_grow();
    start(server, 0x40000);
    step(server);
    constexpr uint32_t kGone = 12000;
    const auto stand_in = [](uint32_t i, bool more) {
        return put(KILN_CONTENT_ITEMS, R"({"guid":")" + guid(kItems, i) + R"(","name":"Gone_)" + std::to_string(i) + R"(","base":")" + fake::kBase +
                                           R"(","placeholder":{"mod":"gone-mod"})" + (more ? R"(,"more":true})" : "}"));
    };
    fake::quiet_world = kc::ready_world = server.at, fake::its_thread = true;  // kiln.content's own Pre: the registries are ready
    const uint32_t was = count_of(server.item_map());
    for (uint32_t i = 0; i + 1 < kGone; ++i) stand_in(i, true);
    check(count_of(server.item_map()) == was, "none goes in while more follow");
    check(stand_in(kGone - 1, false) && found(server.item_map(), kItems, kGone) == kGone, "all go in with the last one");
    check(lines("grew from room") == 1 && lines("not registered") == 0, "and the list grows once for them");
    check(std::none_of(kc::g_defs.begin(), kc::g_defs.end(), [](const auto& d) { return d->text.find("more") != std::string::npos; }),
          "the mark is no part of a definition");
    check(stand_in(0, false) && lines("redefined") == 0, "made once more, it is the same one");
    fake::quiet_world = kc::ready_world = 0, fake::its_thread = false;
}

// A mod's file saved while the world runs: what is there is replaced in its place, also in a list with no room.
void case_hot_reload() {
    the_game(), lists_grow();
    start(server, 0x40000);
    add_items(0, kFullItems);
    step(server);
    const uint32_t made = creates;
    const uint64_t before = find(server.item_map(), lists::id_of(kItems, 0));
    put(KILN_CONTENT_ITEMS, R"({"guid":")" + guid(kItems, 0) + R"(","name":"Mod_Item_0","base":"Game_Item_7"})");
    step(server);
    const uint64_t after = find(server.item_map(), lists::id_of(kItems, 0));
    check(after && after != before && creates == made && count_of(server.item_map()) == kItemRoom, "a changed item takes its own place");
    add_items(kFullItems, kFullItems + 1);
    step(server);
    check(creates == made + 1 && find(server.item_map(), lists::id_of(kItems, 0)) == after && find(server.item_map(), lists::id_of(kItems, kFullItems)), "a new one grows the list");
}

// What `kiln limits` and the support report say of it.
kiln::limits::LimitsEngine* g_limits = nullptr;
void case_limits() {
    the_game(), lists_grow();
    static std::string file;
    static kiln::limits::LimitsEngine engine{[](KilnOwner) { return true; }, [](std::string j) { file = std::move(j); }, [] { return std::string("2027-01-01T00:00:00Z"); }};
    static KilnLimitsInternalApi table{};
    g_limits = &engine;
    table.header = {sizeof table, KILN_LIMITS_INTERNAL_VERSION};
    table.observe = [](const KilnLimitObserve* o, uint64_t* rev) { return g_limits->observe(o, rev); };
    table.end = [](KilnOwner o, KilnStr key, const KilnLimitScope* s) { return g_limits->end(o, key, s); };
    engine.set_runtime("test", 1, KILN_SIDE_SERVER, "0000", true, true);
    engine.enable_reporting();
    fake::api.service = [](KilnStr name, uint32_t v) -> const void* {
        return std::string(name.ptr, name.len) == KILN_LIMITS_INTERNAL_SERVICE ? static_cast<const void*>(&table) : fake::service(name, v);
    };
    kc::g_recipe_kind.off = "Kiln has not checked how this game build keeps its recipe list";
    start(server, 0x40000);
    add_items(0, 5000), add_recipes(0, kFullRecipes + 7);
    step(server);
    KilnCapacityInfo i{};
    i.size = sizeof i;
    const std::string items = "content.items", recipes = "content.recipes";
    check(engine.get_room({items.data(), items.size()}, KILN_WORLD_SERVER, &i) == KILN_OK && i.capacity == 16384 && i.game_used == kGameItems && i.kiln_used == 5000,
          "items: 9,213 of 16,384");
    check(engine.get_room({recipes.data(), recipes.size()}, KILN_WORLD_SERVER, &i) == KILN_OK && i.capacity == 4096 && i.game_used + i.kiln_used == 4096,
          "recipes: 4,096 of 4,096");
    check(file.find("\"stockCapacity\":8192") != std::string::npos && file.find("\"expanded\":true") != std::string::npos, "the report knows the game's own room");
    check(file.find("Kiln has not checked how this game build keeps its recipe list") != std::string::npos, "and why the recipes do not fit");
    const std::string was = file;
    for (int n = 0; n < 5; ++n) step(server);
    check(file == was, "once");
}

// What each build's signatures decide (id_lists_boot).
std::set<std::string> g_lacks;
std::map<std::string, int64_t> g_moved;
bool g_gate_on = true;
void case_signatures() {
    the_game();
    kc::E.hm_bits = 0x08, kc::E.hm_cap = 0x10, kc::E.hm_keys = 0x28, kc::E.hm_values = 0x40, kc::E.hm_count = 0x54;
    fake::api.feature = [](KilnStr n) { return !g_lacks.count(std::string(n.ptr, n.len)); };
    fake::api.constant = [](KilnStr n, int64_t* out) -> KilnResult {
        const std::string name(n.ptr, n.len), field = name.substr(name.rfind('.') + 1);
        static const std::map<std::string, int64_t> header{{"bits", 0x08}, {"cap", 0x10}, {"keys", 0x28}, {"values", 0x40}, {"limit", 0x50}, {"count", 0x54}};
        if (const auto at = g_moved.find(name); at != g_moved.end()) return *out = at->second, KILN_OK;
        if (name == "content/itemmap.reg_offset") return *out = kItemMap, KILN_OK;
        if (name == "content/recipemap.reg_offset") return *out = kRecipeMap, KILN_OK;
        if (name == "content/lootmap.reg_offset") return *out = kLootMap, KILN_OK;
        const auto at = header.find(field);
        return at == header.end() ? KILN_ERR_NOT_FOUND : (*out = at->second, KILN_OK);
    };
    static KilnGateFunctionsApi gate{};
    gate.header = {sizeof gate, KILN_GATE_FUNCTIONS_VERSION};
    gate.state = [](uint32_t) -> uint32_t { return g_gate_on ? KILN_GF_STATE_RESOLVED : 0; };
    kiln::gate::functions::bind(&gate);
    random_loot();
    const auto said = [] { return kc::g_item_kind.off + "|" + kc::g_recipe_kind.off + "|" + kc::g_loot_kind.off; };
    const size_t before = fake::lines.size();
    kc::id_lists_boot();
    check(said() == "||" && kc::g_item_kind.frees && kc::g_recipe_kind.frees && kc::g_loot_kind.frees, "all there: all three grow: " + said());
    g_lacks = {"content.recipe_map"}, kc::id_lists_boot();
    check(kc::g_item_kind.off.empty() && kc::g_recipe_kind.off.find("content.recipe_map") != std::string::npos, "one list's signature missing: only that one stays");
    g_lacks = {"content.loot_map"}, kc::id_lists_boot();
    check(said().rfind("||", 0) == 0 && kc::g_loot_kind.off.find("content.loot_map") != std::string::npos, "the loot list's: only that one");
    g_lacks = {"gamedata.perk_map_layout"}, kc::id_lists_boot();
    check(!kc::g_item_kind.off.empty() && !kc::g_recipe_kind.off.empty(), "the create's missing: neither grows");
    g_lacks = {"gamedata.perk_map_free"}, kc::id_lists_boot();
    check(said() == "||" && !kc::g_item_kind.frees, "the destroy's missing: all grow, nothing is freed");
    g_lacks.clear(), g_moved = {{"content/itemmap.limit", 0x4c}}, kc::id_lists_boot();
    check(!kc::g_item_kind.off.empty() && kc::g_recipe_kind.off.empty(), "another header: that list stays");
    g_moved = {{"content/recipemap.reg_offset", 0x50}}, kc::id_lists_boot();
    check(kc::g_item_kind.off.empty() && !kc::g_recipe_kind.off.empty(), "another place: that list stays");
    g_moved.clear(), g_gate_on = false, kc::id_lists_boot();
    check(!kc::g_item_kind.off.empty() && !kc::g_recipe_kind.off.empty(), "the game's create not callable: neither grows");
    check(fake::lines.size() == before, "nothing of it is logged");
}
}  // namespace

int main() {
    const Case cases[] = {
        {"8,191 items and 4,095 recipes", &case_one_left},
        {"8,192 items and 4,096 recipes", &case_just_full},
        {"8,193 items and 4,097 recipes", &case_one_more},
        {"12,000 items and 8,000 recipes of mods", &case_many},
        {"one more at a time during play", &case_during_play},
        {"away from the world's Pre", &case_waits},
        {"in another handler of the world's Pre", &case_other_handlers},
        {"the ready check", &case_ready_check},
        {"a client world loads", &case_client_load},
        {"the main menu", &case_menu},
        {"a player without the mods joins", &case_joins},
        {"hosting", &case_hosting},
        {"hosting, and the client world loads", &case_hosting_loads},
        {"the game's create fails", &case_create_fails},
        {"a copy that does not check out", &case_bad_copy},
        {"another loader's list", &case_other_loader},
        {"a game build Kiln does not know", &case_unknown_build},
        {"recipes on such a build", &case_recipes_refused},
        {"a player with such a build joins", &case_join_unknown_build},
        {"random loot", &case_loot},
        {"random loot on a build Kiln does not know", &case_loot_unknown_build},
        {"random loot on a build whose rolls Kiln does not know", &case_loot_unknown_rolls},
        {"another loader's random loot", &case_loot_other_loader},
        {"pictures", &case_pictures},
        {"no checked destroy", &case_no_destroy},
        {"worlds come and go", &case_worlds},
        {"the stand-ins of mods that are gone", &case_stand_ins},
        {"hot reload", &case_hot_reload},
        {"the limits service", &case_limits},
        {"signatures", &case_signatures},
    };
    return run_cases(cases, "item-room-test");
}
