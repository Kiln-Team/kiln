// SPDX-License-Identifier: MIT
// gate: binder definitions (paired sizing and code patching of workshop recipe lists, client UI unlocked recipe lists, and workshop map; writes via kiln::limits_util::PatchGroup)
// gate: raw-function workshop list, UI list, and map-init instruction immediate sites (read/patched via PatchGroup; never invoked as functions here)
#include "recipe_room.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <set>
#include <unordered_map>

namespace kc::recipe_room {
namespace {

using namespace kiln::limits_util;
namespace rl = kiln::recipe_list;

bool matches_bytes(Code& code, uintptr_t at, std::initializer_list<uint8_t> expected) {
    uint8_t buf[16]{};
    return expected.size() <= sizeof buf && code.read_bytes(at, buf, expected.size()) &&
           std::equal(expected.begin(), expected.end(), buf);
}

bool make_rip_rel32(uintptr_t next_rip, uintptr_t target, int32_t* out_disp) noexcept {
    if (!out_disp) return false;
    const int64_t diff = static_cast<int64_t>(target) - static_cast<int64_t>(next_rip);
    if (diff < INT32_MIN || diff > INT32_MAX) return false;
    *out_disp = static_cast<int32_t>(diff);
    return true;
}

bool check_ws_constants(Code& code, const char** missing) {
    int64_t ws_off = 0, ws_stride = 0, ws_count = 0, ws_max = 0, ws_init = 0;
    if (!code.constant("content/recipes.workshops", &ws_off) || ws_off <= 0) {
        if (missing) *missing = "content/recipes.workshops";
        return false;
    }
    if (!code.constant("content/recipes.ws_stride", &ws_stride) || ws_stride != static_cast<int64_t>(kStockWsStride)) {
        if (missing) *missing = "content/recipes.ws_stride";
        return false;
    }
    if (!code.constant("content/recipes.ws_count", &ws_count) || ws_count != static_cast<int64_t>(kStockWsCount)) {
        if (missing) *missing = "content/recipes.ws_count";
        return false;
    }
    if (!code.constant("content/recipes.ws_max", &ws_max) || ws_max != static_cast<int64_t>(kStockListMax)) {
        if (missing) *missing = "content/recipes.ws_max";
        return false;
    }
    if (!code.constant("content/recipes.ws_init_req", &ws_init) || ws_init != static_cast<int64_t>(kStockMapRequest)) {
        if (missing) *missing = "content/recipes.ws_init_req";
        return false;
    }
    return true;
}

bool check_ui_constants(Code& code, const char** missing) {
    int64_t s = 0, c = 0, f = 0, nw = 0, un = 0, mx = 0, mr = 0;
    if (!code.constant("content/ui.unlocked_stride", &s) || s != static_cast<int64_t>(kStockUiStride)) {
        if (missing) *missing = "content/ui.unlocked_stride";
        return false;
    }
    if (!code.constant("content/ui.unlocked_count", &c) || c != static_cast<int64_t>(kStockUiCount)) {
        if (missing) *missing = "content/ui.unlocked_count";
        return false;
    }
    if (!code.constant("content/ui.unlocked_flag", &f) || f != static_cast<int64_t>(kStockUiFlag)) {
        if (missing) *missing = "content/ui.unlocked_flag";
        return false;
    }
    if (!code.constant("content/ui.unlocked_new", &nw) || nw != static_cast<int64_t>(kStockUiNew)) {
        if (missing) *missing = "content/ui.unlocked_new";
        return false;
    }
    if (!code.constant("content/ui.unlocked_unread", &un) || un != static_cast<int64_t>(kStockUiUnread)) {
        if (missing) *missing = "content/ui.unlocked_unread";
        return false;
    }
    if (!code.constant("content/ui.unlocked_max", &mx) || mx != static_cast<int64_t>(kStockUiMax)) {
        if (missing) *missing = "content/ui.unlocked_max";
        return false;
    }
    if (!code.constant("content/ui.map_init_req", &mr) || mr != static_cast<int64_t>(kStockMapRequest)) {
        if (missing) *missing = "content/ui.map_init_req";
        return false;
    }
    return true;
}

bool check_ui_recipe_map_constants(Code& code, const char** missing) {
    int64_t state_req = 0, seen_req = 0;
    if (!code.constant("content/ui.recipe_state_init_req", &state_req) ||
        state_req != static_cast<int64_t>(kStockUiRecipeMapMax)) {
        if (missing) *missing = "content/ui.recipe_state_init_req";
        return false;
    }
    if (!code.constant("content/ui.recipe_seen_init_req", &seen_req) ||
        seen_req != static_cast<int64_t>(kStockUiRecipeMapMax)) {
        if (missing) *missing = "content/ui.recipe_seen_init_req";
        return false;
    }
    return true;
}

// Appends the client UiPlayDataInit recipe state (+0x23d0 / G38UiPlayData+0x21e0) and recipe unlock-seen
// (+0x2378 / G38UiPlayData+0x2188) growth-enable sites (both or neither).
bool collect_ui_recipe_map_sites(Code& code, std::vector<PatchSite>* out, bool* out_foreign_req,
                                 const char** missing) {
    if (out_foreign_req) *out_foreign_req = false;
    uintptr_t state_site = 0, seen_site = 0;
    if (!code.symbol("content/UiPlayDataInitRecipeStateSite", &state_site) || !state_site) {
        if (missing) *missing = "content/UiPlayDataInitRecipeStateSite";
        return false;
    }
    if (!code.symbol("content/UiPlayDataInitRecipeSeenSite", &seen_site) || !seen_site) {
        if (missing) *missing = "content/UiPlayDataInitRecipeSeenSite";
        return false;
    }
    // kiln-game-value: sigdb content/UiPlayDataInitRecipeStateSite, on all 7 clients
    if (!matches_bytes(code, state_site, {0x48, 0x8B, 0x17, 0x48, 0x8D, 0x8F, 0xD0, 0x23, 0x00, 0x00}) ||
        // kiln-game-value: sigdb content/UiPlayDataInitRecipeStateSite, mov r8d + call
        !matches_bytes(code, state_site + 13, {0x41, 0xB8}) || !matches_bytes(code, state_site + 19, {0xE8})) {
        if (missing) *missing = "content/UiPlayDataInitRecipeStateSite instructions";
        return false;
    }
    // kiln-game-value: sigdb content/UiPlayDataInitRecipeSeenSite, on all 7 clients
    if (!matches_bytes(code, seen_site, {0x48, 0x8B, 0x17, 0x48, 0x8D, 0x8F, 0x78, 0x23, 0x00, 0x00}) ||
        // kiln-game-value: sigdb content/UiPlayDataInitRecipeSeenSite, mov r8d + call
        !matches_bytes(code, seen_site + 13, {0x41, 0xB8}) || !matches_bytes(code, seen_site + 19, {0xE8})) {
        if (missing) *missing = "content/UiPlayDataInitRecipeSeenSite instructions";
        return false;
    }
    // A loader can redirect the call without changing the request or the growth flag.
    auto calls = [&](uintptr_t site, const char* name, uintptr_t& ctor) {
        int32_t rel = 0;
        // kiln-game-value: sigdb UiPlayDataInitRecipeStateSite and RecipeSeenSite rel32, bytes 20..23
        return code.symbol(name, &ctor) && ctor && code.read_bytes(site + 20, &rel, sizeof rel) &&
               site + 24 + static_cast<intptr_t>(rel) == ctor;
    };
    uintptr_t state_ctor = 0, seen_ctor = 0;
    if (!calls(state_site, "content/UiRecipeStateMapCreate", state_ctor) ||
        !calls(seen_site, "content/UiRecipeSeenMapCreate", seen_ctor) ||
        // kiln-game-value: sigdb @content/UiRecipeStateMapCreate.grow on all seven clients
        !matches_bytes(code, state_ctor + 338, {0x45,0x84,0xff,0x74,0x0a,0xd1,0xed,0x89,0x6f,0x50,0x48,0x89,0x37}) ||
        // kiln-game-value: sigdb @content/UiRecipeSeenMapCreate.grow on all seven clients
        !matches_bytes(code, seen_ctor + 342, {0x45,0x84,0xff,0x74,0x0c,0x41,0xd1,0xee,0x44,0x89,0x77,0x50,0x48,0x89,0x37})) {
        if (missing) *missing = "UI recipe map constructors";
        return false;
    }
    uint32_t state_req = 0, seen_req = 0;
    // kiln-game-value: sigdb content/UiPlayDataInitRecipeStateSite, mov r8d imm32 at +15
    if (!code.read_bytes(state_site + 15, &state_req, sizeof state_req) ||
        // kiln-game-value: sigdb content/UiPlayDataInitRecipeSeenSite, mov r8d imm32 at +15
        !code.read_bytes(seen_site + 15, &seen_req, sizeof seen_req)) {
        if (missing) *missing = "ui recipe map init request unreadable";
        return false;
    }
    if (state_req != kStockUiRecipeMapMax || seen_req != kStockUiRecipeMapMax) {
        if (out_foreign_req) *out_foreign_req = true;
    }
    // kiln-game-value: sigdb content/UiPlayDataInitRecipeStateSite, xor r9d,r9d (growth OFF)
    static constexpr uint8_t kXorR9d[3] = {0x45, 0x33, 0xC9};
    // kiln-game-value: sigdb content/UiPlayDataInitRecipeSeenSite, mov r9b, 1 (growth ON)
    static constexpr uint8_t kMovR9b1[3] = {0x41, 0xB1, 0x01};
    out->push_back(PatchSite::bytes("ui recipe state grow on", state_site + 10, kXorR9d, kMovR9b1, 3));
    out->push_back(PatchSite::bytes("ui recipe seen grow on", seen_site + 10, kXorR9d, kMovR9b1, 3));
    return true;
}

// Appends the workshop-map initial request site (mov r8d, 0x40 inside RecipeFinishLoading).
bool collect_ws_map_init_site(Code& code, uint32_t target_req, std::vector<PatchSite>* out, const char** missing) {
    uintptr_t site = 0;
    if (!code.symbol("content/WorkshopMapInitSite", &site) || !site) {
        if (missing) *missing = "content/WorkshopMapInitSite";
        return false;
    }
    // kiln-game-value: kept: RecipeFinishLoading growth=1 (41 B1 01) + mov r8d, imm32 (41 B8) checked on all 13 builds
    if (!matches_bytes(code, site, {0x41, 0xB1, 0x01, 0x4C, 0x89, 0x6C, 0x24, 0x60, 0x41, 0xB8})) {
        if (missing) *missing = "content/WorkshopMapInitSite instructions";
        return false;
    }
    out->push_back(PatchSite::u32("ws map init req", site + 10, kStockMapRequest, target_req));
    return true;
}

// Appends the client UiPlayDataInit Map 1 & Map 2 growth-enable and (optional) initial-request sites.
bool collect_ui_map_init_sites(Code& code, uint32_t target_req, bool raise_req, std::vector<PatchSite>* out,
                               const char** missing) {
    uintptr_t site = 0;
    if (!code.symbol("content/UiPlayDataInitMapsSite", &site) || !site) {
        if (missing) *missing = "content/UiPlayDataInitMapsSite";
        return false;
    }
    // kiln-game-value: kept: UiPlayDataInit Map 1 (+0x2430) and Map 2 (+0x2488) xor r9d,r9d + mov r8d,0x40 on all 7 clients
    if (!matches_bytes(code, site, {0x48, 0x8D, 0x8F, 0x30, 0x24, 0x00, 0x00}) ||
        !matches_bytes(code, site + 10, {0x41, 0xB8}) || !matches_bytes(code, site + 16, {0xE8}) ||
        !matches_bytes(code, site + 21, {0x48, 0x8B, 0x17, 0x48, 0x8D, 0x8F, 0x88, 0x24, 0x00, 0x00}) ||
        !matches_bytes(code, site + 34, {0x41, 0xB8}) || !matches_bytes(code, site + 40, {0xE8})) {
        if (missing) *missing = "content/UiPlayDataInitMapsSite instructions";
        return false;
    }
    static constexpr uint8_t kXorR9d[3] = {0x45, 0x33, 0xC9};  // xor r9d, r9d (growth OFF)
    static constexpr uint8_t kMovR9b1[3] = {0x41, 0xB1, 0x01}; // mov r9b, 1   (growth ON)
    out->push_back(PatchSite::bytes("ui map1 grow on", site + 7, kXorR9d, kMovR9b1, 3));
    if (raise_req) out->push_back(PatchSite::u32("ui map1 init req", site + 12, kStockMapRequest, target_req));
    out->push_back(PatchSite::bytes("ui map2 grow on", site + 31, kXorR9d, kMovR9b1, 3));
    if (raise_req) out->push_back(PatchSite::u32("ui map2 init req", site + 36, kStockMapRequest, target_req));
    return true;
}

// Appends all 18 non-bound workshop-list sites (8 strides + 10 counts) to `out` and places the 1 admitting bound
// (`ws_max`) into `out_bound` so the caller can append all admitting bounds strictly LAST.
bool collect_ws_list_sites(Code& code, const ListLayout& layout, std::vector<PatchSite>* out, PatchSite* out_bound,
                           const char** missing) {
    auto sym = [&](const char* name, uintptr_t* addr) {
        if (!code.symbol(name, addr) || !*addr) {
            if (missing) *missing = name;
            return false;
        }
        return true;
    };
    uintptr_t create_s = 0, lookup_s = 0, lookup_c = 0, ins_s = 0, ins_c = 0;
    uintptr_t mig_s = 0, mig_c0 = 0, mig_c2 = 0, ralloc_s = 0, rehash_s = 0;
    uintptr_t rfl_s = 0, rfl_ic = 0, rfl_mx = 0, rfl_inc = 0;
    if (!sym("content/WorkshopMapCreateStrideSite", &create_s) ||
        !sym("content/WorkshopLookupSpanStrideSite", &lookup_s) ||
        !sym("content/WorkshopLookupSpanCountSite", &lookup_c) ||
        !sym("content/WorkshopMapInsertSlotStrideSite", &ins_s) ||
        !sym("content/WorkshopMapInsertSlotCountSite", &ins_c) ||
        !sym("content/WorkshopMapMigrateStrideSite", &mig_s) ||
        !sym("content/WorkshopMapMigrateCount0Site", &mig_c0) ||
        !sym("content/WorkshopMapMigrateCount2Site", &mig_c2) ||
        !sym("content/WorkshopMapRehashAllocStrideSite", &ralloc_s) ||
        !sym("content/WorkshopMapRehashStrideSite", &rehash_s) ||
        !sym("content/RecipeFinishLoadingStrideSite", &rfl_s) ||
        !sym("content/RecipeFinishLoadingInitCountSite", &rfl_ic) ||
        !sym("content/RecipeFinishLoadingMaxSite", &rfl_mx) ||
        !sym("content/RecipeFinishLoadingIncCountSite", &rfl_inc)) {
        return false;
    }
    // Preflight every opcode prefix before adding its PatchSite.
    // kiln-game-value: kept: instruction opcodes verified identical across all 7 clients and 6 servers
    if (!matches_bytes(code, create_s, {0x48, 0x69, 0xDD}) ||
        !matches_bytes(code, lookup_s, {0x48, 0x69, 0xC8}) ||
        !matches_bytes(code, lookup_c, {0x0F, 0xB7, 0x81}) ||
        !matches_bytes(code, ins_s, {0x4C, 0x69, 0xD2}) ||
        !matches_bytes(code, ins_c, {0x66, 0x41, 0x89, 0x82}) ||
        !matches_bytes(code, mig_s, {0x48, 0x69, 0xF8}) ||
        !matches_bytes(code, mig_s + 7, {0x48, 0x69, 0xDD}) ||
        !matches_bytes(code, mig_c0, {0x66, 0x89, 0x87}) ||
        !matches_bytes(code, mig_c0 + 7, {0x44, 0x0F, 0xB7, 0x83}) ||
        !matches_bytes(code, mig_c2, {0x0F, 0xB7, 0x83}) ||
        !matches_bytes(code, mig_c2 + 7, {0x49, 0x8B, 0xCC, 0x66, 0x89, 0x87}) ||
        !matches_bytes(code, mig_c2 + 17, {0x33, 0xC0, 0x66, 0x89, 0x83}) ||
        !matches_bytes(code, ralloc_s, {0x48, 0x69, 0xEF}) ||
        !matches_bytes(code, rehash_s, {0x4D, 0x69, 0xC7}) ||
        !matches_bytes(code, rehash_s + 7, {0x41, 0xB9, 0x08, 0x00, 0x00, 0x00}) ||
        !matches_bytes(code, rfl_s, {0x49, 0x69, 0xD0}) ||
        !matches_bytes(code, rfl_s + 7, {0x41, 0x83, 0xE2, 0x3F}) ||
        !matches_bytes(code, rfl_ic, {0x66, 0x44, 0x89, 0xBA}) ||
        !matches_bytes(code, rfl_ic + 8, {0xEB, 0x03}) ||
        !matches_bytes(code, rfl_mx, {0x0F, 0xB7, 0x82}) ||
        !matches_bytes(code, rfl_mx + 7, {0xB9}) ||
        !matches_bytes(code, rfl_mx + 12, {0x66, 0x3B, 0xC1}) ||
        !matches_bytes(code, rfl_inc, {0x66, 0xFF, 0x82})) {
        if (missing) *missing = "workshop list instruction opcodes";
        return false;
    }

    const uint32_t st = layout.ws_stride;
    const uint32_t ct = layout.ws_count;
    // All 8 strides and 10 counts first (backing & readers).
    out->push_back(PatchSite::u32("ws create stride", create_s + 3, kStockWsStride, st));
    out->push_back(PatchSite::u32("ws lookup stride", lookup_s + 3, kStockWsStride, st));
    out->push_back(PatchSite::u32("ws lookup count", lookup_c + 3, kStockWsCount, ct));
    out->push_back(PatchSite::u32("ws insert stride", ins_s + 3, kStockWsStride, st));
    out->push_back(PatchSite::u32("ws insert count", ins_c + 4, kStockWsCount, ct));
    out->push_back(PatchSite::u32("ws migrate dst stride", mig_s + 3, kStockWsStride, st));
    out->push_back(PatchSite::u32("ws migrate src stride", mig_s + 10, kStockWsStride, st));
    out->push_back(PatchSite::u32("ws migrate init count", mig_c0 + 3, kStockWsCount, ct));
    out->push_back(PatchSite::u32("ws migrate read count", mig_c0 + 11, kStockWsCount, ct));
    out->push_back(PatchSite::u32("ws migrate copy read count", mig_c2 + 3, kStockWsCount, ct));
    out->push_back(PatchSite::u32("ws migrate copy dst count", mig_c2 + 13, kStockWsCount, ct));
    out->push_back(PatchSite::u32("ws migrate copy zero count", mig_c2 + 22, kStockWsCount, ct));
    out->push_back(PatchSite::u32("ws rehash alloc stride", ralloc_s + 3, kStockWsStride, st));
    out->push_back(PatchSite::u32("ws rehash empty stride", rehash_s + 3, kStockWsStride, st));
    out->push_back(PatchSite::u32("ws rfl stride", rfl_s + 3, kStockWsStride, st));
    out->push_back(PatchSite::u32("ws rfl init count", rfl_ic + 4, kStockWsCount, ct));
    out->push_back(PatchSite::u32("ws rfl read count", rfl_mx + 3, kStockWsCount, ct));
    out->push_back(PatchSite::u32("ws rfl inc count", rfl_inc + 3, kStockWsCount, ct));
    // Admitting bound (written last by caller).
    *out_bound = PatchSite::u32("ws rfl max", rfl_mx + 8, kStockListMax, layout.max_entries);
    return true;
}

// Appends all 60 non-bound client UI list sites (5 hand-list redirects + 14 strides + 41 tails including all 13
// external readers) to `out`, and places `ui_max` into `out_bound` to be appended LAST.
bool collect_ui_list_sites(Code& code, const ListLayout& layout, uintptr_t hand_list_buf, bool build_hand_repl,
                           std::vector<PatchSite>* out, PatchSite* out_bound, const char** missing) {
    auto sym = [&](const char* name, uintptr_t* addr) {
        if (!code.symbol(name, addr) || !*addr) {
            if (missing) *missing = name;
            return false;
        }
        return true;
    };
    uintptr_t hand_rst = 0, hand_lea = 0, m2_s = 0, m1_s = 0, tail_init = 0, uru_mx = 0, uru_inc = 0;
    uintptr_t uru_flg = 0, uru_new = 0, uru_unr = 0, uru_lp_s = 0, uru_lp_c = 0;
    uintptr_t ucreate_s = 0, urehash_s = 0, uralloc_s = 0, umig_s = 0, umig_c0 = 0, umig_tail = 0;
    uintptr_t uins_s = 0, uins_tail = 0, ufind_s = 0, st_m1 = 0, st_m2 = 0, j_flg = 0, j_new_s = 0, j_new_c = 0;
    uintptr_t ext_fc = 0, ext_fn = 0, ext_an0 = 0, ext_ac0 = 0, ext_ac1 = 0, ext_ac2 = 0;
    uintptr_t knowledge0 = 0, knowledge1 = 0;
    uintptr_t ext_an1 = 0, ext_hc0 = 0, ext_hc1 = 0, ext_an2 = 0, ext_an3 = 0;

    if (!sym("content/UruHandResetSite", &hand_rst) || !sym("content/UruHandLeaSite", &hand_lea) ||
        !sym("content/UruMap2StrideSite", &m2_s) || !sym("content/UruMap1StrideSite", &m1_s) ||
        !sym("content/UruTailInitSite", &tail_init) || !sym("content/UruMaxSite", &uru_mx) ||
        !sym("content/UruIncCountSite", &uru_inc) || !sym("content/UruFlagSite", &uru_flg) ||
        !sym("content/UruNewIncSite", &uru_new) || !sym("content/UruUnreadIncSite", &uru_unr) ||
        !sym("content/UruLoopStrideSite", &uru_lp_s) || !sym("content/UruLoopCountSite", &uru_lp_c) ||
        !sym("content/UiUnlockedMapCreateStrideSite", &ucreate_s) ||
        !sym("content/UiUnlockedMapRehashStrideSite", &urehash_s) ||
        !sym("content/UiUnlockedMapRehashAllocStrideSite", &uralloc_s) ||
        !sym("content/UiUnlockedMapMigrateStrideSite", &umig_s) ||
        !sym("content/UiUnlockedMapMigrateCount0Site", &umig_c0) ||
        !sym("content/UiUnlockedMapMigrateTailSite", &umig_tail) ||
        !sym("content/UiUnlockedMapInsertSlotStrideSite", &uins_s) ||
        !sym("content/UiUnlockedMapInsertSlotTailSite", &uins_tail) ||
        !sym("content/UiUnlockedMapFindStrideSite", &ufind_s) ||
        !sym("content/UiStationSelectMap1Site", &st_m1) || !sym("content/UiStationSelectMap2Site", &st_m2) ||
        !sym("content/UiJournalFlagSite", &j_flg) || !sym("content/UiJournalNewStrideSite", &j_new_s) ||
        !sym("content/UiJournalNewCountSite", &j_new_c) ||
        !sym("content/UiExtFindCountSite", &ext_fc) || !sym("content/UiExtFindNewSite", &ext_fn) ||
        !sym("content/UiExtActiveNew0Site", &ext_an0) || !sym("content/UiExtActiveCount0Site", &ext_ac0) ||
        !sym("content/UiExtActiveCount1Site", &ext_ac1) || !sym("content/UiExtActiveCount2Site", &ext_ac2) ||
        !sym("content/UiExtActiveNew1Site", &ext_an1) || !sym("content/UiExtHelperCount0Site", &ext_hc0) ||
        !sym("content/UiExtHelperCount1Site", &ext_hc1) || !sym("content/UiExtActiveNew2Site", &ext_an2) ||
        !sym("content/UiExtKnowledgeCount0Site", &knowledge0) || !sym("content/UiExtKnowledgeCount1Site", &knowledge1) ||
        !sym("content/UiExtActiveNew3Site", &ext_an3)) {
        return false;
    }

    // Preflight opcode prefixes for every UI site (verified across all 7 clients).
    const bool st_m1_ok = matches_bytes(code, st_m1, {0x49, 0x69, 0xC8}) || matches_bytes(code, st_m1, {0x49, 0x69, 0xD0});
    // kiln-game-value: kept: UI instruction prefixes checked on all 7 clients in limits_2_recipes_sigdb_test.py
    if (!st_m1_ok ||
        !matches_bytes(code, hand_rst + 8, {0x48, 0x8D, 0x4D, 0x80}) ||
        !matches_bytes(code, hand_lea + 7, {0xE9}) ||
        !matches_bytes(code, hand_lea + 12, {0x45, 0x85, 0xFF, 0x75, 0x0C}) ||
        !matches_bytes(code, hand_lea + 24, {0xE9}) ||
        !matches_bytes(code, m2_s, {0x48, 0x69, 0xDA}) ||
        !matches_bytes(code, m1_s, {0x48, 0x69, 0xDA}) ||
        !matches_bytes(code, tail_init, {0x4C, 0x89, 0xA3}) ||
        !matches_bytes(code, tail_init + 7, {0x4C, 0x89, 0xA3}) ||
        !matches_bytes(code, tail_init + 14, {0xC6, 0x83}) ||
        !matches_bytes(code, tail_init + 20, {0x00, 0x66, 0x44, 0x89, 0xA3}) ||
        !matches_bytes(code, uru_mx, {0x0F, 0xB7, 0x83}) ||
        !matches_bytes(code, uru_mx + 7, {0xB9}) ||
        !matches_bytes(code, uru_mx + 12, {0x66, 0x3B, 0xC1}) ||
        !matches_bytes(code, uru_inc, {0x66, 0xFF, 0x83}) ||
        !matches_bytes(code, uru_flg, {0x08, 0x83}) ||
        !matches_bytes(code, uru_new, {0x48, 0xFF, 0x83}) ||
        !matches_bytes(code, uru_unr, {0x48, 0xFF, 0x83}) ||
        !matches_bytes(code, uru_lp_s, {0x48, 0x69, 0xD0}) ||
        !matches_bytes(code, uru_lp_s + 16, {0x80, 0xBA}) ||
        !matches_bytes(code, uru_lp_c, {0x66, 0x83, 0xBA}) ||
        !matches_bytes(code, ucreate_s, {0x48, 0x69, 0xDD}) ||
        !matches_bytes(code, urehash_s, {0x4D, 0x69, 0xC7}) ||
        !matches_bytes(code, uralloc_s, {0x48, 0x69, 0xEF}) ||
        !matches_bytes(code, umig_s, {0x48, 0x69, 0xF8}) ||
        !matches_bytes(code, umig_s + 7, {0x48, 0x69, 0xDD}) ||
        !matches_bytes(code, umig_c0, {0x66, 0x89, 0x87}) ||
        !matches_bytes(code, umig_c0 + 7, {0x44, 0x0F, 0xB7, 0x83}) ||
        !matches_bytes(code, umig_tail, {0x0F, 0xB7, 0x83}) ||
        !matches_bytes(code, umig_tail + 10, {0x66, 0x89, 0x87}) ||
        !matches_bytes(code, umig_tail + 19, {0x66, 0x89, 0x83}) ||
        !matches_bytes(code, umig_tail + 26, {0x0F, 0xB6, 0x83}) ||
        !matches_bytes(code, umig_tail + 33, {0x88, 0x87}) ||
        !matches_bytes(code, umig_tail + 39, {0x48, 0x8B, 0x83}) ||
        !matches_bytes(code, umig_tail + 46, {0x48, 0x89, 0x87}) ||
        !matches_bytes(code, umig_tail + 53, {0x48, 0x8B, 0x83}) ||
        !matches_bytes(code, umig_tail + 60, {0x48, 0x89, 0x87}) ||
        !matches_bytes(code, uins_s, {0x49, 0x69, 0xD1}) ||
        !matches_bytes(code, uins_tail, {0x66, 0x89, 0x82}) ||
        !matches_bytes(code, uins_tail + 7, {0x88, 0x82}) ||
        !matches_bytes(code, uins_tail + 13, {0x48, 0x89, 0x82}) ||
        !matches_bytes(code, uins_tail + 20, {0x48, 0x89, 0x82}) ||
        !matches_bytes(code, ufind_s, {0x48, 0x69, 0xC0}) ||
        !matches_bytes(code, st_m2, {0x49, 0x69, 0xC0}) ||
        !matches_bytes(code, j_flg, {0x48, 0x69, 0xCB}) ||
        !matches_bytes(code, j_flg + 7, {0x44, 0x38, 0xA4, 0x01}) ||
        !matches_bytes(code, j_new_s, {0x49, 0x69, 0xD8}) ||
        !matches_bytes(code, j_new_c, {0x4C, 0x39, 0x83}) ||
        !matches_bytes(code, ext_fc, {0x0F, 0xB7, 0xB8}) ||
        !matches_bytes(code, ext_fn, {0x4D, 0x39, 0xBE}) ||
        !matches_bytes(code, ext_an0, {0x4C, 0x39, 0xB0}) ||
        !matches_bytes(code, ext_ac0, {0x66, 0x83, 0xBA}) ||
        !matches_bytes(code, ext_ac1, {0x66, 0x44, 0x39, 0x80}) ||
        !matches_bytes(code, ext_ac2, {0x0F, 0xB7, 0x88}) ||
        !matches_bytes(code, ext_an1, {0x48, 0x83, 0xB8}) ||
        !matches_bytes(code, ext_hc0, {0x66, 0x3B, 0xAA}) ||
        !matches_bytes(code, ext_hc1, {0x0F, 0xB7, 0x86}) ||
        !matches_bytes(code, ext_an2, {0x48, 0x83, 0xB9}) ||
        !matches_bytes(code, knowledge0, {0x66, 0x3B, 0xB2}) ||
        !matches_bytes(code, knowledge1, {0x0F, 0xB7, 0x87}) ||
        !matches_bytes(code, ext_an3, {0x48, 0x83, 0xB9})) {
        if (missing) *missing = "client UI list instruction opcodes";
        return false;
    }

    // 5 inline hand-list redirect sites (exact same instruction lengths as stock).
    // kiln-game-value: sigdb content/UruHandResetSite (stock mov [rdi+0x910/0x918/0x920] verified on all 7 clients)
    static constexpr uint8_t kOrigHandCnt[8] = {0x66, 0x44, 0x89, 0xBF, 0x10, 0x09, 0x00, 0x00};
    // kiln-game-value: sigdb content/UruHandResetSite (stock mov [rdi+0x918] verified on all 7 clients)
    static constexpr uint8_t kOrigHandNew[7] = {0x4C, 0x89, 0xBF, 0x18, 0x09, 0x00, 0x00};
    // kiln-game-value: sigdb content/UruHandResetSite (stock mov [rdi+0x920] verified on all 7 clients)
    static constexpr uint8_t kOrigHandUnr[7] = {0x4C, 0x89, 0xBF, 0x20, 0x09, 0x00, 0x00};
    // kiln-game-value: sigdb content/UruHandLeaSite (stock lea rbx, [rdi+0x110] verified on all 7 clients)
    static constexpr uint8_t kOrigHandLea[7] = {0x48, 0x8D, 0x9F, 0x10, 0x01, 0x00, 0x00};

    // kiln-game-value: not a game value: x86-64 RIP-relative mov/lea encoding emitted by Kiln
    uint8_t repl_cnt[8] = {0x66, 0x44, 0x89, 0x3D, 0, 0, 0, 0};
    // kiln-game-value: not a game value: x86-64 RIP-relative mov encoding emitted by Kiln
    uint8_t repl_new[7] = {0x4C, 0x89, 0x3D, 0, 0, 0, 0};
    // kiln-game-value: not a game value: x86-64 RIP-relative mov encoding emitted by Kiln
    uint8_t repl_unr[7] = {0x4C, 0x89, 0x3D, 0, 0, 0, 0};
    // kiln-game-value: not a game value: x86-64 RIP-relative lea encoding emitted by Kiln
    uint8_t repl_lea0[7] = {0x48, 0x8D, 0x1D, 0, 0, 0, 0};
    // kiln-game-value: not a game value: x86-64 RIP-relative lea encoding emitted by Kiln
    uint8_t repl_lea1[7] = {0x48, 0x8D, 0x1D, 0, 0, 0, 0};

    if (build_hand_repl) {
        if (!hand_list_buf || (hand_list_buf & 7u) != 0) {
            if (missing) *missing = "hand list buffer alignment";
            return false;
        }
        int32_t d_cnt = 0, d_new = 0, d_unr = 0, d_l0 = 0, d_l1 = 0;
        if (!make_rip_rel32(hand_rst + 8, hand_list_buf + layout.ui_count, &d_cnt) ||
            !make_rip_rel32(hand_rst + 19, hand_list_buf + layout.ui_new, &d_new) ||
            !make_rip_rel32(hand_rst + 26, hand_list_buf + layout.ui_unread, &d_unr) ||
            !make_rip_rel32(hand_lea + 7, hand_list_buf, &d_l0) ||
            !make_rip_rel32(hand_lea + 24, hand_list_buf, &d_l1)) {
            if (missing) *missing = "hand list RIP-relative reach";
            return false;
        }
        std::memcpy(repl_cnt + 4, &d_cnt, 4);
        std::memcpy(repl_new + 3, &d_new, 4);
        std::memcpy(repl_unr + 3, &d_unr, 4);
        std::memcpy(repl_lea0 + 3, &d_l0, 4);
        std::memcpy(repl_lea1 + 3, &d_l1, 4);
    } else {
        std::memcpy(repl_cnt, kOrigHandCnt, sizeof repl_cnt);
        std::memcpy(repl_new, kOrigHandNew, sizeof repl_new);
        std::memcpy(repl_unr, kOrigHandUnr, sizeof repl_unr);
        std::memcpy(repl_lea0, kOrigHandLea, sizeof repl_lea0);
        std::memcpy(repl_lea1, kOrigHandLea, sizeof repl_lea1);
    }

    out->push_back(PatchSite::bytes("ui hand reset count", hand_rst, kOrigHandCnt, repl_cnt, 8));
    out->push_back(PatchSite::bytes("ui hand reset new", hand_rst + 12, kOrigHandNew, repl_new, 7));
    out->push_back(PatchSite::bytes("ui hand reset unread", hand_rst + 19, kOrigHandUnr, repl_unr, 7));
    out->push_back(PatchSite::bytes("ui hand lea 0", hand_lea, kOrigHandLea, repl_lea0, 7));
    out->push_back(PatchSite::bytes("ui hand lea 1", hand_lea + 17, kOrigHandLea, repl_lea1, 7));

    // All 14 UI stride sites (0x818 -> ui_stride).
    const uint32_t st = layout.ui_stride;
    const uint32_t ct = layout.ui_count;
    const uint32_t fl = layout.ui_flag;
    const uint32_t nw = layout.ui_new;
    const uint32_t un = layout.ui_unread;

    out->push_back(PatchSite::u32("ui uru map2 stride", m2_s + 3, kStockUiStride, st));
    out->push_back(PatchSite::u32("ui uru map1 stride", m1_s + 3, kStockUiStride, st));
    out->push_back(PatchSite::u32("ui uru loop stride", uru_lp_s + 3, kStockUiStride, st));
    out->push_back(PatchSite::u32("ui map create stride", ucreate_s + 3, kStockUiStride, st));
    out->push_back(PatchSite::u32("ui map rehash stride", urehash_s + 3, kStockUiStride, st));
    out->push_back(PatchSite::u32("ui map rehash alloc stride", uralloc_s + 3, kStockUiStride, st));
    out->push_back(PatchSite::u32("ui map migrate dst stride", umig_s + 3, kStockUiStride, st));
    out->push_back(PatchSite::u32("ui map migrate src stride", umig_s + 10, kStockUiStride, st));
    out->push_back(PatchSite::u32("ui map insert stride", uins_s + 3, kStockUiStride, st));
    out->push_back(PatchSite::u32("ui map find stride", ufind_s + 3, kStockUiStride, st));
    out->push_back(PatchSite::u32("ui station map1 stride", st_m1 + 3, kStockUiStride, st));
    out->push_back(PatchSite::u32("ui station map2 stride", st_m2 + 3, kStockUiStride, st));
    out->push_back(PatchSite::u32("ui journal flag stride", j_flg + 3, kStockUiStride, st));
    out->push_back(PatchSite::u32("ui journal new stride", j_new_s + 3, kStockUiStride, st));

    // All 41 UI tail sites (+0x800, +0x804, +0x808, +0x810).
    // UnlockedRecipeUpdate (11 sites)
    out->push_back(PatchSite::u32("ui uru init unread", tail_init + 3, kStockUiUnread, un));
    out->push_back(PatchSite::u32("ui uru init new", tail_init + 10, kStockUiNew, nw));
    out->push_back(PatchSite::u32("ui uru init flag", tail_init + 16, kStockUiFlag, fl));
    out->push_back(PatchSite::u32("ui uru init count", tail_init + 25, kStockUiCount, ct));
    out->push_back(PatchSite::u32("ui uru read count", uru_mx + 3, kStockUiCount, ct));
    out->push_back(PatchSite::u32("ui uru inc count", uru_inc + 3, kStockUiCount, ct));
    out->push_back(PatchSite::u32("ui uru or flag", uru_flg + 2, kStockUiFlag, fl));
    out->push_back(PatchSite::u32("ui uru inc new", uru_new + 3, kStockUiNew, nw));
    out->push_back(PatchSite::u32("ui uru inc unread", uru_unr + 3, kStockUiUnread, un));
    out->push_back(PatchSite::u32("ui uru loop flag", uru_lp_s + 18, kStockUiFlag, fl));
    out->push_back(PatchSite::u32("ui uru loop count", uru_lp_c + 3, kStockUiCount, ct));
    // UiUnlockedMapInsertSlot (4 sites)
    out->push_back(PatchSite::u32("ui insert count", uins_tail + 3, kStockUiCount, ct));
    out->push_back(PatchSite::u32("ui insert flag", uins_tail + 9, kStockUiFlag, fl));
    out->push_back(PatchSite::u32("ui insert new", uins_tail + 16, kStockUiNew, nw));
    out->push_back(PatchSite::u32("ui insert unread", uins_tail + 23, kStockUiUnread, un));
    // UiUnlockedMapMigrate (11 sites)
    out->push_back(PatchSite::u32("ui migrate init count", umig_c0 + 3, kStockUiCount, ct));
    out->push_back(PatchSite::u32("ui migrate read count", umig_c0 + 11, kStockUiCount, ct));
    out->push_back(PatchSite::u32("ui migrate copy read count", umig_tail + 3, kStockUiCount, ct));
    out->push_back(PatchSite::u32("ui migrate copy dst count", umig_tail + 13, kStockUiCount, ct));
    out->push_back(PatchSite::u32("ui migrate copy zero count", umig_tail + 22, kStockUiCount, ct));
    out->push_back(PatchSite::u32("ui migrate copy read flag", umig_tail + 29, kStockUiFlag, fl));
    out->push_back(PatchSite::u32("ui migrate copy dst flag", umig_tail + 35, kStockUiFlag, fl));
    out->push_back(PatchSite::u32("ui migrate copy read new", umig_tail + 42, kStockUiNew, nw));
    out->push_back(PatchSite::u32("ui migrate copy dst new", umig_tail + 49, kStockUiNew, nw));
    out->push_back(PatchSite::u32("ui migrate copy read unread", umig_tail + 56, kStockUiUnread, un));
    out->push_back(PatchSite::u32("ui migrate copy dst unread", umig_tail + 63, kStockUiUnread, un));
    // Journal checks (2 sites)
    out->push_back(PatchSite::u32("ui journal flag", j_flg + 11, kStockUiFlag, fl));
    out->push_back(PatchSite::u32("ui journal new", j_new_c + 3, kStockUiNew, nw));
    // External readers (13 sites)
    out->push_back(PatchSite::u32("ui ext find count", ext_fc + 3, kStockUiCount, ct));
    out->push_back(PatchSite::u32("ui ext find new", ext_fn + 3, kStockUiNew, nw));
    out->push_back(PatchSite::u32("ui ext active new 0", ext_an0 + 3, kStockUiNew, nw));
    out->push_back(PatchSite::u32("ui ext active count 0", ext_ac0 + 3, kStockUiCount, ct));
    out->push_back(PatchSite::u32("ui ext active count 1", ext_ac1 + 4, kStockUiCount, ct));
    out->push_back(PatchSite::u32("ui ext active count 2", ext_ac2 + 3, kStockUiCount, ct));
    out->push_back(PatchSite::u32("ui ext active new 1", ext_an1 + 3, kStockUiNew, nw));
    out->push_back(PatchSite::u32("ui ext helper count 0", ext_hc0 + 3, kStockUiCount, ct));
    out->push_back(PatchSite::u32("ui ext helper count 1", ext_hc1 + 3, kStockUiCount, ct));
    out->push_back(PatchSite::u32("ui ext active new 2", ext_an2 + 3, kStockUiNew, nw));
    out->push_back(PatchSite::u32("ui ext active new 3", ext_an3 + 3, kStockUiNew, nw));

    out->push_back(PatchSite::u32("ui knowledge first count", knowledge0 + 3, kStockUiCount, ct));
    out->push_back(PatchSite::u32("ui knowledge loop count", knowledge1 + 3, kStockUiCount, ct));

    // Admitting UI bound (written LAST by caller).
    *out_bound = PatchSite::u32("ui uru max", uru_mx + 8, kStockUiMax, layout.max_entries);
    return true;
}

bool read_map_header(WorkshopMapIo& io, uintptr_t map_addr, MapHeader* out) {
    if (!map_addr || !out || !io.read(map_addr, out, sizeof *out)) return false;
    return out->capacity != 0 && is_power_of_two(out->capacity) && out->capacity <= kMaxMapBuckets &&
           out->bits != 0 && out->keys != 0 && out->values != 0 && out->count <= out->capacity;
}

int popcount64(uint64_t x) noexcept {
    int n = 0;
    while (x) {
        x &= (x - 1);
        ++n;
    }
    return n;
}

}  // namespace

bool ListLayout::valid() const noexcept {
    if (max_entries < kStockListMax || max_entries > kMaxListEntries || (max_entries & 1u) != 0) return false;
    if (ws_count != max_entries * 8u || ws_stride != ws_count + 8u) return false;
    if (ui_count != max_entries * 4u || (ui_count & 7u) != 0) return false;
    if (ui_flag != ui_count + 4u || ui_new != ui_count + 8u || ui_unread != ui_count + 16u ||
        ui_stride != ui_count + 24u)
        return false;
    return rl::fits(ws_sizes()) && ws_stride <= static_cast<uint32_t>(INT32_MAX) &&
           ui_stride <= static_cast<uint32_t>(INT32_MAX);
}

bool derive_layout(uint32_t n, ListLayout* out) noexcept {
    if (!out || n < kStockListMax || n > kMaxListEntries || (n & 1u) != 0) return false;
    uint64_t ws_c = 0, ws_s = 0, ui_c = 0, ui_s = 0;
    if (!checked_mul(n, 8u, &ws_c) || !checked_add(ws_c, 8u, &ws_s) ||
        !checked_mul(n, 4u, &ui_c) || !checked_add(ui_c, 24u, &ui_s))
        return false;
    if (ws_s > static_cast<uint64_t>(rl::kLongestList) || ws_s > static_cast<uint64_t>(INT32_MAX) ||
        ui_s > static_cast<uint64_t>(INT32_MAX))
        return false;
    ListLayout l{};
    l.max_entries = n;
    l.ws_count = static_cast<uint32_t>(ws_c);
    l.ws_stride = static_cast<uint32_t>(ws_s);
    l.ui_count = static_cast<uint32_t>(ui_c);
    l.ui_flag = static_cast<uint32_t>(ui_c + 4u);
    l.ui_new = static_cast<uint32_t>(ui_c + 8u);
    l.ui_unread = static_cast<uint32_t>(ui_c + 16u);
    l.ui_stride = static_cast<uint32_t>(ui_s);
    if (!l.valid()) return false;
    *out = l;
    return true;
}

const char* ui_family_name(UiFamily f) noexcept {
    switch (f) {
        case UiFamily::Hand: return "hand";
        case UiFamily::Journal: return "journal";
        case UiFamily::Station: return "station";
        default: return "unknown";
    }
}

CensusSummary compute_census(const std::vector<RecipeEntry>& recipes,
                             const std::vector<WorkshopInfo>& known_workshops,
                             bool is_client) {
    CensusSummary out{};
    // Workshop lookup matching WorkshopRegistry (ignoreInJournalUi determines Map 1 vs Map 2).
    std::unordered_map<uint32_t, bool> ws_ignore;
    ws_ignore.reserve(known_workshops.size());
    for (const WorkshopInfo& w : known_workshops) {
        if (w.workshop_id != 0) ws_ignore.try_emplace(w.workshop_id, w.ignore_in_journal_ui);
    }

    std::set<uint32_t> seen_recipe_ids;
    std::set<uint32_t> seen_game_ws;
    std::set<uint32_t> seen_all_ws;
    std::set<uint32_t> seen_journal_ws;
    std::set<uint32_t> seen_station_ws;

    for (const RecipeEntry& r : recipes) {
        if (seen_recipe_ids.insert(r.recipe_id).second) {
            if (r.from_game) {
                ++out.game_recipe_ids;
            } else {
                ++out.mod_recipe_ids;
                if (!r.mod.empty()) ++out.recipe_contributors[r.mod];
            }
        } else {
            ++out.duplicate_recipe_appends;
        }
        // Row 9: RecipeFinishLoading appends every RecipeInfo* to workshops_map[workshop_id]
        // (including workshop 0 and duplicate recipe IDs!).
        if (!r.hidden_in_workshop) {
            ListCount& lc = out.workshops[r.workshop_id];
            if (r.from_game) {
                ++lc.game;
                if (seen_game_ws.insert(r.workshop_id).second && seen_all_ws.insert(r.workshop_id).second) {
                    ++out.game_workshops;
                }
            } else {
                ++lc.mod;
                if (!r.mod.empty()) ++lc.contributors[r.mod];
                if (seen_all_ws.insert(r.workshop_id).second) {
                    ++out.mod_workshops;
                    if (!r.mod.empty()) ++out.workshop_contributors[r.mod];
                }
            }
        }
        // Row 10: Client UnlockedRecipeUpdate routes every eligible RecipeInfo in RecipeAll:
        //  - wid == 0 -> Hand list (regardless of WorkshopRegistry)
        //  - wid != 0 -> skipped if not in WorkshopRegistry; else ignoreInJournalUi ? Station (Map 2) : Journal (Map 1)
        if (is_client && !r.hidden_in_ui) {
            bool routed = false;
            UiListKey key{};
            if (r.workshop_id == 0) {
                key = {UiFamily::Hand, 0};
                routed = true;
            } else if (const auto it = ws_ignore.find(r.workshop_id); it != ws_ignore.end()) {
                key = {it->second ? UiFamily::Station : UiFamily::Journal, r.workshop_id};
                routed = true;
                if (it->second) seen_station_ws.insert(r.workshop_id);
                else seen_journal_ws.insert(r.workshop_id);
            }
            if (routed) {
                ListCount& uc = out.ui_lists[key];
                if (r.from_game) ++uc.game;
                else {
                    ++uc.mod;
                    if (!r.mod.empty()) ++uc.contributors[r.mod];
                }
            }
        }
    }

    // Also include declared workshops that have no recipes yet if a mod registered them into WorkshopRegistry/map.
    for (const WorkshopInfo& w : known_workshops) {
        if (!w.from_game && w.workshop_id != 0 && seen_all_ws.insert(w.workshop_id).second) {
            ++out.mod_workshops;
            if (!w.mod.empty()) ++out.workshop_contributors[w.mod];
        }
    }

    out.unique_recipe_ids = seen_recipe_ids.size();
    out.ui_journal_workshops = seen_journal_ws.size();
    out.ui_station_workshops = seen_station_ws.size();

    for (const auto& [wid, lc] : out.workshops) {
        if (lc.total() > out.max_workshop_recipes) {
            out.max_workshop_recipes = lc.total();
            out.max_workshop_id = wid;
        }
    }
    for (const auto& [uk, lc] : out.ui_lists) {
        if (lc.total() > out.max_ui_recipes) {
            out.max_ui_recipes = lc.total();
            out.max_ui_key = uk;
        }
    }
    out.worst_list_demand = std::max(out.max_workshop_recipes, is_client ? out.max_ui_recipes : uint64_t{0});
    return out;
}

PlanResult compute_plan(const PlanInput& in) {
    PlanResult r{};
    r.layout = ListLayout{};
    r.map_request = kStockMapRequest;
    r.map_buckets = kStockMapBuckets;
    r.map_admissible = kStockMapRequest;
    r.admitted_list_max = kStockListMax;

    // Never refuse what ran before when clean archive counts cannot be read: warn and keep stock.
    if (!in.archive_known) {
        r.status = PlanStatus::UnknownArchive;
        r.reason = "clean game recipe archive could not be counted; keeping stock recipe limits";
        return r;
    }

    const uint64_t list_demand = in.census.worst_list_demand;
    const uint64_t ws_demand = in.census.total_workshops();
    const uint64_t ui_map_demand = in.is_client ? in.census.max_ui_map_workshops() : 0;
    const uint64_t map_demand = std::max(ws_demand, ui_map_demand);
    const uint64_t recipe_demand = in.census.unique_recipe_ids;

    const bool need_list_grow = list_demand > kStockListMax;
    const bool need_map_grow = map_demand > kStockMapRequest;
    const bool need_recipe_maps_grow = in.is_client && recipe_demand > kStockUiRecipeMapMax;

    // Foreign loader detection: never overwrite another mod's code edits!
    if (in.foreign_ws || (in.is_client && (in.foreign_ui || in.foreign_ui_recipe_maps))) {
        r.status = PlanStatus::Foreign;
        if (in.foreign_ws && rl::fits(in.foreign_ws_sizes) && in.foreign_ws_sizes.max > kStockListMax) {
            if (!in.is_client || in.foreign_ui_verified) {
                r.admitted_list_max = static_cast<uint32_t>(in.foreign_ws_sizes.max);
                r.reason = "workshop list loader was already modified by another loader; keeping foreign layout without rewriting";
            } else {
                r.admitted_list_max = kStockListMax;
                r.reason = "workshop list loader was modified by another loader without verified client UI list expansion; keeping client admission at 512";
            }
        } else {
            r.reason = in.foreign_ws ? "workshop list code operands were already modified by another loader"
                       : in.foreign_ui_recipe_maps
                           ? "client UI recipe map initializer was already modified by another loader"
                           : "client UI unlocked-list code operands were already modified by another loader";
        }
        return r;
    }

    // Clean game or mods fitting stock: zero patches, zero hooks, zero extra memory!
    if (!need_list_grow && !need_map_grow && !need_recipe_maps_grow) {
        r.status = PlanStatus::Stock;
        return r;
    }

    // Check qualification for all required dimensions as ONE transaction.
    if (need_list_grow && !in.ws_qualified) {
        r.status = PlanStatus::Unqualified;
        r.reason = "content.recipe_lists is not qualified on this build";
        return r;
    }
    if (need_list_grow && in.is_client && !in.ui_qualified) {
        r.status = PlanStatus::Unqualified;
        r.reason = "content.recipe_ui_lists is not qualified on this build";
        return r;
    }
    if (need_map_grow && !in.map_qualified) {
        r.status = PlanStatus::Unqualified;
        r.reason = "content.workshop_map is not qualified on this build";
        return r;
    }
    if (need_map_grow && in.is_client && !in.ui_qualified) {
        r.status = PlanStatus::Unqualified;
        r.reason = "content.recipe_ui_lists is not qualified for client UI map growth on this build";
        return r;
    }
    if (need_recipe_maps_grow && !in.ui_recipe_maps_qualified) {
        r.status = PlanStatus::Unqualified;
        r.reason = "content.recipe_ui_state_maps is not qualified on this build";
        return r;
    }

    // Compute effective ceilings (honoring optional test/policy overrides and peer common width).
    uint32_t eff_max_list = kMaxListEntries;
    if (in.max_list_override > 0 && in.max_list_override < eff_max_list) {
        eff_max_list = static_cast<uint32_t>(checked_align_down(in.max_list_override, 2));
    }
    if (in.peer_max_list > 0 && in.peer_max_list < eff_max_list) {
        eff_max_list = static_cast<uint32_t>(checked_align_down(in.peer_max_list, 2));
    }
    uint64_t eff_max_buckets = std::min(kMaxMapBuckets, rl::kMostSlots);
    if (in.max_buckets_override > 0 && in.max_buckets_override < eff_max_buckets) {
        eff_max_buckets = prev_pow2(in.max_buckets_override);
    }

    // 1. Size process-lifetime N (even, 512..eff_max_list).
    ListLayout chosen_layout{};
    bool trimmed = false;
    if (need_list_grow) {
        SizePolicy lp{};
        lp.stock = kStockListMax;
        lp.floor = kStockListMax;
        lp.max_representable = eff_max_list;
        lp.quantum = 2;  // even rounding keeps 4*N 8-byte aligned for UI u64 tail fields
        lp.changed = true;
        const SizeResult lsr = compute_size(list_demand, 0, lp);
        if (lsr.status == SizeStatus::Overflow) {
            r.status = PlanStatus::Overflow;
            r.reason = "recipe list demand overflowed 64-bit arithmetic";
            return r;
        }
        if (lsr.status != SizeStatus::Ok || lsr.capacity > kMaxListEntries) {
            r.status = PlanStatus::ExceedsMax;
            r.reason = "recipe list demand " + std::to_string(list_demand) + " exceeds maximum " +
                       std::to_string(eff_max_list);
            return r;
        }
        uint32_t n32 = 0;
        if (!checked_narrow(lsr.capacity, &n32) || !derive_layout(n32, &chosen_layout)) {
            r.status = PlanStatus::ExceedsMax;
            r.reason = "derived recipe list layout for N=" + std::to_string(lsr.capacity) + " is not representable";
            return r;
        }
        trimmed = trimmed || lsr.trimmed_headroom;
    }

    // 2. Size workshop map initial request (and client Map 1 / Map 2 initial request).
    uint32_t chosen_req = kStockMapRequest;
    uint64_t chosen_buckets = kStockMapBuckets;
    uint64_t chosen_admissible = kStockMapRequest;
    if (need_map_grow) {
        SizePolicy mp{};
        mp.stock = kStockMapRequest;
        mp.floor = kStockMapRequest;
        mp.max_representable = eff_max_buckets / 2;
        mp.quantum = 1;
        mp.changed = true;
        mp.double_on_grow = true;

        HashMapRule rule{};
        rule.load_num = 1;
        rule.load_den = 2;
        rule.request_is_half_buckets = true;

        const HashSizeResult hsr = compute_hash_size(map_demand, 0, mp, rule, eff_max_buckets);
        if (hsr.status == SizeStatus::Overflow) {
            r.status = PlanStatus::Overflow;
            r.reason = "workshop map demand overflowed 64-bit arithmetic";
            return r;
        }
        if (hsr.status != SizeStatus::Ok || hsr.request > static_cast<uint64_t>(INT32_MAX)) {
            r.status = PlanStatus::ExceedsMax;
            r.reason = "workshop map demand " + std::to_string(map_demand) + " exceeds maximum buckets " +
                       std::to_string(eff_max_buckets);
            return r;
        }
        chosen_req = static_cast<uint32_t>(hsr.request);
        chosen_buckets = hsr.buckets;
        chosen_admissible = hsr.admissible;
        trimmed = trimmed || hsr.trimmed_headroom;
    }

    // 3. Size client UI recipe state (+0x21e0) and unlock-seen (+0x2188) growable maps.
    //    Stock already allocates 8,192 buckets (4,096 half-load); growth past 4,096 rehashes 4x below 0x20000 then 2x.
    uint64_t chosen_recipe_buckets = kStockUiRecipeMapBuckets;
    uint64_t chosen_recipe_admissible = kStockUiRecipeMapMax;
    uint64_t extra_recipe_map_bytes = 0;
    if (need_recipe_maps_grow) {
        SizePolicy rp{};
        rp.stock = kStockUiRecipeMapMax;
        rp.floor = kStockUiRecipeMapMax;
        rp.max_representable = kMaxUiRecipeMapMax;
        rp.quantum = 1;
        rp.changed = true;
        rp.double_on_grow = false;

        HashMapRule rule{};
        rule.load_num = 1;
        rule.load_den = 2;
        rule.request_is_half_buckets = true;

        const HashSizeResult hsr = compute_hash_size(recipe_demand, 0, rp, rule, kMaxUiRecipeMapMax * 2u);
        if (hsr.status == SizeStatus::Overflow) {
            r.status = PlanStatus::Overflow;
            r.reason = "UI recipe map demand overflowed 64-bit arithmetic";
            return r;
        }
        if (hsr.status != SizeStatus::Ok) {
            r.status = PlanStatus::ExceedsMax;
            r.reason = "distinct recipe count " + std::to_string(recipe_demand) + " exceeds UI recipe map maximum " +
                       std::to_string(kMaxUiRecipeMapMax);
            return r;
        }
        uint64_t live_buckets = kStockUiRecipeMapBuckets;
        while (live_buckets / 2u < recipe_demand && live_buckets < kMaxUiRecipeMapMax * 2u) {
            // kiln-game-value: kept: client find_or_insert grows 4x below 0x20000 buckets, then 2x (7 archived clients)
            live_buckets = live_buckets < 0x20000u ? live_buckets * 4u : live_buckets * 2u;
        }
        // Only the allowGrow bit changes. The game doesn't allocate the planner's 12.5% margin.
        chosen_recipe_buckets = live_buckets;
        chosen_recipe_admissible = live_buckets / 2;
        if (live_buckets > kStockUiRecipeMapBuckets) {
            const uint64_t added = live_buckets - kStockUiRecipeMapBuckets;
            // Both maps combined: (4B key + 1B val + 1/8B bit) + (4B key + 2B val + 1/8B bit) = 11.25 B/bucket.
            extra_recipe_map_bytes = added * 11u + added / 4u;
        }
    }

    // Each factor is bounded by kMaxMapBuckets and the u16 list ceiling. Include empty
    // buckets and both UI maps. Only a list expansion allocates a separate hand buffer.
    auto bytes = [&] {
        return chosen_buckets * chosen_layout.ws_stride +
               (in.is_client ? (2 * chosen_buckets + need_list_grow) * chosen_layout.ui_stride : 0) +
               extra_recipe_map_bytes;
    };
    const auto over_budget = [&] { return in.memory_budget_bytes && bytes() > in.memory_budget_bytes; };
    if (over_budget() && need_map_grow) {
        // Rounding the 1/8 margin can need a whole extra power of two (e.g. 120 workshops).
        while (chosen_buckets / 4 >= map_demand && over_budget()) {
            chosen_buckets /= 2;
            chosen_admissible = chosen_req = static_cast<uint32_t>(chosen_buckets / 2);
            trimmed = true;
        }
    }
    if (over_budget() && need_list_grow) {
        const auto minimum = static_cast<uint32_t>((list_demand + 1) & ~uint64_t{1});
        if (minimum < chosen_layout.max_entries && derive_layout(minimum, &chosen_layout)) trimmed = true;
    }
    const uint64_t total_bytes = bytes();
    if (in.memory_budget_bytes > 0 && total_bytes > in.memory_budget_bytes) {
        r.status = PlanStatus::ExceedsMax;
        r.reason = "recipe tables would require " + std::to_string(total_bytes) + " B (exceeds budget " +
                   std::to_string(in.memory_budget_bytes) + " B)";
        return r;
    }

    const uint64_t stock_bytes = kStockMapBuckets * kStockWsStride +
                                 (in.is_client ? (2u * kStockMapBuckets * kStockUiStride) : 0u);
    r.status = PlanStatus::Expand;
    r.layout = chosen_layout;
    r.map_request = chosen_req;
    r.map_buckets = chosen_buckets;
    r.map_admissible = chosen_admissible;
    r.admitted_list_max = chosen_layout.max_entries;
    r.ui_recipe_map_buckets = chosen_recipe_buckets;
    r.ui_recipe_map_admissible = chosen_recipe_admissible;
    r.patch_lists = need_list_grow;
    r.patch_map_init = need_map_grow;
    r.enable_ui_map_growth = in.is_client && (need_map_grow || need_list_grow);
    r.enable_ui_recipe_maps_growth = need_recipe_maps_grow;
    r.trimmed_headroom = trimmed;
    r.estimated_extra_bytes = total_bytes > stock_bytes ? (total_bytes - stock_bytes) : 0u;
    return r;
}

ForeignProbe probe_live_code(Code& code, bool is_client) {
    ForeignProbe p{};
    const ListLayout stock{};
    std::vector<PatchSite> sites;
    PatchSite bound{};
    const char* miss = nullptr;
    p.ws_resolved = check_ws_constants(code, &miss) && collect_ws_list_sites(code, stock, &sites, &bound, &miss);
    sites.push_back(bound);
    p.ws_foreign = p.ws_resolved && PatchGroup::any_foreign(code, sites.data(), sites.size());

    sites.clear();
    p.map_resolved = collect_ws_map_init_site(code, kStockMapRequest, &sites, &miss);
    p.map_foreign = p.map_resolved && PatchGroup::any_foreign(code, sites.data(), sites.size());
    if (is_client) {
        sites.clear();
        uintptr_t done = 0;
        p.ui_resolved = check_ui_constants(code, &miss) &&
                        collect_ui_map_init_sites(code, kStockMapRequest, true, &sites, &miss) &&
                        collect_ui_list_sites(code, stock, 0, false, &sites, &bound, &miss) &&
                        code.symbol("content/UnlockedRecipeUpdateDone", &done) &&
                        // kiln-game-value: sigdb content/UnlockedRecipeUpdateDone, on all 7 clients
                        matches_bytes(code, done, {0x4c, 0x8b, 0xa4, 0x24, 0x98, 0x01, 0x00, 0x00,
                                                   // kiln-game-value: sigdb content/UnlockedRecipeUpdateDone
                                                   0x4c, 0x8b, 0xb4, 0x24, 0x90, 0x01, 0x00, 0x00});
        sites.push_back(bound);
        p.ui_foreign = p.ui_resolved && PatchGroup::any_foreign(code, sites.data(), sites.size());

        sites.clear();
        bool req_foreign = false;
        p.ui_recipe_maps_resolved = check_ui_recipe_map_constants(code, &miss) &&
                                    collect_ui_recipe_map_sites(code, &sites, &req_foreign, &miss);
        p.ui_recipe_maps_foreign =
            p.ui_recipe_maps_resolved && (req_foreign || PatchGroup::any_foreign(code, sites.data(), sites.size()));
    }
    return p;
}

PatchOutcome apply_transaction(Code& code, const PlanResult& plan, bool is_client, uintptr_t hand_list_buf,
                               bool already_started, TransactionState* out_state) {
    if (already_started) return {PatchStatus::Late, 0, 0, "recipe tables already constructed"};
    if (plan.status != PlanStatus::Expand ||
        (!plan.patch_lists && !plan.patch_map_init && !plan.enable_ui_map_growth && !plan.enable_ui_recipe_maps_growth)) {
        return {PatchStatus::NothingToDo, 0, 0, nullptr};
    }
    if (!plan.layout.valid()) return {PatchStatus::InvalidPlan, 0, 0, "invalid list layout"};
    if (plan.patch_lists && plan.layout.max_entries <= kStockListMax) {
        return {PatchStatus::InvalidPlan, 0, 0, "patch_lists requested at stock size"};
    }
    if (plan.patch_map_init &&
        (plan.map_request <= kStockMapRequest || !is_power_of_two(plan.map_request) ||
         plan.map_request > kMaxMapBuckets / 2)) {
        return {PatchStatus::InvalidPlan, 0, 0, "invalid workshop map request"};
    }

    const char* missing = nullptr;
    if ((plan.patch_lists || plan.patch_map_init) && !check_ws_constants(code, &missing)) {
        return {PatchStatus::Differs, 0, 0, missing};
    }
    if (is_client && (plan.patch_lists || plan.enable_ui_map_growth) && !check_ui_constants(code, &missing)) {
        return {PatchStatus::Differs, 0, 0, missing};
    }
    if (is_client && plan.enable_ui_recipe_maps_growth && !check_ui_recipe_map_constants(code, &missing)) {
        return {PatchStatus::Differs, 0, 0, missing};
    }

    std::vector<PatchSite> sites;
    std::vector<PatchSite> bounds;  // written strictly LAST!
    sites.reserve(96);

    if (plan.patch_map_init) {
        if (!collect_ws_map_init_site(code, plan.map_request, &sites, &missing)) {
            return {PatchStatus::Differs, 0, 0, missing};
        }
    }
    if (is_client && (plan.enable_ui_map_growth || plan.patch_map_init)) {
        if (!collect_ui_map_init_sites(code, plan.map_request, plan.patch_map_init, &sites, &missing)) {
            return {PatchStatus::Differs, 0, 0, missing};
        }
    }
    if (is_client && plan.enable_ui_recipe_maps_growth) {
        bool req_foreign = false;
        if (!collect_ui_recipe_map_sites(code, &sites, &req_foreign, &missing)) {
            return {PatchStatus::Differs, 0, 0, missing};
        }
        if (req_foreign) {
            return {PatchStatus::Foreign, 0, 0, "ui recipe map init request modified by another loader"};
        }
    }
    if (plan.patch_lists) {
        PatchSite ws_bound{};
        if (!collect_ws_list_sites(code, plan.layout, &sites, &ws_bound, &missing)) {
            return {PatchStatus::Differs, 0, 0, missing};
        }
        bounds.push_back(ws_bound);

        if (is_client) {
            if (!hand_list_buf || (hand_list_buf & 7u) != 0) {
                return {PatchStatus::InvalidPlan, 0, 0, "missing or misaligned hand_list_buf"};
            }
            PatchSite ui_bound{};
            if (!collect_ui_list_sites(code, plan.layout, hand_list_buf, true, &sites, &ui_bound, &missing)) {
                const bool reach_err = missing && std::strstr(missing, "reach") != nullptr;
                return {reach_err ? PatchStatus::InvalidPlan : PatchStatus::Differs, 0, 0, missing};
            }
            bounds.push_back(ui_bound);
        }
    }

    // Append admitting bounds LAST so backing, strides, counts, tails and redirects are all live first.
    for (const PatchSite& b : bounds) sites.push_back(b);

    std::vector<KilnHandle> handles(sites.size(), 0);
    const PatchResult pr = PatchGroup::apply(code, sites.data(), sites.size(), handles.data(), already_started);
    if (pr.status != kiln::limits_util::PatchStatus::Installed) {
        PatchStatus st = PatchStatus::Differs;
        switch (pr.status) {
            case kiln::limits_util::PatchStatus::Late: st = PatchStatus::Late; break;
            case kiln::limits_util::PatchStatus::ForeignOrDiffers: st = PatchStatus::Foreign; break;
            case kiln::limits_util::PatchStatus::WriteFailed: st = PatchStatus::WriteFailed; break;
            case kiln::limits_util::PatchStatus::RollbackFailed: st = PatchStatus::RollbackFailed; break;
            case kiln::limits_util::PatchStatus::InvalidSite: st = PatchStatus::InvalidPlan; break;
            case kiln::limits_util::PatchStatus::ReadFailed:
            default: st = PatchStatus::Differs; break;
        }
        return {st, sites.size(), pr.site_index, pr.site_name};
    }

    if (out_state) {
        out_state->is_client = is_client;
        out_state->layout = plan.layout;
        out_state->map_request = plan.map_request;
        out_state->patch_lists = plan.patch_lists;
        out_state->patch_map_init = plan.patch_map_init;
        out_state->enable_ui_map_growth = plan.enable_ui_map_growth;
        out_state->enable_ui_recipe_maps_growth = plan.enable_ui_recipe_maps_growth;
        out_state->hand_list_buf = hand_list_buf;
        out_state->sites = std::move(sites);
        out_state->handles = std::move(handles);
    }
    return {PatchStatus::Installed, out_state ? out_state->sites.size() : handles.size(), 0, nullptr};
}

bool restore_transaction(Code& code, TransactionState& state) {
    if (state.sites.empty() || state.sites.size() != state.handles.size()) return false;
    const bool ok = PatchGroup::restore(code, state.sites.data(), state.sites.size(), state.handles.data());
    if (ok) {
        state.sites.clear();
        state.handles.clear();
        state.patch_lists = false;
        state.patch_map_init = false;
        state.enable_ui_map_growth = false;
        state.enable_ui_recipe_maps_growth = false;
    }
    return ok;
}

bool verify_rehash_matches_sizes(Code& code, const rl::Sizes& sizes, std::string* why) {
    if (!rl::fits(sizes)) {
        if (why) *why = "invalid workshop list sizes";
        return false;
    }
    uintptr_t rehash = 0, release = 0;
    if (!code.symbol("content/WorkshopMapRehash", &rehash) ||
        !code.symbol("content/WorkshopMapRelease", &release) ||
        // kiln-game-value: sigdb content/WorkshopMapRehash, 13 archives
        !matches_bytes(code, rehash, {0x40, 0x55, 0x57, 0x41, 0x57, 0x48, 0x8d, 0x6c, 0x24, 0xb9, 0x48, 0x81, 0xec}) ||
        // kiln-game-value: sigdb content/WorkshopMapRelease, 13 archives
        !matches_bytes(code, release, {0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57, 0x48, 0x83, 0xec, 0x20}) ||
        // kiln-game-value: sigdb content/WorkshopMapRelease, 13 archives
        !matches_bytes(code, release + 20, {0x39, 0x71, 0x54, 0x74, 0x03, 0x89, 0x71, 0x54, 0x48, 0x8b, 0x51, 0x08})) {
        if (why) *why = "workshop map rehash or release entry changed";
        return false;
    }
    // Check the same instructions as startup, including both sides of each migration.
    ListLayout live{};
    live.ws_stride = static_cast<uint32_t>(sizes.stride);
    live.ws_count = static_cast<uint32_t>(sizes.count);
    live.max_entries = static_cast<uint32_t>(sizes.max);
    std::vector<PatchSite> sites;
    PatchSite bound{};
    const char* missing = nullptr;
    if (!collect_ws_list_sites(code, live, &sites, &bound, &missing)) {
        if (why) *why = missing ? missing : "workshop map instructions missing";
        return false;
    }
    sites.push_back(bound);
    for (const PatchSite& site : sites) {
        uint8_t bytes[4]{};
        if (site.width != sizeof bytes || !code.read_bytes(site.address, bytes, sizeof bytes) ||
            std::memcmp(bytes, site.replacement.data(), sizeof bytes) != 0) {
            if (why) *why = std::string(site.name) + " disagrees with live workshop list layout";
            return false;
        }
    }
    return true;
}

bool sync_hand_list_to_inline(const uint8_t* enlarged_hand, const ListLayout& layout, uint8_t* inline_hand_0x818) noexcept {
    if (!enlarged_hand || !inline_hand_0x818 || !layout.valid()) return false;
    uint16_t count = 0;
    uint8_t flag = 0;
    uint64_t new_count = 0, unread_count = 0;
    std::memcpy(&count, enlarged_hand + layout.ui_count, sizeof count);
    std::memcpy(&flag, enlarged_hand + layout.ui_flag, sizeof flag);
    std::memcpy(&new_count, enlarged_hand + layout.ui_new, sizeof new_count);
    std::memcpy(&unread_count, enlarged_hand + layout.ui_unread, sizeof unread_count);

    // Mirror first min(count, 512) u32 IDs into the inline ID buffer (+0x000..+0x7ff),
    // and write exact true metadata into +0x800, +0x804, +0x808, +0x810.
    // Never write at or past +0x818 (totalNewCount at +0x818 / ui+0x2b08, unlockedWorkshopsCount at +0x820 / ui+0x2b10).
    const uint32_t copy_ids = std::min<uint32_t>(count, kStockUiMax);
    if (copy_ids > 0) std::memcpy(inline_hand_0x818, enlarged_hand, static_cast<size_t>(copy_ids) * 4u);
    std::memcpy(inline_hand_0x818 + kStockUiCount, &count, sizeof count);
    std::memcpy(inline_hand_0x818 + kStockUiFlag, &flag, sizeof flag);
    std::memcpy(inline_hand_0x818 + kStockUiNew, &new_count, sizeof new_count);
    std::memcpy(inline_hand_0x818 + kStockUiUnread, &unread_count, sizeof unread_count);
    return true;
}

GrowResult grow_workshop_map(WorkshopMapIo& io, uintptr_t map_addr, const rl::Sizes& sizes, uint64_t batch_add,
                             uint64_t max_buckets, uint64_t memory_budget_bytes) {
    GrowResult r{};
    if (!rl::fits(sizes)) {
        r.status = GrowStatus::Unreadable;
        r.why = "workshop list sizes are invalid";
        return r;
    }
    MapHeader hdr{};
    if (!read_map_header(io, map_addr, &hdr)) {
        r.status = GrowStatus::Unreadable;
        r.why = "workshop map header is unreadable or corrupt";
        return r;
    }
    r.old_capacity = hdr.capacity;
    r.new_capacity = hdr.capacity;

    if (batch_add == 0 || fits_direct_three_quarters(hdr.count, batch_add, hdr.capacity)) {
        r.status = GrowStatus::AlreadyFits;
        return r;
    }
    if (hdr.allocator == 0) {
        r.status = GrowStatus::NoAllocator;
        r.why = "workshop map has no allocator (growth disabled)";
        return r;
    }

    // Compute target power-of-two bucket count: at least 2x current capacity and big enough for
    // both half-load native threshold (count + batch_add <= new_cap / 2) and ¾ direct ceiling.
    uint64_t needed = 0;
    if (!checked_add(hdr.count, batch_add, &needed)) {
        r.status = GrowStatus::ExceedsMax;
        r.why = "workshop map demand overflow";
        return r;
    }
    const uint64_t cap_limit = std::min(kMaxMapBuckets, rl::kMostSlots);
    const uint64_t eff_max = std::min(max_buckets ? prev_pow2(max_buckets) : cap_limit, cap_limit);
    SizePolicy mp{};
    mp.stock = hdr.capacity / 2;
    mp.current = hdr.capacity / 2;
    mp.floor = hdr.capacity / 2;
    mp.max_representable = eff_max / 2;
    mp.changed = true;
    mp.double_on_grow = true;
    HashMapRule rule{};
    rule.load_num = 1;
    rule.load_den = 2;
    rule.request_is_half_buckets = true;
    const HashSizeResult hsr = compute_hash_size(needed, 0, mp, rule, eff_max);
    if (hsr.status != SizeStatus::Ok || hsr.buckets <= hdr.capacity || hsr.buckets > eff_max ||
        !fits_direct_three_quarters(hdr.count, batch_add, hsr.buckets)) {
        r.status = GrowStatus::ExceedsMax;
        r.why = "workshop map cannot grow to fit " + std::to_string(needed) + " workshops (max buckets " +
                std::to_string(eff_max) + ")";
        return r;
    }
    // The live map, private clone and candidate coexist during engine migration.
    const uint64_t stride = static_cast<uint64_t>(sizes.stride);
    const auto bytes = [stride](uint64_t n) { return n * (stride + 4) + ((n + 63) / 64) * 8; };
    const uint64_t peak_bytes = 2 * bytes(hdr.capacity) + bytes(hsr.buckets);
    if (memory_budget_bytes && peak_bytes > memory_budget_bytes) {
        r.status = GrowStatus::ExceedsMax;
        r.why = "workshop map growth needs " + std::to_string(peak_bytes) + " B during migration";
        return r;
    }
    if (hdr.threshold != hdr.capacity / 2 || hdr.key_bytes != hdr.capacity * 4 ||
        hdr.value_bytes != hdr.capacity * stride) {
        r.status = GrowStatus::Unreadable;
        r.why = "workshop map backing disagrees with its capacity or live stride";
        return r;
    }

    struct SavedEntry {
        uint32_t key = 0;
        uint16_t count = 0;
        uintptr_t values = 0;
    };
    std::vector<SavedEntry> saved;
    saved.reserve(hdr.count);
    const uint64_t old_words = (hdr.capacity + 63u) / 64u;
    std::vector<uint64_t> old_bits(old_words, 0);
    if (!io.read(hdr.bits, old_bits.data(), static_cast<size_t>(old_words * 8u))) {
        r.status = GrowStatus::Unreadable;
        r.why = "could not read workshop map occupancy bitset before rehash";
        return r;
    }
    for (uint64_t slot = 0; slot < hdr.capacity; ++slot) {
        if (((old_bits[slot >> 6] >> (slot & 63u)) & 1u) == 0) continue;
        SavedEntry se{};
        const uintptr_t arr = hdr.values + slot * static_cast<uint64_t>(sizes.stride);
        if (!io.read(hdr.keys + slot * 4u, &se.key, 4) ||
            !io.read(arr + static_cast<uint64_t>(sizes.count), &se.count, 2) ||
            se.count > sizes.max) {
            r.status = GrowStatus::Unreadable;
            r.why = "occupied workshop map slot unreadable or count past limit before rehash";
            return r;
        }
        se.values = arr;
        saved.push_back(se);
    }
    if (saved.size() != hdr.count) {
        r.status = GrowStatus::Unreadable;
        r.why = "workshop map bitset popcount (" + std::to_string(saved.size()) + ") != count (" +
                std::to_string(hdr.count) + ") before rehash";
        return r;
    }

    // Invoke the engine's own WorkshopMapRehash(map, target_buckets) in the world's exclusive phase.
    const uintptr_t staged = io.stage_rehash(hdr, hsr.buckets);
    if (!staged || staged == map_addr) {
        r.status = GrowStatus::RehashFailed;
        r.why = "engine WorkshopMapRehash to " + std::to_string(hsr.buckets) + " buckets failed";
        return r;
    }

    // Verify the rehashed map: header, vacant bitset masks, and exact linear-probe lookup of every old entry.
    MapHeader after{};
    if (!read_map_header(io, staged, &after) || after.capacity != hsr.buckets || after.count != hdr.count ||
        after.allocator != hdr.allocator || after.keys == hdr.keys || after.values == hdr.values || after.bits == hdr.bits ||
        after.key_bytes != after.capacity * 4 || after.value_bytes != after.capacity * stride ||
        after.threshold != after.capacity / 2) {
        r.status = GrowStatus::VerifyFailed;
        r.why = "post-rehash workshop map header verification failed";
        return r;
    }
    const uint64_t new_words = (after.capacity + 63u) / 64u;
    std::vector<uint64_t> new_bits(new_words, 0);
    if (!io.read(after.bits, new_bits.data(), static_cast<size_t>(new_words * 8u))) {
        r.status = GrowStatus::VerifyFailed;
        r.why = "could not read post-rehash occupancy bitset";
        return r;
    }
    // Verify vacant masks: exact total set bits == hdr.count, and zero stray bits past after.capacity.
    uint64_t set_bits = 0;
    for (uint64_t w = 0; w < new_words; ++w) {
        uint64_t word = new_bits[w];
        if (w + 1 == new_words && (after.capacity & 63u) != 0) {
            const uint64_t valid_mask = (uint64_t{1} << (after.capacity & 63u)) - 1u;
            if ((word & ~valid_mask) != 0) {
                r.status = GrowStatus::VerifyFailed;
                r.why = "post-rehash occupancy bitset has non-zero vacant tail bits";
                return r;
            }
        }
        set_bits += static_cast<uint64_t>(popcount64(word));
    }
    if (set_bits != hdr.count) {
        r.status = GrowStatus::VerifyFailed;
        r.why = "post-rehash occupancy popcount (" + std::to_string(set_bits) + ") != expected (" +
                std::to_string(hdr.count) + ")";
        return r;
    }

    // Probe every saved entry in the new table using the game's exact linear probe sequence.
    const uint64_t mask = after.capacity - 1u;
    std::map<uintptr_t, uintptr_t> moved;
    for (const SavedEntry& se : saved) {
        uint64_t slot = static_cast<uint64_t>(se.key) & mask;
        bool matched = false;
        for (uint64_t step = 0; step < after.capacity; ++step) {
            if (((new_bits[slot >> 6] >> (slot & 63u)) & 1u) == 0) break;
            uint32_t k = 0;
            if (!io.read(after.keys + slot * 4u, &k, 4)) break;
            if (k == se.key) {
                const uintptr_t arr = after.values + slot * static_cast<uint64_t>(sizes.stride);
                uint16_t cnt = 0;
                matched = io.read(arr + static_cast<uint64_t>(sizes.count), &cnt, 2) && cnt == se.count;
                // The old map is still live. Check the middle of long lists as well as both ends.
                uint8_t old_chunk[512], new_chunk[512];
                moved.emplace(se.values, arr);
                const size_t bytes_in_use = static_cast<size_t>(cnt) * 8;
                for (size_t i = 0; matched && i < bytes_in_use; i += sizeof old_chunk) {
                    const size_t n = std::min(sizeof old_chunk, bytes_in_use - i);
                    matched = io.read(se.values + i, old_chunk, n) && io.read(arr + i, new_chunk, n) &&
                              std::memcmp(old_chunk, new_chunk, n) == 0;
                }
                break;
            }
            slot = (slot + 1u) & mask;
        }
        if (!matched) {
            r.status = GrowStatus::VerifyFailed;
            r.why = "post-rehash probe failed for workshop " + std::to_string(se.key);
            return r;
        }
        ++r.entries_verified;
    }

    if (!io.publish(map_addr, hdr, moved)) {
        r.status = GrowStatus::VerifyFailed;
        r.why = "workshop map changed before the verified copy could be installed";
        return r;
    }
    r.status = GrowStatus::Rehashed;
    r.new_capacity = after.capacity;
    return r;
}

}  // namespace kc::recipe_room
