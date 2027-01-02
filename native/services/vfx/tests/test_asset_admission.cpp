// SPDX-License-Identifier: MIT
// Runs the boot cook's actual option assignments with a tiny combined registry, and boot.cpp's count of the mods' effects
// that asks for the larger table.
#include "cook/vfxcook.h"
#include "effect_room_runtime.h"
#include "../assets/kiln_assets_internal.h"
#include "mesh_room_runtime.h"
#include "ledger.h"
#include "services/kiln_assets_vfx.h"

#include <cstdio>
#include <set>
#include <string>
#include <vector>

namespace kvb {
ojson parse_relaxed(const std::string& text) { return ojson::parse(text, nullptr, false, true); }  // pack.cpp's, without the cook
}

namespace kvx::expansion {
int g_asked = 0;
uint32_t g_need = 0, g_answer = 4096;
uint32_t room_for(uint32_t need) {
    ++g_asked, g_need = need;
    return g_answer;
}
}  // namespace kvx::expansion

namespace {
using namespace kvx;
using kvb::ojson;
#include "ask_room.inc"
#include "mesh_request.inc"
namespace effect_test {
using namespace kvx::effect_room;
#include "effect_request.inc"
}

int g_set = 0;
uint32_t g_capacity = 2048;
KilnResult KILN_CALL fake_budget(KilnAssetsVfxBudget* out) {
    out->capacity = g_capacity, out->game = 1611, out->reserved = 0;
    return KILN_OK;
}
KilnResult KILN_CALL fake_set(KilnOwner, uint32_t capacity) {
    ++g_set, g_capacity = capacity;
    return KILN_OK;
}
// What kiln.assets says a start can have of streamed textures (kiln#536) and of materials; an older one has no such answer.
KilnAssetsInternalApi g_assets_inside{};
const void* KILN_CALL fake_service(KilnStr name, uint32_t) {
    return std::string_view(name.ptr, name.len) == KILN_ASSETS_INTERNAL_SERVICE ? &g_assets_inside : nullptr;
}
const KilnApi* fake_api() {
    static KilnApi api{};
    api.service = &fake_service;
    g_assets_inside.header.size = sizeof g_assets_inside;
    g_assets_inside.stream_textures = []() -> uint32_t { return 20479; };
    g_assets_inside.materials = [](uint32_t kind) -> uint32_t { return kind == 1 ? 8192 : kind == 6 ? 1024 : 128; };
    return &api;
}
const KilnApi* const g_api = fake_api();

// One mod with `blocks` effects, split over a data file and a stored one.
std::vector<kvb::ModInput> mods_with(uint32_t blocks) {
    kvb::ModInput m;
    m.id = "pack";
    std::string a = "{\"vfx\":{", b = "{\"vfx\":{";
    for (uint32_t i = 0; i < blocks; ++i) {
        std::string& to = i % 2 ? a : b;
        to += std::string(to.back() == '{' ? "" : ",") + "\"fx" + std::to_string(i) + "\":{}";
    }
    m.documents.emplace_back("blocks/a.json", a + "},\"materials\":{\"x\":{}}} // relaxed");
    m.documents.emplace_back("pending/b.json", b + "}}");
    m.documents.emplace_back("blocks/other.json", "[]");
    return {m};
}
bool ask_case(uint32_t blocks, int asked, uint32_t admission, uint32_t archive = 1611) {
    KilnAssetsVfxApi api{};
    api.budget = &fake_budget, api.set_capacity = &fake_set;
    expansion::g_asked = g_set = 0;
    g_capacity = 2048;
    ledger::Boot b;
    b.admission = 2048, b.game_vfx = 1611;
    ask_room(mods_with(blocks), archive, &api, 1, &b);
    if (expansion::g_asked == asked && g_set == asked && b.admission == admission) return true;
    std::fprintf(stderr, "FAIL: %u blocks: asked %d time(s), admission %u\n", blocks, expansion::g_asked, b.admission);
    return false;
}
}  // namespace

