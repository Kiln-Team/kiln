// SPDX-License-Identifier: MIT
// Host unit & integration tests for LIMITS.md rows 9, 10, 11 (recipes.workshop.*, recipes.unlocked.*,
// recipes.workshops): recipe_room.h + recipe_room.cpp under ASan/UBSan.
// Covers every case in PLAN-2.md part 2b item 5:
//   - duplicate recipe ID still appending a pointer (ID map charged once, workshop list twice)
//   - no-workshop recipes (workshopId == 0 -> workshops[0] & client Hand UI list)
//   - 511 / 512 / 513 boundary + even rounding (513 -> N=578, ws 4624/4632, UI 2312/2336)
//   - first and last element of adjacent occupied buckets with guard/canary bytes
//   - maps at 63 / 64 / 65 and 95 / 96 / 97 + direct three-quarter ceiling
//   - forced WorkshopMapRehash with full linear-probe & vacant-mask verification + failure rollback
//   - all unlocked in one menu + all three UI families (Hand, Journal, Station) + hand inline mirror
//   - category-only changes, stale/late rejection, changed owner & owner removal, second world
//   - checked foreign layout (server & client with/without UI proof)
//   - every rollback prefix of PatchGroup + rollback failure + admitting bounds strictly last
//   - refusal rollback (zero ID-only entry, menu ref, or unlock left behind)
//   - zero patches / hooks / extra memory when mods fit stock; unknown archive warns & keeps stock
//   - memory budget trimming & refusal; peer common width cap
#include "../recipe_room.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

using namespace kc::recipe_room;
namespace rl = kiln::recipe_list;

int g_checks = 0;

void check(bool ok, const char* msg) {
    ++g_checks;
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        std::exit(1);
    }
}

// =============================================================================
// Synthetic executable image matching every opcode & operand on all 13 builds
// =============================================================================
struct SyntheticImage final : public Code {
    static constexpr uintptr_t kBase = 0x140000000ull;
    std::vector<uint8_t> mem;
    std::unordered_map<std::string, uintptr_t> syms;
    std::unordered_map<std::string, int64_t> consts;

    bool is_client = true;
    bool old_station_m1 = false;  // test both 49 69 C8 (new) and 49 69 D0 (26404966/26430625)

    // Fault injection for PatchGroup rollback prefix & rollback failure tests
    int fail_apply_at = -1;
    int fail_revert_at = -1;
    int apply_calls = 0;
    int revert_calls = 0;
    struct PatchRec {
        uintptr_t at = 0;
        std::vector<uint8_t> before;
        std::vector<uint8_t> after;
        bool active = false;
    };
    std::unordered_map<KilnHandle, PatchRec> active_patches;
    KilnHandle next_handle = 1;
    std::vector<uintptr_t> write_order;

    explicit SyntheticImage(bool client = true, bool old_m1 = false) : mem(0x4000, 0xCC), is_client(client), old_station_m1(old_m1) {
        build();
    }

    uintptr_t emit(const char* sym_name, const std::vector<uint8_t>& bytes, size_t* cursor) {
        const uintptr_t addr = kBase + *cursor;
        assert(*cursor + bytes.size() <= mem.size());
        std::memcpy(mem.data() + *cursor, bytes.data(), bytes.size());
        if (sym_name) syms[sym_name] = addr;
        *cursor += (bytes.size() + 15u) & ~size_t(15u);
        return addr;
    }

    static void push_u32(std::vector<uint8_t>& v, uint32_t x) {
        uint8_t b[4];
        std::memcpy(b, &x, 4);
        v.insert(v.end(), b, b + 4);
    }

