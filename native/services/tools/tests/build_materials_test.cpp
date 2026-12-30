// SPDX-License-Identifier: MIT
// Real production path tests for kiln.build.materials (build_materials.h + build_materials_runtime.inl in presentation.cpp).
// Exercises per-mod add/remove/clear/get/getAll, owner retirement, selector_enter/leave across groups1 (full) and
// groups2 (currentOnly), owned-row preservation, Mode 0/3 stale-row stripping, capacity caps, expanded 105-row layout,
// ammo::observe listing, custom terrain tool filtering, MaterialPaging coordination, and client world lifecycle.
#define main presentation_fixture
#include "presentation_api.cpp"
#undef main
#include "../ammo_runtime.h"
#include "../build_materials.h"

#include <cstring>
#include <iostream>
#include <vector>

namespace {
KilnClientState g_client_state{};
KilnResult KILN_CALL fake_client_state(KilnClientState* out) {
    *out = g_client_state;
    return KILN_OK;
}
bool KILN_CALL fake_client_thread() { return true; }

KilnWorldEventFn g_world_cb{};
void* g_world_user{};
KilnResult KILN_CALL fake_subscribe_world(KilnOwner, KilnWorldEventFn fn, void* user, KilnHandle* out) {
    g_world_cb = fn;
    g_world_user = user;
    *out = 77;
    return KILN_OK;
}

std::unordered_set<KilnOwner> g_live_owners{10, 20, 30, 88};
KilnResult KILN_CALL live_tick(KilnOwner owner, int32_t, KilnTickFn, void*, KilnHandle* out) {
    if (!g_live_owners.contains(owner)) return KILN_ERR_REVOKED;
    *out = 1;
    return KILN_OK;
}

uint32_t g_held_item = 0;
uint32_t KILN_CALL fake_held() { return g_held_item; }

// Simulates vanilla MaterialSelector Mode 0 (active group keeps rows and zeroes stock, then adds owned stock).
struct OwnedStock { uint32_t group, item; uint64_t stock; };
std::vector<OwnedStock> g_owned;
bool g_clear_groups = false;

void simulate_vanilla_body(uint8_t* base, size_t stride, size_t sel_off, size_t val_off, size_t active_off,
                           uint8_t current_only, uint32_t finalizer_selected[7]) {
    uint8_t active = base[active_off];
    for (uint32_t g = 0; g < 7; ++g) {
        if (current_only && active != g) continue;
        auto* grp = reinterpret_cast<SelectorGroup*>(base + g * stride);
        if (g_clear_groups) {
            grp->count = 0;
        } else {
            // Mode 0 active / Mode 3 behavior: keep existing rows and zero their stock.
            for (uint64_t i = 0; i < grp->count; ++i) grp->data[i].count = 0;
        }
        for (const auto& o : g_owned) {
            if (o.group != g) continue;
            bool merged = false;
            for (uint64_t i = 0; i < grp->count; ++i) {
                if (grp->data[i].item == o.item) {
                    grp->data[i].count += o.stock;
                    merged = true;
                    break;
                }
            }
            if (!merged && grp->count < grp->capacity) {
                SelectorRow r{};
                r.item = o.item;
                r.source[0] = 0x55;
                r.count = o.stock;
                grp->data[grp->count++] = r;
            }
        }
        // Simulate ui/AmmoFinalizer running inside MaterialSelector BEFORE tap_done.
        uint64_t sel = 0;
        uint8_t valid = 0;
        if (finalizer_selected && finalizer_selected[g]) {
            for (uint64_t i = 0; i < grp->count; ++i) {
                if (grp->data[i].item == finalizer_selected[g]) {
                    sel = i;
                    valid = 1;
                    break;
                }
            }
        }
        std::memcpy(base + g * stride + sel_off, &sel, sizeof sel);
        std::memcpy(base + g * stride + val_off, &valid, sizeof valid);
    }
}

void init_legacy_hud(std::vector<uint8_t>& buf, uint8_t active) {
    constexpr size_t stride = sizeof(SelectorGroup);
    buf.assign(stride * 7 + 16, 0);
    for (uint32_t g = 0; g < 7; ++g) {
        auto* grp = reinterpret_cast<SelectorGroup*>(buf.data() + g * stride);
        grp->data = grp->inline_rows;
        grp->count = 0;
        grp->capacity = 64;
    }
    buf[stride * 7] = active;
}

void init_expanded_hud(std::vector<uint8_t>& buf, uint8_t active) {
    constexpr size_t stride = 0xa20;
    buf.assign(stride * 7 + 16, 0);
    for (uint32_t g = 0; g < 7; ++g) {
        auto* grp = reinterpret_cast<SelectorGroup*>(buf.data() + g * stride);
        grp->data = reinterpret_cast<SelectorRow*>(buf.data() + g * stride + 0x28);
        grp->count = 0;
        grp->capacity = 105;
    }
    buf[stride * 7] = active;
}

void run_selector_pass(std::vector<uint8_t>& buf, void* access, uint8_t current_only,
                       uint32_t finalizer_selected[7], bool use_paging_callback = false) {
    auto* groups = reinterpret_cast<SelectorGroup*>(buf.data());
    const auto frame = reinterpret_cast<uintptr_t>(buf.data()) ^ 0x1234u;
    selector_enter(groups, access, current_only, frame);
    simulate_vanilla_body(buf.data(), ammo::layout.stride, ammo::layout.selected, ammo::layout.valid,
                          ammo::layout.active, current_only, finalizer_selected);
    if (use_paging_callback) {
        CHECK(material_paging.apply_materials(frame, groups));
    }
    selector_leave(frame, groups);
}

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

