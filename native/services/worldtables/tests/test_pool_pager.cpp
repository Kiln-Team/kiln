// SPDX-License-Identifier: MIT
// Host test for building material pool paging past 64 / 105 (LIMITS.md rows 5-6, PLAN-2.md part 2a step 2).
// Exercises old 63/64/65, new 104/105/106, multi-page wraparound, controller multi-step deltas, focus clear/restore
// on removal/mode-switch/off-page, clean/unpressured zero-paging invariance, custom pool overrides, duplicate item
// deduplication, inventory + magic-chest + linked stock totals (incl. mode 1/4 poolRow rules), tool filter on a paged
// terrain pool, zero/stale counts, direct picks, MaterialPoolLookup slicing, MaterialPreview bounding, and merge/budget
// agreement at logical capacity 65535.
#include "merge.h"
#include "pool_pager.h"
#include "pool_room.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <vector>

using namespace kwt;
using namespace kwt::pool_pager;

namespace {

int g_pass = 0, g_fail = 0;
void check(const char* name, bool ok) {
    if (ok) {
        ++g_pass;
    } else {
        ++g_fail;
        std::fprintf(stderr, "FAIL: %s\n", name);
    }
}

std::vector<uint32_t> make_items(uint32_t base, uint32_t count) {
    std::vector<uint32_t> v;
    v.reserve(count);
    for (uint32_t i = 0; i < count; ++i) v.push_back(base + i);
    return v;
}

// Host substitute for native MaterialRowAdd and the native amount sort.
// Keep the original stock/mode checks without simulating either in the game.
struct SimulatedPager : Pager {
    void begin_group(GatherFrame& f, uint32_t g, uint8_t mode, uint32_t cur_selected_item) {
        if (!is_group_paged(g)) return;
        f.rebuilding[g] = true;
        f.mode[g] = mode;
        f.entry_selected_item[g] = cur_selected_item;
        f.staged[g].clear();
    }

    // Mirrors build/client.MaterialRowAdd + its count helper (0xeb4380) without overflowing inline_rows.
    bool record_row_add(GatherFrame& f, uint32_t g, uint8_t mode, uint32_t item, uint32_t raw_count,
                        uint32_t has_instance, uint32_t container_key, uint8_t slot, uint8_t pool_row) {
        if (!is_group_paged(g) || !f.rebuilding[g]) return false;
        if (item == 0) return true;
        const uint64_t amount = has_instance ? 1ull : static_cast<uint64_t>(raw_count);
        auto& rows = f.staged[g];
        for (auto& r : rows) {
            if (r.item == item) {
                r.stock = amount > UINT64_MAX - r.stock ? UINT64_MAX : r.stock + amount;
                return true;
            }
        }
        // Modes 1 (Last Used) and 4 (Favorites) only append when pool_row != 0.
        if (pool_row == 0 && (mode == 1 || mode == 4)) return true;
        if (rows.size() >= kMaxBackingRows) return true;
        SelectorRow row{};
        row.item = item;
        row.container_key = container_key;
        row.slot = slot;
        row.stock = amount;
        rows.push_back(row);
        return true;
    }

    void finalize_group(const GatherFrame& f, uint32_t g, uint8_t mode, SelectorRow* out_rows, uint32_t out_cap,
                        uint32_t* out_count, uint64_t* out_selected, uint8_t* out_has_selected,
                        const std::vector<uint32_t>* allowed_items = nullptr) {
        auto rows = f.staged[g];
        if (allowed_items) std::erase_if(rows, [&](const auto& r) {
            return std::find(allowed_items->begin(), allowed_items->end(), r.item) == allowed_items->end();
        });
        if (mode == 2) std::stable_sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) {
            return a.stock > b.stock;
        });
        const auto id = group(g).remembered_item;
        finish(g, mode, rows, id ? id : f.entry_selected_item[g], allowed_items != nullptr,
               out_rows, out_cap, out_count, out_selected, out_has_selected);
    }
};

void gather_all(SimulatedPager& p, GatherFrame& f, uint32_t group, uint8_t mode, const std::vector<uint32_t>& items,
                uint32_t cur_selected_item, const std::vector<uint32_t>* stocks = nullptr) {
    f.reset(0x10000, false);
    p.begin_group(f, group, mode, cur_selected_item);
    for (size_t i = 0; i < items.size(); ++i) {
        const uint32_t st = stocks ? (*stocks)[i] : static_cast<uint32_t>(i + 1);
        p.record_row_add(f, group, mode, items[i], st, 0, 0xdeadbeefu, static_cast<uint8_t>(i & 7u), 1);
    }
}

}  // namespace