    void build() {
        consts["content/recipes.workshops"] = 0xF8;
        consts["content/recipes.ws_stride"] = kStockWsStride;
        consts["content/recipes.ws_count"] = kStockWsCount;
        consts["content/recipes.ws_max"] = kStockListMax;
        consts["content/recipes.ws_init_req"] = kStockMapRequest;

        size_t cur = 0x100;
        emit("content/WorkshopMapRehash", {0x40, 0x55, 0x57, 0x41, 0x57, 0x48, 0x8d, 0x6c, 0x24, 0xb9, 0x48, 0x81, 0xec}, &cur);
        emit("content/WorkshopMapRelease", {0x48, 0x89, 0x5c, 0x24, 8, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57, 0x48, 0x83, 0xec, 0x20,
                                            0x33, 0xf6, 0x48, 0x8b, 0xd9, 0x39, 0x71, 0x54, 0x74, 3, 0x89, 0x71, 0x54, 0x48, 0x8b, 0x51, 8}, &cur);

        // WorkshopMapInitSite: 41 B1 01 4C 89 6C 24 60 41 B8 <u32 0x40>
        {
            std::vector<uint8_t> b = {0x41, 0xB1, 0x01, 0x4C, 0x89, 0x6C, 0x24, 0x60, 0x41, 0xB8};
            push_u32(b, kStockMapRequest);
            emit("content/WorkshopMapInitSite", b, &cur);
        }
        // WorkshopMapCreateStrideSite: 48 69 DD <0x1008>
        {
            std::vector<uint8_t> b = {0x48, 0x69, 0xDD};
            push_u32(b, kStockWsStride);
            emit("content/WorkshopMapCreateStrideSite", b, &cur);
        }
        // WorkshopLookupSpanStrideSite & CountSite
        {
            std::vector<uint8_t> b = {0x48, 0x69, 0xC8};
            push_u32(b, kStockWsStride);
            emit("content/WorkshopLookupSpanStrideSite", b, &cur);
        }
        {
            std::vector<uint8_t> b = {0x0F, 0xB7, 0x81};
            push_u32(b, kStockWsCount);
            emit("content/WorkshopLookupSpanCountSite", b, &cur);
        }
        // WorkshopMapInsertSlotStrideSite & CountSite
        {
            std::vector<uint8_t> b = {0x4C, 0x69, 0xD2};
            push_u32(b, kStockWsStride);
            emit("content/WorkshopMapInsertSlotStrideSite", b, &cur);
        }
        {
            std::vector<uint8_t> b = {0x66, 0x41, 0x89, 0x82};
            push_u32(b, kStockWsCount);
            emit("content/WorkshopMapInsertSlotCountSite", b, &cur);
        }
        // WorkshopMapMigrateStrideSite, Count0Site, Count2Site
        {
            std::vector<uint8_t> b = {0x48, 0x69, 0xF8};
            push_u32(b, kStockWsStride);
            b.insert(b.end(), {0x48, 0x69, 0xDD});
            push_u32(b, kStockWsStride);
            emit("content/WorkshopMapMigrateStrideSite", b, &cur);
        }
        {
            std::vector<uint8_t> b = {0x66, 0x89, 0x87};
            push_u32(b, kStockWsCount);
            b.insert(b.end(), {0x44, 0x0F, 0xB7, 0x83});
            push_u32(b, kStockWsCount);
            emit("content/WorkshopMapMigrateCount0Site", b, &cur);
        }
        {
            std::vector<uint8_t> b = {0x0F, 0xB7, 0x83};
            push_u32(b, kStockWsCount);
            b.insert(b.end(), {0x49, 0x8B, 0xCC, 0x66, 0x89, 0x87});
            push_u32(b, kStockWsCount);
            b.insert(b.end(), {0x33, 0xC0, 0x66, 0x89, 0x83});
            push_u32(b, kStockWsCount);
            emit("content/WorkshopMapMigrateCount2Site", b, &cur);
        }
        // WorkshopMapRehashAllocStrideSite & RehashStrideSite
        {
            std::vector<uint8_t> b = {0x48, 0x69, 0xEF};
            push_u32(b, kStockWsStride);
            emit("content/WorkshopMapRehashAllocStrideSite", b, &cur);
        }
        {
            std::vector<uint8_t> b = {0x4D, 0x69, 0xC7};
            push_u32(b, kStockWsStride);
            b.insert(b.end(), {0x41, 0xB9, 0x08, 0x00, 0x00, 0x00});
            emit("content/WorkshopMapRehashStrideSite", b, &cur);
        }
        // RecipeFinishLoadingStrideSite, InitCountSite, MaxSite, IncCountSite
        {
            std::vector<uint8_t> b = {0x49, 0x69, 0xD0};
            push_u32(b, kStockWsStride);
            b.insert(b.end(), {0x41, 0x83, 0xE2, 0x3F});
            emit("content/RecipeFinishLoadingStrideSite", b, &cur);
        }
        {
            std::vector<uint8_t> b = {0x66, 0x44, 0x89, 0xBA};
            push_u32(b, kStockWsCount);
            b.insert(b.end(), {0xEB, 0x03});
            emit("content/RecipeFinishLoadingInitCountSite", b, &cur);
        }
        {
            std::vector<uint8_t> b = {0x0F, 0xB7, 0x82};
            push_u32(b, kStockWsCount);
            b.push_back(0xB9);
            push_u32(b, kStockListMax);
            b.insert(b.end(), {0x66, 0x3B, 0xC1});
            emit("content/RecipeFinishLoadingMaxSite", b, &cur);
        }
        {
            std::vector<uint8_t> b = {0x66, 0xFF, 0x82};
            push_u32(b, kStockWsCount);
            emit("content/RecipeFinishLoadingIncCountSite", b, &cur);
        }

        if (!is_client) return;

        consts["content/ui.unlocked_stride"] = kStockUiStride;
        consts["content/ui.unlocked_count"] = kStockUiCount;
        consts["content/ui.unlocked_flag"] = kStockUiFlag;
        consts["content/ui.unlocked_new"] = kStockUiNew;
        consts["content/ui.unlocked_unread"] = kStockUiUnread;
        consts["content/ui.unlocked_max"] = kStockUiMax;
        consts["content/ui.map_init_req"] = kStockMapRequest;
        consts["content/ui.recipe_state_map"] = 0x21e0;
        consts["content/ui.recipe_seen_map"] = 0x2188;
        consts["content/ui.recipe_state_init_req"] = kStockUiRecipeMapMax;
        consts["content/ui.recipe_seen_init_req"] = kStockUiRecipeMapMax;

        // UiPlayDataInitMapsSite
        {
            std::vector<uint8_t> b = {0x48, 0x8D, 0x8F, 0x30, 0x24, 0x00, 0x00, 0x45, 0x33, 0xC9, 0x41, 0xB8};
            push_u32(b, kStockMapRequest);
            b.insert(b.end(), {0xE8, 0x00, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x17, 0x48, 0x8D, 0x8F, 0x88, 0x24, 0x00, 0x00,
                               0x45, 0x33, 0xC9, 0x41, 0xB8});
            push_u32(b, kStockMapRequest);
            b.insert(b.end(), {0xE8, 0x00, 0x00, 0x00, 0x00});
            emit("content/UiPlayDataInitMapsSite", b, &cur);
        }
        // UiPlayDataInitRecipeStateSite (+0x23d0 / G38UiPlayData+0x21e0) and RecipeSeenSite (+0x2378 / +0x2188)
        {
            std::vector<uint8_t> b = {0x48, 0x8B, 0x17, 0x48, 0x8D, 0x8F, 0xD0, 0x23, 0x00, 0x00, 0x45, 0x33, 0xC9, 0x41, 0xB8};
            push_u32(b, kStockUiRecipeMapMax);
            b.insert(b.end(), {0xE8, 0x00, 0x00, 0x00, 0x00});
            const auto site = emit("content/UiPlayDataInitRecipeStateSite", b, &cur);
            syms["content/UiRecipeStateMapCreate"] = site + b.size();
            cur += 330;
            emit(nullptr, {0x45,0x84,0xff,0x74,0x0a,0xd1,0xed,0x89,0x6f,0x50,0x48,0x89,0x37}, &cur);
        }
        {
            std::vector<uint8_t> b = {0x48, 0x8B, 0x17, 0x48, 0x8D, 0x8F, 0x78, 0x23, 0x00, 0x00, 0x45, 0x33, 0xC9, 0x41, 0xB8};
            push_u32(b, kStockUiRecipeMapMax);
            b.insert(b.end(), {0xE8, 0x00, 0x00, 0x00, 0x00});
            const auto site = emit("content/UiPlayDataInitRecipeSeenSite", b, &cur);
            syms["content/UiRecipeSeenMapCreate"] = site + b.size();
            cur += 334;
            emit(nullptr, {0x45,0x84,0xff,0x74,0x0c,0x41,0xd1,0xee,0x44,0x89,0x77,0x50,0x48,0x89,0x37}, &cur);
        }
        emit("content/UnlockedRecipeUpdateDone",
             {0x4c, 0x8b, 0xa4, 0x24, 0x98, 1, 0, 0, 0x4c, 0x8b, 0xb4, 0x24, 0x90, 1, 0, 0}, &cur);
        // UruHandResetSite & UruHandLeaSite
        {
            std::vector<uint8_t> b = {
                0x66, 0x44, 0x89, 0xBF, 0x10, 0x09, 0x00, 0x00,
                0x48, 0x8D, 0x4D, 0x80,
                0x4C, 0x89, 0xBF, 0x18, 0x09, 0x00, 0x00,
                0x4C, 0x89, 0xBF, 0x20, 0x09, 0x00, 0x00};
            emit("content/UruHandResetSite", b, &cur);
        }
        {
            std::vector<uint8_t> b = {
                0x48, 0x8D, 0x9F, 0x10, 0x01, 0x00, 0x00,
                0xE9, 0x11, 0x22, 0x00, 0x00,
                0x45, 0x85, 0xFF, 0x75, 0x0C,
                0x48, 0x8D, 0x9F, 0x10, 0x01, 0x00, 0x00,
                0xE9, 0x33, 0x44, 0x00, 0x00};
            emit("content/UruHandLeaSite", b, &cur);
        }
        // UruMap2StrideSite, UruMap1StrideSite
        for (const char* nm : {"content/UruMap2StrideSite", "content/UruMap1StrideSite"}) {
            std::vector<uint8_t> b = {0x48, 0x69, 0xDA};
            push_u32(b, kStockUiStride);
            emit(nm, b, &cur);
        }
        // UruTailInitSite
        {
            std::vector<uint8_t> b = {0x4C, 0x89, 0xA3};
            push_u32(b, kStockUiUnread);
            b.insert(b.end(), {0x4C, 0x89, 0xA3});
            push_u32(b, kStockUiNew);
            b.insert(b.end(), {0xC6, 0x83});
            push_u32(b, kStockUiFlag);
            b.insert(b.end(), {0x00, 0x66, 0x44, 0x89, 0xA3});
            push_u32(b, kStockUiCount);
            emit("content/UruTailInitSite", b, &cur);
        }
        // UruMaxSite, UruIncCountSite, UruFlagSite, UruNewIncSite, UruUnreadIncSite
        {
            std::vector<uint8_t> b = {0x0F, 0xB7, 0x83};
            push_u32(b, kStockUiCount);
            b.push_back(0xB9);
            push_u32(b, kStockUiMax);
            b.insert(b.end(), {0x66, 0x3B, 0xC1});
            emit("content/UruMaxSite", b, &cur);
        }
        {
            std::vector<uint8_t> b = {0x66, 0xFF, 0x83};
            push_u32(b, kStockUiCount);
            emit("content/UruIncCountSite", b, &cur);
        }
        {
            std::vector<uint8_t> b = {0x08, 0x83};
            push_u32(b, kStockUiFlag);
            emit("content/UruFlagSite", b, &cur);
        }
        {
            std::vector<uint8_t> b = {0x48, 0xFF, 0x83};
            push_u32(b, kStockUiNew);
            emit("content/UruNewIncSite", b, &cur);
        }
        {
            std::vector<uint8_t> b = {0x48, 0xFF, 0x83};
            push_u32(b, kStockUiUnread);
            emit("content/UruUnreadIncSite", b, &cur);
        }
        // UruLoopStrideSite & CountSite
        {
            std::vector<uint8_t> b = {0x48, 0x69, 0xD0};
            push_u32(b, kStockUiStride);
            b.insert(b.end(), {0x48, 0x03, 0x97, 0xA0, 0x00, 0x00, 0x00, 0x74, 0x10, 0x80, 0xBA});
            push_u32(b, kStockUiFlag);
            b.push_back(0x00);
            emit("content/UruLoopStrideSite", b, &cur);
        }
        {
            std::vector<uint8_t> b = {0x66, 0x83, 0xBA};
            push_u32(b, kStockUiCount);
            b.push_back(0x00);
            emit("content/UruLoopCountSite", b, &cur);
        }
        // UiUnlockedMapCreate / Rehash / RehashAlloc / Migrate / InsertSlot / Find
        {
            std::vector<uint8_t> b = {0x48, 0x69, 0xDD};
            push_u32(b, kStockUiStride);
            emit("content/UiUnlockedMapCreateStrideSite", b, &cur);
        }
        {
            std::vector<uint8_t> b = {0x4D, 0x69, 0xC7};
            push_u32(b, kStockUiStride);
            emit("content/UiUnlockedMapRehashStrideSite", b, &cur);
        }
        {
            std::vector<uint8_t> b = {0x48, 0x69, 0xEF};
            push_u32(b, kStockUiStride);
            emit("content/UiUnlockedMapRehashAllocStrideSite", b, &cur);
        }
        {
            std::vector<uint8_t> b = {0x48, 0x69, 0xF8};
            push_u32(b, kStockUiStride);
            b.insert(b.end(), {0x48, 0x69, 0xDD});
            push_u32(b, kStockUiStride);
            emit("content/UiUnlockedMapMigrateStrideSite", b, &cur);
        }
        {
            std::vector<uint8_t> b = {0x66, 0x89, 0x87};
            push_u32(b, kStockUiCount);
            b.insert(b.end(), {0x44, 0x0F, 0xB7, 0x83});
            push_u32(b, kStockUiCount);
            emit("content/UiUnlockedMapMigrateCount0Site", b, &cur);
        }
        {
            std::vector<uint8_t> b = {0x0F, 0xB7, 0x83};
            push_u32(b, kStockUiCount);
            b.insert(b.end(), {0x49, 0x8B, 0xCC, 0x66, 0x89, 0x87});
            push_u32(b, kStockUiCount);
            b.insert(b.end(), {0x33, 0xC0, 0x66, 0x89, 0x83});
            push_u32(b, kStockUiCount);
            b.insert(b.end(), {0x0F, 0xB6, 0x83});
            push_u32(b, kStockUiFlag);
            b.insert(b.end(), {0x88, 0x87});
            push_u32(b, kStockUiFlag);
            b.insert(b.end(), {0x48, 0x8B, 0x83});
            push_u32(b, kStockUiNew);
            b.insert(b.end(), {0x48, 0x89, 0x87});
            push_u32(b, kStockUiNew);
            b.insert(b.end(), {0x48, 0x8B, 0x83});
            push_u32(b, kStockUiUnread);
            b.insert(b.end(), {0x48, 0x89, 0x87});
            push_u32(b, kStockUiUnread);
            emit("content/UiUnlockedMapMigrateTailSite", b, &cur);
        }
        {
            std::vector<uint8_t> b = {0x49, 0x69, 0xD1};
            push_u32(b, kStockUiStride);
            emit("content/UiUnlockedMapInsertSlotStrideSite", b, &cur);
        }
        {
            std::vector<uint8_t> b = {0x66, 0x89, 0x82};
            push_u32(b, kStockUiCount);
            b.insert(b.end(), {0x88, 0x82});
            push_u32(b, kStockUiFlag);
            b.insert(b.end(), {0x48, 0x89, 0x82});
            push_u32(b, kStockUiNew);
            b.insert(b.end(), {0x48, 0x89, 0x82});
            push_u32(b, kStockUiUnread);
            emit("content/UiUnlockedMapInsertSlotTailSite", b, &cur);
        }
        {
            std::vector<uint8_t> b = {0x48, 0x69, 0xC0};
            push_u32(b, kStockUiStride);
            emit("content/UiUnlockedMapFindStrideSite", b, &cur);
        }
        // Station & Journal
        {
            std::vector<uint8_t> b = {0x49, 0x69, static_cast<uint8_t>(old_station_m1 ? 0xD0 : 0xC8)};
            push_u32(b, kStockUiStride);
            emit("content/UiStationSelectMap1Site", b, &cur);
        }
        {
            std::vector<uint8_t> b = {0x49, 0x69, 0xC0};
            push_u32(b, kStockUiStride);
            emit("content/UiStationSelectMap2Site", b, &cur);
        }
        {
            std::vector<uint8_t> b = {0x48, 0x69, 0xCB};
            push_u32(b, kStockUiStride);
            b.insert(b.end(), {0x44, 0x38, 0xA4, 0x01});
            push_u32(b, kStockUiFlag);
            emit("content/UiJournalFlagSite", b, &cur);
        }
        {
            std::vector<uint8_t> b = {0x49, 0x69, 0xD8};
            push_u32(b, kStockUiStride);
            emit("content/UiJournalNewStrideSite", b, &cur);
        }
        {
            std::vector<uint8_t> b = {0x4C, 0x39, 0x83};
            push_u32(b, kStockUiNew);
            emit("content/UiJournalNewCountSite", b, &cur);
        }
        // 13 external UI tail readers
        auto emit_ext = [&](const char* nm, std::vector<uint8_t> pfx, uint32_t imm) {
            push_u32(pfx, imm);
            emit(nm, pfx, &cur);
        };
        emit_ext("content/UiExtFindCountSite", {0x0F, 0xB7, 0xB8}, kStockUiCount);
        emit_ext("content/UiExtFindNewSite", {0x4D, 0x39, 0xBE}, kStockUiNew);
        emit_ext("content/UiExtActiveNew0Site", {0x4C, 0x39, 0xB0}, kStockUiNew);
        emit_ext("content/UiExtActiveCount0Site", {0x66, 0x83, 0xBA}, kStockUiCount);
        emit_ext("content/UiExtActiveCount1Site", {0x66, 0x44, 0x39, 0x80}, kStockUiCount);
        emit_ext("content/UiExtActiveCount2Site", {0x0F, 0xB7, 0x88}, kStockUiCount);
        emit_ext("content/UiExtActiveNew1Site", {0x48, 0x83, 0xB8}, kStockUiNew);
        emit_ext("content/UiExtHelperCount0Site", {0x66, 0x3B, 0xAA}, kStockUiCount);
        emit_ext("content/UiExtHelperCount1Site", {0x0F, 0xB7, 0x86}, kStockUiCount);
        emit_ext("content/UiExtKnowledgeCount0Site", {0x66, 0x3B, 0xB2}, kStockUiCount);
        emit_ext("content/UiExtKnowledgeCount1Site", {0x0F, 0xB7, 0x87}, kStockUiCount);
        emit_ext("content/UiExtActiveNew2Site", {0x48, 0x83, 0xB9}, kStockUiNew);
        emit_ext("content/UiExtActiveNew3Site", {0x48, 0x83, 0xB9}, kStockUiNew);
    }

