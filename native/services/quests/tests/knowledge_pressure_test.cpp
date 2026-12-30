// SPDX-License-Identifier: MIT
// Host unit tests for live-count knowledge pressure warnings (knowledge_pressure.h) and removal of the static-definition
// warning in questpack.cpp / bootpack.cpp, plus exact per-mod knowledge owner attribution.
#include "../bootpack.h"
#include "../knowledge_pressure.h"
#include "../questpack.h"
#include "quest_layout_fixture.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

using namespace kiln::knowledge_pressure;
using namespace kiln::qb;

int g_checks = 0;

void check(bool ok, const char* msg) {
    ++g_checks;
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        std::exit(1);
    }
}

void put32(Bytes& b, size_t at, uint32_t v) { std::memcpy(b.data() + at, &v, 4); }
void array(Bytes& b, size_t field, size_t bytes, uint32_t count) {
    const size_t at = (b.size() + 7) & ~size_t(7);
    b.resize(at + bytes, 0);
    put32(b, field, static_cast<uint32_t>(static_cast<int32_t>(at - field)));
    put32(b, field + 4, count);
}

// Synthetic GameKnowledgeResource (72 B header, 12 B world objects, 24 B player objects).
Bytes knowledge_of(uint32_t world_n, uint32_t player_n) {
    Bytes b(72, 0);
    // worldKnowledge at +0: buckets (1 bucket spanning all), keys (u32), values (12 B each)
    array(b, 0, 8, 1);
    put32(b, b.size() - 8, 0);
    put32(b, b.size() - 4, world_n);
    array(b, 8, size_t{4} * world_n, world_n);
    for (uint32_t i = 0; i < world_n; ++i) put32(b, b.size() - size_t{4} * (world_n - i), 0x00100000u + i);
    array(b, 16, size_t{12} * world_n, world_n);
    for (uint32_t i = 0; i < world_n; ++i) {
        const size_t at = b.size() - size_t{12} * (world_n - i);
        put32(b, at, 0x00100000u + i);
    }

    // playerKnowledge at +24: buckets (1 bucket spanning all), keys (u32), values (24 B each)
    array(b, 24, 8, 1);
    put32(b, b.size() - 8, 0);
    put32(b, b.size() - 4, player_n);
    array(b, 32, size_t{4} * player_n, player_n);
    for (uint32_t i = 0; i < player_n; ++i) put32(b, b.size() - size_t{4} * (player_n - i), 0x00200000u + i);
    array(b, 40, size_t{24} * player_n, player_n);
    for (uint32_t i = 0; i < player_n; ++i) {
        const size_t at = b.size() - size_t{24} * (player_n - i);
        put32(b, at, 0x00200000u + i);
    }
    return b;
}

void test_thresholds() {
    Tracker t;
    static_assert(kWorldReserved == kReservedWorld && kPlayerReserved == kReservedPlayer);
    static_assert(kWorldWarnThreshold == 5143 && kPlayerWarnThreshold == 9350);
    for (uint32_t n : {566u, 1211u, 3737u, 5142u})
        check(t.next(n, 9349) == Level::Ok, "below both thresholds stays quiet");
    check(t.next(5143, 9349) == Level::Near, "first near world");
    check(t.next(5800, 9350) == Level::Ok, "second map reaching near does not repeat");
    check(t.next(0, 0) == Level::Ok && t.next(5143, 10500) == Level::Ok, "dip and rejoin do not re-arm");
    check(t.next(6049, 11000) == Level::Full, "full player escalates once");
    check(t.next(6050, 0) == Level::Ok && t.next(6100, 11000) == Level::Ok, "full is final");
    t.reset();
    check(t.next(0, 9350) == Level::Near && t.next(6050, 0) == Level::Full, "new world, opposite order");
    t.reset();
    check(t.next(6050, 9350) == Level::Full && t.next(5143, 0) == Level::Ok,
          "simultaneous levels produce only the highest, with no later downgrade");
}

