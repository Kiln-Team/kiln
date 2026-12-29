// SPDX-License-Identifier: MIT
// Host unit tests for kiln.character_editor's pure core (ASan/UBSan + TSan).
#include <atomic>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "../character_editor_core.h"

using namespace kiln::chareditor;

namespace {

KilnStr ks(const char* s) { return KilnStr{s, s ? std::strlen(s) : 0}; }

struct FakeUi final : UiOps {
    uintptr_t next_id = 1;
    std::vector<uintptr_t> open_frames;
    std::vector<std::string> texts;
    std::vector<uint32_t> fills;
    std::vector<uint32_t> images_drawn;
    std::set<int> click_on_test_num;  // 1-based click_test call index that returns true
    int click_calls = 0;
    uint32_t fake_image_id = 777;
    bool fail_next_begin = false;

    uintptr_t begin_vstack(float) override {
        if (fail_next_begin) return fail_next_begin = false, 0;
        const uintptr_t h = next_id++;
        open_frames.push_back(h);
        return h;
    }
    uintptr_t begin_grid(uint32_t, float, float) override {
        if (fail_next_begin) return fail_next_begin = false, 0;
        const uintptr_t h = next_id++;
        open_frames.push_back(h);
        return h;
    }
    uintptr_t begin_child(uint64_t, float, float, float, float, float) override {
        if (fail_next_begin) return fail_next_begin = false, 0;
        const uintptr_t h = next_id++;
        open_frames.push_back(h);
        return h;
    }
    void end_frame(uintptr_t handle) override {
        assert(!open_frames.empty() && open_frames.back() == handle);
        open_frames.pop_back();
    }
    bool fill_rect(uintptr_t, uint32_t abgr, float) override {
        fills.push_back(abgr);
        return true;
    }
    bool draw_image(uintptr_t, uint32_t ui_image_id, uint32_t, float) override {
        images_drawn.push_back(ui_image_id);
        return true;
    }
    bool draw_text(std::string_view text, uint32_t, bool, bool) override {
        texts.emplace_back(text);
        return true;
    }
    bool click_test(uintptr_t) override {
        ++click_calls;
        return click_on_test_num.count(click_calls) != 0;
    }
    uint32_t resolve_image(KilnOwner, uint64_t image_key, uintptr_t) override {
        return image_key != 0 ? fake_image_id : 0u;
    }
};

void test_color_and_slider_math() {
    assert(rgba_to_abgr(0x112233ffu) == 0xff332211u);
    assert(rgba_to_abgr(0xff000080u) == 0x800000ffu);
    assert(fnv1a64("") == 0xcbf29ce484222325ull);
    assert(fnv1a64("Looks") != fnv1a64("Other"));

    assert(std::fabs(snap_slider(0.37f, 0.0f, 1.0f, 0.25f) - 0.25f) < 1e-5f);
    assert(std::fabs(snap_slider(0.38f, 0.0f, 1.0f, 0.25f) - 0.50f) < 1e-5f);
    assert(std::fabs(snap_slider(-5.0f, 0.0f, 10.0f, 1.0f) - 0.0f) < 1e-5f);
    assert(std::fabs(snap_slider(99.0f, 0.0f, 10.0f, 1.0f) - 10.0f) < 1e-5f);
    assert(std::fabs(step_slider(0.5f, +1, 0.0f, 1.0f, 0.25f) - 0.75f) < 1e-5f);
    assert(std::fabs(step_slider(0.0f, -1, 0.0f, 1.0f, 0.25f) - 0.0f) < 1e-5f);
    assert(format_slider_value(5.0f, 1.0f) == "5");
    assert(format_slider_value(0.5f, 0.1f) == "0.5");
}

void test_tab_bar_and_overflow_paging() {
    Core core;
    TabBarEntryRaw vanilla[10]{};
    for (uint8_t i = 0; i < 10; ++i) {
        vanilla[i].tab_index = i;
        vanilla[i].icon[0] = static_cast<uint8_t>(0xa0 + i);
    }

    // No mod tabs -> build_tab_bar returns false (vanilla untouched).
    std::vector<TabBarEntryRaw> out;
    std::vector<std::string> labels;
    assert(!core.build_tab_bar(KILN_CHAR_EDITOR_MODE_CREATOR, vanilla, 10, &out, &labels));

    // Register 8 tabs (more than 6 inline slots): first 5 go to 10..14, slot 15 is overflow pager holding 5..7.
    for (int i = 0; i < 8; ++i) {
        std::string title = "Tab" + std::to_string(i);
        KilnCharEditorTab t{};
        t.size = sizeof(t);
        t.tab_id = static_cast<uint64_t>(i + 1);
        t.modes = KILN_CHAR_EDITOR_SHOW_BOTH;
        t.order = i * 10;
        t.icon = static_cast<uint32_t>(i % 10);
        t.camera = (i == 0) ? KILN_CHAR_EDITOR_CAM_HEAD : KILN_CHAR_EDITOR_CAM_DEFAULT;
        t.title = ks(title.c_str());
        assert(core.set_tab(101, &t) == KILN_OK);
    }

    assert(core.build_tab_bar(KILN_CHAR_EDITOR_MODE_CREATOR, vanilla, 10, &out, &labels));
    assert(out.size() == 16);  // 10 vanilla + 6 mod slots (never overflows 16)
    assert(out[10].tab_index == 10 && out[10].icon[0] == 0xa0);
    assert(out[14].tab_index == 14 && out[14].icon[0] == 0xa4);
    assert(out[15].tab_index == 15);  // overflow pager
    assert(std::string(out[15].label.ptr, out[15].label.len) == "More");
    assert(core.slot_camera(KILN_CHAR_EDITOR_MODE_CREATOR, 10) == KILN_CHAR_EDITOR_CAM_HEAD);
    assert(core.clamp_tab_index(KILN_CHAR_EDITOR_MODE_CREATOR, 16) == kVanillaTabName);
    assert(core.clamp_tab_index(KILN_CHAR_EDITOR_MODE_BARBER, 16) == kVanillaTabBody);

    // Clicking the second extra tab pill in slot 15 switches overflow selection to Tab6!
    FakeUi ui;
    ui.click_on_test_num.insert(2);  // pill 0 = Tab5 (click 1), pill 1 = Tab6 (click 2)
    assert(core.render_slot(KILN_CHAR_EDITOR_MODE_CREATOR, 15, ui));
    assert(ui.open_frames.empty());

    FakeUi ui2;
    assert(core.render_slot(KILN_CHAR_EDITOR_MODE_CREATOR, 15, ui2));
    assert(ui2.open_frames.empty());
    bool saw_tab6 = false;
    for (const auto& txt : ui2.texts)
        if (txt == "Tab6") saw_tab6 = true;
    assert(saw_tab6);
}

void test_all_row_widgets_and_actions() {
    Core core;

    KilnCharEditorItem swatches[2]{};
    swatches[0] = {sizeof(KilnCharEditorItem), 0xff0000ffu, 0, ks("Red")};
    swatches[1] = {sizeof(KilnCharEditorItem), 0x00ff00ffu, 0, ks("Green")};

    KilnCharEditorItem tiles[2]{};
    tiles[0] = {sizeof(KilnCharEditorItem), 0x334455ffu, 55, ks("Hero")};
    tiles[1] = {sizeof(KilnCharEditorItem), 0x667788ffu, 0, ks("Ranger")};

    KilnCharEditorRow rows[6]{};
    rows[0] = {sizeof(KilnCharEditorRow), KILN_CHAR_EDITOR_ROW_LABEL, 10, ks("Header"), 0, 0, 0, -1, 0, 0, 0, 0, 0, 0, nullptr, 0, 0};
    rows[1] = {sizeof(KilnCharEditorRow), KILN_CHAR_EDITOR_ROW_SWATCHES, 11, ks("Skin"), 0, 4, 0, 0, 0, 0, 0, 0, 0, 0, swatches, 2, 0};
    rows[2] = {sizeof(KilnCharEditorRow), KILN_CHAR_EDITOR_ROW_TILES, 12, ks("Presets"), 0, 2, 1.5f, 1, 0, 0, 0, 0, 0, 0, tiles, 2, 0};
    rows[3] = {sizeof(KilnCharEditorRow), KILN_CHAR_EDITOR_ROW_SLIDER, 13, ks("Intensity"), 0, 0, 0, -1, 0.0f, 10.0f, 1.0f, 5.0f, 0, 0, nullptr, 0, 0};
    rows[4] = {sizeof(KilnCharEditorRow), KILN_CHAR_EDITOR_ROW_TOGGLE, 14, ks("New Proportions"), 0, 0, 0, -1, 0, 0, 0, 0, 1, 0, nullptr, 0, 0};
    rows[5] = {sizeof(KilnCharEditorRow), KILN_CHAR_EDITOR_ROW_BUTTON, 15, ks("Reset"), 0, 0, 0, -1, 0, 0, 0, 0, 0, 0, nullptr, 0, 0};

    KilnCharEditorTab tab{};
    tab.size = sizeof(tab);
    tab.tab_id = 42;
    tab.modes = KILN_CHAR_EDITOR_SHOW_BOTH;
    tab.title = ks("Looks");
    tab.rows = rows;
    tab.row_count = 6;
    assert(core.set_tab(7, &tab) == KILN_OK);

    // Click order: swatches(1,2), tiles(3,4), slider minus(5), segs(6..15), plus(16), toggle(17), button(18)
    FakeUi ui;
    ui.click_on_test_num = {2, 3, 16, 17, 18};  // swatch[1], tile[0], slider '+', toggle OFF, button
    assert(core.render_slot(KILN_CHAR_EDITOR_MODE_BARBER, 10, ui));
    assert(ui.open_frames.empty());
    assert(ui.images_drawn.size() == 1 && ui.images_drawn[0] == 777u);

    KilnCharEditorEvent evs[16]{};
    uint32_t n = 0;
    assert(core.poll_events(evs, 16, &n) == KILN_OK);
    assert(n == 5);
    assert(evs[0].kind == KILN_CHAR_EDITOR_EV_ROW_ACTION && evs[0].row_id == 11 && evs[0].item_index == 1);
    assert(evs[1].kind == KILN_CHAR_EDITOR_EV_ROW_ACTION && evs[1].row_id == 12 && evs[1].item_index == 0);
    assert(evs[2].kind == KILN_CHAR_EDITOR_EV_ROW_ACTION && evs[2].row_id == 13 && std::fabs(evs[2].slider_value - 6.0f) < 1e-4f);
    assert(evs[3].kind == KILN_CHAR_EDITOR_EV_ROW_ACTION && evs[3].row_id == 14 && evs[3].toggle_value == 0u);
    assert(evs[4].kind == KILN_CHAR_EDITOR_EV_ROW_ACTION && evs[4].row_id == 15);
}

void test_lifecycle_and_preview_auto_clear() {
    Core core;
    uint8_t guid[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    uint8_t setup[44]{};
    setup[0] = 1;  // Male
    uint32_t preset = 0x11223344u;
    std::memcpy(setup + kSetupPresetOff, &preset, 4);

    // 1. Creator open -> preview set -> finish clears preview automatically!
    core.on_creator_begin(2, guid, setup, "Hero");
    assert(core.current_mode() == KILN_CHAR_EDITOR_MODE_CREATOR);
    assert(core.active_creator_slot() == 2);

    KilnCharEditorPreview vp{};
    vp.size = sizeof(vp);
    vp.flags = KILN_CHAR_EDITOR_PREVIEW_SKIN_COLOR | KILN_CHAR_EDITOR_PREVIEW_HAIR_COLOR_ID;
    vp.skin_rgba = 0x112233ffu;
    vp.hair_color_id = 0x55667788u;
    assert(core.set_preview(5, KILN_CHAR_EDITOR_PREVIEW_LAYER_VISUALS, &vp) == KILN_OK);

    KilnCharEditorPreview ep{};
    ep.size = sizeof(ep);
    ep.flags = KILN_CHAR_EDITOR_PREVIEW_SKIN_COLOR | KILN_CHAR_EDITOR_PREVIEW_LOOK | KILN_CHAR_EDITOR_PREVIEW_HAIR_ITEM;
    ep.skin_rgba = 0xaa00bbffu;  // higher layer wins over layer 0!
    ep.hair_item = 0x99887766u;
    uint32_t new_preset = 0xabcdef01u;
    std::memcpy(ep.setup + kSetupPresetOff, &new_preset, 4);
    assert(core.set_preview(6, KILN_CHAR_EDITOR_PREVIEW_LAYER_EDITOR, &ep) == KILN_OK);

    // Test AppearancePrefix before & after composition
    uint8_t out_setup[44]{};
    bool preset_changed = false, hair_ov = false, hair_hide = false, beard_ov = false, beard_hide = false;
    uint32_t out_preset = 0, out_hair = 0, out_beard = 0;
    assert(core.compose_preview_before(setup, out_setup, &preset_changed, &out_preset, &hair_ov, &out_hair, &hair_hide, &beard_ov,
                                       &out_beard, &beard_hide));
    assert(preset_changed && out_preset == new_preset);
    assert(hair_ov && !hair_hide && out_hair == 0x99887766u);
    assert(core.resolve_preview_gradient_color(1, 1, 3) == 0x55667788u);

    // 24 appearance records of 0x58 bytes each; mark slot 0 non-zero GUID, slot 1 zero GUID
    std::vector<uint8_t> recs(24 * 0x58, 0);
    recs[0] = 1;  // slot 0 has model GUID
    recs[15 * 0x58] = 1;  // slot 15 (armour, > body_last=14) must NOT be overwritten
    PreviewRecordLayout pl{};
    core.apply_preview_after(recs.data(), pl);
    uint32_t got_skin = 0;
    std::memcpy(&got_skin, recs.data() + 0x48, 4);
    assert(got_skin == rgba_to_abgr(0xaa00bbffu));
    assert(recs[0x54] == 1);
    assert(recs[0x58 + 0x54] == 0);       // empty slot untouched
    assert(recs[15 * 0x58 + 0x54] == 0);  // armour slot untouched

    // Finish creator -> emits FINISHED + auto-clears preview
    core.on_creator_finish(2, guid, true, setup, true, "Alden");
    assert(core.current_mode() == KILN_CHAR_EDITOR_MODE_NONE);
    assert(!core.has_active_preview());

    KilnCharEditorEvent evs[8]{};
    uint32_t n = 0;
    assert(core.poll_events(evs, 8, &n) == KILN_OK);
    assert(n == 2);
    assert(evs[0].kind == KILN_CHAR_EDITOR_EV_OPENED && evs[0].mode == KILN_CHAR_EDITOR_MODE_CREATOR && evs[0].has_guid == 1);
    assert(evs[1].kind == KILN_CHAR_EDITOR_EV_FINISHED && evs[1].applied == 1 && std::string(evs[1].name) == "Alden");

    // 2. Barber open -> visuals layer persists after close, editor layer auto-clears!
    assert(core.set_preview(5, KILN_CHAR_EDITOR_PREVIEW_LAYER_VISUALS, &vp) == KILN_OK);
    core.on_barber_page(setup, 100);
    assert(core.set_preview(6, KILN_CHAR_EDITOR_PREVIEW_LAYER_EDITOR, &ep) == KILN_OK);
    core.on_barber_apply(setup);
    core.on_ui_frame_tick(101);
    assert(core.current_mode() == KILN_CHAR_EDITOR_MODE_BARBER);
    core.keep_barber_alive(102);  // a barber frame without its page (prompt over it) keeps it open
    core.on_ui_frame_tick(104);
    assert(core.current_mode() == KILN_CHAR_EDITOR_MODE_BARBER);
    core.on_ui_frame_tick(105);  // 3 frames gone -> closed (applied)
    assert(core.current_mode() == KILN_CHAR_EDITOR_MODE_NONE);
    core.keep_barber_alive(106);  // never opens a closed barber
    assert(core.current_mode() == KILN_CHAR_EDITOR_MODE_NONE);
    // Editor layer cleared, Visuals layer preserved for in-world!
    const EffectivePreview rem = core.effective_preview();
    assert((rem.flags & KILN_CHAR_EDITOR_PREVIEW_LOOK) == 0);
    assert(rem.skin_abgr == rgba_to_abgr(0x112233ffu));

    assert(core.poll_events(evs, 8, &n) == KILN_OK);
    assert(n == 2);
    assert(evs[0].kind == KILN_CHAR_EDITOR_EV_OPENED && evs[0].mode == KILN_CHAR_EDITOR_MODE_BARBER);
    assert(evs[1].kind == KILN_CHAR_EDITOR_EV_FINISHED && evs[1].mode == KILN_CHAR_EDITOR_MODE_BARBER && evs[1].applied == 1);
}

void test_owner_retirement_and_images() {
    Core core;
    uint8_t px[16]{};
    uint64_t pk1 = 0;
    assert(core.supply_image(10, 1, 2, 2, px, 8, &pk1) == KILN_OK && pk1 != 0);
    assert(core.lookup_image_pool_key(10, 1) == pk1);
    auto up = core.take_pending_image_uploads(1);
    assert(up.size() == 1 && up[0].pool_key == pk1);
    assert(core.take_pending_image_uploads(1).empty());
    // Epoch move triggers re-supply
    core.note_image_epoch_moved(2);
    assert(core.take_pending_image_uploads(2).size() == 1);

    // Owner retirement wipes tabs, previews, images and rejects future calls with KILN_ERR_REVOKED
    KilnCharEditorTab t{};
    t.size = sizeof(t);
    t.tab_id = 1;
    t.modes = KILN_CHAR_EDITOR_SHOW_BOTH;
    t.title = ks("Temp");
    assert(core.set_tab(10, &t) == KILN_OK);
    // Re-supplying a key moves it to a fresh pool key and hands back the old one for release.
    uint64_t pk2 = 0, replaced = 0;
    assert(core.supply_image(10, 1, 2, 2, px, 8, &pk2, &replaced) == KILN_OK && pk2 != pk1 && replaced == pk1);
    assert(core.has_pending_image_uploads(2));
    assert(core.take_pending_image_uploads(2).size() == 1 && !core.has_pending_image_uploads(2));
    assert(core.has_pending_image_uploads(3));  // the pool's images moved: everything goes again
    // clear_owner hands back every pool key the owner held.
    uint64_t pk3 = 0;
    assert(core.supply_image(11, 7, 2, 2, px, 8, &pk3) == KILN_OK);
    std::vector<uint64_t> released;
    assert(core.clear_owner(11, &released) == KILN_OK && released.size() == 1 && released[0] == pk3);
    assert(core.lookup_image_pool_key(11, 7) == 0);
    released.clear();
    core.mark_owner_revoked(10, &released);
    assert(released.size() == 1 && released[0] == pk2);
    assert(!core.has_pending_image_uploads(4));  // nothing held, nothing to upload
    assert(!core.has_tabs_for_mode(KILN_CHAR_EDITOR_MODE_CREATOR));
    assert(core.lookup_image_pool_key(10, 1) == 0);
    assert(core.set_tab(10, &t) == KILN_ERR_REVOKED);
    assert(core.supply_image(10, 2, 2, 2, px, 8) == KILN_ERR_REVOKED);
}

void test_image_upload_retry_and_refusal() {
    Core core;
    uint8_t px[16]{};
    // 50 pending pictures: a Deferred reply stops the batch after the first call and backs off cheaply.
    for (uint64_t k = 1; k <= 50; ++k) assert(core.supply_image(10, k, 2, 2, px, 8) == KILN_OK);

    int supply_calls = 0;
    int refused_logs = 0;
    auto defer_all = [&](const ImageAsset&, uint32_t* st, uint32_t* why) -> KilnResult {
        ++supply_calls;
        *st = kNativeImageSupplyDeferred;
        *why = 4u;  // not ready
        return KILN_OK;
    };
    auto count_refused = [&](const ImageAsset&, uint32_t) { ++refused_logs; };

    core.pump_image_uploads(0, 1, defer_all, count_refused);
    assert(supply_calls == 1 && refused_logs == 0);
    for (uint64_t f = 2; f < 1 + kImageDeferMinFrames; ++f) assert(!core.has_pending_image_uploads(0, f));
    assert(core.has_pending_image_uploads(0, 1 + kImageDeferMinFrames));

    // Repeated deferrals with no progress double up to kImageDeferMaxFrames (15 -> 30 -> 60 -> 120 -> 120).
    uint64_t f = 1 + kImageDeferMinFrames;  // 16
    core.pump_image_uploads(0, f, defer_all, count_refused);
    assert(supply_calls == 2 && !core.has_pending_image_uploads(0, f + 29) && core.has_pending_image_uploads(0, f + 30));
    f += 30;  // 46
    core.pump_image_uploads(0, f, defer_all, count_refused);
    assert(supply_calls == 3 && !core.has_pending_image_uploads(0, f + 59) && core.has_pending_image_uploads(0, f + 60));
    f += 60;  // 106
    core.pump_image_uploads(0, f, defer_all, count_refused);
    assert(supply_calls == 4 && !core.has_pending_image_uploads(0, f + 119) && core.has_pending_image_uploads(0, f + 120));
    f += 120;  // 226
    core.pump_image_uploads(0, f, defer_all, count_refused);
    assert(supply_calls == 5 && !core.has_pending_image_uploads(0, f + 119) && core.has_pending_image_uploads(0, f + 120));
    f += 120;  // 346

    // Partial progress (Busy after 10 accepted): remaining 40 retry after kImageDeferMinFrames, not 120.
    int accepted = 0;
    int wave_calls = 0;
    core.pump_image_uploads(
        0, f,
        [&](const ImageAsset&, uint32_t* st, uint32_t* why) -> KilnResult {
            ++wave_calls;
            if (accepted < 10) {
                ++accepted;
                *st = kNativeImageSupplyAccepted;
                *why = 0u;
            } else {
                *st = kNativeImageSupplyDeferred;
                *why = 10u;  // busy
            }
            return KILN_OK;
        },
        count_refused);
    assert(accepted == 10 && wave_calls == 11);
    assert(!core.has_pending_image_uploads(0, f + kImageDeferMinFrames - 1));
    assert(core.has_pending_image_uploads(0, f + kImageDeferMinFrames));
    f += kImageDeferMinFrames;
    core.pump_image_uploads(
        0, f,
        [&](const ImageAsset&, uint32_t* st, uint32_t* why) -> KilnResult {
            ++accepted;
            *st = kNativeImageSupplyAccepted;
            *why = 0u;
            return KILN_OK;
        },
        count_refused);
    assert(accepted == 50 && !core.has_pending_image_uploads(0, f));

    // Refused picture: logged once in plain words, does not block siblings, stays quiet across epoch moves until replaced.
    assert(core.supply_image(10, 200, 2, 2, px, 8) == KILN_OK);
    assert(core.supply_image(10, 201, 2, 2, px, 8) == KILN_OK);
    uint64_t refused_key = 0;
    uint32_t refused_why = 0;
    int good_accepted = 0;
    core.pump_image_uploads(
        0, f + 1,
        [&](const ImageAsset& a, uint32_t* st, uint32_t* why) -> KilnResult {
            if (a.key == 200) {
                *st = kNativeImageSupplyRefused;
                *why = 3u;  // too large
            } else {
                ++good_accepted;
                *st = kNativeImageSupplyAccepted;
                *why = 0u;
            }
            return KILN_OK;
        },
        [&](const ImageAsset& a, uint32_t why) {
            ++refused_logs;
            refused_key = a.key;
            refused_why = why;
        });
    assert(refused_logs == 1 && refused_key == 200 && refused_why == 3u && good_accepted == 1);
    assert(std::string_view(native_image_refusal_reason(refused_why)).find("too large") != std::string_view::npos);
    assert(!core.has_pending_image_uploads(0, f + 1000));

    // Epoch move re-uploads the 51 good images immediately, skips the refused one, and clears any pending backoff.
    int reuploaded = 0;
    core.note_image_epoch_moved(1);
    assert(core.has_pending_image_uploads(1, f + 2));
    core.pump_image_uploads(
        1, f + 2,
        [&](const ImageAsset& a, uint32_t* st, uint32_t* why) -> KilnResult {
            assert(a.key != 200);
            ++reuploaded;
            *st = kNativeImageSupplyAccepted;
            *why = 0u;
            return KILN_OK;
        },
        count_refused);
    assert(reuploaded == 51 && refused_logs == 1 && !core.has_pending_image_uploads(1, f + 2));

    // Replacing the refused image clears its refusal and uploads the new copy.
    assert(core.supply_image(10, 200, 2, 2, px, 8) == KILN_OK);
    assert(core.has_pending_image_uploads(1, f + 3));
    int replaced_accepted = 0;
    core.pump_image_uploads(
        1, f + 3,
        [&](const ImageAsset& a, uint32_t* st, uint32_t* why) -> KilnResult {
            assert(a.key == 200);
            ++replaced_accepted;
            *st = kNativeImageSupplyAccepted;
            *why = 0u;
            return KILN_OK;
        },
        count_refused);
    assert(replaced_accepted == 1 && !core.has_pending_image_uploads(1, f + 3));

    // A deferred image is retried immediately (without waiting for backoff) when an epoch transition happens.
    assert(core.supply_image(10, 300, 2, 2, px, 8) == KILN_OK);
    core.pump_image_uploads(1, f + 10, defer_all, count_refused);
    assert(!core.has_pending_image_uploads(1, f + 11));
    core.note_image_epoch_moved(2);
    assert(core.has_pending_image_uploads(2, f + 11));
}

// The page indexes its tab list with the current tab and no bounds check: a Kiln index past this frame's list must be
// moved back (to Name in the creator, Body in the barber); the game's own indices never are.
void test_stale_tab_index() {
    for (uint64_t t = 0; t < kVanillaTabCount; ++t) {
        assert(!tab_index_stale(t, kVanillaTabCount));  // vanilla tabs, no mod tabs
        assert(!tab_index_stale(t, 0));                  // even when the list could not be read
    }
    assert(tab_index_stale(10, 10));   // the selected mod tab was removed / its mod unloaded / native tabs faulted
    assert(tab_index_stale(15, 12));   // fewer mod tabs than before
    assert(!tab_index_stale(11, 12));  // still there
    assert(tab_index_stale(16, 16));   // never past the 16-entry inline list
    assert(fallback_tab_index(KILN_CHAR_EDITOR_MODE_CREATOR) == kVanillaTabName);
    assert(fallback_tab_index(KILN_CHAR_EDITOR_MODE_BARBER) == kVanillaTabBody);

    // The next-tab advance past the last mod tab lands on the same fallback.
    Core core;
    KilnCharEditorTab t{};
    t.size = sizeof(t);
    t.tab_id = 1;
    t.modes = KILN_CHAR_EDITOR_SHOW_BOTH;
    t.title = ks("One");
    assert(core.set_tab(7, &t) == KILN_OK);
    assert(core.clamp_tab_index(KILN_CHAR_EDITOR_MODE_CREATOR, 10) == 10);
    assert(core.clamp_tab_index(KILN_CHAR_EDITOR_MODE_CREATOR, 11) == fallback_tab_index(KILN_CHAR_EDITOR_MODE_CREATOR));
    assert(core.clamp_tab_index(KILN_CHAR_EDITOR_MODE_BARBER, 11) == fallback_tab_index(KILN_CHAR_EDITOR_MODE_BARBER));
    assert(core.clamp_tab_index(KILN_CHAR_EDITOR_MODE_CREATOR, 8) == 8);
}

void test_concurrent_stress() {
    Core core;
    std::atomic<bool> stop{false};
    std::thread writer([&] {
        for (int i = 0; i < 400; ++i) {
            KilnCharEditorTab t{};
            t.size = sizeof(t);
            t.tab_id = static_cast<uint64_t>((i % 4) + 1);
            t.modes = KILN_CHAR_EDITOR_SHOW_BOTH;
            t.title = ks("Stress");
            core.set_tab(50, &t);

            KilnCharEditorPreview p{};
            p.size = sizeof(p);
            p.flags = KILN_CHAR_EDITOR_PREVIEW_SKIN_COLOR;
            p.skin_rgba = static_cast<uint32_t>(i);
            core.set_preview(50, KILN_CHAR_EDITOR_PREVIEW_LAYER_EDITOR, &p);
            if (i % 10 == 0) core.remove_tab(50, 1);
        }
        stop.store(true, std::memory_order_release);
    });
    std::thread reader([&] {
        uint8_t setup[44]{};
        uint8_t out_s[44]{};
        std::vector<uint8_t> recs(24 * 0x58, 0);
        PreviewRecordLayout pl{};
        while (!stop.load(std::memory_order_acquire)) {
            FakeUi ui;
            core.render_slot(KILN_CHAR_EDITOR_MODE_CREATOR, 10, ui);
            core.compose_preview_before(setup, out_s, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
            core.apply_preview_after(recs.data(), pl);
            KilnCharEditorEvent evs[8]{};
            uint32_t n = 0;
            core.poll_events(evs, 8, &n);
        }
    });
    writer.join();
    reader.join();
}

}  // namespace

int main() {
    test_color_and_slider_math();
    test_tab_bar_and_overflow_paging();
    test_stale_tab_index();
    test_all_row_widgets_and_actions();
    test_lifecycle_and_preview_auto_clear();
    test_owner_retirement_and_images();
    test_image_upload_retry_and_refusal();
    test_concurrent_stress();
    std::printf("character_editor_core_test: ALL PASSED\n");
    return 0;
}