int main() {
    if (!ask_case(437, 0, 2048) || !ask_case(438, 1, 4096)) return 1;
    if (kvx::expansion::g_need != 2049) return std::fprintf(stderr, "FAIL: need %u\n", kvx::expansion::g_need), 1;
    // another loader added 40 effects to the archive: they need room too; an archive that says less changes nothing
    if (!ask_case(397, 0, 2048, 1651) || !ask_case(398, 1, 4096, 1651) || kvx::expansion::g_need != 2049 || !ask_case(437, 0, 2048, 0))
        return std::fprintf(stderr, "FAIL: another loader's effects are not counted\n"), 1;
    {
        // a block a mod's code stored for the next start is the effect its data file defines, also under a new name: one place
        auto mods = mods_with(437);
        mods[0].documents.emplace_back("pending/again.json", mods[0].documents[0].second);
        mods[0].documents.emplace_back("pending/renamed.json", "{\"vfx\":{\"new\":{\"was\":\"fx0\"}}}");
        KilnAssetsVfxApi api{};
        api.budget = &fake_budget, api.set_capacity = &fake_set;
        expansion::g_asked = g_set = 0, g_capacity = 2048;
        ledger::Boot b;
        b.admission = 2048, b.game_vfx = 1611;
        ask_room(mods, 1611, &api, 1, &b);
        if (expansion::g_asked || b.admission != 2048)
            return std::fprintf(stderr, "FAIL: 437 effects, some stored twice: asked %d time(s) for %u\n", expansion::g_asked, expansion::g_need), 1;
        std::puts("PASS VFX room: an effect in two files takes one place");
    }
    kvx::expansion::g_answer = 2048;  // no larger table here: the cook admits against the stock one
    ledger::Boot off;
    off.admission = 2048, off.game_vfx = 1611;
    KilnAssetsVfxApi api{};
    api.budget = &fake_budget, api.set_capacity = &fake_set;
    g_set = 0, g_capacity = 2048;
    ask_room(mods_with(438), 1611, &api, 1, &off);
    if (g_set || off.admission != 2048) return std::fprintf(stderr, "FAIL: a stock answer changed the admission\n"), 1;
    std::puts("PASS VFX room: 437 blocks ask for none, 438 ask once, a stock answer changes nothing");

    kvb::GameCounts g_game{};
    g_game.vfx = 1575;
    struct { struct { uint32_t admission, reserved; } b; } lb{{2048, 1}};
#include "asset_admission.inc"
    kvb::Budget budget(opt.game, opt.capacity);
    kvb::BudgetNeed pack;
    pack.vfx = 473;
    std::string reason;
    const bool accepted = budget.try_add(pack, &reason);
    const uint32_t type_list_count = g_game.vfx + lb.b.reserved + budget.used_vfx();
    if (accepted || type_list_count > lb.b.admission) {
        std::fprintf(stderr, "FAIL: %u original + %u raw asset + %u cooked = %u VFX reach a %u-entry registry\n",
                     g_game.vfx, lb.b.reserved, budget.used_vfx(), type_list_count, lb.b.admission);
        return 1;
    }
    pack.vfx = 472;
    if (reason != "VFX: needs 473, 472 left" || !budget.try_add(pack, nullptr) ||
        g_game.vfx + lb.b.reserved + budget.used_vfx() != lb.b.admission) {
        std::fprintf(stderr, "FAIL: a fitting pack must fill the registry, refusal was %s\n", reason.c_str());
        return 1;
    }
    std::puts("PASS VFX boot admission: 473 refused, 472 fit with one external VFX resource");

    // Streamed textures: the cook fills what the start can have, 20,479 less the game's 14,169, and never one more.
    {
        kvb::Budget textures(opt.game, opt.capacity);
        kvb::BudgetNeed many;
        for (int i = 0; i < 6311; ++i) many.streamed_textures.insert(std::to_string(i));
        std::string why;
        const bool over = textures.try_add(many, &why);
        many.streamed_textures.erase("0");
        if (over || why != "streamed textures: needs 6311, 6310 left" || !textures.try_add(many, nullptr) || textures.room_streamed_textures() != 0)
            return std::fprintf(stderr, "FAIL: streamed textures, refusal was %s\n", why.c_str()), 1;
        g_assets_inside.header.size = offsetof(KilnAssetsInternalApi, stream_textures);
        if (kiln_assets_stream_textures(g_api, 16383) != 16383 || kiln_assets_stream_textures(nullptr, 16383) != 16383)
            return std::fprintf(stderr, "FAIL: without the answer the game's own number stays\n"), 1;
    }
    std::puts("PASS VFX boot admission: 6,310 streamed textures of mods fit, 6,311 don't, and the game's own number without kiln.assets' answer");

    // Materials the same way: 8,192 less the game's 3,471, and 1,024 on the Grid effect.
    {
        const kvb::Budget materials(opt.game, opt.capacity);
        kvb::BudgetNeed fits, over;
        fits.materials = 8192 - opt.game.materials, fits.grid_materials = 1024;
        over.materials = fits.materials + 1, over.grid_materials = 1025;
        const kvb::BudgetCheck ok = materials.check_add(fits), warned = materials.check_add(over);  // more than fit is a warning, no refusal
        if (!ok.ok || !ok.warnings.empty() || !warned.ok || warned.warnings.size() != 2 ||
            warned.warnings[0].find("needs 4722, 4721 left of 8192 Pbr material slots (8193 total)") == std::string::npos ||
            warned.warnings[1].find("needs 1025, 1024 left of 1024 (1025 total)") == std::string::npos)
            return std::fprintf(stderr, "FAIL: the room for materials: %s\n", warned.warnings.empty() ? "no warning" : warned.warnings[0].c_str()), 1;
        g_assets_inside.header.size = offsetof(KilnAssetsInternalApi, materials);
        if (kiln_assets_materials(g_api, 1, 4096) != 4096 || kiln_assets_materials(nullptr, 6, 128) != 128)
            return std::fprintf(stderr, "FAIL: without the answer the game's own numbers of materials stay\n"), 1;
    }
    std::puts("PASS VFX boot admission: 8,192 PBR and 1,024 grid materials fit, one more is a warning, and the game's own numbers without kiln.assets' answer");

    {
        kvb::CookOptions opt{};
        kvb::Guid a{}, b{};
        b.b[0] = 1;
        opt.existing_meshes = {{a, 60000, false, 0, "replaced"}, {b, 28000, false, 0, "raw"}};
        kvb::CookResult final{};
        final.used_meshes = 2;
        final.used_mesh_bytes = 28140;
        kvb::ServedResource item{};
        item.type = kvb::kTypeMesh;
        item.guid = a;
        item.mod = "cooked";
        item.data.resize(56);
        item.data[8] = 140;
        final.resources.push_back(item);
        const auto req = final_mesh_request(opt, final, true);
        if (req.mod_new_meshes != 2 || req.mod_added_bytes != 28140 || req.contributors.size() != 2 ||
            req.contributors[0].mod != "cooked" || req.contributors[0].bytes != 140 ||
            req.contributors[1].mod != "raw" || req.contributors[1].bytes != 28000) return 1;
        std::puts("PASS final mesh request: two winning GUIDs, no charge for the replaced layer");
    }
    // Mesh byte admission: 19,860 B fits stock; 19,861 B exceeds stock and grows via request_mesh_bytes;
    // duplicate blobs across 2 distinct GUIDs charge twice; GUID replacement charges net delta only.
    {
        kvb::Budget mb;
        kvb::Guid g1{}, g2{};
        g1.b[0] = 1;
        g2.b[0] = 2;
        kvb::BudgetNeed fit;
        fit.mesh_entries.push_back({g1, 19860, false, 0, "m1"});
        auto c0 = mb.check_add(fit);
        if (!c0.ok || c0.mesh_bytes_over) return std::fprintf(stderr, "FAIL: 19,860 B must fit stock\n"), 1;

        kvb::BudgetNeed over;
        over.mesh_entries.push_back({g1, 19861, false, 0, "m1"});
        auto c1 = mb.check_add(over);
        if (c1.ok || !c1.only_mesh_bytes_over || c1.why != "mesh memory (bytes): needs 19861, 19860 left")
            return std::fprintf(stderr, "FAIL: 19,861 B stock refusal mismatch: %s\n", c1.why.c_str()), 1;

        mb.set_mesh_bytes_capacity(17891328u);  // +64 KiB
        kvb::BudgetNeed dup;
        dup.mesh_entries.push_back({g1, 32768, false, 0, "m1"});
        dup.mesh_entries.push_back({g2, 32768, false, 0, "m1"});
        auto c2 = mb.check_add(dup);
        if (!c2.ok || c2.new_meshes != 2 || c2.mesh_bytes_needed != 65536 || !mb.commit_add(dup, &c2))
            return std::fprintf(stderr, "FAIL: duplicate blob on 2 GUIDs must charge 65,536 B and 2 records\n"), 1;

        kvb::BudgetNeed rep;
        rep.mesh_entries.push_back({g1, 10000, false, 0, "m2"});
        auto c3 = mb.check_add(rep);
        if (!c3.ok || c3.new_meshes != 0 || c3.mesh_bytes_delta != -22768 || !mb.commit_add(rep, &c3) ||
            mb.used_meshes() != 2 || mb.used_mesh_bytes() != 42768)
            return std::fprintf(stderr, "FAIL: GUID replacement accounting wrong\n"), 1;
        std::puts("PASS VFX mesh admission: 19,860 stock, 19,861 growth, duplicate blobs and GUID replacement");
    }
    // Effect room request + sound/curve/curve-bytes admission boundaries.
    {
        KilnAssetsInternalApi assets{};
        assets.vfx_sound_layers = [](void (*fn)(const KilnAssetsSoundLayer*, void*), void* user) {
            KilnAssetsSoundLayer l{};
            l.game_sound_count = 6;
            l.game_known = 1;
            l.mod = {"rawmod", 6};
            l.sound_guid[0] = 1;
            fn(&l, user);
            l.sound_guid[0] = 2;
            fn(&l, user);
            l.mod = {"cookmod", 7};
            fn(&l, user);  // shared key
            l.sound_guid[0] = 3;
            fn(&l, user);
        };
        assets.vfx_curve_layers = [](void (*fn)(const KilnAssetsCurveLayer*, void*), void* user) {
            KilnAssetsCurveLayer l{};
            l.game_count = 8;
            l.game_bytes = 2048;
            l.game_max_slack = 128;
            l.game_known = 1;
            l.guid[0] = 11;
            l.mod = {"oldmod", 6};
            l.curve_bytes = 4000;
            fn(&l, user);
            l.mod = {"winmod", 6};
            l.curve_bytes = 1024;
            fn(&l, user);
            l.guid[0] = 12;
            l.mod = {"raw2", 4};
            l.curve_bytes = 2048;
            fn(&l, user);
        };
        const auto ereq = effect_test::final_effect_request(assets);
        if (ereq.mod_added_sounds != 3 || ereq.mod_added_curves != 2 || ereq.mod_added_curve_bytes != 3072 ||
            ereq.max_curve_slack != 128 || ereq.sound_contributors.size() != 2 || ereq.curve_contributors.size() != 2 ||
            ereq.curve_byte_contributors.size() != 2)
            return std::fprintf(stderr, "FAIL: final_effect_request contributor rollup mismatch\n"), 1;
        // Verify winning curve layer (c1 -> winmod 1024, not oldmod 4000)
        bool saw_winmod = false, saw_oldmod = false;
        for (const auto& c : ereq.curve_byte_contributors) {
            if (c.mod == "winmod" && c.quantity == 1024) saw_winmod = true;
            if (c.mod == "oldmod") saw_oldmod = true;
        }
        if (!saw_winmod || saw_oldmod) return std::fprintf(stderr, "FAIL: replaced curve layer was charged\n"), 1;

        kvb::Guid c1{};
        kvb::Budget unrelated;
        if (!unrelated.seed_curve({c1, 9000, false, 0, "raw"}) || !unrelated.check_add({}).ok)
            return std::fprintf(stderr, "FAIL: raw curve pressure refused an unrelated block\n"), 1;
        kvb::Budget eb;
        kvb::BudgetNeed s10;
        for (int i = 0; i < 10; ++i) s10.sounds.insert("s" + std::to_string(i));
        if (!eb.check_add(s10).ok) return std::fprintf(stderr, "FAIL: 6+10=16 sounds must fit stock\n"), 1;
        kvb::BudgetNeed s11 = s10;
        s11.sounds.insert("s10");
        auto cs = eb.check_add(s11);
        if (cs.ok || !cs.sounds_over || !cs.growable_only_over)
            return std::fprintf(stderr, "FAIL: 6+11=17 sounds must trip sounds_over\n"), 1;
        eb.set_sounds_capacity(24);
        if (!eb.commit_add(s11, nullptr) || eb.used_sounds() != 11)
            return std::fprintf(stderr, "FAIL: enlarged sound cap 24 must accept 11 mod sounds\n"), 1;

        // Curve count (8+8=16 fits, 8+9=17 trips) and curve bytes (8192 fits, 8193 trips, plus OA slack).
        kvb::BudgetNeed c9;
        for (int i = 0; i < 9; ++i) {
            kvb::Guid g{};
            g.b[0] = static_cast<uint8_t>(50 + i);
            c9.curve_entries.push_back({g, 64, false, 0, "cm"});
        }
        auto cc = eb.check_add(c9);
        if (cc.ok || !cc.curves_over || !cc.growable_only_over)
            return std::fprintf(stderr, "FAIL: 8+9=17 curves must trip curves_over\n"), 1;
        eb.set_curves_capacity(65);
        if (!eb.commit_add(c9, nullptr) || eb.used_curves() != 9)
            return std::fprintf(stderr, "FAIL: enlarged curve cap 65 must accept 9 mod curves\n"), 1;

        // Curve bytes around 8,192 B (current used_curve_bytes = 9 * 64 = 576 B; 8192 - 576 = 7616 B left).
        kvb::Guid gbig{};
        gbig.b[0] = 99;
        kvb::BudgetNeed bfit;
        bfit.curve_entries.push_back({gbig, 7168, false, 0, "bm"});  // 7168 = 7<<10, 0 OA slack, 576+7168=7744 <= 8192
        if (!eb.check_add(bfit).ok) return std::fprintf(stderr, "FAIL: 7744 curve bytes must fit stock 8192\n"), 1;
        kvb::BudgetNeed bover;
        bover.curve_entries.push_back({gbig, 7620, false, 0, "bm"});  // 576+7620 = 8196 > 8192
        auto cb = eb.check_add(bover);
        if (cb.ok || !cb.curve_bytes_over || !cb.growable_only_over)
            return std::fprintf(stderr, "FAIL: >8192 curve bytes must trip curve_bytes_over\n"), 1;
        eb.set_curve_bytes_capacity(16384);
        if (!eb.commit_add(bover, nullptr) || eb.used_curve_bytes() != 576 + 7620)
            return std::fprintf(stderr, "FAIL: enlarged curve bytes 16384 must accept 7620 B curve\n"), 1;
        std::puts("PASS VFX effect admission: final_effect_request, sounds 16/17, curves 16/17, curve bytes 8192");
    }
}