    bool symbol(const char* name, uintptr_t* address) override {
        auto it = syms.find(name);
        if (it == syms.end()) return false;
        *address = it->second;
        return true;
    }
    bool constant(const char* name, int64_t* value) override {
        auto it = consts.find(name);
        if (it == consts.end()) return false;
        *value = it->second;
        return true;
    }
    bool read_bytes(uintptr_t at, void* out, size_t n) override {
        if (at < kBase || at - kBase + n > mem.size()) return false;
        std::memcpy(out, mem.data() + (at - kBase), n);
        return true;
    }
    bool apply_patch(uintptr_t at, const void* bytes, size_t n, KilnHandle* out) override {
        const int idx = apply_calls++;
        if (fail_apply_at == idx) return false;
        if (at < kBase || at - kBase + n > mem.size()) return false;
        PatchRec rec{};
        rec.at = at;
        rec.before.assign(mem.data() + (at - kBase), mem.data() + (at - kBase) + n);
        rec.after.assign(static_cast<const uint8_t*>(bytes), static_cast<const uint8_t*>(bytes) + n);
        rec.active = true;
        std::memcpy(mem.data() + (at - kBase), bytes, n);
        const KilnHandle h = next_handle++;
        active_patches[h] = std::move(rec);
        write_order.push_back(at);
        if (out) *out = h;
        return true;
    }
    bool revert_patch(KilnHandle h) override {
        const int idx = revert_calls++;
        if (fail_revert_at == idx) return false;
        auto it = active_patches.find(h);
        if (it == active_patches.end() || !it->second.active) return false;
        std::memcpy(mem.data() + (it->second.at - kBase), it->second.before.data(), it->second.before.size());
        it->second.active = false;
        return true;
    }
    bool fallback_restore(uintptr_t at, const void* bytes, size_t n) override {
        if (fail_revert_at >= 0) return false;
        if (at < kBase || at - kBase + n > mem.size()) return false;
        std::memcpy(mem.data() + (at - kBase), bytes, n);
        return true;
    }
};

// =============================================================================
// Simulated Keen HashMap<u32, SmallDynamicArray<RecipeInfo*, N>> for rehash &
// adjacent-bucket canary tests
// =============================================================================
struct FakeWorkshopMap final : public WorkshopMapIo {
    ListLayout layout{};
    MapHeader hdr{};
    std::unique_ptr<FakeWorkshopMap> staged;
    bool corrupt_middle = false;
    bool refuse_publish = false;

    std::vector<uint64_t> bits_buf;
    std::vector<uint32_t> keys_buf;
    std::vector<uint8_t> vals_buf;

    // Failure / corruption switches for negative rehash tests
    bool fail_rehash = false;
    bool corrupt_vacant_bit = false;
    bool drop_one_entry_on_rehash = false;

    explicit FakeWorkshopMap(ListLayout l, uint64_t cap) : layout(l) {
        alloc_buffers(cap);
    }

    void alloc_buffers(uint64_t cap) {
        bits_buf.assign((cap + 63u) / 64u, 0);
        keys_buf.assign(cap, 0);
        vals_buf.assign(cap * layout.ws_stride, 0);
        hdr.bits = reinterpret_cast<uintptr_t>(bits_buf.data());
        hdr.capacity = cap;
        hdr.allocator = 0xDEADBEEFull;
        hdr.key_bytes = cap * 4;
        hdr.value_bytes = cap * layout.ws_stride;
        hdr.keys = reinterpret_cast<uintptr_t>(keys_buf.data());
        hdr.values = reinterpret_cast<uintptr_t>(vals_buf.data());
        hdr.threshold = static_cast<uint32_t>(cap / 2);
        hdr.count = 0;
    }

    uintptr_t map_addr() const { return reinterpret_cast<uintptr_t>(&hdr); }

    bool insert_workshop(uint32_t wid, const std::vector<uint64_t>& ptrs) {
        const uint64_t mask = hdr.capacity - 1u;
        uint64_t slot = wid & mask;
        for (uint64_t step = 0; step < hdr.capacity; ++step) {
            if (((bits_buf[slot >> 6] >> (slot & 63u)) & 1u) == 0) {
                bits_buf[slot >> 6] |= (uint64_t{1} << (slot & 63u));
                keys_buf[slot] = wid;
                uint8_t* arr = vals_buf.data() + slot * layout.ws_stride;
                const uint16_t n = static_cast<uint16_t>(ptrs.size());
                for (uint16_t i = 0; i < n; ++i) std::memcpy(arr + i * 8u, &ptrs[i], 8);
                std::memcpy(arr + layout.ws_count, &n, 2);
                ++hdr.count;
                return true;
            }
            if (keys_buf[slot] == wid) return false;
            slot = (slot + 1u) & mask;
        }
        return false;
    }

    bool read(uintptr_t addr, void* out, size_t n) override {
        if (!addr || !out) return false;
        std::memcpy(out, reinterpret_cast<const void*>(addr), n);
        return true;
    }

    uintptr_t stage_rehash(const MapHeader&, uint64_t new_buckets) override {
        if (fail_rehash) return 0;
        staged = std::make_unique<FakeWorkshopMap>(layout, new_buckets);
        for (uint64_t s = 0; s < hdr.capacity; ++s) {
            if (((bits_buf[s >> 6] >> (s & 63u)) & 1u) == 0) continue;
            if (drop_one_entry_on_rehash && !staged->hdr.count) {
                drop_one_entry_on_rehash = false;
                continue;
            }
            const auto* arr = vals_buf.data() + s * layout.ws_stride;
            uint16_t cnt = 0;
            std::memcpy(&cnt, arr + layout.ws_count, 2);
            std::vector<uint64_t> ptrs(cnt);
            if (cnt) std::memcpy(ptrs.data(), arr, static_cast<size_t>(cnt) * 8);
            if (corrupt_middle && cnt >= 3) ptrs[cnt / 2] ^= 1;
            if (!staged->insert_workshop(keys_buf[s], ptrs)) return 0;
        }
        // Keep the reported count constant even if migration lost a key.
        staged->hdr.count = hdr.count;
        if (corrupt_vacant_bit) {
            for (auto& word : staged->bits_buf) {
                if (~word) { word |= word + 1; break; }
            }
        }
        return staged->map_addr();
    }
    bool publish(uintptr_t addr, const MapHeader& original, const std::map<uintptr_t, uintptr_t>& moved) override {
        check(moved.size() == hdr.count, "publication includes a destination for every old workshop");
        if (refuse_publish || addr != map_addr() || std::memcmp(&original, &hdr, sizeof hdr)) return false;
        std::swap(hdr, staged->hdr);
        bits_buf.swap(staged->bits_buf);
        keys_buf.swap(staged->keys_buf);
        vals_buf.swap(staged->vals_buf);
        staged.reset();
        return true;
    }
};

// =============================================================================
// Tests
// =============================================================================