    // Per-owner cap (512).
    for (uint32_t i = 1; i <= KILN_BUILD_MATERIALS_MAX_PER_OWNER; ++i)
        CHECK(reg.add(10, KILN_BUILD_SHAPE_ROOF, 5000 + i) == KILN_OK);
    CHECK(reg.add(10, KILN_BUILD_SHAPE_ROOF, 9999) == KILN_ERR_BUFFER_TOO_SMALL);
    // Idempotent add of existing item still succeeds at the cap.
    CHECK(reg.add(10, KILN_BUILD_SHAPE_ROOF, 5001) == KILN_OK);
    // Another owner has its own 512 budget.
    CHECK(reg.add(20, KILN_BUILD_SHAPE_ROOF, 9999) == KILN_OK);
    reg.clear();
    CHECK(!reg.has_any());
}
}  // namespace

int main() {
    presentation_fixture();
    test_portable_registry();

    // Wire up production runtime globals in presentation.cpp.
    KilnClientApi client_table{};
    client_table.state = &fake_client_state;
    client_table.on_client_thread = &fake_client_thread;
    KilnApi fake{};
    fake.size = sizeof fake;
    fake.abi_version = KILN_ABI_VERSION;
    fake.subscribe_tick = &live_tick;
    fake.unsubscribe = &unsubscribe;
    fake.subscribe_world = &fake_subscribe_world;
    fake.service = &service;
    fake.constant = &catalog_fixture_constant;
    fake.feature = &catalog_fixture_feature;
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

    const KilnBuildMaterialsApi* bm = kiln_tools_build_materials_api();
    CHECK(bm && bm->header.size == sizeof(KilnBuildMaterialsApi) && bm->header.version == KILN_BUILD_MATERIALS_VERSION);

    // Before start(), add answers UNAVAILABLE.
    build_materials::stop();
    CHECK(!build_materials::available());
    CHECK(bm->add(10, KILN_BUILD_SHAPE_WALL, 2001) == KILN_ERR_UNAVAILABLE);

    CHECK(build_materials::start());
    CHECK(build_materials::available());
    CHECK(bm->add(999, KILN_BUILD_SHAPE_WALL, 2001) == KILN_ERR_REVOKED);

    // Add materials for Wall (3), Roof (4), Terrain (2) across two mods.
    CHECK(bm->add(10, KILN_BUILD_SHAPE_WALL, 2001) == KILN_OK);   // owned by player (stock 42)
    CHECK(bm->add(10, KILN_BUILD_SHAPE_WALL, 2002) == KILN_OK);   // unowned
    CHECK(bm->add(20, KILN_BUILD_SHAPE_WALL, 2003) == KILN_OK);   // unowned (mod 20)
    CHECK(bm->add(10, KILN_BUILD_SHAPE_ROOF, 3001) == KILN_OK);   // unowned roof
    CHECK(bm->add(10, KILN_BUILD_SHAPE_TERRAIN, 4001) == KILN_OK); // unowned terrain

    CHECK(material_paging.keep_zero_stock(3, 2002));
    CHECK(material_paging.keep_zero_stock(3, 2003));
    CHECK(!material_paging.keep_zero_stock(3, 9999));
    CHECK(!material_paging.keep_zero_stock(0, 2002));  // arrows untouched
    CHECK(material_paging.extra_count(3) == 3);
    CHECK(material_paging.extra_count(4) == 1);
    CHECK(material_paging.extra_count(2) == 1);
    CHECK(material_paging.extra_count(5) == 0);

    // Build groups1 (legacy 64-slot layout, currentOnly = 0): owned stock keeps its count & source; unowned appended at 0.
    uint32_t held = 100;
    const uint32_t* access[16]{};
    access[15] = &held;
    g_owned = {
        {0, 500, 10},    // arrow
        {2, 4000, 25},   // owned terrain
        {3, 2001, 42},   // owned wall (also added by mod 10)
        {3, 2099, 0},    // vanilla zero-stock wall row (kept in Mode 0 active)
        {4, 3000, 7},    // owned roof
    };
    g_clear_groups = false;
    std::vector<uint8_t> hud1;
    init_legacy_hud(hud1, 3);
    uint32_t fin_sel[7]{};
    fin_sel[3] = 2001;
    run_selector_pass(hud1, access, 0, fin_sel);

    auto group_of = [](std::vector<uint8_t>& buf, uint32_t g) -> SelectorGroup* {
        return reinterpret_cast<SelectorGroup*>(buf.data() + g * ammo::layout.stride);
    };
    // Arrows untouched.
    CHECK(group_of(hud1, 0)->count == 1 && group_of(hud1, 0)->data[0].item == 500);
    // Wall: 2001 (stock 42, source 0x55), 2099 (vanilla stock 0), 2002 (stock 0), 2003 (stock 0) — no duplicate of 2001!
    auto* wall = group_of(hud1, 3);
    CHECK(wall->count == 4);
    CHECK(wall->data[0].item == 2001 && wall->data[0].count == 42 && wall->data[0].source[0] == 0x55);
    CHECK(wall->data[1].item == 2099 && wall->data[1].count == 0);
    CHECK(wall->data[2].item == 2002 && wall->data[2].count == 0 && wall->data[2].source[0] == 0);
    CHECK(wall->data[3].item == 2003 && wall->data[3].count == 0 && wall->data[3].source[0] == 0);
    // Roof: 3000 (stock 7), 3001 (stock 0).
    CHECK(group_of(hud1, 4)->count == 2 && group_of(hud1, 4)->data[1].item == 3001 && group_of(hud1, 4)->data[1].count == 0);
    // Terrain: 4000 (stock 25), 4001 (stock 0).
    CHECK(group_of(hud1, 2)->count == 2 && group_of(hud1, 2)->data[1].item == 4001 && group_of(hud1, 2)->data[1].count == 0);

    // kiln.ui.ammo v2 list() observes the mod-added materials!
    KilnUiAmmoList listed{};
    listed.size = sizeof listed;
    CHECK(kiln_tools_ammo_api()->list(KUA_STOCK_BLUEPRINT, &listed) == KILN_OK);
    CHECK(listed.count == 4 && listed.rows[2].item == 2002 && listed.rows[2].count == 0 && listed.rows[3].item == 2003);

    // Mode 0/3 stale-row removal: mod 10 removes 2002, mod 20 retires -> BOTH disappear on next pass without clearing,
    // while vanilla's own zero-stock row 2099 and owned row 2001 remain untouched!
    CHECK(bm->remove(10, KILN_BUILD_SHAPE_WALL, 2002) == KILN_OK);
    g_live_owners.erase(20);
    owner_retiring(20, nullptr);
    run_selector_pass(hud1, access, 0, fin_sel);
    CHECK(wall->count == 2 && wall->data[0].item == 2001 && wall->data[0].count == 42 && wall->data[1].item == 2099);

    // groups2 (currentOnly = 1) + selection preservation across rebuild for a mod-added item.
    CHECK(bm->add(10, KILN_BUILD_SHAPE_WALL, 2050) == KILN_OK);
    std::vector<uint8_t> hud2;
    init_legacy_hud(hud2, 3);
    uint32_t no_sel[7]{};
    run_selector_pass(hud2, access, 1, no_sel);
    auto* wall2 = group_of(hud2, 3);
    CHECK(wall2->count == 3 && wall2->data[2].item == 2050);
    // Roof (inactive group) was NOT modified in currentOnly = 1 pass.
    CHECK(group_of(hud2, 4)->count == 0);
    // Select mod-added 2050 in groups2, then rebuild with currentOnly = 1 (finalizer doesn't know 2050 before tap_done):
    // entry_selected restores selection to 2050 cleanly!
    wall2->selected = 2;
    wall2->has_selected = 1;
    run_selector_pass(hud2, access, 1, no_sel);
    CHECK(wall2->count == 3 && wall2->has_selected == 1 && wall2->selected == 2 && wall2->data[2].item == 2050);

    // MaterialPaging apply_materials callback does not double-append when selector_leave follows.
    run_selector_pass(hud2, access, 1, no_sel, /*use_paging_callback=*/true);
    CHECK(wall2->count == 3 && wall2->data[2].item == 2050);

    // Copied groups2 (matching sort modes skipped MaterialSelector) strips a removed mod row when groups2 later
    // switches to currentOnly = 1, while keeping a vanilla recently-spent row (count == 0, non-zero source).
    std::vector<uint8_t> hud_copied;
    init_legacy_hud(hud_copied, 3);
    auto* wall_cp = group_of(hud_copied, 3);
    wall_cp->data[0] = wall2->data[0];  // 2001, source 0x55 (owned)
    wall_cp->data[1] = wall2->data[1];  // 2099, source 0x55, count 0 (vanilla recently spent)
    wall_cp->data[2] = wall2->data[2];  // 2050, source 0, count 0 (copied from groups1)
    wall_cp->count = 3;
    CHECK(bm->remove(10, KILN_BUILD_SHAPE_WALL, 2050) == KILN_OK);
    run_selector_pass(hud_copied, access, 1, no_sel);
    CHECK(wall_cp->count == 2 && wall_cp->data[0].item == 2001 && wall_cp->data[1].item == 2099);

    // Capacity guard (legacy 64): fill 63 owned walls + add 10 mod walls -> caps cleanly at 64, never overflows!
    g_owned.clear();
    for (uint32_t i = 0; i < 63; ++i) g_owned.push_back({3, 6000 + i, 1});
    for (uint32_t i = 0; i < 10; ++i) CHECK(bm->add(10, KILN_BUILD_SHAPE_WALL, 7000 + i) == KILN_OK);
    g_clear_groups = true;
    run_selector_pass(hud1, access, 0, no_sel);
    CHECK(wall->count == 64 && wall->data[63].item == 2001);

    // Expanded 105-row layout (clients 27054636..27410447): fills cleanly up to 105!
    ammo::layout = {0xa20, 0xa00, 0xa08, 0x46e0, 0x78};
    std::vector<uint8_t> hud_exp;
    init_expanded_hud(hud_exp, 3);
    g_owned.clear();
    for (uint32_t i = 0; i < 100; ++i) g_owned.push_back({3, 6000 + i, 1});
    run_selector_pass(hud_exp, access, 0, no_sel);
    auto* wall_exp = group_of(hud_exp, 3);
    CHECK(wall_exp->count == 105 && wall_exp->data[100].item == 2001 && wall_exp->data[104].item == 7003);

    // Custom terrain tool filter_terrain still restricts group 2 when a custom tool is held!
    ammo::layout = {sizeof(SelectorGroup), offsetof(SelectorGroup, selected), offsetof(SelectorGroup, has_selected),
                    sizeof(SelectorGroup) * 7, 0x78};
    for (uint32_t i = 0; i < KILN_TOOL_HOOK_COUNT; ++i) kiln_tools_report_hook(i, 1);
    auto tool = definition();
    KilnHandle tool_handle = 0;
    CHECK(kiln_tools_define_family(10, &tool, &tool_handle) == KILN_OK);
    g_held_item = tool.tool;
    kiln_tools_presentation_set_held_provider(&fake_held);
    held = tool.tool;
    g_owned = {{2, 1257792166u, 5}, {2, 4000, 3}};
    init_legacy_hud(hud1, 2);
    run_selector_pass(hud1, access, 0, no_sel);
    // Mod added 4001 to Terrain, but custom tool's pool only allows 1257792166u -> filter_terrain wins for custom tools!
    CHECK(group_of(hud1, 2)->count == 1 && group_of(hud1, 2)->data[0].item == 1257792166u);
    CHECK(kiln_tools_remove_family(10, tool_handle) == KILN_OK);
    g_held_item = 0;

    // Client world stop clears tracked group tokens while keeping mod registrations intact.
    CHECK(g_world_cb != nullptr);
    KilnWorldEvent ev{sizeof ev, KILN_WORLD_CLIENT, KILN_WORLD_STOPPING, 4};
    g_world_cb(&ev, g_world_user);
    CHECK(!build_materials::has_injected.load());
    CHECK(build_materials::registry.has_any());

    build_materials::stop();
    CHECK(!build_materials::available());
    CHECK(!build_materials::registry.has_any());

    std::cout << "build_materials_test: " << checks << " checks passed\n";
    return 0;
}
