// SPDX-License-Identifier: MIT
// kiln.content, host test: how many items and recipes a world's lists hold, as kiln.internal.limits gets it (id_counts.h,
// newcontent.cpp note_id_counts; LIMITS.md rows 192 and 193) and as `kiln limits` and Kiln.Limits.GetRoom then read it. The
// registration is the real one over lists of the game's size (item_lists_world.h), the engine behind the service is the core's.
#include "item_lists_world.h"

#include "../../../core/src/services/limits_engine.h"

namespace {
using namespace lists;

std::string file;   // kiln/state/limits.json as last written
int files = 0;      // how often it was built
int refused = 0;    // observations or ends the engine did not take
kiln::limits::LimitsEngine& engine() {
    static kiln::limits::LimitsEngine e{[](KilnOwner) { return true; }, [](std::string j) { file = std::move(j), ++files; },
                                        [] { return std::string("2027-01-01T00:00:00Z"); }};
    return e;
}
KilnLimitsInternalApi table{};
KilnResult took(KilnResult r) { return refused += r != KILN_OK, r; }
const void* KILN_CALL service(KilnStr name, uint32_t version) {
    return std::string(name.ptr, name.len) == KILN_LIMITS_INTERNAL_SERVICE ? &table : fake::service(name, version);
}
void limits_on(uint32_t side = KILN_SIDE_CLIENT) {
    table.header = {sizeof table, KILN_LIMITS_INTERNAL_VERSION};
    table.observe = [](const KilnLimitObserve* o, uint64_t* revision) { return took(engine().observe(o, revision)); };
    table.end = [](KilnOwner owner, KilnStr key, const KilnLimitScope* scope) { return took(engine().end(owner, key, scope)); };
    engine().set_runtime("test", 1, side, "0000", true, true);
    engine().enable_reporting();
    files = 0;
    fake::api.service = &service;
}
KilnCapacityInfo room(const char* key, uint32_t world) {
    KilnCapacityInfo i{};
    i.size = sizeof i;
    check(engine().get_room(KilnStr{key, std::strlen(key)}, world, &i) == KILN_OK, std::string("GetRoom answers for ") + key);
    return i;
}
std::string row(const char* key, const char* world) {
    const size_t at = file.find(std::string("\"key\":\"") + key + "\"");
    for (size_t i = at; i != std::string::npos; i = file.find(std::string("\"key\":\"") + key + "\"", i + 1)) {
        const std::string line = file.substr(i, file.find('\n', i) - i);
        if (line.find(std::string("\"world\":\"") + world + "\"") != std::string::npos) return line;
    }
    return {};
}
void has(const char* key, const char* world, const std::string& part) {
    const std::string r = row(key, world);
    check(r.find(part) != std::string::npos, std::string(world) + " " + key + ": " + part + (r.find(part) == std::string::npos ? " in " + r : ""));
}
void numbers(const World& w, const char* key, uint64_t capacity, uint64_t game, uint64_t mods) {
    const auto i = room(key, w.kind);
    check(i.readiness == KILN_CAPACITY_VALID && i.capacity == capacity && i.game_used == game && i.kiln_used == mods && i.reserved == 0 && i.world_kind == w.kind,
          std::string(key) + ": " + std::to_string(i.game_used) + " + " + std::to_string(i.kiln_used) + " of " + std::to_string(i.capacity));
}

void case_server() {
    the_game(), limits_on(KILN_SIDE_SERVER);
    check(room("content.items", KILN_WORLD_SERVER).readiness != KILN_CAPACITY_VALID, "before a world there is no count");
    check(add_items(0, 30) && add_recipes(0, 20), "a mod adds 30 items and 20 recipes");
    start(server, 0x40000);
    step(server);
    numbers(server, "content.items", 8192, kGameItems, 30);
    numbers(server, "content.recipes", 4096, kGameRecipes, 20);
    has("content.items", "server", "test-items");  // whose they are
    check(files == 2, "one report for each list: " + std::to_string(files));
    for (int i = 0; i < 20; ++i) step(server);
    check(files == 2, "nothing more goes out while nothing changes");
    check(add_items(30, 33), "three more during play");
    step(server);
    numbers(server, "content.items", 8192, kGameItems, 33);
    check(files == 3, "only the list that changed is reported again");
    end(server);
    has("content.items", "server", "\"ended\":true");
    check(room("content.items", KILN_WORLD_SERVER).readiness == KILN_CAPACITY_WORLD_ENDED, "the world is over, and so the answer says");
    start(server, 0x50000);
    step(server);
    numbers(server, "content.items", 8192, kGameItems, 33);
    check(refused == 0, "the service took every report");
}

void case_no_mods() {
    the_game(), limits_on(KILN_SIDE_SERVER);
    start(server, 0x40000);
    step(server);
    numbers(server, "content.items", 8192, kGameItems, 0);
    numbers(server, "content.recipes", 4096, kGameRecipes, 0);
}

// Hosting: the two worlds have lists of their own.
void case_both_worlds() {
    the_game(), limits_on();
    start(server, 0x40000);
    start(client, 0x80000);
    check(add_items(0, 5), "a mod adds five items");
    step(server);
    numbers(server, "content.items", 8192, kGameItems, 5);
    check(room("content.items", KILN_WORLD_CLIENT).readiness != KILN_CAPACITY_VALID, "the client world is not counted yet");
    step(client);
    numbers(client, "content.items", 8192, kGameItems, 5);
    numbers(client, "content.recipes", 4096, kGameRecipes, 0);
    end(server);
    numbers(client, "content.items", 8192, kGameItems, 5);
    check(refused == 0, "the service took every report");
}

// A list that loads later than the items, and a burst of definitions: one report a second.
void case_when() {
    the_game(), limits_on(KILN_SIDE_SERVER);
    start(server, 0x40000);
    set(server.recipes + kResource, uintptr_t{0});
    step(server);
    numbers(server, "content.items", 8192, kGameItems, 0);
    check(room("content.recipes", KILN_WORLD_SERVER).readiness != KILN_CAPACITY_VALID, "recipes not loaded: no count");
    set(server.recipes + kResource, block(16));
    step(server);
    if (room("content.recipes", KILN_WORLD_SERVER).readiness != KILN_CAPACITY_VALID) check(false, "the recipes are counted once they are there");
    const int before = files;
    for (uint32_t i = 0; i < 50; ++i) {
        add_items(i, i + 1);
        server_pre();  // the clock stands still
    }
    check(files == before, "fifty steps within a second: no report");
    step(server);
    numbers(server, "content.items", 8192, kGameItems, 50);
    check(files == before + 1, "then one");
    add_items(50, 51), server_pre();
    end(server);
    has("content.items", "server", "\"kilnUsed\":51");
}

// A longer list than the game made: the room is the list's, the game's own stays known.
void case_longer() {
    the_game(), limits_on(KILN_SIDE_SERVER);
    start(server, 0x40000);
    step(server);
    const uintptr_t longer = block(0x58);
    game_create(longer, kAllocator, 16384);
    for (const auto& [id, info] : game_items) insert(longer, id, info);
    std::memcpy(reinterpret_cast<void*>(server.item_map()), reinterpret_cast<void*>(longer), 0x58);
    add_items(0, 9);
    step(server);
    numbers(server, "content.items", 16384, kGameItems, 9);
    has("content.items", "server", "\"stockCapacity\":8192");
    has("content.items", "server", "\"expanded\":true");
}

void case_no_service() {
    the_game();
    start(server, 0x40000);
    add_items(0, 3);
    step(server);
    end(server);
    check(found(server.item_map(), kItems, 0) == 0 && fake::logged("content.items") == 0, "a core without the service: nothing happens, nothing is logged");
}
}  // namespace

int main() {
    const Case cases[] = {
        {"a dedicated server's world", &case_server},
        {"a world without mods", &case_no_mods},
        {"hosting", &case_both_worlds},
        {"when a count goes out", &case_when},
        {"a list that has grown", &case_longer},
        {"no limits service", &case_no_service},
    };
    return run_cases(cases, "id-counts-test");
}