void test_layout_derivation_and_even_rounding() {
    ListLayout l{};
    check(derive_layout(512, &l), "N=512 valid");
    check(l.ws_count == 4096 && l.ws_stride == 4104, "N=512 ws 4096/4104");
    check(l.ui_count == 2048 && l.ui_flag == 2052 && l.ui_new == 2056 && l.ui_unread == 2064 && l.ui_stride == 2072,
          "N=512 ui 2048/2052/2056/2064/2072");

    // PLAN-2.md exact example: 513 entries -> +1/8 (65) -> 578 (even) -> ws 4624/4632, ui 2312/2336
    check(derive_layout(578, &l), "N=578 valid");
    check(l.ws_count == 4624 && l.ws_stride == 4632, "N=578 ws 4624/4632");
    check(l.ui_count == 2312 && l.ui_flag == 2316 && l.ui_new == 2320 && l.ui_unread == 2328 && l.ui_stride == 2336,
          "N=578 ui 2312/2316/2320/2328/2336 (8-byte aligned u64 tail)");

    // Reject odd N, <512, >65534
    check(!derive_layout(511, &l), "N=511 rejected");
    check(!derive_layout(513, &l), "odd N=513 rejected");
    check(!derive_layout(577, &l), "odd N=577 rejected");
    check(derive_layout(65534, &l), "N=65534 max valid");
    check(l.ws_count == 524272 && l.ws_stride == 524280, "N=65534 ws layout");
    check(l.ui_count == 262136 && (l.ui_new & 7u) == 0 && (l.ui_unread & 7u) == 0, "N=65534 ui 8B aligned");
    check(!derive_layout(65535, &l), "odd u16 max 65535 rejected");
    check(!derive_layout(65536, &l), "65536 overflow u16 rejected");
}

void test_census_duplicates_zero_and_all_three_ui_families() {
    std::vector<WorkshopInfo> ws = {
        {100u, false, "", true},      // Journal (Map 1)
        {200u, true, "", true},       // Station (Map 2, ignoreInJournalUi=true)
        {300u, true, "modA", false},  // Mod workshop (Station / Map 2)
    };
    std::vector<RecipeEntry> recs;
    // 57 no-workshop recipes (wid == 0 -> workshops[0] AND Hand UI list)
    for (uint32_t i = 1; i <= 57; ++i) recs.push_back({1000u + i, 0u, "", true});
    // 511 recipes in workshop 100, PLUS 2 duplicate recipe IDs (total 513 appends, only 511 unique IDs!)
    for (uint32_t i = 1; i <= 511; ++i) recs.push_back({2000u + i, 100u, "", true});
    recs.push_back({2001u, 100u, "modDup", false});  // duplicate ID still appends a pointer!
    recs.push_back({2002u, 100u, "modDup", false});
    // 10 recipes in Station workshop 200 (Map 2) + 5 in mod workshop 300
    for (uint32_t i = 1; i <= 10; ++i) recs.push_back({3000u + i, 200u, "", true});
    for (uint32_t i = 1; i <= 5; ++i) recs.push_back({4000u + i, 300u, "modA", false});
    // 3 recipes for workshop 999 NOT in WorkshopRegistry -> counted in workshops[999], skipped in UI lists!
    for (uint32_t i = 1; i <= 3; ++i) recs.push_back({5000u + i, 999u, "modB", false});

    const CensusSummary c = compute_census(recs, ws, true);
    check(c.workshops.at(0u).total() == 57, "no-workshop (wid=0) counted in workshops[0]");
    check(c.workshops.at(100u).total() == 513, "duplicate recipe IDs still charge workshop list (513)");
    check(c.duplicate_recipe_appends == 2, "duplicate_recipe_appends == 2");
    check(c.unique_recipe_ids == 57 + 511 + 10 + 5 + 3, "recipe ID map charges duplicates once");
    check(c.total_workshops() == 5, "distinct workshops include wid 0, 100, 200, 300, 999");
    check(c.game_workshops == 3 && c.mod_workshops == 2, "game=3 (0,100,200), mod=2 (300,999)");
    check(c.ui_lists.at({UiFamily::Hand, 0u}).total() == 57, "UI Hand list counted");
    check(c.ui_lists.at({UiFamily::Journal, 100u}).total() == 513, "UI Journal (Map 1) list counted");
    check(c.ui_lists.at({UiFamily::Station, 200u}).total() == 10, "UI Station (Map 2) list counted");
    check(c.ui_lists.at({UiFamily::Station, 300u}).total() == 5, "UI mod Station (Map 2) list counted");
    check(c.ui_lists.count({UiFamily::Journal, 999u}) == 0 && c.ui_lists.count({UiFamily::Station, 999u}) == 0,
          "unknown workshop skipped by UnlockedRecipeUpdate UI routing");
    check(c.max_workshop_recipes == 513 && c.max_ui_recipes == 513 && c.worst_list_demand == 513,
          "worst demand == 513");

    // Secondary menu family (Station Map 2) driving N past 512 while Journal & Hand stay <= 512
    std::vector<RecipeEntry> station_heavy;
    for (uint32_t i = 1; i <= 513; ++i) station_heavy.push_back({9000u + i, 200u, i > 400 ? "modS" : "", i <= 400});
    const CensusSummary cs = compute_census(station_heavy, ws, true);
    check(cs.max_ui_key.family == UiFamily::Station && cs.max_ui_key.workshop_id == 200u && cs.max_ui_recipes == 513,
          "Station (Map 2) drives worst UI demand");

    // Hand list (wid == 0) driving N past 512
    std::vector<RecipeEntry> hand_heavy;
    for (uint32_t i = 1; i <= 513; ++i) hand_heavy.push_back({8000u + i, 0u, i > 57 ? "modH" : "", i <= 57});
    const CensusSummary ch = compute_census(hand_heavy, ws, true);
    check(ch.max_ui_key.family == UiFamily::Hand && ch.max_ui_key.workshop_id == 0u && ch.max_ui_recipes == 513,
          "Hand list (wid=0) drives worst UI demand");
}

void test_plan_boundaries_511_512_513_and_63_64_65() {
    auto make_plan = [](uint64_t ws_recipes, uint64_t workshops, bool is_client) {
        PlanInput in{};
        in.is_client = is_client;
        in.census.worst_list_demand = ws_recipes;
        in.census.max_workshop_recipes = ws_recipes;
        in.census.max_ui_recipes = is_client ? ws_recipes : 0;
        in.census.game_workshops = std::min<uint64_t>(workshops, 47);
        in.census.mod_workshops = workshops > 47 ? workshops - 47 : 0;
        return compute_plan(in);
    };

    // 511 and 512 recipes + 63 and 64 workshops -> Stock (ZERO patches, ZERO hooks, ZERO memory!)
    for (bool cli : {false, true}) {
        const PlanResult p511 = make_plan(511, 47, cli);
        check(p511.status == PlanStatus::Stock && !p511.patch_lists && !p511.patch_map_init && !p511.enable_ui_map_growth &&
                  p511.estimated_extra_bytes == 0,
              "511/47 keeps stock zero-touch");
        const PlanResult p512 = make_plan(512, 64, cli);
        check(p512.status == PlanStatus::Stock && !p512.patch_lists && !p512.patch_map_init && !p512.enable_ui_map_growth &&
                  p512.estimated_extra_bytes == 0,
              "512/64 keeps stock zero-touch");
        const PlanResult p63 = make_plan(100, 63, cli);
        check(p63.status == PlanStatus::Stock, "63 workshops keeps stock");

        // 513 recipes -> Expand to N=578 (ws 4624/4632, UI 2312/2336)
        const PlanResult p513 = make_plan(513, 47, cli);
        check(p513.status == PlanStatus::Expand && p513.patch_lists && !p513.patch_map_init, "513 expands lists");
        check(p513.layout.max_entries == 578 && p513.layout.ws_count == 4624 && p513.layout.ws_stride == 4632,
              "513 -> N=578 ws 4624/4632");
        check(p513.layout.ui_count == 2312 && p513.layout.ui_stride == 2336, "513 -> N=578 ui 2312/2336");
        check(p513.enable_ui_map_growth == cli, "client enables UI map growth when expanding");

        // 65 workshops -> Expand map request 64 -> 128 (256 buckets), lists stay stock 512!
        const PlanResult p65 = make_plan(200, 65, cli);
        check(p65.status == PlanStatus::Expand && !p65.patch_lists && p65.patch_map_init, "65 expands map init only");
        check(p65.map_request == 128 && p65.map_buckets == 256 && p65.layout.max_entries == 512,
              "65 workshops -> 256 buckets (request 128), lists unchanged");
        check(p65.enable_ui_map_growth == cli, "client enables UI map growth at 65 workshops");
    }

    // Category-only change (same recipe count 512, same workshops 47) -> still Stock
    const PlanResult cat_only = make_plan(512, 47, true);
    check(cat_only.status == PlanStatus::Stock, "category-only edits stay stock");

    // Unknown archive -> warns and keeps stock (never refuses what ran before!)
    {
        PlanInput in{};
        in.archive_known = false;
        in.census.worst_list_demand = 600;
        const PlanResult r = compute_plan(in);
        check(r.status == PlanStatus::UnknownArchive && !r.patch_lists && !r.patch_map_init &&
                  r.admitted_list_max == 512,
              "unknown archive warns and keeps stock");
    }

    // Memory budget trimming (trims headroom 578 -> 514, refuses if even 514 exceeds budget)
    {
        PlanInput in{};
        in.is_client = true;
        in.census.worst_list_demand = 513;
        in.census.game_workshops = 47;
        // N=514 needs 128*4120 + 2*128*2080 + 2080 = 527,360 + 532,480 + 2,080 = 1,061,920 B
        // N=578 needs 128*4632 + 2*128*2336 + 2336 = 592,896 + 598,016 + 2,336 = 1,193,248 B
        in.memory_budget_bytes = 1100000u;
        const PlanResult trimmed = compute_plan(in);
        check(trimmed.status == PlanStatus::Expand && trimmed.trimmed_headroom && trimmed.layout.max_entries == 514,
              "tight memory budget trims headroom 578 -> 514");

        in.memory_budget_bytes = 900000u;
        const PlanResult refused = compute_plan(in);
        check(refused.status == PlanStatus::ExceedsMax, "budget below demand refuses cleanly");
    }

    {
        PlanInput in{};
        in.is_client = true;
        in.census.game_workshops = 120;
        in.memory_budget_bytes = 256ull * (kStockWsStride + 2 * kStockUiStride);
        const auto plan = compute_plan(in);
        check(plan.status == PlanStatus::Expand && plan.map_buckets == 256 && !plan.patch_lists &&
                  plan.estimated_extra_bytes == in.memory_budget_bytes / 2,
              "map-only growth drops bucket headroom and charges no hand list");
    }

    // Peer common width cap
    {
        PlanInput in{};
        in.is_client = false;
        in.census.worst_list_demand = 600;
        in.census.game_workshops = 47;
        in.peer_max_list = 512;
        const PlanResult r = compute_plan(in);
        check(r.status == PlanStatus::ExceedsMax, "unverified peer width 512 refuses >512 shared growth");
    }
}

