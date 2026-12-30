// SPDX-License-Identifier: MIT
// Host unit tests for actual building material pool width (LIMITS.md rows 5-6, PLAN-2.md part 2a, Step 1):
// layout cross-checking, narrowest-consumer width resolution, fallback on any bad operand, and 64 vs 105 admission.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "merge.h"
#include "pool_room.h"
#include "pool_lists.h"
#include "terrain.h"

using namespace kwt;

namespace {

int g_passed = 0, g_failed = 0;
void check(const char* name, bool ok, const std::string& detail = "") {
    (ok ? g_passed : g_failed)++;
    if (!ok) std::printf("FAIL %s%s%s\n", name, detail.empty() ? "" : ": ", detail.c_str());
}

template <class T>
void wr(Bytes& b, size_t at, T v) {
    std::memcpy(b.data() + at, &v, sizeof v);
}

pool_room::Layout make_layout(int64_t width, int64_t item_pool_ref, bool is_client) {
    pool_room::Layout l{};
    l.stack_max = width;
    l.cache_count = width * 24;
    l.cache_cells = l.cache_count + 8;
    l.cache_stride = l.cache_cells + 8;
    l.item_pool_ref = item_pool_ref;
    if (is_client) {
        l.selector_cap = width;
        l.selector_inline = 0x28;
        l.selector_selected = l.selector_inline + width * 24;
        l.selector_valid = l.selector_selected + 8;
        l.selector_mode = l.selector_valid + 8;
        l.selector_stride = l.selector_mode + 16;
        l.ammo_group_stride = l.selector_stride;
        l.preview_cap = width;
        l.preview_guard_lo = width;
        l.preview_guard_hi = width + 1;
    } else {
        l.server_player_ui_inactive = true;
    }
    return l;
}

Layouts layouts() {
    Layouts L;
    L.reg_terrain = 0;
    L.reg_building = 8;
    L.reg_size = 16;
    L.building = {180, 0, 4, 0x14, 0x18, 0x1c, 0x50, 0x64, 0x6c};
    L.terrain = {184, 0, 4, 0x14, 0x18, 0x1c, 0x54, 0x68, UINT32_MAX, 0x2c, 0x2d};
    L.world_guids = 0x1c;
    L.world_size = 4360;
    L.pools = 0;
    L.pool_stride = 24;
    L.pool_slot = 0;
    L.pool_id = 4;
    L.pool_materials = 8;
    L.pool_name = 16;
    return L;
}

Bytes pool_registry(const std::vector<std::tuple<std::string, uint32_t, uint32_t>>& specs) {
    Bytes b(8 + specs.size() * 24, 0);
    wr<int32_t>(b, 0, 8);
    wr<uint32_t>(b, 4, static_cast<uint32_t>(specs.size()));
    for (size_t i = 0; i < specs.size(); ++i) {
        const auto& [name, pool_id, count] = specs[i];
        const size_t rec = 8 + i * 24;
        wr<uint32_t>(b, rec + 0, static_cast<uint32_t>(i + 1));
        wr<uint32_t>(b, rec + 4, pool_id);
        const size_t list = b.size();
        b.resize(list + size_t{count} * 4);
        for (uint32_t k = 0; k < count; ++k) wr<uint32_t>(b, list + k * 4, 0x10000u * static_cast<uint32_t>(i + 1) + k + 1);
        wr<int32_t>(b, rec + 8, static_cast<int32_t>(list - (rec + 8)));
        wr<uint32_t>(b, rec + 12, count);
        const size_t str = b.size();
        b.insert(b.end(), name.begin(), name.end());
        while (b.size() % 4) b.push_back(0);
        wr<int32_t>(b, rec + 16, static_cast<int32_t>(str - (rec + 16)));
        wr<uint32_t>(b, rec + 20, static_cast<uint32_t>(name.size()));
    }
    return b;
}

Material wall_mat(const std::string& mod, int i) {
    Material m;
    m.mod = mod;
    m.block = "wall_" + std::to_string(i);
    m.guid = derive_guid(mod, "material", m.block);
    m.item = true;
    m.item_id = item_id_of(derive_guid(mod, "item", m.block));
    m.live = true;
    return m;
}

Material terrain_mat(const std::string& mod, int i) {
    Material m;
    m.terrain = true;
    m.mod = mod;
    m.block = "terr_" + std::to_string(i);
    m.guid = derive_guid(mod, "terrain", m.block);
    m.item = true;
    m.item_id = item_id_of(derive_guid(mod, "item", m.block));
    m.live = true;
    return m;
}

void test_layout_resolution() {
    // Old & new clients (64 vs 105)
    {
        auto r64 = pool_room::resolve(make_layout(64, 0x4a4, true), true, 0x4a4);
        check("client 64 qualifies", r64.qualified && r64.native_width == 64 && r64.row_bytes == 24 && r64.reason.empty());
        auto r105 = pool_room::resolve(make_layout(105, 0x4a8, true), true, 0x4a8);
        check("client 105 qualifies",
              r105.qualified && r105.native_width == 105 && r105.cache_width == 105 && r105.selector_width == 105 &&
                  r105.preview_width == 105 && r105.row_bytes == 24);
    }
    // Old & new dedicated servers (player_ui inactive proved)
    {
        auto s64 = pool_room::resolve(make_layout(64, 0x4a4, false), false, 0x4a4);
        check("server 64 qualifies", s64.qualified && s64.native_width == 64);
        auto s105 = pool_room::resolve(make_layout(105, 0x4a8, false), false, 0x4a8);
        check("server 105 qualifies", s105.qualified && s105.native_width == 105);

        auto active_ui = make_layout(105, 0x4a8, false);
        active_ui.server_player_ui_inactive = false;
        auto rs = pool_room::resolve(active_ui, false, 0x4a8);
        check("server active player_ui refuses widening", !rs.qualified && rs.native_width == 64 && !rs.reason.empty());
    }
    // Narrowest consumer governs: a locally wider preview or selector never raises width past cache_width.
    {
        auto l = make_layout(64, 0x4a4, true);
        l.preview_cap = 105;
        l.preview_guard_lo = 105;
        l.preview_guard_hi = 106;
        auto r = pool_room::resolve(l, true, 0x4a4);
        check("preview wider alone stays 64", r.qualified && r.native_width == 64 && r.preview_width == 105);

        l.selector_cap = 105;
        l.selector_selected = l.selector_inline + 105 * 24;
        l.selector_valid = l.selector_selected + 8;
        l.selector_mode = l.selector_valid + 8;
        l.selector_stride = l.selector_mode + 16;
        l.ammo_group_stride = l.selector_stride;
        r = pool_room::resolve(l, true, 0x4a4);
        check("selector+preview wider than cache stays 64", r.qualified && r.native_width == 64);
    }
    // Any single corrupted operand forces safe fallback to 64.
    {
        auto mutate_check = [](const char* name, auto fn) {
            auto l = make_layout(105, 0x4a8, true);
            fn(l);
            auto r = pool_room::resolve(l, true, 0x4a8);
            check(name, !r.qualified && r.native_width == 64 && !r.reason.empty());
        };
        mutate_check("bad stack_max 0", [](auto& l) { l.stack_max = 0; });
        mutate_check("bad stack_max 256", [](auto& l) { l.stack_max = 256; });
        mutate_check("consistent but wrong row size", [](auto& l) {
            l.cache_count=l.stack_max*32;
            l.cache_cells=l.cache_count+8;
            l.cache_stride=l.cache_cells+8;
            l.selector_selected=l.selector_inline+l.selector_cap*32;
            l.selector_valid=l.selector_selected+8;
            l.selector_mode=l.selector_valid+8;
            l.ammo_group_stride=l.selector_stride=l.selector_mode+16;
        });
        mutate_check("bad cache_count indivisible", [](auto& l) { l.cache_count += 3; });
        mutate_check("bad cache_cells", [](auto& l) { l.cache_cells += 8; });
        mutate_check("bad cache_stride", [](auto& l) { l.cache_stride += 8; });
        mutate_check("bad item_pool_ref vs reflection", [](auto& l) { l.item_pool_ref = 0x4a4; });
        mutate_check("bad selector_inline", [](auto& l) { l.selector_inline = 0x24; });
        mutate_check("bad selector_selected", [](auto& l) { l.selector_selected += 24; });
        mutate_check("bad selector_valid", [](auto& l) { l.selector_valid += 4; });
        mutate_check("bad selector_mode", [](auto& l) { l.selector_mode += 8; });
        mutate_check("bad selector_stride", [](auto& l) { l.selector_stride += 16; });
        mutate_check("bad ammo_group_stride cross-check", [](auto& l) { l.ammo_group_stride = 0x648; });
        mutate_check("bad preview_guard_lo", [](auto& l) { l.preview_guard_lo = 64; });
        mutate_check("bad preview_guard_hi", [](auto& l) { l.preview_guard_hi = 105; });
    }
    // Limit key sanitization (matches limits_engine.h::valid_runtime_key and Kiln.Limits.GetRoom: [a-z0-9_.] only, no '-', no 0x... pointer suffix)
    const auto valid_limits_key = [](const std::string& k) {
        if (k.empty() || k.size() > 96 || k.front() == '.' || k.back() == '.') return false;
        bool prev_dot = false;
        for (char c : k) {
            if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '.')) return false;
            if (c == '.' && prev_dot) return false;
            prev_dot = (c == '.');
        }
        const auto pos = k.rfind('.');
        if (pos == std::string::npos) return false;
        const std::string suffix = k.substr(pos + 1);
        return !(suffix.size() >= 10 && suffix.rfind("0x", 0) == 0);
    };
    check("limit key builtin", pool_room::limit_key_for_pool("BuildingDefaultMaterials") == "building.materials.buildingdefaultmaterials");
    check("limit key custom", pool_room::limit_key_for_pool("my-mod:Custom/Pool") == "building.materials.my_mod_custom_pool");
    check("limit key empty", pool_room::limit_key_for_pool("") == "building.materials.unknown");
    check("limit key hex pointer guarded", pool_room::limit_key_for_pool("0x1234567890") == "building.materials.p_0x1234567890");
    check("limit key max len", pool_room::limit_key_for_pool(std::string(200, 'A')).size() <= 95);
    for (const char* s : {"BuildingDefaultMaterials", "my-mod:Custom/Pool", "", "0x1234567890", "a.b-c:d/e"}) {
        check("limit key valid for kiln.limits", valid_limits_key(pool_room::limit_key_for_pool(s)));
    }
    // Reported pool capacity stays at native width when clean/unpressured and expands only when served > stock.
    check("reported cap clean 61/64 -> 64", pool_room::reported_pool_capacity(61, 64, 65535) == 64);
    check("reported cap exact 64/64 -> 64", pool_room::reported_pool_capacity(64, 64, 65535) == 64);
    check("reported cap paged 65/64 -> 65535", pool_room::reported_pool_capacity(65, 64, 65535) == 65535);
    check("reported cap clean 61/105 -> 105", pool_room::reported_pool_capacity(61, 105, 65535) == 105);
    check("reported cap exact 105/105 -> 105", pool_room::reported_pool_capacity(105, 105, 65535) == 105);
    check("reported cap paged 106/105 -> 65535", pool_room::reported_pool_capacity(106, 105, 65535) == 65535);
    check("reported cap unpaged build 106/105 -> 105", pool_room::reported_pool_capacity(106, 105, 105) == 105);
}