void test_attribution_and_formatting() {
    std::unordered_map<uint32_t, std::string> owners;
    std::vector<uint32_t> live;

    // 7 mods with distinct & tied counts + 4,500 base-game entries
    auto add_mod = [&](const char* mod, uint32_t base_id, uint32_t n) {
        for (uint32_t i = 0; i < n; ++i) {
            owners[base_id + i] = mod;
            live.push_back(base_id + i);
        }
    };
    add_mod("mod-small-b", 0x10000, 10);
    add_mod("mod-small-a", 0x20000, 10);
    add_mod("mod-top", 0x30000, 420);
    add_mod("mod-second", 0x40000, 180);
    add_mod("mod-third", 0x50000, 90);
    add_mod("mod-fourth", 0x60000, 50);
    add_mod("mod-fifth", 0x70000, 30);
    for (uint32_t i = 0; i < 4500; ++i) live.push_back(0x800000 + i);

    const Attribution a = attribute_live_ids(live, owners);
    check(a.mod_total == 790 && a.other_total == 4500 && a.omitted_mods == 2, "attribution totals and omitted count");
    check(a.top.size() == 5, "capped to top 5 mods");
    check(a.top[0].mod == "mod-top" && a.top[0].count == 420, "top 1");
    check(a.top[1].mod == "mod-second" && a.top[1].count == 180, "top 2");
    check(a.top[2].mod == "mod-third" && a.top[2].count == 90, "top 3");
    check(a.top[3].mod == "mod-fourth" && a.top[3].count == 50, "top 4");
    check(a.top[4].mod == "mod-fifth" && a.top[4].count == 30, "top 5");

    const std::string wmsg = format_warning(true, 0, 5290, kWorldReserved, Level::Near, a);
    check(wmsg.find("live world knowledge map is near capacity at 5290 / 6050 entries (87%)") != std::string::npos,
          "world warning carries live count, cap, percent");
    check(wmsg.find("mod-top (420), mod-second (180), mod-third (90), mod-fourth (50), mod-fifth (30), and 2 more") !=
              std::string::npos,
          "world warning lists top 5 mods and omitted count");
    check(wmsg.find("(unattributed 4500)") != std::string::npos, "world warning reports unattributed count");

    const std::string pmsg = format_warning(false, 2, 11000, kPlayerReserved, Level::Full, a);
    check(pmsg.find("live player knowledge map (slot 2) reached capacity at 11000 / 11000 entries (100%)") !=
              std::string::npos,
          "player warning uses slot index (never player name) and Full text");

    // Tie-breaking is deterministic (alphabetical by mod id)
    std::vector<uint32_t> tie_ids = {0x10000, 0x20000};
    const Attribution tie = attribute_live_ids(tie_ids, owners);
    check(tie.top.size() == 2 && tie.top[0].mod == "mod-small-a" && tie.top[1].mod == "mod-small-b",
          "equal counts sort alphabetically");

    // Zero mod entries active
    const Attribution vanilla = attribute_live_ids({1, 2, 3}, owners);
    const std::string vmsg = format_warning(true, 0, 5200, kWorldReserved, Level::Near, vanilla);
    check(vmsg.find("Entries without a known mod (3)") != std::string::npos, "unmatched IDs do not imply absence of mods");
}