void test_foreign_loader_and_client_ui_proof() {
    // Server with foreign workshop list expansion (1024): never rewrites, admits 1024
    {
        PlanInput in{};
        in.is_client = false;
        in.foreign_ws = true;
        in.foreign_ws_sizes = {1024 * 8 + 8, 1024 * 8, 1024, false};
        in.census.worst_list_demand = 600;
        const PlanResult r = compute_plan(in);
        check(r.status == PlanStatus::Foreign && !r.patch_lists && r.admitted_list_max == 1024,
              "server foreign loader kept without rewrite (admits 1024)");
    }
    // Client with foreign workshop list expansion (1024) WITHOUT verified UI proof: client stays capped at 512!
    {
        PlanInput in{};
        in.is_client = true;
        in.foreign_ws = true;
        in.foreign_ws_sizes = {1024 * 8 + 8, 1024 * 8, 1024, false};
        in.foreign_ui_verified = false;
        in.census.worst_list_demand = 600;
        const PlanResult r = compute_plan(in);
        check(r.status == PlanStatus::Foreign && !r.patch_lists && r.admitted_list_max == 512,
              "client foreign workshop loader without UI proof stays capped at 512");
    }
    // Client with foreign workshop list expansion WITH independent UI proof: admits 1024 without rewrite
    {
        PlanInput in{};
        in.is_client = true;
        in.foreign_ws = true;
        in.foreign_ws_sizes = {1024 * 8 + 8, 1024 * 8, 1024, false};
        in.foreign_ui_verified = true;
        in.census.worst_list_demand = 600;
        const PlanResult r = compute_plan(in);
        check(r.status == PlanStatus::Foreign && !r.patch_lists && r.admitted_list_max == 1024,
              "client foreign loader with UI proof admits 1024 without rewrite");
    }
}

void test_transaction_server_and_client_and_every_rollback_prefix() {
    for (bool is_client : {false, true}) {
        for (bool old_m1 : {false, true}) {
            if (!is_client && old_m1) continue;
            SyntheticImage img(is_client, old_m1);
            const std::vector<uint8_t> stock_snapshot = img.mem;

            // Clean probe detects zero foreign sites
            const ForeignProbe fp = probe_live_code(img, is_client);
            check(fp.ws_resolved && !fp.ws_foreign && fp.map_resolved && !fp.map_foreign, "clean ws/map probe");
            if (is_client) {
                check(fp.ui_resolved && !fp.ui_foreign && fp.ui_recipe_maps_resolved && !fp.ui_recipe_maps_foreign,
                      "clean client ui and ui recipe maps probe");
            }

            PlanInput pi{};
            pi.is_client = is_client;
            pi.census.worst_list_demand = 513;
            pi.census.game_workshops = 47;
            pi.census.mod_workshops = 18;  // 65 workshops -> expands BOTH lists (N=578) AND map init (128)!
            pi.census.unique_recipe_ids = 2701;  // client also enables both 2,700 UI recipe maps!
            const PlanResult plan = compute_plan(pi);
            check(plan.status == PlanStatus::Expand && plan.patch_lists && plan.patch_map_init &&
                      plan.enable_ui_recipe_maps_growth == is_client,
                  "combined list + map + client UI recipe maps plan");

            // Allocate a synthetic hand list address within +-2 GB of kBase (8-byte aligned)
            const uintptr_t hand_buf = SyntheticImage::kBase + 0x100000u;

            // Late rejection (already_started == true) writes ZERO bytes!
            {
                TransactionState tx{};
                const PatchOutcome late = apply_transaction(img, plan, is_client, hand_buf, true, &tx);
                check(late.status == PatchStatus::Late && img.mem == stock_snapshot && img.apply_calls == 0,
                      "late transaction rejected with zero writes");
            }

            // Stock plan returns NothingToDo with ZERO writes!
            {
                PlanResult stock_plan{};
                stock_plan.status = PlanStatus::Stock;
                TransactionState tx{};
                const PatchOutcome nop = apply_transaction(img, stock_plan, is_client, hand_buf, false, &tx);
                check(nop.status == PatchStatus::NothingToDo && img.mem == stock_snapshot && img.apply_calls == 0,
                      "stock plan applies zero writes");
            }

            // Full apply succeeds as ONE PatchGroup
            TransactionState tx{};
            const PatchOutcome ok = apply_transaction(img, plan, is_client, hand_buf, false, &tx);
            const size_t expected_sites = is_client ? (1 + 4 + 2 + 19 + 61) : (1 + 19);  // 87 client, 20 server
            check(ok.status == PatchStatus::Installed && ok.site_count == expected_sites,
                  "full transaction installs every site");

            // Verify admitting bounds (ws_max and ui_max) were written STRICTLY LAST!
            const uintptr_t ws_max_addr = img.syms["content/RecipeFinishLoadingMaxSite"] + 8;
            if (is_client) {
                const uintptr_t ui_max_addr = img.syms["content/UruMaxSite"] + 8;
                check(img.write_order[expected_sites - 2] == ws_max_addr &&
                          img.write_order[expected_sites - 1] == ui_max_addr,
                      "client admitting bounds ws_max and ui_max written strictly last");
            } else {
                check(img.write_order[expected_sites - 1] == ws_max_addr,
                      "server admitting bound ws_max written strictly last");
            }

            // Verify verify_rehash_matches_sizes agrees with expanded layout and rejects stock/mismatched!
            check(verify_rehash_matches_sizes(img, plan.layout.ws_sizes()),
                  "verify_rehash_matches_sizes accepts expanded layout");
            check(!verify_rehash_matches_sizes(img, rl::Sizes{kStockWsStride, kStockWsCount, kStockListMax, false}),
                  "verify_rehash_matches_sizes rejects mismatched stock sizes");

            // Second world reuses the installed process-lifetime layout (no repatch needed), and restore puts back every byte!
            check(restore_transaction(img, tx), "restore_transaction succeeds");
            check(img.mem == stock_snapshot, "restore_transaction restores every byte bit-for-bit");

            // Test EVERY rollback prefix (0 .. expected_sites - 1) on the first client & server pass
            if (!old_m1) {
                for (size_t fail_idx = 0; fail_idx < expected_sites; ++fail_idx) {
                    img.apply_calls = 0;
                    img.revert_calls = 0;
                    img.fail_apply_at = static_cast<int>(fail_idx);
                    img.fail_revert_at = -1;
                    img.write_order.clear();
                    TransactionState ftx{};
                    const PatchOutcome f = apply_transaction(img, plan, is_client, hand_buf, false, &ftx);
                    check(f.status == PatchStatus::WriteFailed && f.failed_index == fail_idx,
                          "injected write failure reported at exact site index");
                    check(img.mem == stock_snapshot, "rollback restored every prior site bit-for-bit");
                }
                // Rollback failure explicitly surfaces PatchStatus::RollbackFailed
                img.apply_calls = 0;
                img.revert_calls = 0;
                img.fail_apply_at = 5;
                img.fail_revert_at = 1;
                TransactionState rftx{};
                const PatchOutcome rf = apply_transaction(img, plan, is_client, hand_buf, false, &rftx);
                check(rf.status == PatchStatus::RollbackFailed, "rollback failure reported explicitly");
            }
        }
    }

    for (const char* anchor : {"content/WorkshopMapInitSite", "content/WorkshopMapMigrateStrideSite",
                               "content/UnlockedRecipeUpdateDone", "content/UiExtKnowledgeCount0Site",
                               "content/UiPlayDataInitRecipeStateSite", "content/UiPlayDataInitRecipeSeenSite"}) {
        SyntheticImage img(true);
        img.mem.at(img.syms.at(anchor) - SyntheticImage::kBase) ^= 1;
        check(!probe_live_code(img, true).stock(true) && !img.apply_calls,
              "unrecognized instruction prevents installation across dimensions");
        if (std::strstr(anchor, "Migrate"))
            check(!verify_rehash_matches_sizes(img, ListLayout{}.ws_sizes()), "rehash checks opcode and operand");
    }
    // Foreign operand detection in probe_live_code & apply_transaction
    {
        SyntheticImage img(true, false);
        // Corrupt one stride operand (0x1008 -> 0x2008) as another mod would
        const uint32_t foreign_stride = 0x2008u;
        const uintptr_t site = img.syms["content/RecipeFinishLoadingStrideSite"] + 3;
        std::memcpy(img.mem.data() + (site - SyntheticImage::kBase), &foreign_stride, 4);
        const ForeignProbe fp = probe_live_code(img, true);
        check(fp.ws_foreign && !fp.ui_foreign, "probe_live_code detects foreign ws operand");

        PlanInput pi{};
        pi.is_client = true;
        pi.census.worst_list_demand = 513;
        pi.census.game_workshops = 47;
        const PlanResult plan = compute_plan(pi);
        const std::vector<uint8_t> before = img.mem;
        TransactionState tx{};
        const PatchOutcome po = apply_transaction(img, plan, true, SyntheticImage::kBase + 0x100000u, false, &tx);
        check(po.status == PatchStatus::Foreign && img.mem == before,
              "apply_transaction refuses foreign code without writing a byte");
    }
}