void test_width_64_vs_105_admission() {
    const Layouts L = layouts();
    const Bytes game_pools = pool_registry({
        {kWallPool, 0x89bca1a0u, 61},
        {kRoofPool, 0xa0be8a26u, 14},
        {kTerrainPool, 851579436u, 56},
    });
    std::map<std::string, uint32_t> game_counts;
    std::string why;
    check("pool_counts reads synthetic pools", pool_counts(game_pools, L, &game_counts, &why));
    check("wall=61 roof=14 terrain=56", game_counts[kWallPool] == 61 && game_counts[kRoofPool] == 14 && game_counts[kTerrainPool] == 56);

    auto no_custom=L;
    no_custom.pool_id=no_custom.pool_slot=UINT32_MAX;
    check("optional fields missing on unpaged game", extract_paged_pools(game_pools,no_custom,64).empty());
    {
        auto m = wall_mat("small", 1);
        PoolResolution r;
        r.grouped.insert(m.guid);
        r.pools = {{derive_guid("small","pool","one"), "small:one", false, {0x10001, 1, 2, 3}},
                   {derive_guid("small","pool","two"), "small:two", false, {m.item_id}},
                   {derive_guid("small","pool","roof"), "small:roof", true, {7}}};
        auto counts = unpaged_counts(game_pools,L,64,game_counts,{m},r);
        check("refused hook keeps fitting pools and unrelated roof", r.pools.size() == 2 &&
              r.pools.front().name == "small:one" && r.pools.back().name == "small:roof");
        check("native selector fallback counts a shared game item once", counts[kWallPool] == 64 &&
              counts[kRoofPool] == 15 && counts[kTerrainPool] == 56);
        check("fallback explains the one refused pool and releases its material", r.grouped.empty() &&
              r.errors.size() == 1 && r.errors.front().find("two (mod small)") != std::string::npos &&
              r.errors.front().find("64 different materials") != std::string::npos);
    }
    for (uint32_t width : {64u,105u}) {
        auto shared=pool_registry({{kWallPool,1,width-1},{"other:bricks",2,2},{kRoofPool,3,width}});
        wr<uint32_t>(shared,8+24,1); // Two separate wall pools, same equipment slot.
        auto lists=extract_paged_pools(shared,L,width);
        pool_pager::Pager pager;
        check("two fitting pools need one larger selector", lists.size()==2 &&
              pager.configure(width,width,std::move(lists)) && pager.is_group_paged(3) && !pager.is_group_paged(4));
        ArrayView second;
        check("second list reads",array_at(shared,8+24+8,4,&second));
        wr<uint32_t>(shared,size_t(second.base-shared.data()),0x10001);
        check("shared item counts once, exact union needs no pager",extract_paged_pools(shared,L,width).empty());
    }

    // Clean game (no mods): byte-identical at both 64 and 105.
    {
        Bytes out64, out105;
        check("clean merge at 64", merge_pools(game_pools, L, {}, &out64, &why, 64) && out64 == game_pools);
        check("clean merge at 105", merge_pools(game_pools, L, {}, &out105, &why, 105) && out105 == game_pools);
    }

    // Old build (64): 61 + 3 = 64 fits; 4th (65th total) refused; remembered 4th is held.
    {
        std::vector<Material> live;
        for (int i = 0; i < 4; ++i) live.push_back(wall_mat("m", i));
        std::set<Guid> remembered = {live[3].guid};
        std::vector<Material> held;
        std::vector<std::string> refused;
        fit_pools(&live, game_counts, remembered, &held, &refused, 64);
        check("old 64 keeps 3, refuses 1", live.size() == 3 && refused.size() == 1);
        check("old 64 refusal text names 64", refused[0].find("at most 64") != std::string::npos);

        // Writer also enforces 64 when passed 4 placed walls.
        std::vector<Placed> placed4;
        for (int i = 0; i < 4; ++i) placed4.push_back(Placed{wall_mat("m", i), 200 + i, false});
        Bytes merged;
        check("writer refuses 65 at cap 64", !merge_pools(game_pools, L, placed4, &merged, &why, 64));
        check("writer admits 65 at cap 105", merge_pools(game_pools, L, placed4, &merged, &why, 105));
    }

    // New build (105): 61 + 43 = 104, 61 + 44 = 105 fit; 45th (106th total) refused.
    {
        std::vector<Material> live;
        for (int i = 0; i < 45; ++i) live.push_back(wall_mat("m", i));
        std::vector<Material> held;
        std::vector<std::string> refused;
        fit_pools(&live, game_counts, {}, &held, &refused, 105);
        check("new 105 keeps 44, refuses 1", live.size() == 44 && refused.size() == 1);
        check("new 105 refusal text names 105", refused[0].find("at most 105") != std::string::npos);

        std::vector<Placed> placed;
        for (size_t i = 0; i < live.size(); ++i) placed.push_back(Placed{live[i], 130 + static_cast<int>(i), false});
        Bytes merged;
        check("writer admits 105 walls at cap 105", merge_pools(game_pools, L, placed, &merged, &why, 105));
        std::map<std::string, uint32_t> served;
        check("served counts 105 walls", pool_counts(merged, L, &served, &why) && served[kWallPool] == 105);

        auto b105 = pool_budget_counts(kWallPool, 61, 105, 105);
        check("budget at 105 ready", b105.ready && b105.capacity == 105 && b105.game == 61 && b105.kiln == 44);
        auto b_over = pool_budget_counts(kWallPool, 61, 106, 105);
        check("budget at 106/105 mismatch", !b_over.ready);
        auto b_old = pool_budget_counts(kWallPool, 61, 65, 64);
        check("budget at 65/64 mismatch", !b_old.ready);
    }

    // Terrain pool at 105: 56 + 49 = 105 fits; 56 + 50 = 106 refused.
    {
        std::vector<Placed> t49;
        for (int i = 0; i < 49; ++i) t49.push_back(Placed{terrain_mat("t", i), 1 + i, false});
        Bytes out;
        check("terrain 56+49=105 refused at cap 64", !merge_terrain_pool(game_pools, L, t49, &out, &why, 64));
        check("terrain 56+49=105 admitted at cap 105", merge_terrain_pool(game_pools, L, t49, &out, &why, 105));
        t49.push_back(Placed{terrain_mat("t", 49), 50, false});
        check("terrain 56+50=106 refused at cap 105", !merge_terrain_pool(game_pools, L, t49, &out, &why, 105));
    }

    // Frozen 94052da4b1 encoding: one live cell, one kept cell, a 64-item
    // custom pool and a shape bound to it. Neither limit nor page is on wire.
    {
        Material m;
        m.live = true;
        m.guid.b.fill(0x22);
        std::vector<Placed> placed{{m, 130, false}};
        m.live = false;
        m.guid.b.fill(0x44);
        placed.push_back({m, 131, false});
        PoolDefinition def;
        def.valid = true;
        def.mod = "legacy";
        def.block = "walls";
        def.guid.b.fill(0x11);
        Shape shape;
        shape.item.b.fill(0x33);
        shape.pool = def.guid;
        std::map<std::string, PoolGameMaterial> catalog;
        for (uint32_t id = 1000; id < 1064; ++id) {
            auto& e = def.entries.emplace_back();
            e.game_material = std::to_string(id);
            catalog[e.game_material].item = id;
        }
        check("legacy live-cell hash excludes kept rows", handshake_hash(placed) == "3df7f5cf332a4cc5");
        Bytes baseline;
        for (uint32_t width : {64u, 105u, pool_room::kMaxLogicalCapacity}) {
            auto r = resolve_pools({def}, {}, catalog, width);
            admit_custom_pools(game_pools, L, &r, width);
            Bytes output;
            check("legacy 64 admitted and written", r.errors.empty() && r.pools.size() == 1 &&
                  merge_pools(game_pools, L, {}, r.pools, &output, &why, r.grouped, width), why);
            if (width == 64) baseline = output;
            check("legacy 64 unchanged pool bytes", !baseline.empty() && output == baseline);
            const auto hash = handshake_hash(placed, {}, r.pools, {shape});
            check("legacy 64 unchanged wire hash", hash == "b28c05ae66dfec69", hash);
            if (!r.pools.empty()) {
                std::swap(r.pools[0].items.front(), r.pools[0].items.back());
                check("changed order differs on wire", hash != handshake_hash(placed, {}, r.pools, {shape}));
            }
        }
    }

    // Custom building pool with 105 entries: refused at 64, admitted & written at 105, 106 refused at 105.
    {
        std::vector<Material> mats;
        PoolDefinition def;
        def.mod = "wide";
        def.block = "many";
        def.guid = derive_guid("wide", "materialpool", "many");
        def.valid = true;
        for (int i = 0; i < 105; ++i) {
            mats.push_back(wall_mat("wide", i));
            PoolEntry e;
            e.material = "wide:wall_" + std::to_string(i);
            def.entries.push_back(e);
        }
        auto r64 = resolve_pools({def}, mats, {}, 64);
        check("custom pool 105 refused at cap 64", r64.arguments_invalid && r64.pools.empty());
        auto r105 = resolve_pools({def}, mats, {}, 105);
        check("custom pool 105 resolved at cap 105", !r105.arguments_invalid && r105.errors.empty() && r105.pools.size() == 1 && r105.pools[0].items.size() == 105);
        admit_custom_pools(game_pools, L, &r105, 105);
        check("custom pool 105 admitted at cap 105", r105.pools.size() == 1 && r105.errors.empty());

        std::vector<Placed> placed;
        for (size_t i = 0; i < mats.size(); ++i) placed.push_back(Placed{mats[i], 130 + static_cast<int>(i), false});
        Bytes merged;
        check("custom pool 105 merges at cap 105",
              merge_pools(game_pools, L, placed, r105.pools, &merged, &why, r105.grouped, 105));
        std::map<std::string, uint32_t> served;
        check("custom pool 105 served with 105 items",
              pool_counts(merged, L, &served, &why) && served["wide:many"] == 105 && served[kWallPool] == 61);

        // 106th entry refused at cap 105.
        mats.push_back(wall_mat("wide", 105));
        PoolEntry e106;
        e106.material = "wide:wall_105";
        def.entries.push_back(e106);
        auto r106 = resolve_pools({def}, mats, {}, 105);
        check("custom pool 106 refused at cap 105", r106.arguments_invalid && r106.pools.empty());
    }

    // read_blocks stages custom pools with >64 entries so native admission (not parser) decides against running build width.
    {
        ojson arr = ojson::array();
        for (int i = 0; i < 105; ++i) arr.push_back(ojson{{"material", "wall_" + std::to_string(i)}});
        ojson doc = {{"buildingMaterialPools", {{"wide", {{"name", "Wide"}, {"materials", arr}}}}}};
        ModFile mf;
        mf.mod = "m";
        mf.clients = "mod";
        read_blocks(doc, &mf);
        check("read_blocks accepts 105-entry buildingMaterialPool",
              mf.errors.empty() && mf.pools.size() == 1 && mf.pools[0].entries.size() == 105);
    }
}

}  // namespace

int main() {
    test_layout_resolution();
    test_width_64_vs_105_admission();
    std::printf("pool room: %d checks passed, %d failed\n", g_passed, g_failed);
    return g_failed ? 1 : 0;
}