void test_no_static_definition_warning_and_owner_capture() {
    // Synthetic static definition counts (> 6,050 world and > 11,000 player static defs!):
    // compile_pack and bootpack::build MUST produce ZERO static-definition warning and MUST never refuse!
    Bytes base = knowledge_of(6055, 11080);
    Guid gk{};
    parse_guid(kGuidKnowledge, &gk);

    GameData game;
    game.read = [&](const Guid& g, uint32_t type, const uint8_t** data, size_t* len) {
        if (type == kTypeKnowledge && g == gk) {
            *data = base.data();
            *len = base.size();
            return true;
        }
        return false;
    };

    ModInput mod_a;
    mod_a.id = "pack-core";
    mod_a.documents.push_back(ojson{{"knowledge",
                                     {{"flag_one", {{"type", "bool"}, {"scope", "both"}}},
                                      {"flag_two", {{"type", "bool"}, {"scope", "world"}}}}}});
    mod_a.files.push_back("quests/core.json");
    mod_a.recipes = {0x00cc0001u, 0x00cc0002u};

    ModInput mod_b;
    mod_b.id = "pack-extra";
    mod_b.items = {0x00dd0001u};

    // 1. One-pass compile_pack with > 6,050 world and > 11,000 player definitions: ZERO warning!
    const PackOut one_pass = compile_pack({mod_a, mod_b}, game, true);
    check(one_pass.ok && one_pass.errors.empty(), "high static definition counts build cleanly without refusal");
    for (const std::string& w : one_pass.warnings) {
        check(w.find("reserves its knowledge maps") == std::string::npos &&
                  w.find("untested beyond") == std::string::npos,
              "no static-definition reservation warning emitted");
    }
    uint32_t cw = 0, cp = 0;
    check(knowledge_counts(one_pass.res_knowledge.data(), one_pass.res_knowledge.size(), &cw, &cp) &&
              cw == 6057u && cp == 11084u,
          "rebuilt static tables hold > 6,050 world and > 11,000 player definitions without warning");

    // 2. Per-mod bootpack::build populates exact knowledge_owners for explicit + auto knowledge and skips refused mods!
    std::map<uint32_t, Bytes> store;
    store[kTypeKnowledge] = base;
    bootpack::Backend backend;
    backend.game.read = [&](const Guid& g, uint32_t type, const uint8_t** data, size_t* len) {
        if (type == kTypeKnowledge && g == gk) {
            *data = store[kTypeKnowledge].data();
            *len = store[kTypeKnowledge].size();
            return true;
        }
        return false;
    };
    bootpack::Owner next_owner = 1;
    backend.owner = [&](const std::string&) { return next_owner++; };
    backend.begin = [](bootpack::Owner, const std::string&, std::string*) { return true; };
    backend.put = [&](bootpack::Owner, const bootpack::Resource& r, std::string*) {
        if (r.type == kTypeKnowledge && r.bytes) store[kTypeKnowledge] = *r.bytes;
        return true;
    };
    backend.define = [](bootpack::Owner, bool, const std::string&, std::string*) { return true; };
    backend.text = [](bootpack::Owner, const TextOut&, std::string*) { return true; };
    backend.finish = [](bootpack::Owner, std::string*) { return true; };
    backend.rollback = [](bootpack::Owner, std::string*) { return true; };

    ModInput broken;
    broken.id = "pack-broken";
    broken.documents.push_back(ojson{{"knowledge", {{"bad", {{"type", "nonsense"}}}}}});
    broken.files.push_back("quests/broken.json");

    const bootpack::Result res = bootpack::build({mod_a, mod_b, broken}, backend);
    check(!res.stopped, "bootpack does not stop on high static counts or one broken mod");
    for (const std::string& w : res.warnings) {
        check(w.find("reserves its knowledge maps") == std::string::npos &&
                  w.find("untested beyond") == std::string::npos,
              "bootpack emits no static-definition reservation warning");
    }
    const auto& world = res.knowledge_owners.world;
    const auto& player = res.knowledge_owners.player;
    const uint32_t both = derive_id("pack-core", "know", "flag_one");
    const uint32_t world_only = derive_id("pack-core", "know", "flag_two");
    check(world.at(both) == "pack-core" && player.at(both) == "pack-core", "both scopes attributed");
    check(world.at(world_only) == "pack-core" && !player.contains(world_only), "world-only ID never blames a player");
    check(player.at(0x00cc0001u) == "pack-core" && player.at(0x00cc0002u) == "pack-core" &&
              player.at(0x00dd0001u) == "pack-extra", "auto IDs use the original mod");
    check(world.size() == 2 && player.size() == 4, "no game, wrong-scope or refused IDs");
    Owners unknown;
    unknown.add(12, "unqualified", true, true);
    check(unknown.world.empty() && unknown.player.empty(), "no guess for unnamed entries");
}

}  // namespace

int main() {
    quest_fixture::use();
    test_thresholds();
    test_attribution_and_formatting();
    test_no_static_definition_warning_and_owner_capture();
    std::printf("knowledge_pressure_test: %d checks passed\n", g_checks);
    return 0;
}