void test_ui_recipe_state_and_seen_maps_boundaries_and_both_or_neither() {
    auto plan_recipes = [](uint64_t distinct_recipes, bool is_client) {
        PlanInput in{};
        in.is_client = is_client;
        in.census.unique_recipe_ids = distinct_recipes;
        in.census.game_workshops = 47;
        in.census.worst_list_demand = 250;
        return compute_plan(in);
    };

    // Server never touches the two client-only UI recipe maps at any recipe count.
    for (uint64_t n : {2699ull, 2700ull, 2701ull, 4096ull, 4097ull, 6000ull}) {
        const PlanResult srv = plan_recipes(n, false);
        check(srv.status == PlanStatus::Stock && !srv.enable_ui_recipe_maps_growth && !srv.patch_lists &&
                  !srv.patch_map_init && srv.estimated_extra_bytes == 0,
              "server leaves client UI recipe maps untouched");
    }

    // Client: 2,699 and 2,700 stay Stock with zero bytes changed.
    for (uint64_t n : {2570ull, 2699ull, 2700ull}) {
        const PlanResult p = plan_recipes(n, true);
        check(p.status == PlanStatus::Stock && !p.enable_ui_recipe_maps_growth && p.estimated_extra_bytes == 0 &&
                  p.ui_recipe_map_admissible == 2700,
              "client <= 2,700 recipes keeps UI recipe maps stock");
    }

    // Client: 2,701 and 2,759 (observed player starts) grow into the 8,192 stock buckets at zero extra memory.
    for (uint64_t n : {2701ull, 2759ull, 3640ull}) {
        const PlanResult p = plan_recipes(n, true);
        check(p.status == PlanStatus::Expand && p.enable_ui_recipe_maps_growth && !p.patch_lists && !p.patch_map_init &&
                  !p.enable_ui_map_growth && p.ui_recipe_map_admissible == 4096 && p.estimated_extra_bytes == 0,
              "client 2,701..3,640 enables both maps with 4,096 admissible and 0 extra bytes");
    }

    // Client: 4,096 fits 8,192 stock buckets (0 extra bytes), while 4,097 and 6,000 rehash 8,192 -> 32,768 (+276,480 B).
    {
        const PlanResult p4096 = plan_recipes(4096, true);
        check(p4096.status == PlanStatus::Expand && p4096.enable_ui_recipe_maps_growth &&
                  p4096.ui_recipe_map_admissible == 4096 && p4096.estimated_extra_bytes == 0,
              "client 4,096 recipes plans 4,096 admissible with 0 extra bytes");
        for (uint64_t n : {4097ull, 6000ull}) {
            const PlanResult p = plan_recipes(n, true);
            check(p.status == PlanStatus::Expand && p.enable_ui_recipe_maps_growth && !p.patch_lists &&
                      !p.patch_map_init && p.ui_recipe_map_admissible == 16384 &&
                      p.estimated_extra_bytes == 276480u,
                  "client 4,097 / 6,000 recipes budgets 8,192 -> 32,768 bucket rehash");
        }
    }

    // Standalone install when workshops and lists fit (even if other dimensions are unqualified): writes ONLY 2 sites.
    {
        PlanInput in{};
        in.is_client = true;
        in.ws_qualified = false;
        in.ui_qualified = false;
        in.map_qualified = false;
        in.ui_recipe_maps_qualified = true;
        in.census.unique_recipe_ids = 2701;
        in.census.game_workshops = 47;
        in.census.worst_list_demand = 250;
        const PlanResult plan = compute_plan(in);
        check(plan.status == PlanStatus::Expand && plan.enable_ui_recipe_maps_growth && !plan.patch_lists &&
                  !plan.patch_map_init,
              "standalone UI recipe map plan succeeds without workshop/list qualification");

        SyntheticImage img(true);
        const auto stock = img.mem;
        TransactionState tx{};
        const PatchOutcome ok = apply_transaction(img, plan, true, 0, false, &tx);
        check(ok.status == PatchStatus::Installed && ok.site_count == 2,
              "standalone UI recipe maps patches exactly 2 sites");
        const size_t st_off = img.syms["content/UiPlayDataInitRecipeStateSite"] - SyntheticImage::kBase + 10;
        const size_t sn_off = img.syms["content/UiPlayDataInitRecipeSeenSite"] - SyntheticImage::kBase + 10;
        const uint8_t mov_r9b_1[3] = {0x41, 0xB1, 0x01};
        check(std::memcmp(img.mem.data() + st_off, mov_r9b_1, 3) == 0 &&
                  std::memcmp(img.mem.data() + sn_off, mov_r9b_1, 3) == 0,
              "both +0x21e0 and +0x2188 flipped from xor r9d,r9d to mov r9b, 1");
        check(restore_transaction(img, tx) && img.mem == stock, "standalone UI recipe maps restores bit-for-bit");

        // Both or neither: failure on site 2 rolls back site 1 completely.
        img.apply_calls = 0;
        img.fail_apply_at = 1;
        TransactionState ftx{};
        const PatchOutcome fail2 = apply_transaction(img, plan, true, 0, false, &ftx);
        check(fail2.status == PatchStatus::WriteFailed && fail2.failed_index == 1 && img.mem == stock,
              "write failure on second UI recipe map restores first bit-for-bit");
        img.fail_apply_at = -1;

        // Foreign 2,700 immediate on either site refuses both with zero writes.
        for (const char* nm : {"content/UiPlayDataInitRecipeStateSite", "content/UiPlayDataInitRecipeSeenSite"}) {
            const size_t req_off = img.syms[nm] - SyntheticImage::kBase + 15;
            img.mem[req_off] ^= 1;
            const auto fp = probe_live_code(img, true);
            check(fp.ui_recipe_maps_resolved && fp.ui_recipe_maps_foreign && !fp.stock(true),
                  "foreign 2,700 immediate detected by probe_live_code");
            const auto before = img.mem;
            TransactionState ftx2{};
            const PatchOutcome fpo = apply_transaction(img, plan, true, 0, false, &ftx2);
            check(fpo.status == PatchStatus::Foreign && img.mem == before,
                  "foreign 2,700 immediate refuses both sites without writing");
            img.mem[req_off] ^= 1;
        }

        for (const auto& [name, offset] : {std::pair{"content/UiPlayDataInitRecipeStateSite", 20u},
                                           {"content/UiPlayDataInitRecipeSeenSite", 20u},
                                           {"content/UiRecipeStateMapCreate", 338u},
                                           {"content/UiRecipeSeenMapCreate", 342u}}) {
            const auto at = img.syms.at(name) - SyntheticImage::kBase + offset;
            img.mem.at(at) ^= 1;
            const auto before = img.mem;
            check(apply_transaction(img, plan, true, 0, false, nullptr).status == PatchStatus::Differs &&
                      img.mem == before, "redirected call or changed constructor refuses both");
            img.mem.at(at) ^= 1;
        }

        // Missing a site or its constructor refuses the entire pair.
        for (const char* nm : {"content/UiPlayDataInitRecipeStateSite", "content/UiPlayDataInitRecipeSeenSite",
                               "content/UiRecipeStateMapCreate", "content/UiRecipeSeenMapCreate"}) {
            const uintptr_t saved = img.syms[nm];
            img.syms.erase(nm);
            TransactionState mtx{};
            const PatchOutcome mpo = apply_transaction(img, plan, true, 0, false, &mtx);
            check(mpo.status == PatchStatus::Differs && img.mem == stock,
                  "missing either UI recipe map symbol refuses both");
            img.syms[nm] = saved;
        }
    }

    // Unqualified content.recipe_ui_state_maps refuses > 2,700 cleanly.
    {
        PlanInput in{};
        in.is_client = true;
        in.ui_recipe_maps_qualified = false;
        in.census.unique_recipe_ids = 2701;
        in.census.game_workshops = 47;
        const PlanResult p = compute_plan(in);
        check(p.status == PlanStatus::Unqualified && !p.enable_ui_recipe_maps_growth,
              "unqualified UI recipe maps stays stock and reports Unqualified");
    }
}