int main() {
    // 1. Clean / unpressured games: 63/64 on old build and 104/105 on new build never arm paging.
    {
        SimulatedPager p;
        check("old 63 unpaged", !p.configure(64, 64, {{1, 3, "BuildingDefaultMaterials", make_items(10000, 63)}}));
        check("old 63 has_paged_pools false", !p.has_paged_pools());
        check("old 64 unpaged", !p.configure(64, 64, {{1, 3, "BuildingDefaultMaterials", make_items(10000, 64)}}));
        check("old 64 group 3 unpaged", !p.is_group_paged(3));
        // Game-only clean counts (61 / 14 / 56 / 5) stay completely unpaged on both 64 and 105.
        std::vector<PagedPoolConfig> clean = {
            {1, 3, "BuildingDefaultMaterials", make_items(1000, 61)},
            {2, 4, "BuildingRoofMaterials", make_items(2000, 14)},
            {3, 2, "TerrainMaterials", make_items(3000, 56)},
            {4, 5, "OvergrowthMaterials", make_items(4000, 5)},
        };
        check("clean 64 unpaged", !p.configure(64, 64, clean));
        check("clean 105 unpaged", !p.configure(105, 105, clean));
        uint32_t buf[128]{};
        uint64_t out_n = 999;
        auto raw61 = make_items(1000, 61);
        check("clean lookup untouched", !p.slice_for_pool_lookup(raw61.data(), raw61.size(), buf, 128, &out_n));

        check("new 104 unpaged", !p.configure(105, 105, {{1, 3, "BuildingDefaultMaterials", make_items(20000, 104)}}));
        check("new 105 unpaged", !p.configure(105, 105, {{1, 3, "BuildingDefaultMaterials", make_items(20000, 105)}}));
        // Non-material groups (0=arrows, 1=spells, 6=bait) are NEVER paged even if oversized.
        check("non-material groups ignored",
              !p.configure(64, 64,
                           {{10, 0, "Arrows", make_items(100, 80)},
                            {11, 1, "Spells", make_items(200, 80)},
                            {12, 6, "Bait", make_items(300, 80)}}));
        check("group 0 never paged", !p.is_group_paged(0));
        check("group 1 never paged", !p.is_group_paged(1));
        check("group 6 never paged", !p.is_group_paged(6));
    }

    // 2. Old build 65 boundary (2 pages: 64 + 1) and lookup/selector/cycle wraparound.
    {
        auto items65 = make_items(10000, 65);
        SimulatedPager p;
        check("old 65 paged", p.configure(64, 64, {{1, 3, "BuildingDefaultMaterials", items65}}));
        check("old 65 group 3 paged", p.is_group_paged(3));
        check("old 65 group 4 unpaged", !p.is_group_paged(4));

        // Before first selector gather, MaterialPoolLookup serves page 0 (64 items).
        std::array<uint32_t, 128> lbuf{};
        uint64_t lcount = 0;
        check("old 65 pre-gather lookup sliced",
              p.slice_for_pool_lookup(items65.data(), items65.size(), lbuf.data(), 128, &lcount));
        check("old 65 pre-gather lookup count 64", lcount == 64 && lbuf[0] == 10000 && lbuf[63] == 10063);

        GatherFrame f;
        gather_all(p, f, 3, 3, items65, 10063);
        std::array<SelectorRow, 64> rows{};
        uint32_t cnt = 0;
        uint64_t sel = 0;
        uint8_t valid = 0;
        p.finalize_group(f, 3, 3, rows.data(), 64, &cnt, &sel, &valid);
        check("old 65 page 0 count 64", cnt == 64 && valid == 1 && sel == 63);
        check("old 65 page 0 items match", rows[0].item == 10000 && rows[63].item == 10063);
        check("old 65 page count 2", p.page_count(3) == 2);

        // Step +1 from last slot of page 0 -> flips to page 1, item 10064!
        auto c1 = p.cycle_group(3, +1, sel, valid != 0, rows.data(), 64);
        check("old 65 flip to page 1",
              c1.status == kCycleStatusOk && c1.page == 1 && c1.slice_count == 1 && c1.local_selected == 0 &&
                  c1.has_selected && c1.item == 10064 && rows[0].item == 10064);

        // MaterialPoolLookup now serves page 1 (1 item: 10064)!
        check("old 65 page 1 lookup sliced",
              p.slice_for_pool_lookup(items65.data(), items65.size(), lbuf.data(), 128, &lcount));
        check("old 65 page 1 lookup count 1", lcount == 1 && lbuf[0] == 10064);

        // Step +1 wraps from page 1 back to page 0 (item 10000).
        auto c2 = p.cycle_group(3, +1, c1.local_selected, c1.has_selected, rows.data(), 64);
        check("old 65 wrap forward to page 0",
              c2.status == kCycleStatusOk && c2.page == 0 && c2.slice_count == 64 && c2.local_selected == 0 &&
                  c2.item == 10000 && rows[0].item == 10000);

        // Step -1 wraps backwards from item 0 (page 0) to item 64 (page 1).
        auto c3 = p.cycle_group(3, -1, c2.local_selected, c2.has_selected, rows.data(), 64);
        check("old 65 wrap backward to page 1",
              c3.status == kCycleStatusOk && c3.page == 1 && c3.slice_count == 1 && c3.local_selected == 0 &&
                  c3.item == 10064 && rows[0].item == 10064);
    }

    // 3. New build 106 boundary (2 pages: 105 + 1).
    {
        auto items106 = make_items(20000, 106);
        SimulatedPager p;
        check("new 106 paged", p.configure(105, 105, {{1, 3, "BuildingDefaultMaterials", items106}}));
        check("new 106 page_size 105", p.page_size() == 105);

        GatherFrame f;
        gather_all(p, f, 3, 3, items106, 20104);
        std::array<SelectorRow, 105> rows{};
        uint32_t cnt = 0;
        uint64_t sel = 0;
        uint8_t valid = 0;
        p.finalize_group(f, 3, 3, rows.data(), 105, &cnt, &sel, &valid);
        check("new 106 page 0 count 105", cnt == 105 && valid == 1 && sel == 104 && rows[104].item == 20104);

        auto c1 = p.cycle_group(3, +1, sel, valid != 0, rows.data(), 105);
        check("new 106 flip to page 1",
              c1.status == kCycleStatusOk && c1.page == 1 && c1.slice_count == 1 && c1.local_selected == 0 &&
                  c1.item == 20105 && rows[0].item == 20105);

        std::array<uint32_t, 128> lbuf{};
        uint64_t lcount = 0;
        check("new 106 lookup page 1",
              p.slice_for_pool_lookup(items106.data(), items106.size(), lbuf.data(), 128, &lcount));
        check("new 106 lookup count 1 item 20105", lcount == 1 && lbuf[0] == 20105);

        auto c2 = p.cycle_group(3, -1, c1.local_selected, c1.has_selected, rows.data(), 105);
        check("new 106 step back to page 0 slot 104",
              c2.status == kCycleStatusOk && c2.page == 0 && c2.slice_count == 105 && c2.local_selected == 104 &&
                  c2.item == 20104);
    }

    // 4. Multi-page full traversal (250 items on 64 -> 4 pages; 250 on 105 -> 3 pages) + controller multi-step deltas.
    {
        auto items250 = make_items(30000, 250);
        for (uint32_t width : {64u, 105u}) {
            SimulatedPager p;
            check("multi-page configured", p.configure(width, width, {{1, 3, "BuildingDefaultMaterials", items250}}));
            GatherFrame f;
            gather_all(p, f, 3, 3, items250, 30000);
            std::vector<SelectorRow> rows(width);
            uint32_t cnt = 0;
            uint64_t sel = 0;
            uint8_t valid = 0;
            p.finalize_group(f, 3, 3, rows.data(), width, &cnt, &sel, &valid);
            check("multi-page page count", p.page_count(3) == (width == 64 ? 4u : 3u));

            // Walk forward all 250 items: every real ID seen exactly once, zero fake IDs.
            std::set<uint32_t> seen;
            seen.insert(rows[sel].item);
            bool order_ok = (rows[sel].item == 30000);
            for (uint32_t step = 1; step < 250; ++step) {
                auto c = p.cycle_group(3, +1, sel, valid != 0, rows.data(), width);
                if (c.status != kCycleStatusOk || c.item != 30000 + step || !c.has_selected ||
                    rows[c.local_selected].item != c.item) {
                    order_ok = false;
                }
                seen.insert(c.item);
                sel = c.local_selected;
                valid = c.has_selected ? 1 : 0;
            }
            check("multi-page forward walk visits all 250 in order", order_ok && seen.size() == 250);

            // Walk backward all 250 items from 249 down to 0.
            bool back_ok = true;
            for (int step = 248; step >= 0; --step) {
                auto c = p.cycle_group(3, -1, sel, valid != 0, rows.data(), width);
                if (c.status != kCycleStatusOk || c.item != 30000u + static_cast<uint32_t>(step)) back_ok = false;
                sel = c.local_selected;
                valid = c.has_selected ? 1 : 0;
            }
            check("multi-page backward walk exact", back_ok && sel == 0 && p.group(3).active_page == 0);

            // Controller multi-step delta (+70, -120, +127, -128) and delta == 0.
            auto cz = p.cycle_group(3, 0, sel, valid != 0, rows.data(), width);
            check("delta 0 returns ZeroDelta", cz.status == kCycleStatusZeroDelta && cz.item == 0);
            auto cp = p.cycle_group(3, 70, sel, valid != 0, rows.data(), width);
            check("controller +70 lands on 30070",
                  cp.status == kCycleStatusOk && cp.item == 30070 && cp.page == 70 / width);
            auto cn = p.cycle_group(3, -120, cp.local_selected, cp.has_selected, rows.data(), width);
            // (70 - 120) mod 250 = 200
            check("controller -120 wraps to 30200",
                  cn.status == kCycleStatusOk && cn.item == 30200 && cn.page == 200 / width);
            auto cmax = p.cycle_group(3, -128, cn.local_selected, cn.has_selected, rows.data(), width);
            // (200 - 128) = 72
            check("controller -128 lands on 30072", cmax.status == kCycleStatusOk && cmax.item == 30072);
        }
    }

    // 5. Removal of selected item, shrinking pages, off-page preservation, direct pick.
    {
        auto items140 = make_items(40000, 140);
        SimulatedPager p;
        p.configure(64, 64, {{1, 3, "BuildingDefaultMaterials", items140}});
        GatherFrame f;
        gather_all(p, f, 3, 3, items140, 40000);
        std::array<SelectorRow, 64> rows{};
        uint32_t cnt = 0;
        uint64_t sel = 0;
        uint8_t valid = 0;
        p.finalize_group(f, 3, 3, rows.data(), 64, &cnt, &sel, &valid);

        // Direct pick (e.g. crosshair eyedropper) jumps to page 2 (item 40130 = index 130 -> page 2, slot 2).
        check("direct pick jumps to page 2", p.on_pick(3, 40130) && p.group(3).active_page == 2);
        p.finalize_group(f, 3, 3, rows.data(), 64, &cnt, &sel, &valid);
        check("direct pick finalized on page 2 slot 2", cnt == 12 && valid == 1 && sel == 2 && rows[2].item == 40130);

        // Explicit page turn to page 0 preserves remembered_item off-page while showing valid=0 on page 0.
        check("off-page turn preserves focus",
              p.set_page(3, 0, rows.data(), 64, &cnt, &sel, &valid) && cnt == 64 && valid == 0 &&
                  p.group(3).remembered_item == 40130);
        // Turning back to page 2 restores valid=1, sel=2.
        check("return to page 2 restores focus",
              p.set_page(3, 2, rows.data(), 64, &cnt, &sel, &valid) && cnt == 12 && valid == 1 && sel == 2);

        // Remove the selected item (40130) from the next gather -> focus clears cleanly!
        auto reduced = items140;
        reduced.erase(reduced.begin() + 130);
        gather_all(p, f, 3, 3, reduced, 40130);
        p.finalize_group(f, 3, 3, rows.data(), 64, &cnt, &sel, &valid);
        check("removed selected item clears focus",
              valid == 0 && p.group(3).remembered_item == 0 && cnt == 11 && p.group(3).active_page == 2);

        // Cycling after focus clear recovers cleanly to first (+1) or last (-1) item instead of getting stuck.
        auto rec = p.cycle_group(3, +1, sel, valid != 0, rows.data(), 64);
        check("cycle after focus clear recovers to index 0",
              rec.status == kCycleStatusOk && rec.item == 40000 && rec.page == 0 && rec.local_selected == 0);

        // Shrink list from 139 down to 10 items while on page 2 -> active_page clamps to 0.
        p.set_page(3, 2);
        auto small10 = make_items(40000, 10);
        gather_all(p, f, 3, 3, small10, 40000);
        p.finalize_group(f, 3, 3, rows.data(), 64, &cnt, &sel, &valid);
        check("shrink clamps active_page to 0", p.group(3).active_page == 0 && cnt == 10 && valid == 1 && sel == 0);
    }

    // 6. Inventory + magic-chest + linked building stock totals, duplicate dedupe, saturating add, modes 0/1/2/3/4.
    {
        auto items80 = make_items(50000, 80);
        SimulatedPager p;
        p.configure(64, 64, {{1, 3, "BuildingDefaultMaterials", items80}});
        GatherFrame f;
        f.reset(0x20000, false);
        p.begin_group(f, 3, 0, 50070);

        // Item 50070 gets backpack (12) + instanced (+1) + magic chest (50) + stations.cpp linked stock (200) = 263.
        p.record_row_add(f, 3, 0, 50070, 12, 0, 0x1111u, 3, 0);
        p.record_row_add(f, 3, 0, 50070, 999, 1, 0x2222u, 4, 0);  // has_instance=1 -> +1 (exact 0xeb4380 rule!)
        p.record_row_add(f, 3, 0, 50070, 50, 0, 0x3333u, 5, 0);
        p.record_row_add(f, 3, 0, 50070, 200, 0, 0x4444u, 0, 0);
        // Item 50001 gets zero stock (dropped in mode 0 / mode 2, kept in mode 3).
        p.record_row_add(f, 3, 0, 50001, 0, 0, 0u, 0, 0);
        // Item 50002 gets saturating overflow stock.
        p.record_row_add(f, 3, 0, 50002, UINT32_MAX, 0, 0x5555u, 1, 0);
        p.record_row_add(f, 3, 0, 50002, 500, 0, 0x5555u, 1, 0);
        // Item 50003 gets stock 1000 (sorts before 50070 in mode 2).
        p.record_row_add(f, 3, 0, 50003, 1000, 0, 0x6666u, 2, 0);
        // Ignored zero item id.
        p.record_row_add(f, 3, 0, 0, 50, 0, 0u, 0, 0);

        std::array<SelectorRow, 64> rows{};
        uint32_t cnt = 0;
        uint64_t sel = 0;
        uint8_t valid = 0;
        p.finalize_group(f, 3, 0, rows.data(), 64, &cnt, &sel, &valid);
        check("mode 0 drops zero stock and dedupes", cnt == 3);
        check("combined stock exact (12+1+50+200=263)",
              rows[0].item == 50070 && rows[0].stock == 263 && rows[0].container_key == 0x1111u && rows[0].slot == 3);
        check("u64 stock sum above u32 max",
              rows[1].item == 50002 && rows[1].stock == uint64_t(UINT32_MAX) + 500ull);
        check("mode 0 keeps focus on 50070", valid == 1 && sel == 0);

        // Mode 2 (By Amount): stable-sorts descending -> 50002 (u32max+500), 50003 (1000), 50070 (263); keeps focus on 50070!
        p.finalize_group(f, 3, 2, rows.data(), 64, &cnt, &sel, &valid);
        check("mode 2 sorts descending by stock",
              cnt == 3 && rows[0].item == 50002 && rows[1].item == 50003 && rows[2].item == 50070);
        check("mode 2 remaps focus to slot 2", valid == 1 && sel == 2);

        // Mode 3 (All Materials): keeps zero-stock 50001 in original order.
        p.finalize_group(f, 3, 3, rows.data(), 64, &cnt, &sel, &valid);
        check("mode 3 keeps zero-stock row", cnt == 4 && rows[1].item == 50001 && rows[1].stock == 0);

        // Mode 1 (Last Used) & Mode 4 (Favorites): pool_row=0 NEVER appends unlisted rows, only adds stock to listed ones.
        // Switching from mode 3 (focus 50070) to mode 1 (only 50010 listed) clears stale focus 50070 cleanly;
        // once 50010 is picked, mode 4 preserves focus on 50010.
        {
            GatherFrame mf;
            mf.reset(0x20000, false);
            p.begin_group(mf, 3, 1, 50010);
            p.record_row_add(mf, 3, 1, 50010, 0, 0, 0u, 0, 1);    // listed (pool_row=1) -> appended at 0
            p.record_row_add(mf, 3, 1, 50010, 42, 0, 0x99u, 1, 0); // stock add to listed -> 42
            p.record_row_add(mf, 3, 1, 50099, 99, 0, 0x88u, 2, 0); // unlisted (pool_row=0) -> ignored!
            p.finalize_group(mf, 3, 1, rows.data(), 64, &cnt, &sel, &valid);
            check("mode 1 poolRow ignores unlisted and clears absent focus",
                  cnt == 1 && rows[0].item == 50010 && rows[0].stock == 42 && valid == 0 && p.group(3).remembered_item == 0);

            p.on_pick(3, 50010);
            mf.reset(0x20000, false);
            p.begin_group(mf, 3, 4, 50010);
            p.record_row_add(mf, 3, 4, 50010, 0, 0, 0u, 0, 1);
            p.record_row_add(mf, 3, 4, 50010, 42, 0, 0x99u, 1, 0);
            p.record_row_add(mf, 3, 4, 50099, 99, 0, 0x88u, 2, 0);
            p.finalize_group(mf, 3, 4, rows.data(), 64, &cnt, &sel, &valid);
            check("mode 4 poolRow ignores unlisted and preserves picked focus",
                  cnt == 1 && rows[0].item == 50010 && rows[0].stock == 42 && valid == 1 && sel == 0);
        }
    }

    // 7. Tool filter on paged TerrainMaterials (group 2): items on page 1 pack cleanly onto page 0.
    {
        auto terrain80 = make_items(60000, 80);
        SimulatedPager p;
        check("terrain 80 paged", p.configure(64, 64, {{851579436u, 2, "TerrainMaterials", terrain80}}));
        GatherFrame f;
        gather_all(p, f, 2, 3, terrain80, 60070);
        std::array<SelectorRow, 64> rows{};
        uint32_t cnt = 0;
        uint64_t sel = 0;
        uint8_t valid = 0;

        // Tool policy allows 5 items that all originally sat on page 1 (indices 65, 68, 70, 72, 79).
        const std::vector<uint32_t> allowed = {60065, 60068, 60070, 60072, 60079};
        p.finalize_group(f, 2, 3, rows.data(), 64, &cnt, &sel, &valid, &allowed);
        check("tool filter packs allowed page-1 items onto page 0",
              cnt == 5 && p.group(2).active_page == 0 && rows[0].item == 60065 && rows[4].item == 60079);
        check("tool filter preserves allowed selected item 60070", valid == 1 && sel == 2 && rows[2].item == 60070);

        // Switching to a tool policy that disallows 60070 clears focus cleanly.
        const std::vector<uint32_t> allowed2 = {60065, 60068};
        p.finalize_group(f, 2, 3, rows.data(), 64, &cnt, &sel, &valid, &allowed2);
        check("tool filter clears disallowed focus", cnt == 2 && valid == 0 && p.group(2).remembered_item == 0);
    }

    // 8. Custom pool override (group 4), zero/stale counts, unrecognized lookup fallback, and preview bounding.
    {
        auto roof120 = make_items(70000, 120);
        SimulatedPager p;
        // Narrow preview_cap (50 < native_width 105) clamps page_size to 50 so preview never overflows.
        check("custom roof pool paged", p.configure(105, 50, {{0xabcd1234u, 4, "mod:roofs", roof120}}));
        check("page_size respects narrow preview_cap", p.page_size() == 50);
        check("bound_preview_count clamps 120 -> 50", p.bound_preview_count(120) == 50);
        check("bound_preview_count leaves 30 alone", p.bound_preview_count(30) == 30);

        // Empty group cycle returns kCycleStatusEmpty (0x1f).
        std::array<SelectorRow, 50> rows{};
        auto ce = p.cycle_group(4, +1, 0, true, rows.data(), 50);
        check("empty group cycle returns 0x1f", ce.status == kCycleStatusEmpty && ce.item == 0);

        // Populate and pass a stale cur_selected_idx (9999 >= slice_len) -> recovers safely without OOB.
        GatherFrame f;
        gather_all(p, f, 4, 3, roof120, 70005);
        uint32_t cnt = 0;
        uint64_t sel = 0;
        uint8_t valid = 0;
        p.finalize_group(f, 4, 3, rows.data(), 50, &cnt, &sel, &valid);
        auto cs = p.cycle_group(4, +1, 9999, true, rows.data(), 50);
        check("stale selected index falls back to remembered item",
              cs.status == kCycleStatusOk && cs.item == 70006 && cs.local_selected == 6);

        // Unrecognized >native_width lookup span is defensively clamped to page_size().
        auto unknown150 = make_items(90000, 150);
        std::array<uint32_t, 128> lbuf{};
        uint64_t lcount = 0;
        check("unrecognized oversized lookup defensively clamped",
              p.slice_for_pool_lookup(unknown150.data(), unknown150.size(), lbuf.data(), 128, &lcount) &&
                  lcount == 50 && lbuf[0] == 90000 && lbuf[49] == 90049);
    }

    // 8b. Overlapping paged pools in group 3 never leak cross-pool items, and mode-0 partial backing fills cleanly.
    {
        auto walls120 = make_items(10000, 120);
        std::vector<uint32_t> bricks111;
        bricks111.push_back(10000);  // shared item with BuildingDefaultMaterials
        for (uint32_t i = 0; i < 110; ++i) bricks111.push_back(20000 + i);
        std::set<uint32_t> bricks_set(bricks111.begin(), bricks111.end());

        SimulatedPager p;
        check("two group-3 paged pools configured",
              p.configure(105, 105,
                          {{1, 3, "BuildingDefaultMaterials", walls120}, {2, 3, "mod:bricks", bricks111}}));

        // Gather BuildingDefaultMaterials into group 3 backing, then query MaterialPoolLookup for mod:bricks.
        GatherFrame f;
        gather_all(p, f, 3, 3, walls120, 10000);
        std::array<SelectorRow, 105> rows{};
        uint32_t cnt = 0;
        uint64_t sel = 0;
        uint8_t valid = 0;
        p.finalize_group(f, 3, 3, rows.data(), 105, &cnt, &sel, &valid);

        std::array<uint32_t, 128> lbuf{};
        uint64_t lcount = 0;
        check("cross-pool lookup slices mod:bricks to 105",
              p.slice_for_pool_lookup(bricks111.data(), bricks111.size(), lbuf.data(), 128, &lcount) && lcount == 105);
        std::set<uint32_t> returned(lbuf.begin(), lbuf.begin() + lcount);
        bool all_bricks = returned.size() == 105;
        for (uint32_t id : returned) {
            if (!bricks_set.count(id)) all_bricks = false;
        }
        check("cross-pool lookup leaks zero BuildingDefaultMaterials-only items", all_bricks);

        // Mode 0 partial backing (3 owned items incl. off-page 10115): lookup includes 10115 and fills remaining slots from walls120.
        GatherFrame f0;
        f0.reset(0x30000, false);
        p.begin_group(f0, 3, 0, 10115);
        p.record_row_add(f0, 3, 0, 10001, 5, 0, 1u, 0, 0);
        p.record_row_add(f0, 3, 0, 10002, 5, 0, 1u, 1, 0);
        p.record_row_add(f0, 3, 0, 10115, 5, 0, 1u, 2, 0);
        p.finalize_group(f0, 3, 0, rows.data(), 105, &cnt, &sel, &valid);
        check("mode 0 partial lookup fills 105 including off-page owned 10115",
              p.slice_for_pool_lookup(walls120.data(), walls120.size(), lbuf.data(), 128, &lcount) && lcount == 105);
        std::set<uint32_t> ret0(lbuf.begin(), lbuf.begin() + lcount);
        check("mode 0 partial lookup unique and holds 10115",
              ret0.size() == 105 && ret0.count(10001) && ret0.count(10002) && ret0.count(10115));

        // Direct on_pick before next gather guarantees picked item appears in lookup slice.
        p.on_pick(3, 10118);
        check("post-pick lookup includes 10118 before gather",
              p.slice_for_pool_lookup(walls120.data(), walls120.size(), lbuf.data(), 128, &lcount) && lcount <= 105 &&
                  std::find(lbuf.begin(), lbuf.begin() + lcount, 10118u) != lbuf.begin() + lcount);
    }

    // 9. Admission + budget parity past 64/105 up to logical capacity 65535.
    {
        std::map<std::string, uint32_t> game = {{kWallPool, 61}, {kRoofPool, 14}};
        std::vector<Material> live;
        for (uint32_t i = 0; i < 60; ++i) {
            Material m;
            m.mod = "bigmod";
            m.block = "wall_" + std::to_string(i);
            m.guid.b.fill(0);
            m.guid.b[0] = 0x55;
            m.guid.b[14] = static_cast<uint8_t>(i >> 8);
            m.guid.b[15] = static_cast<uint8_t>(i & 0xff);
            m.item = true;
            m.item_id = 80000 + i;
            live.push_back(m);
        }
        std::vector<Material> held;
        std::vector<std::string> refused;
        fit_pools(&live, game, {}, &held, &refused, pool_room::kMaxLogicalCapacity);
        check("fit_pools at logical cap admits all 60 (61+60=121)", live.size() == 60 && refused.empty());

        const auto b = pool_budget_counts(kWallPool, 61, 121, pool_room::kMaxLogicalCapacity);
        check("pool_budget_counts agrees at 121 of 65535",
              b.ready && b.capacity == pool_room::kMaxLogicalCapacity && b.game == 61 && b.kiln == 60);
    }

    // 10. Mode 0 / Mode 2 zero-stock predicate preserves mod-added rows across pages while dropping others.
    {
        auto items80 = make_items(55000, 80);
        SimulatedPager p;
        check("keep_zero 80 paged", p.configure(64, 64, {{1, 3, "BuildingDefaultMaterials", items80}}));
        std::vector<SelectorRow> rows;
        for (uint32_t i = 0; i < 64; ++i) {
            SelectorRow r{};
            r.item = 55000 + i;
            r.stock = i + 1;
            rows.push_back(r);
        }
        // Vanilla zero-stock row (dropped in modes 0 and 2) + mod-added zero-stock row (kept via predicate).
        SelectorRow drop_zero{};
        drop_zero.item = 55070;
        drop_zero.stock = 0;
        rows.push_back(drop_zero);
        SelectorRow keep_mod{};
        keep_mod.item = 90001;
        keep_mod.stock = 0;
        rows.push_back(keep_mod);

        auto keep_fn = +[](uint32_t g, uint32_t item) -> bool { return g == 3 && item == 90001; };
        std::array<SelectorRow, 64> slice{};
        uint32_t cnt = 0;
        uint64_t sel = 0;
        uint8_t valid = 0;

        auto rows_m0 = rows;
        p.finish(3, 0, rows_m0, 90001, false, slice.data(), 64, &cnt, &sel, &valid, keep_fn);
        check("mode 0 keep_zero drops vanilla zero and keeps mod zero on page 1",
              p.group(3).backing.size() == 65 && p.group(3).active_page == 1 && cnt == 1 && valid == 1 && sel == 0 &&
                  slice[0].item == 90001 && slice[0].stock == 0);

        auto rows_m2 = rows;
        p.finish(3, 2, rows_m2, 90001, false, slice.data(), 64, &cnt, &sel, &valid, keep_fn);
        check("mode 2 keep_zero preserves mod zero-stock row",
              p.group(3).backing.size() == 65 && p.group(3).backing.back().item == 90001 && valid == 1 &&
                  slice[0].item == 90001);
    }

    // 11. A page that leaves rows free: the pools that need pages stay the same, a page is shorter, and the preview still
    // takes a list the game has added one row to.
    {
        SimulatedPager p;
        check("free rows: a pool of 105 needs no pages", !p.configure(105, 105, {{1, 3, "walls", make_items(1000, 105)}}, 4));
        check("free rows: a pool of 106 gets pages of 101",
              p.configure(105, 105, {{1, 3, "walls", make_items(1000, 106)}}, 4) && p.page_size() == 101);
        check("free rows: the preview's own bound stays", p.bound_preview_count(105) == 105 && p.bound_preview_count(106) == 105);
        check("free rows: a narrower preview already leaves them",
              p.configure(105, 64, {{1, 3, "walls", make_items(1000, 106)}}, 4) && p.page_size() == 64);
    }

    std::printf("pool pager: %d checks passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
