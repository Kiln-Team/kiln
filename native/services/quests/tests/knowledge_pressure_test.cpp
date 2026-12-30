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

void test_thresholds_and_krmfp6_silence() {
    Tracker t;
    Level lvl = Level::Ok;

    // Clean lab world (566 / 6,050) and real player log KR-MFP6 (1,211 / 6,050 live world entries despite
    // 5,950 / 11,077 static definitions): ZERO warnings!
    check(!t.should_warn_world(566, &lvl), "clean lab 566 live world entries stays silent");
    check(!t.should_warn_world(1211, &lvl), "KR-MFP6 1,211 live world entries stays silent");
    check(!t.should_warn_world(kWorldWarnThreshold - 1, &lvl), "5,142 live world entries stays silent");

    // Crossing 85% (5,143 / 6,050) warns ONCE (Near), does not spam while climbing below 6,050.
    check(t.should_warn_world(kWorldWarnThreshold, &lvl) && lvl == Level::Near, "5,143 warns Near");
    check(!t.should_warn_world(kWorldWarnThreshold, &lvl), "5,143 does not repeat");
    check(!t.should_warn_world(5800, &lvl), "5,800 does not repeat Near");
    check(!t.should_warn_world(kWorldReserved - 1, &lvl), "6,049 does not repeat Near");

    // Reaching full capacity (6,050 / 6,050) escalates ONCE (Full), then stays quiet.
    check(t.should_warn_world(kWorldReserved, &lvl) && lvl == Level::Full, "6,050 escalates to Full");
    check(!t.should_warn_world(kWorldReserved, &lvl), "6,050 does not repeat");
    check(!t.should_warn_world(6100, &lvl), "6,100 does not repeat Full");

    // Player thresholds (85% = 9,350; 100% = 11,000), tracked per slot independently.
    check(!t.should_warn_player(0, 2500, &lvl), "2,500 live player entries stays silent");
    check(!t.should_warn_player(0, kPlayerWarnThreshold - 1, &lvl), "9,349 live player entries stays silent");
    check(t.should_warn_player(0, kPlayerWarnThreshold, &lvl) && lvl == Level::Near, "9,350 warns Near for slot 1");
    check(!t.should_warn_player(0, 10500, &lvl), "10,500 does not repeat Near");
    check(t.should_warn_player(1, kPlayerWarnThreshold, &lvl) && lvl == Level::Near, "slot 2 tracked independently");
    check(t.should_warn_player(0, kPlayerReserved, &lvl) && lvl == Level::Full, "11,000 escalates to Full");
    check(!t.should_warn_player(0, kPlayerReserved, &lvl), "11,000 does not repeat Full");

    // Player leaves slot 1 -> slot resets so next player in slot 1 is warned cleanly if near cap.
    t.note_player_gone(0);
    check(t.should_warn_player(0, kPlayerWarnThreshold, &lvl) && lvl == Level::Near,
          "after player leaves slot 1, new player near threshold warns again");

    // World reset clears world + all player slots.
    t.reset();
    check(t.should_warn_world(kWorldWarnThreshold, &lvl) && lvl == Level::Near,
          "new world warns cleanly after reset");
    check(t.should_warn_player(1, kPlayerWarnThreshold, &lvl) && lvl == Level::Near,
          "slot 2 warns cleanly after world reset");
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
    check(wmsg.find("live world knowledge map is near capacity: 5290 / 6050 entries (87%)") != std::string::npos,
          "world warning carries live count, cap, percent");
    check(wmsg.find("mod-top (420), mod-second (180), mod-third (90), mod-fourth (50), mod-fifth (30), and 2 more") !=
              std::string::npos,
          "world warning lists top 5 mods and omitted count");
    check(wmsg.find("(game/other: 4500)") != std::string::npos, "world warning reports game/other count");

    const std::string pmsg = format_warning(false, 2, 11000, kPlayerReserved, Level::Full, a);
    check(pmsg.find("live player knowledge map (slot 2) reached capacity: 11000 / 11000 entries (100%)") !=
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
    check(vmsg.find("no mod entries active (game/other: 3)") != std::string::npos, "zero mod entries formatted cleanly");
}

void test_no_static_definition_warning_and_owner_capture() {
    // Reproduce KR-MFP6 / trimmed-pack static definition counts (> 6,050 world and > 11,000 player static defs!):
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
    std::unordered_map<uint32_t, std::string> owners;
    for (const auto& [id, owner] : res.knowledge_owners) owners.emplace(id, owner);

    const uint32_t flag_one_id = derive_id("pack-core", "know", "flag_one");
    const uint32_t flag_two_id = derive_id("pack-core", "know", "flag_two");
    check(owners[flag_one_id] == "pack-core" && owners[flag_two_id] == "pack-core",
          "explicit mod knowledge attributed to pack-core");
    check(owners[0x00cc0001u] == "pack-core" && owners[0x00cc0002u] == "pack-core",
          "auto recipe knowledge attributed to pack-core");
    check(owners[0x00dd0001u] == "pack-extra", "auto item knowledge attributed to pack-extra");
    check(!owners.contains(0x00100000u) && !owners.contains(0x00200000u),
          "vanilla static knowledge IDs are never attributed to a mod");
    for (const auto& [id, owner] : owners) {
        (void)id;
        check(owner != "pack-broken", "refused mod contributes no knowledge owners");
    }
}

}  // namespace

int main() {
    quest_fixture::use();
    test_thresholds_and_krmfp6_silence();
    test_attribution_and_formatting();
    test_no_static_definition_warning_and_owner_capture();
    std::printf("knowledge_pressure_test: %d checks passed\n", g_checks);
    return 0;
}