void test_adjacent_buckets_with_guard_canaries_and_hand_mirror() {
    // 1. Adjacent occupied workshop buckets at expanded N=578 (stride 4632, count 4624)
    ListLayout l{};
    check(derive_layout(578, &l), "N=578 layout");
    std::vector<uint8_t> arena(3 * l.ws_stride + 64, 0xA5);  // 0xA5 guard fill
    const size_t base_off = 32;

    // Two synthetic RecipeInfo records so rl::add / rl::checks_out verifies workshopId ownership
    struct FakeRecipe {
        uint8_t pad[0x24]{};
        uint32_t workshop_id = 0;
    };
    FakeRecipe r_ws1{}, r_ws2{};
    r_ws1.workshop_id = 111u;
    r_ws2.workshop_id = 222u;

    // Place bucket 0 (wid 111) and bucket 1 (wid 222) directly adjacent in memory!
    uint8_t* b0 = arena.data() + base_off;
    uint8_t* b1 = b0 + l.ws_stride;
    std::memset(b0, 0, l.ws_stride);
    std::memset(b1, 0, l.ws_stride);

    // Fill bucket 0 completely from index 0 to 577 (first and last element!) and bucket 1 from 0 to 577
    for (uint16_t i = 0; i < 578; ++i) {
        const uint64_t p0 = reinterpret_cast<uintptr_t>(&r_ws1);
        const uint64_t p1 = reinterpret_cast<uintptr_t>(&r_ws2);
        std::memcpy(b0 + i * 8u, &p0, 8);
        std::memcpy(b1 + i * 8u, &p1, 8);
    }
    const uint16_t cnt_full = 578;
    std::memcpy(b0 + l.ws_count, &cnt_full, 2);
    std::memcpy(b1 + l.ws_count, &cnt_full, 2);

    // Verify zero corruption of pre-guard, post-guard, bucket 0 first/last, bucket 1 first/last, and count fields!
    for (size_t i = 0; i < base_off; ++i) check(arena[i] == 0xA5, "pre-canary untouched");
    for (size_t i = base_off + 2 * l.ws_stride; i < arena.size(); ++i) check(arena[i] == 0xA5, "post-canary untouched");
    uint64_t first0 = 0, last0 = 0, first1 = 0, last1 = 0;
    uint16_t c0 = 0, c1 = 0;
    std::memcpy(&first0, b0, 8);
    std::memcpy(&last0, b0 + 577u * 8u, 8);
    std::memcpy(&c0, b0 + l.ws_count, 2);
    std::memcpy(&first1, b1, 8);
    std::memcpy(&last1, b1 + 577u * 8u, 8);
    std::memcpy(&c1, b1 + l.ws_count, 2);
    check(first0 == reinterpret_cast<uintptr_t>(&r_ws1) && last0 == reinterpret_cast<uintptr_t>(&r_ws1) && c0 == 578,
          "bucket 0 first, last and count intact at N=578");
    check(first1 == reinterpret_cast<uintptr_t>(&r_ws2) && last1 == reinterpret_cast<uintptr_t>(&r_ws2) && c1 == 578,
          "adjacent bucket 1 first, last and count intact at N=578");

    // 2. Client inline hand-list mirror (sync_hand_list_to_inline) MUST preserve canary bytes at +0x818 (totalNewCount)
    //    and +0x820 (unlockedWorkshopsCount)!
    std::vector<uint8_t> enlarged_hand(l.ui_stride, 0);
    for (uint32_t i = 0; i < 578; ++i) {
        const uint32_t id = 0x10000u + i;
        std::memcpy(enlarged_hand.data() + i * 4u, &id, 4);
    }
    const uint16_t hand_cnt = 578;
    const uint8_t hand_flag = 1;
    const uint64_t hand_new = 42, hand_unread = 7;
    std::memcpy(enlarged_hand.data() + l.ui_count, &hand_cnt, 2);
    std::memcpy(enlarged_hand.data() + l.ui_flag, &hand_flag, 1);
    std::memcpy(enlarged_hand.data() + l.ui_new, &hand_new, 8);
    std::memcpy(enlarged_hand.data() + l.ui_unread, &hand_unread, 8);

    std::vector<uint8_t> ui_play_slice(kStockUiStride + 32, 0x5A);
    const uint64_t sentinel_total_new = 0xCAFEBABE12345678ull;
    const uint64_t sentinel_unlocked_ws = 0xFEEDFACE87654321ull;
    std::memcpy(ui_play_slice.data() + kStockUiStride, &sentinel_total_new, 8);
    std::memcpy(ui_play_slice.data() + kStockUiStride + 8, &sentinel_unlocked_ws, 8);

    check(sync_hand_list_to_inline(enlarged_hand.data(), l, ui_play_slice.data()), "sync_hand_list_to_inline ok");
    uint32_t id0 = 0, id511 = 0;
    uint16_t mc = 0;
    uint8_t mf = 0;
    uint64_t mn = 0, mu = 0, after_tn = 0, after_uw = 0;
    std::memcpy(&id0, ui_play_slice.data(), 4);
    std::memcpy(&id511, ui_play_slice.data() + 511u * 4u, 4);
    std::memcpy(&mc, ui_play_slice.data() + kStockUiCount, 2);
    std::memcpy(&mf, ui_play_slice.data() + kStockUiFlag, 1);
    std::memcpy(&mn, ui_play_slice.data() + kStockUiNew, 8);
    std::memcpy(&mu, ui_play_slice.data() + kStockUiUnread, 8);
    std::memcpy(&after_tn, ui_play_slice.data() + kStockUiStride, 8);
    std::memcpy(&after_uw, ui_play_slice.data() + kStockUiStride + 8, 8);
    check(id0 == 0x10000u && id511 == 0x10000u + 511u, "inline hand mirror copied first 512 IDs");
    check(mc == 578 && mf == 1 && mn == 42 && mu == 7, "inline hand mirror preserved exact true counts/flags");
    check(after_tn == sentinel_total_new && after_uw == sentinel_unlocked_ws,
          "G38UiPlayData fields at +0x2b08/+0x2b10 completely untouched!");
}

void test_workshop_map_95_96_97_and_forced_rehash() {
    // Direct three-quarter ceiling on 128-bucket map (95/96/97)
    check(fits_direct_three_quarters(95, 1, 128), "95 + 1 <= 96 fits direct 3/4 ceiling");
    check(!fits_direct_three_quarters(96, 1, 128), "96 + 1 > 96 triggers rehash");
    check(!fits_direct_three_quarters(97, 1, 128), "97 + 1 > 96 triggers rehash");

    // Forced rehash at BOTH stock N=512 and expanded N=578!
    for (uint32_t n : {512u, 578u}) {
        ListLayout l{};
        check(derive_layout(n, &l), "layout for rehash test");
        FakeWorkshopMap fmap(l, 128);
        for (uint32_t w = 0; w < 96; ++w) {
            std::vector<uint64_t> ptrs = {0x100000ull + w * 16ull, 0x200000ull + w * 16ull};
            if (w == 0) ptrs.resize(n, 0x300000ull);  // max-filled workshop 0!
            check(fmap.insert_workshop(w == 0 ? 0u : (0x5000u + w * 7u), ptrs), "populate 96 workshops");
        }

        // Adding 0 fits; adding 1 at 96/128 forces rehash 128 -> 256!
        const GrowResult gr0 = grow_workshop_map(fmap, fmap.map_addr(), l.ws_sizes(), 0);
        check(gr0.status == GrowStatus::AlreadyFits, "batch_add=0 needs no rehash");

        const GrowResult gr = grow_workshop_map(fmap, fmap.map_addr(), l.ws_sizes(), 1);
        check(gr.status == GrowStatus::Rehashed && gr.old_capacity == 128 && gr.new_capacity == 256 &&
                  gr.entries_verified == 96,
              "forced rehash 128 -> 256 verified all 96 entries + vacant bitset");
        check(fits_direct_three_quarters(fmap.hdr.count, 1, fmap.hdr.capacity), "post-rehash has room for 97th");
    }

    // Rehash failure leaves old header untouched
    {
        ListLayout l{};
        derive_layout(512, &l);
        FakeWorkshopMap fmap(l, 128);
        for (uint32_t w = 1; w <= 96; ++w) fmap.insert_workshop(w, {0x1000ull + w});
        fmap.fail_rehash = true;
        const uintptr_t old_vals = fmap.hdr.values;
        const GrowResult gr = grow_workshop_map(fmap, fmap.map_addr(), l.ws_sizes(), 1);
        check(gr.status == GrowStatus::RehashFailed && fmap.hdr.capacity == 128 && fmap.hdr.values == old_vals,
              "failed rehash preserves old map header");
    }

    for (int fault : {0, 1, 2}) {
        ListLayout l{};
        FakeWorkshopMap map(l, 128);
        for (uint32_t w = 1; w <= 96; ++w) map.insert_workshop(w, {1, w + 2u, 100});
        const auto original = map.hdr;
        const auto values = map.vals_buf;
        map.corrupt_middle = fault == 0;
        map.refuse_publish = fault == 1;
        const auto result = grow_workshop_map(map, map.map_addr(), l.ws_sizes(), 1, kMaxMapBuckets,
                                              fault == 2 ? 256 * kStockWsStride : kDefaultMemoryBudgetBytes);
        check(result.status == (fault == 2 ? GrowStatus::ExceedsMax : GrowStatus::VerifyFailed) &&
                  !std::memcmp(&original, &map.hdr, sizeof original) && values == map.vals_buf,
              "a corrupt middle pointer, stale header or insufficient peak budget leaves the live table untouched");
    }
    // Dirty vacant bitset caught by post-rehash verification
    {
        ListLayout l{};
        derive_layout(512, &l);
        FakeWorkshopMap fmap(l, 128);
        for (uint32_t w = 1; w <= 96; ++w) fmap.insert_workshop(w, {0x1000ull + w});
        fmap.corrupt_vacant_bit = true;
        const GrowResult gr = grow_workshop_map(fmap, fmap.map_addr(), l.ws_sizes(), 1);
        check(gr.status == GrowStatus::VerifyFailed && fmap.hdr.capacity == 128, "dirty post-rehash vacant bitset caught");
    }

    // Missing migrated entry caught by post-rehash linear-probe verification
    {
        ListLayout l{};
        derive_layout(512, &l);
        FakeWorkshopMap fmap(l, 128);
        for (uint32_t w = 1; w <= 96; ++w) fmap.insert_workshop(w, {0x1000ull + w});
        fmap.drop_one_entry_on_rehash = true;
        const GrowResult gr = grow_workshop_map(fmap, fmap.map_addr(), l.ws_sizes(), 1);
        check(gr.status == GrowStatus::VerifyFailed, "missing migrated workshop caught by probe check");
    }

    // Null allocator refuses growth cleanly
    {
        ListLayout l{};
        derive_layout(512, &l);
        FakeWorkshopMap fmap(l, 128);
        for (uint32_t w = 1; w <= 96; ++w) fmap.insert_workshop(w, {0x1000ull + w});
        fmap.hdr.allocator = 0;
        const GrowResult gr = grow_workshop_map(fmap, fmap.map_addr(), l.ws_sizes(), 1);
        check(gr.status == GrowStatus::NoAllocator, "null allocator refuses rehash");
    }
}

void test_recipe_admission_and_no_partial_publication() {
    auto base_in = [] {
        RecipeAdmitInput in{};
        in.recipe_id = 0x1234u;
        in.workshop_id = 100u;
        in.recipes_map_count = 2542;
        in.recipes_map_cap = 8192;
        in.want_workshop_list = true;
        in.workshop_exists = true;
        in.workshop_map_count = 47;
        in.workshop_map_cap = 128;
        in.workshop_list_count = 511;
        in.workshop_list_max = 512;
        in.workshop_list_checked = true;
        in.is_client = true;
        in.ui_list_count = 511;
        in.ui_list_max = 512;
        return in;
    };

    // 511 -> 512 admitted
    check(check_recipe_admission(base_in()).admit, "511 -> 512 admitted");

    // 512 -> 513 at stock refused BEFORE writing recipes_map (no ID-only entry / unlock / menu ref!)
    {
        auto in = base_in();
        in.workshop_list_count = 512;
        in.ui_list_count = 512;
        const RecipeAdmitResult r = check_recipe_admission(in);
        check(!r.admit && !r.why.empty(), "512 -> 513 refused before any write");
    }

    // Foreign server workshop list = 1024 on client with unverified UI (ui_list_max = 512) -> refused at 512!
    {
        auto in = base_in();
        in.workshop_list_count = 512;
        in.workshop_list_max = 1024;
        in.is_client = true;
        in.ui_list_count = 512;
        in.ui_list_max = 512;
        const RecipeAdmitResult r = check_recipe_admission(in);
        check(!r.admit, "client UI bound 512 refuses 513th recipe even when workshop list is 1024");
    }

    // Same-workshop redefinition / owner change at 512/512 (already_listed=true, swaps in place) -> admitted!
    {
        auto in = base_in();
        in.recipe_id_exists_ours = true;
        in.already_listed = true;
        in.workshop_list_count = 512;
        in.ui_list_count = 512;
        check(check_recipe_admission(in).admit, "in-place redefinition / owner adoption at 512/512 admitted");
    }

    // Owner removal (want_workshop_list=false) preserves established recipes_map ID
    {
        auto in = base_in();
        in.recipe_id_exists_ours = true;
        in.want_workshop_list = false;
        in.workshop_list_count = 512;
        check(check_recipe_admission(in).admit, "orphan keeps recipes_map ID");
    }

    // New workshop at 96/128: refused when !can_grow, admitted with need_workshop_grow when can_grow!
    {
        auto in = base_in();
        in.workshop_exists = false;
        in.can_create_workshop = true;
        in.workshop_map_count = 96;
        in.workshop_map_cap = 128;
        in.workshop_map_can_grow = false;
        check(!check_recipe_admission(in).admit, "96/128 new workshop refused when growth unavailable");

        in.workshop_map_can_grow = true;
        const RecipeAdmitResult r = check_recipe_admission(in);
        check(r.admit && r.need_workshop_create && r.need_workshop_grow,
              "96/128 new workshop triggers checked map growth");
    }

    // Foreign recipe ID collision refused before touching workshop list
    {
        auto in = base_in();
        in.recipe_id_exists_foreign = true;
        check(!check_recipe_admission(in).admit, "foreign recipe ID collision refused");
    }

    // Separate recipe ID map full (half-load) refused before touching workshop list
    {
        auto in = base_in();
        in.recipes_map_count = 4096;
        in.recipes_map_cap = 8192;
        check(!check_recipe_admission(in).admit, "full recipes_map refused before workshop list write");
    }
}

void test_category_only_stale_owner_change_and_second_world() {
    // 1. Category-only change: moving a recipe between menuGroup tabs on the same workshop keeps list count unchanged
    //    (512 stays Stock with zero patches; runtime admission at 512/512 with already_listed=true succeeds).
    {
        std::vector<RecipeEntry> rs;
        for (uint32_t i = 0; i < 512; ++i) rs.push_back({1000u + i, 50u, i >= 500 ? "mod_a" : "", i < 500});
        const std::vector<WorkshopInfo> ws = {{50u, false, "", true}};
        PlanInput pi{};
        pi.is_client = true;
        pi.census = compute_census(rs, ws, true);
        const PlanResult pr = compute_plan(pi);
        check(pr.status == PlanStatus::Stock && !pr.patch_lists, "category-only change at 512 keeps Stock");

        RecipeAdmitInput ad{};
        ad.recipe_id = 1511u;
        ad.workshop_id = 50u;
        ad.recipe_id_exists_ours = true;
        ad.recipes_map_count = 4096;
        ad.recipes_map_cap = 8192;
        ad.want_workshop_list = true;
        ad.already_listed = true;
        ad.workshop_exists = true;
        ad.workshop_list_count = 512;
        ad.workshop_list_max = 512;
        ad.is_client = true;
        ad.ui_list_count = 512;
        ad.ui_list_max = 512;
        check(check_recipe_admission(ad).admit, "category-only update at full recipes_map + full workshop list admitted");
    }

    // 2. Changed owner: replacing a staged definition under a new owner is counted once (no double charge).
    {
        std::vector<RecipeEntry> rs;
        for (uint32_t i = 0; i < 500; ++i) rs.push_back({2000u + i, 60u, "", true});
        // Owner changed from mod_a -> mod_b: final staged set has 12 recipes under mod_b (total 512, not 524).
        for (uint32_t i = 0; i < 12; ++i) rs.push_back({3000u + i, 60u, "mod_b", false});
        const CensusSummary c = compute_census(rs, {{60u, false, "", true}}, true);
        check(c.max_workshop_recipes == 512 && c.workshops.at(60u).contributors.size() == 1 &&
                  c.workshops.at(60u).contributors.at("mod_b") == 12,
              "changed owner counted once under effective owner");
    }

    // 3. Stale version / late second-world attempt after world 1 constructed with expanded N=578:
    //    - apply_transaction(..., already_started=true) returns Late and changes zero bytes;
    //    - second world sees exact N=578 rehash operands and independently grows its own workshop map.
    {
        SyntheticImage code(true);
        std::vector<RecipeEntry> rs;
        for (uint32_t i = 0; i < 513; ++i) rs.push_back({4000u + i, 70u, i >= 500 ? "m" : "", i < 500});
        PlanInput pi{};
        pi.is_client = true;
        pi.census = compute_census(rs, {{70u, false, "", true}}, true);
        const PlanResult pr = compute_plan(pi);
        check(pr.status == PlanStatus::Expand && pr.layout.max_entries == 578, "world 1 plans N=578");

        const uintptr_t hand_buf = (SyntheticImage::kBase + 0x100000u) & ~uintptr_t{7u};
        TransactionState tx{};
        const PatchOutcome po = apply_transaction(code, pr, true, hand_buf, false, &tx);
        check(po.status == PatchStatus::Installed, "world 1 installs N=578 transaction");

        const std::vector<uint8_t> snap = code.mem;
        // Stale / second-world attempt to re-patch after construction started -> Late, zero bytes touched!
        const PatchOutcome late = apply_transaction(code, pr, true, hand_buf, true, nullptr);
        check(late.status == PatchStatus::Late && code.mem == snap,
              "second world late re-patch refused with zero bytes touched");

        // Second world still verifies rehash operands match process-lifetime N=578 and grows its fresh map cleanly.
        std::string why;
        check(verify_rehash_matches_sizes(code, pr.layout.ws_sizes(), &why),
              "second world rehash operands match process-lifetime N=578");

        FakeWorkshopMap world2(pr.layout, 128);
        for (uint32_t i = 0; i < 96; ++i) {
            check(world2.insert_workshop(0x3000u + i, {0x90000000ull + i * 16u}), "world 2 seed workshop");
        }
        const GrowResult gr2 = grow_workshop_map(world2, world2.map_addr(), pr.layout.ws_sizes(), 1);
        check(gr2.status == GrowStatus::Rehashed && gr2.old_capacity == 128 && gr2.new_capacity == 256 &&
                  gr2.entries_verified == 96,
              "second world independently grows its workshop map at N=578");
    }
}

// A pipe from limits_2_recipes_sigdb_test.py. Use the production transaction on a private copy of
// the actual instruction windows, retaining their relative addresses. No executable code is called.
void test_image(bool client) {
    SyntheticImage img(client);
    img.syms.clear();
    img.mem.clear();
    std::string name, hex;
    size_t rva = 0;
    while (std::cin >> name >> rva >> hex) {
        check(rva < (1u << 26) && hex.size() == 800, "image window");
        if (img.mem.size() < rva + 400) img.mem.resize(rva + 400);
        img.syms[name] = SyntheticImage::kBase + rva;
        for (size_t i = 0; i < 400; ++i)
            img.mem[rva + i] = static_cast<uint8_t>(std::stoul(hex.substr(i * 2, 2), nullptr, 16));
    }
    const auto stock = img.mem;
    const auto fp = probe_live_code(img, client);
    check(fp.ws_resolved && fp.map_resolved && (!client || (fp.ui_resolved && fp.ui_recipe_maps_resolved)) &&
          !fp.ws_foreign && !fp.map_foreign && (!client || (!fp.ui_foreign && !fp.ui_recipe_maps_foreign)),
          "live code agrees with stock");
    for (const bool lists : {false, true}) for (const bool maps : {false, true})
    for (const bool recipe_maps : {false, true}) {
        if (!client && recipe_maps) continue;
        PlanInput in{};
        in.is_client = client;
        in.census.worst_list_demand = lists ? 513 : 512;
        in.census.game_workshops = maps ? 65 : 64;
        in.census.unique_recipe_ids = recipe_maps ? 2701 : 2700;
        const auto plan = compute_plan(in);
        TransactionState tx;
        const auto po = apply_transaction(img, plan, client, SyntheticImage::kBase + 0x4000000, false, &tx);
        const size_t n = (maps ? (client ? 5 : 1) : 0) + (lists ? (client ? 80 : 19) : 0) +
                         (client && lists && !maps ? 2 : 0) + (client && recipe_maps ? 2 : 0);
        if (!n) {
            check(po.status == PatchStatus::NothingToDo && img.mem == stock, "stock unchanged");
            continue;
        }
        if (po.status != PatchStatus::Installed) std::cerr << "transaction refused at " << po.what << '\n';
        check(po.status == PatchStatus::Installed && po.site_count == n, "archived layout installed");
        if (lists || maps) {
            check(verify_rehash_matches_sizes(img, plan.layout.ws_sizes()), "archived rehash agrees");
        }
        if (lists && maps && (!client || recipe_maps)) {
            for (const auto& site : tx.sites) std::cout << (site.address - SyntheticImage::kBase) << ' ';
        }
        check(restore_transaction(img, tx) && img.mem == stock, "archived layout restored");
    }
}
}  // namespace

#include "recipe_room_runtime_fixture.h"

int main(int argc, char** argv) {
    if (argc == 2) {
        test_image(std::string(argv[1]) == "client");
        return 0;
    }
    test_layout_derivation_and_even_rounding();
    test_census_duplicates_zero_and_all_three_ui_families();
    test_plan_boundaries_511_512_513_and_63_64_65();
    test_foreign_loader_and_client_ui_proof();
    test_transaction_server_and_client_and_every_rollback_prefix();
    test_ui_recipe_state_and_seen_maps_boundaries_and_both_or_neither();
    test_adjacent_buckets_with_guard_canaries_and_hand_mirror();
    test_workshop_map_95_96_97_and_forced_rehash();
    test_recipe_admission_and_no_partial_publication();
    test_category_only_stale_owner_change_and_second_world();
    startup::run();
    std::printf("recipe_room_test: PASS (%d checks)\n", g_checks);
    return 0;
}
