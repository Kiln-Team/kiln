// SPDX-License-Identifier: MIT
// Host unit tests for kiln.character_editor's pure core (ASan/UBSan + TSan).
#include <algorithm>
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
#include "../../visuals/preview_subject.h"

using namespace kiln::chareditor;

namespace {

KilnStr ks(const char* s) { return KilnStr{s, s ? std::strlen(s) : 0}; }

struct FakeUi : UiOps {
    struct FittedCall {
        std::string text;
        uint32_t abgr = 0;
        bool small_text = false;
        uint16_t align = 0;
    };
    struct GridRecord {
        uintptr_t handle = 0;
        uint32_t cols = 0;
        int direct_children = 0;
    };

    struct Slice {
        uint8_t texture;
        UiRect rect;
        float edge;
        UiTint tint;
    };
    std::vector<Slice> slices;
    EditorArt skin{};
    bool decorated = false, rect_ready = true, hot = false, can_draw = true;
    int hover_tests = 0, plain_calls = 0;
    UiRect bounds{20, 30, 100, 72};

    void enable_art() {
        decorated = true;
        skin.corner = 16;
        skin.gold = {0xff6384c0u, 1.25f};
        skin.tile.image[0] = 1;
        skin.selected.image[0] = 2;
        skin.shadow.image[0] = 3;
        skin.panel.image[0] = 4;
        skin.pattern.image[0] = 5;
        skin.outline.image[0] = 6;
        skin.arrow.image[0] = 7;
        skin.rail.image[0] = 8;
        skin.knob.image[0] = 9;
        skin.dark = {0x99040404u, 1};
        skin.lit = {0x99202020u, 1};
        skin.pattern_colour = {0xff555555u, 1};
    }
    const EditorArt* art() override { return decorated ? &skin : nullptr; }
    bool frame_rect(uintptr_t, UiRect& r) override { r = bounds; return rect_ready; }
    bool hovered(uintptr_t) override { ++hover_tests; return hot; }
    void plain(const char*) override { ++plain_calls; }
    bool draw_nine(uintptr_t, UiRect r, const NineSlice& src, float edge, UiTint tint) override {
        if (!can_draw) return false;
        assert(src.valid() && tint.valid());
        slices.push_back({src.image[0], r, edge, tint});
        return true;
    }

    uintptr_t next_id = 1;
    std::vector<uintptr_t> open_frames;
    std::vector<std::string> texts;
    std::vector<std::string> unfitted_texts;
    std::vector<FittedCall> fitted_texts;
    std::vector<uint32_t> fills;
    std::vector<uint32_t> images_drawn;
    std::vector<float> child_heights;
    std::vector<float> bottom_strip_heights;
    std::vector<GridRecord> grids;
    std::set<int> click_on_test_num;  // 1-based click_test call index that returns true
    int click_calls = 0;
    uint32_t fake_image_id = 777;
    bool fail_next_begin = false;
    bool scroll_enabled = true;
    bool scroll_open = false;
    int scroll_begins = 0;
    int scroll_ends = 0;

    // Emulate only the game's side of the contract. The test chooses the focused node, and
    // end_scroll follows it in a viewport with room for three targets. No focus index in Core.
    bool pad = false;
    size_t focus = 0, first_visible = 0;
    int action = -1;
    std::vector<uintptr_t> registered;
    std::vector<uint8_t> requested;
    bool gamepad_active() const override { return pad && scroll_open; }
    float register_node(uintptr_t h) override {
        assert(gamepad_active() && open_frames.back() == h);
        registered.push_back(h);
        return registered.size() == focus + 1 ? focus_strength(300000000) : 0;
    }
    bool take_action(uintptr_t h, uint8_t key) override {
        assert(open_frames.back() == h);
        if (focus < registered.size()) assert(registered[focus] == h);
        else assert(open_frames.size() == 1 && key == 0);
        requested.push_back(key);
        if (key != action) return false;
        action = -1;
        return true;
    }
    std::string next_text() override { return "Weiter"; }

    KilnOwner scroll_owner = 0;
    uint64_t scroll_tab = 0;
    uintptr_t begin_scroll(KilnOwner owner, uint64_t tab) override {
        scroll_owner = owner;
        scroll_tab = tab;
        if (!scroll_enabled) return 0;
        assert(!scroll_open);
        scroll_open = true;
        ++scroll_begins;
        return 1u;
    }
    void end_scroll(uintptr_t handle) override {
        assert(handle == 1u && scroll_open && open_frames.empty());
        if (gamepad_active() && focus < registered.size()) {
            if (focus < first_visible) first_visible = focus;
            if (focus >= first_visible + 3) first_visible = focus - 2;
        }
        scroll_open = false;
        ++scroll_ends;
    }
    uintptr_t begin_vstack(float) override {
        if (fail_next_begin) return fail_next_begin = false, 0;
        const uintptr_t h = next_id++;
        open_frames.push_back(h);
        return h;
    }
    uintptr_t begin_grid(uint32_t cols, float, float) override {
        if (fail_next_begin) return fail_next_begin = false, 0;
        const uintptr_t h = next_id++;
        open_frames.push_back(h);
        grids.push_back(GridRecord{h, cols, 0});
        return h;
    }
    uintptr_t begin_child(uint64_t, float fixed_height, float, float, float, float) override {
        if (fail_next_begin) return fail_next_begin = false, 0;
        if (!open_frames.empty()) {
            const uintptr_t parent = open_frames.back();
            for (auto& g : grids) {
                if (g.handle == parent) {
                    ++g.direct_children;
                    break;
                }
            }
        }
        child_heights.push_back(fixed_height);
        const uintptr_t h = next_id++;
        open_frames.push_back(h);
        return h;
    }
    uintptr_t begin_bottom_strip(uint64_t, float height) override {
        if (fail_next_begin) return fail_next_begin = false, 0;
        bottom_strip_heights.push_back(height);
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
        unfitted_texts.emplace_back(text);
        return true;
    }
    bool draw_text_fitted(std::string_view text, uint32_t abgr, bool small_text, uint16_t align) override {
        texts.emplace_back(text);
        fitted_texts.push_back(FittedCall{std::string(text), abgr, small_text, align});
        return true;
    }
    bool pointer_available = false;
    float cursor = 0;
    uint8_t press = 0;
    int track_tests = 0;
    bool pointer_x(uintptr_t, float& x) override { x = cursor; return pointer_available; }
    uint8_t press_state(uintptr_t) override { ++track_tests; return press; }
    int sounds = 0;
    bool translated = false;
    std::vector<bool> bold;
    bool row_text(std::string_view text, uint32_t abgr, bool small, uint16_t align, bool strong) override {
        bold.push_back(strong);
        return draw_text_fitted(text, abgr, small, align);
    }
    std::string toggle_text(bool on) override {
        if (!translated) return UiOps::toggle_text(on);
        return on ? "Ein" : "Aus";
    }
    void toggle_sound() override { ++sounds; }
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
    assert(format_slider_value(0.25f, 0.25f) == "0.25");
    assert(format_slider_value(2.5f, 1.0f) == "2.5");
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
    assert(!Core::build_tab_bar(core.compute_slots(KILN_CHAR_EDITOR_MODE_CREATOR), vanilla, 10, &out, &labels));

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

    assert(Core::build_tab_bar(core.compute_slots(KILN_CHAR_EDITOR_MODE_CREATOR), vanilla, 10, &out, &labels));
    assert(out.size() == 16);  // 10 vanilla + 6 mod slots (never overflows 16)
    assert(out[10].tab_index == 10 && out[10].icon[0] == 0xa0);
    assert(out[14].tab_index == 14 && out[14].icon[0] == 0xa4);
    assert(out[15].tab_index == 15);  // overflow pager
    assert(std::string(out[15].label.ptr, out[15].label.len) == "More");
    assert(core.compute_slots(KILN_CHAR_EDITOR_MODE_CREATOR)[0].camera == KILN_CHAR_EDITOR_CAM_HEAD);
    assert(core.reconcile_selected_tab(KILN_CHAR_EDITOR_MODE_CREATOR, 16, core.compute_slots(KILN_CHAR_EDITOR_MODE_CREATOR)) == kVanillaTabName);
    assert(core.reconcile_selected_tab(KILN_CHAR_EDITOR_MODE_BARBER, 16, core.compute_slots(KILN_CHAR_EDITOR_MODE_BARBER)) == kVanillaTabBody);

    // Clicking the second extra tab pill in slot 15 switches overflow selection to Tab6!
    FakeUi ui;
    ui.click_on_test_num.insert(2);  // pill 0 = Tab5 (click 1), pill 1 = Tab6 (click 2)
    assert(core.render_slot(KILN_CHAR_EDITOR_MODE_CREATOR, 15, ui));
    assert(ui.open_frames.empty());

    FakeUi ui2;
    assert(core.render_slot(KILN_CHAR_EDITOR_MODE_CREATOR, 15, ui2));
    assert(ui.scroll_owner == 101 && ui.scroll_tab == 6 && ui2.scroll_tab == 7);
    assert(ui2.open_frames.empty());
    bool saw_tab6 = false;
    for (const auto& txt : ui2.texts)
        if (txt == "Tab6") saw_tab6 = true;
    assert(saw_tab6);

    // A removed last tab must not leave the pager icon or camera pointing one past the shorter list.
    FakeUi last;
    last.click_on_test_num = {3};
    assert(core.render_slot(KILN_CHAR_EDITOR_MODE_CREATOR, 15, last));
    assert(core.remove_tab(101, 8) == KILN_OK);
    assert(core.compute_slots(KILN_CHAR_EDITOR_MODE_CREATOR).back().tab_id == 6);
    FakeUi shorter;
    assert(core.render_slot(KILN_CHAR_EDITOR_MODE_CREATOR, 15, shorter) && shorter.scroll_tab == 6);
}

void test_bar_width_and_indices() {
    struct Window { int w, h; };
    constexpr Window windows[] = {{1920, 1080}, {1920, 1200}, {2520, 1080}, {3840, 1080}, {1440, 1080}, {3440, 1369}};
    TabBarEntryRaw vanilla[10]{};
    for (uint8_t i = 0; i < 10; ++i) vanilla[i].tab_index = i;
    Core core;
    const std::string word(240, 'W');
    for (unsigned mods = 0; mods <= 8; ++mods) {
        if (mods) {
            KilnCharEditorTab t{};
            t.size = sizeof(t);
            t.tab_id = mods;
            t.title = ks(word.c_str());
            assert(core.set_tab(7, &t) == KILN_OK);
        }
        for (auto mode : {KILN_CHAR_EDITOR_MODE_CREATOR, KILN_CHAR_EDITOR_MODE_BARBER}) {
            const bool creator = mode == KILN_CHAR_EDITOR_MODE_CREATOR;
            const size_t base = creator ? 10 : 9;
            const auto slots = core.compute_slots(mode);
            std::vector<TabBarEntryRaw> out;
            std::vector<std::string> labels;
            assert(Core::build_tab_bar(slots, vanilla, base, &out, &labels) == (mods != 0));
            const TabBarLayout layout{base, mods ? out.size() : base};
            assert(layout.count == base + (mods > 6 ? 6 : mods));
            if (mods) {
                assert(std::memcmp(out.data(), vanilla, base * sizeof(*vanilla)) == 0);
                assert(slots.back().is_overflow_pager == (mods > 6));
                for (size_t i = 0; i < layout.count; ++i) {
                    assert(out[i].tab_index == i);
                    const auto page = layout.page_index(i);
                    assert(page == (i < base ? i : slots[i - base].slot_index));
                    assert(layout.button_index(page) == i);
                }
                assert(labels.back() == (mods > 6 ? "More" : word));
            } else {
                assert(out.empty() && labels.empty() && layout.icon_side() == 50);
            }
            const float panel = creator ? 770 : 900;
            const float stock = static_cast<float>(60 * base - 10);
            assert(layout.icon_side() >= 26 && layout.icon_side() <= 50);
            for (auto window : windows) {
                for (float scale : {0.75f, 1.0f, 1.25f, 1.5f}) {
                    const float px = scale * window.h / 1080.0f;
                    // Leave ALL the stock remainder to the outer padding, button hints and their gaps.
                    const float left = window.w - panel * px;
                    const float right = left + stock * px;
                    const float used = layout.count * layout.icon_side() + (layout.count - 1) * 10.0f;
                    assert(left + used * px <= right + 0.001f);
                }
            }
        }
    }
    core.use_pager_only();
    const auto slots = core.compute_slots(KILN_CHAR_EDITOR_MODE_BARBER);
    assert(slots.size() == 1 && slots[0].title == "More" && slots[0].slot_index == 10);
    assert(core.reconcile_selected_tab(KILN_CHAR_EDITOR_MODE_BARBER, 11, core.compute_slots(KILN_CHAR_EDITOR_MODE_BARBER)) == kVanillaTabBody);
    FakeUi pager;
    pager.click_on_test_num = {8};
    assert(core.render_slot(KILN_CHAR_EDITOR_MODE_BARBER, 10, pager));
    assert(pager.unfitted_texts.empty() && pager.fitted_texts.size() == 8);
    assert(core.compute_slots(KILN_CHAR_EDITOR_MODE_BARBER)[0].tab_id == 8);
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

    // Click order: swatches(1,2), tiles(3,4), slider minus(5), fallback track(6..26), plus(27), toggle(28), button(29)
    FakeUi ui;
    ui.click_on_test_num = {2, 3, 27, 28, 29};  // swatch[1], tile[0], slider '+', toggle OFF, button
    assert(core.render_slot(KILN_CHAR_EDITOR_MODE_BARBER, 10, ui));
    assert(ui.open_frames.empty());
    assert(ui.images_drawn.size() == 1 && ui.images_drawn[0] == 777u);
    assert(ui.unfitted_texts.empty() && ui.fitted_texts.front().text == "Header");
    assert(ui.fitted_texts[1].text == "Skin" && ui.fitted_texts[1].align == 0x0201u);
    assert(ui.fitted_texts[1].abgr == 0xffd5cdc0u && !ui.bold[0] && !ui.bold[1]);
    assert(ui.fitted_texts[2].text == "Presets" && !ui.fitted_texts[2].small_text);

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

void test_controller_rows() {
    assert(std::fabs(focus_strength(0) - 1.4f) < 1e-5f);
    assert(std::fabs(focus_strength(300000000) - 2.0f) < 1e-5f);
    assert(std::fabs(focus_strength(900000000) - 0.8f) < 1e-5f);
    assert(focus_strength(1200000000) == focus_strength(0));

    Core core;
    KilnCharEditorItem items[4]{};
    for (auto& item : items) item = {sizeof(item), 0x00ff00ffu, 0, ks("Item")};
    KilnCharEditorRow rows[12]{};
    for (uint32_t i = 0; i < 12; ++i) {
        rows[i].size = sizeof(rows[i]);
        rows[i].row_id = i + 1;
        rows[i].label = ks("Row");
    }
    const auto list = [&](int i, uint32_t kind, uint32_t count) {
        rows[i].kind = kind;
        rows[i].columns = 3;
        rows[i].items = items;
        rows[i].item_count = count;
    };
    rows[0].kind = KILN_CHAR_EDITOR_ROW_LABEL;
    list(1, KILN_CHAR_EDITOR_ROW_TILES, 4);       // a second row with one real cell
    list(2, KILN_CHAR_EDITOR_ROW_SWATCHES, 2);    // a placeholder in the third column
    list(3, KILN_CHAR_EDITOR_ROW_TILES, 3);
    rows[3].flags = KILN_CHAR_EDITOR_ROW_DISABLED;
    list(4, KILN_CHAR_EDITOR_ROW_TILES, 2);
    rows[4].flags = KILN_CHAR_EDITOR_ROW_TEXT_TABS;
    rows[5].kind = KILN_CHAR_EDITOR_ROW_TOGGLE;
    list(6, KILN_CHAR_EDITOR_ROW_CHOICE, 1);
    list(7, KILN_CHAR_EDITOR_ROW_CHOICE, 3);
    rows[8].kind = KILN_CHAR_EDITOR_ROW_SLIDER;
    rows[8].max_value = 10;
    rows[8].value = 5;
    rows[8].step = 0.5f;
    rows[9].kind = KILN_CHAR_EDITOR_ROW_SLIDER;   // constant
    rows[10].kind = KILN_CHAR_EDITOR_ROW_BUTTON;
    rows[10].flags = KILN_CHAR_EDITOR_ROW_DISABLED;
    rows[11].kind = KILN_CHAR_EDITOR_ROW_BUTTON;
    KilnCharEditorTab tab{};
    tab.size = sizeof(tab);
    tab.tab_id = 1;
    tab.rows = rows;
    tab.row_count = 12;
    assert(core.set_tab(7, &tab) == KILN_OK);

    const auto render = [&](size_t focus, int action, uint64_t expected_row) {
        FakeUi ui;
        ui.pad = true;
        ui.focus = focus;
        ui.action = action;
        ui.enable_art();
        ui.bounds.w = 560;
        ui.pointer_available = true;
        ui.press = 1;
        ui.click_on_test_num.insert(1);
        assert(core.render_slot(KILN_CHAR_EDITOR_MODE_BARBER, 10, ui));
        assert(ui.open_frames.empty() && ui.scroll_ends == 1 && ui.registered.size() == 13);
        assert(!ui.track_tests && !ui.click_calls && ui.texts.back() == "Weiter");
        assert(ui.first_visible == (focus > 2 ? focus - 2 : 0));
        int pulses = 0;
        for (const auto& slice : ui.slices)
            if (slice.texture == 2 && slice.tint.abgr == ui.skin.gold.abgr && slice.tint.intensity == 2.0f) ++pulses;
        assert(pulses == 1);
        if (focus == 12) {
            assert(ui.requested.empty() && ui.action == action);  // the page handles Next / Back
        } else if ((focus == 9 || focus == 10) && action != 0) {
            assert((ui.requested == std::vector<uint8_t>{0, 6, 7}));
        } else {
            assert((ui.requested == std::vector<uint8_t>{0}));
        }
        KilnCharEditorEvent ev[2]{};
        uint32_t count = 0;
        assert(core.poll_events(ev, 2, &count) == KILN_OK);
        if (expected_row) {
            assert(ui.action == -1 && count == 1 && ev[0].row_id == expected_row);
            assert(ev[0].owner == 7 && ev[0].tab_id == tab.tab_id && ev[0].kind == KILN_CHAR_EDITOR_EV_ROW_ACTION);
        } else {
            assert(count == 0 && ui.action == action);
        }
        return ev[0];
    };
    for (int i = 0; i < 4; ++i) assert(render(i, 0, 2).item_index == i);
    for (int i = 0; i < 2; ++i) assert(render(4 + i, 0, 3).item_index == i);
    render(5, 7, 0);  // spatial navigation, no action
    assert(render(6, 0, 5).item_index == 0);
    assert(render(7, 0, 5).item_index == 1);
    assert(render(8, 0, 6).toggle_value == 1);
    assert(render(9, 6, 8).item_index == 2);
    assert(render(9, 7, 8).item_index == 0);
    assert(render(9, 0, 8).item_index == 1);
    assert(render(10, 6, 9).slider_value == 4.5f);
    assert(render(10, 7, 9).slider_value == 5.0f);
    assert(render(10, 0, 9).slider_value == 5.5f);
    render(11, 0, 12);
    render(11, 1, 0);  // never steal Back
    render(12, 0, 0);

    FakeUi entering;
    entering.pad = true;
    entering.focus = 99;  // the game has not assigned initial focus yet
    entering.action = 0;
    assert(core.render_slot(KILN_CHAR_EDITOR_MODE_CREATOR, 10, entering));
    assert(entering.action == -1 && entering.requested.size() == 1);

    // Register offscreen rows even before the first layout has supplied a rectangle.
    FakeUi offscreen;
    offscreen.pad = true;
    offscreen.rect_ready = false;
    offscreen.focus = 11;
    offscreen.action = 0;
    assert(core.render_slot(KILN_CHAR_EDITOR_MODE_CREATOR, 10, offscreen));
    assert(offscreen.registered.size() == 13 && offscreen.first_visible == 9 && offscreen.action == -1);
    FakeUi missing;
    missing.pad = true;
    missing.scroll_enabled = false;
    missing.click_on_test_num.insert(1);
    assert(core.render_slot(KILN_CHAR_EDITOR_MODE_CREATOR, 10, missing));
    assert(missing.registered.empty() && missing.click_calls && missing.texts.back() != "Weiter");
    KilnCharEditorEvent events[3]{};
    uint32_t count = 0;
    assert(core.poll_events(events, 3, &count) == KILN_OK && count == 2);
    assert(events[0].row_id == 12 && events[1].row_id == 2);

    // More has its own short final line. Picking a pill changes the page without a row event.
    tab.row_count = 0;
    for (uint64_t id = 2; id <= 10; ++id) {
        tab.tab_id = id;
        tab.order = static_cast<int32_t>(id);
        assert(core.set_tab(7, &tab) == KILN_OK);
    }
    FakeUi more;
    more.pad = true;
    more.focus = 4;
    more.action = 0;
    assert(core.render_slot(KILN_CHAR_EDITOR_MODE_CREATOR, 15, more));
    assert(more.registered.size() == 6 && more.first_visible == 2 && more.action == -1);
    assert(core.poll_events(events, 3, &count) == KILN_OK && count == 0);
    FakeUi switched;
    assert(core.render_slot(KILN_CHAR_EDITOR_MODE_CREATOR, 15, switched) && switched.scroll_tab == 10);
}

void test_controller_tab_retirement() {
    KilnCharEditorRow button{};
    button.size = sizeof button;
    button.kind = KILN_CHAR_EDITOR_ROW_BUTTON;
    button.row_id = 1;
    KilnCharEditorTab tab{};
    tab.size = sizeof tab;
    tab.tab_id = 5;
    tab.rows = &button;
    tab.row_count = 1;

    for (auto mode : {KILN_CHAR_EDITOR_MODE_CREATOR, KILN_CHAR_EDITOR_MODE_BARBER}) {
        for (bool pager : {false, true}) {
            Core core;
            if (pager) core.use_pager_only();
            assert(core.set_tab(7, &tab) == KILN_OK && core.set_tab(8, &tab) == KILN_OK);
            core.on_customization_page(mode, nullptr, {}, 10, 1);
            auto slots = core.compute_slots(mode);
            assert(slots.front().owner == 7 && core.reconcile_selected_tab(mode, 10, core.compute_slots(mode)) == 10);
            if (pager) core.mark_owner_revoked(7);
            else assert(core.remove_tab(7, tab.tab_id) == KILN_OK);

            // The list still has a slot 10, and both owners even use the same tab id.
            assert(core.compute_slots(mode).front().owner == 8);
            assert(core.reconcile_selected_tab(mode, 10, core.compute_slots(mode)) == fallback_tab_index(mode));
            FakeUi stale;
            stale.pad = true;
            stale.action = 0;
            assert(!core.render_slot(mode, 10, stale, &slots.front()));
            assert(stale.action == 0 && !stale.scroll_begins && stale.registered.empty());
            core.on_customization_page(mode, nullptr, {}, fallback_tab_index(mode), 2);
            assert(core.reconcile_selected_tab(mode, 10, core.compute_slots(mode)) == 10);  // an explicit visit works
        }
    }

    // Retirement during the unlocked draw still ends navigation and consumes A, without queuing a stale event.
    struct RetireOnPress final : FakeUi {
        Core core;
        bool take_action(uintptr_t h, uint8_t key) override {
            if (!FakeUi::take_action(h, key)) return false;
            core.mark_owner_revoked(scroll_owner);
            return true;
        }
    } draw;
    draw.pad = true;
    draw.action = 0;
    assert(draw.core.set_tab(7, &tab) == KILN_OK);
    assert(draw.core.render_slot(KILN_CHAR_EDITOR_MODE_BARBER, 10, draw));
    assert(draw.action == -1 && !draw.gamepad_active() && draw.scroll_ends == 1 && draw.open_frames.empty());
    KilnCharEditorEvent event{};
    uint32_t count = 0;
    assert(draw.core.poll_events(&event, 1, &count) == KILN_OK && count == 0);
}

void test_tile_art_and_fallbacks() {
    Core core;
    KilnCharEditorItem item{sizeof(KilnCharEditorItem), 0x334455ffu, 55, ks("Hero")};
    KilnCharEditorRow rows[2]{};
    rows[0] = {sizeof(KilnCharEditorRow), KILN_CHAR_EDITOR_ROW_SWATCHES, 1, {}, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, &item, 1, 0};
    rows[1] = {sizeof(KilnCharEditorRow), KILN_CHAR_EDITOR_ROW_TILES, 2, {}, 0, 1, 1, 0, 0, 0, 0, 0, 0, 0, &item, 1, 0};
    KilnCharEditorTab tab{};
    tab.size = sizeof(tab);
    tab.tab_id = 42;
    tab.rows = rows;
    tab.row_count = 2;
    assert(core.set_tab(7, &tab) == KILN_OK);
    FakeUi ui;
    ui.enable_art();
    ui.hot = true;
    ui.click_on_test_num = {2};
    assert(core.render_slot(KILN_CHAR_EDITOR_MODE_CREATOR, 10, ui));
    assert(ui.open_frames.empty() && ui.slices.size() == 5 && ui.bottom_strip_heights.size() == 1);
    const auto& s = ui.slices;
    assert(s[0].texture == 1 && s[0].edge == 12 && s[0].rect.x == 14 && s[0].rect.w == 112);
    assert(s[0].tint.intensity == 1.5f && s[1].texture == 3 && s[1].edge == 5 && s[1].rect.w == 100);
    assert(s[1].tint.abgr == 0xff000000u && s[2].texture == 2 && s[2].tint.abgr == ui.skin.gold.abgr);
    assert(s[3].texture == 1 && s[3].edge == 16 && s[3].rect.y == 22 && s[3].rect.h == 88);
    assert(s[4].texture == 2 && s[4].tint.intensity == 1.25f);
    KilnCharEditorEvent ev[2]{};
    uint32_t n = 0;
    assert(core.poll_events(ev, 2, &n) == KILN_OK && n == 1 && ev[0].row_id == 2 && ev[0].item_index == 0);
    for (int missing = 0; missing < 9; ++missing) {
        FakeUi flat;
        flat.enable_art();
        switch (missing) {
            case 0: flat.decorated = false; break;
            case 1: flat.skin.corner = NAN; break;
            case 2: flat.skin.tile = {}; break;
            case 3: flat.skin.selected = {}; break;
            case 4: flat.skin.gold.intensity = NAN; break;
            case 5: flat.can_draw = false; break;
            case 6: flat.rect_ready = false; break;
            case 7: flat.skin.tile.border[1] = -1; break;
            case 8: flat.skin.shadow = {}; break;
        }
        assert(core.render_slot(KILN_CHAR_EDITOR_MODE_BARBER, 10, flat));
        assert(flat.open_frames.empty() && flat.slices.size() == (missing == 8 ? 2u : 0u));
        assert(!flat.images_drawn.empty() && flat.fitted_texts.size() == 1 && flat.click_calls == 2);
    }
    rows[0].flags = rows[1].flags = KILN_CHAR_EDITOR_ROW_DISABLED;
    rows[0].selected_index = rows[1].selected_index = -1;
    assert(core.set_tab(7, &tab) == KILN_OK);
    FakeUi off;
    off.enable_art();
    off.hot = true;
    assert(core.render_slot(KILN_CHAR_EDITOR_MODE_BARBER, 10, off));
    assert(!off.click_calls && !off.hover_tests && off.slices.size() == 2 && off.slices[0].tint.intensity == 1);
}

void test_switch_panel() {
    Core core;
    KilnCharEditorRow row{sizeof(KilnCharEditorRow), KILN_CHAR_EDITOR_ROW_TOGGLE, 8, ks("Show"), 0, 0, 0, -1,
                          0, 0, 0, 0, 1, 0, nullptr, 0, 0};
    KilnCharEditorTab tab{};
    tab.size = sizeof(tab);
    tab.tab_id = 9;
    tab.rows = &row;
    tab.row_count = 1;
    assert(core.set_tab(7, &tab) == KILN_OK);
    for (int missing = 0; missing <= 12; ++missing) {
        assert(core.set_tab(7, &tab) == KILN_OK);
        FakeUi ui;
        ui.enable_art();
        ui.hot = missing == 0;
        ui.translated = missing == 0;
        ui.click_on_test_num = {1, 2};
        switch (missing) {
            case 1: ui.decorated = false; break;
            case 2: ui.skin.panel = {}; break;
            case 3: ui.skin.outline = {}; break;
            case 4: ui.skin.gold = {}; break;
            case 5: ui.skin.dark = {}; break;
            case 6: ui.skin.lit = {}; break;
            case 7: ui.skin.pattern = {}; break;
            case 8: ui.skin.arrow = {}; break;
            case 9: ui.can_draw = false; break;
            case 10: ui.rect_ready = false; break;
            case 11: ui.skin.pattern_colour = {}; break;
            case 12: break;  // idle
        }
        assert(core.render_slot(KILN_CHAR_EDITOR_MODE_BARBER, 10, ui));
        assert(ui.open_frames.empty() && ui.child_heights.front() == 84);
        assert(ui.click_calls == 1 && ui.sounds == 1);
        KilnCharEditorEvent ev[2]{};
        uint32_t n = 0;
        assert(core.poll_events(ev, 2, &n) == KILN_OK && n == 1 && ev[0].row_id == 8 && !ev[0].toggle_value);
        const auto& value = ui.fitted_texts.back();
        assert(value.text == (missing ? "On" : "Ein") && value.align == 0x0203u && ui.bold.back());
        const auto label = ui.fitted_texts.size() - 2;
        assert(ui.fitted_texts[label].text == "Show" && !ui.bold[label] && ui.fitted_texts[label].align == 0x0201u);
        if (!missing || missing == 12) {
            assert(ui.slices.size() == 4 && ui.slices[0].texture == 4 && ui.slices[1].texture == 5);
            assert(ui.slices[0].tint.abgr == (missing ? ui.skin.dark.abgr : ui.skin.lit.abgr));
            assert((ui.slices[1].tint.abgr >> 24) == (missing ? 0x33u : 0x66u));
            assert(ui.slices[2].texture == 6 && ui.slices[2].tint.intensity == (missing ? 0.4f : 1.25f));
            assert(ui.slices[3].texture == 7 && ui.slices[3].rect.w == 30);
        } else if (missing == 7 || missing == 11) {
            assert(ui.slices.size() == 3 && ui.slices[1].texture == 6);
        } else if (missing == 8) {
            assert(ui.slices.size() == 3 && ui.texts.front() == ">");
        } else {
            assert(!ui.fills.empty());
        }
    }
    row.flags = KILN_CHAR_EDITOR_ROW_DISABLED | KILN_CHAR_EDITOR_ROW_SMALL;
    row.checked = 0;
    assert(core.set_tab(7, &tab) == KILN_OK);
    FakeUi off;
    off.enable_art();
    off.hot = true;
    assert(core.render_slot(KILN_CHAR_EDITOR_MODE_CREATOR, 10, off));
    assert(off.child_heights.front() == 56 && off.texts.back() == "Off" && off.fitted_texts.back().small_text);
    assert(!off.click_calls && !off.sounds && !off.hover_tests && off.slices.front().tint.intensity == 0.5f);
}

void test_action_panel() {
    Core core;
    KilnCharEditorRow row{sizeof(KilnCharEditorRow), KILN_CHAR_EDITOR_ROW_BUTTON, 5, ks("Reset"), 0x112233ffu, 0, 0,
                          -1, 0, 0, 0, 0, 0, 0, nullptr, 0, 0};
    KilnCharEditorTab tab{};
    tab.size = sizeof(tab);
    tab.tab_id = 9;
    tab.rows = &row;
    tab.row_count = 1;
    for (int state = 0; state < 5; ++state) {
        FakeUi ui;
        ui.enable_art();
        ui.hot = true;
        ui.click_on_test_num = {1, 2};
        if (state == 1) ui.decorated = false;
        if (state == 2) ui.skin.outline = {};
        if (state == 3) ui.skin.pattern = {};
        if (state == 4) row.flags = KILN_CHAR_EDITOR_ROW_DISABLED | KILN_CHAR_EDITOR_ROW_SMALL;
        assert(core.set_tab(7, &tab) == KILN_OK);
        assert(core.render_slot(KILN_CHAR_EDITOR_MODE_CREATOR, 10, ui));
        assert(ui.open_frames.empty() && ui.fitted_texts.size() == 1 && ui.bold.front());
        assert(ui.fitted_texts[0].text == "Reset" && ui.fitted_texts[0].align == 0x0202u);
        if (!state) assert(ui.slices.size() == 3 && ui.slices[0].tint.abgr == 0xff332211u);
        if (state == 1 || state == 2) assert(ui.fills.size() == 1 && ui.fills[0] == 0xff332211u);
        if (state == 3) assert(ui.slices.size() == 2 && ui.slices.back().texture == 6);
        KilnCharEditorEvent ev[2]{};
        uint32_t n = 0;
        assert(core.poll_events(ev, 2, &n) == KILN_OK);
        if (state == 4) {
            assert(!n && !ui.click_calls && !ui.hover_tests && ui.child_heights.front() == 56);
        } else {
            assert(n == 1 && ev[0].row_id == 5 && ev[0].item_index == -1 && ui.click_calls == 1);
            assert(ui.child_heights.front() == 84);
        }
    }
}

void test_choice_cycle() {
    Core core;
    KilnCharEditorItem items[3] = {{sizeof(KilnCharEditorItem), 0, 0, ks("Light")},
                                   {sizeof(KilnCharEditorItem), 0, 0, ks("Medium")},
                                   {sizeof(KilnCharEditorItem), 0, 0, ks("Heavy")}};
    KilnCharEditorRow row{sizeof(KilnCharEditorRow), KILN_CHAR_EDITOR_ROW_CHOICE, 5, ks("Build"), 0, 0, 0,
                          0, 0, 0, 0, 0, 0, KILN_CHAR_EDITOR_ROW_SMALL, items, 3, 0};
    KilnCharEditorTab tab{};
    tab.size = sizeof(tab);
    tab.tab_id = 9;
    tab.rows = &row;
    tab.row_count = 1;
    assert(core.set_tab(7, &tab) == KILN_OK);
    // No resubmission between clicks. Each render sees the previous click's new selection.
    for (int i = 0; i < 3; ++i) {
        FakeUi ui;
        if (i != 1) ui.enable_art();
        ui.click_on_test_num = {1, 2};
        assert(core.render_slot(KILN_CHAR_EDITOR_MODE_CREATOR, 10, ui));
        assert(ui.open_frames.empty() && ui.sounds == 1 && ui.click_calls == 1 && ui.child_heights.front() == 56);
        assert(ui.slices.empty() == (i == 1) && ui.texts.back() == items[i].label.ptr);
        KilnCharEditorEvent ev[2]{};
        uint32_t n = 0;
        assert(core.poll_events(ev, 2, &n) == KILN_OK && n == 1);
        assert(ev[0].item_index == (i + 1) % 3 && ev[0].row_id == 5);
    }
    row.selected_index = 0;
    for (uint32_t count : {3u, 1u}) {
        row.item_count = count;
        row.flags = count == 1 ? 0u : static_cast<uint32_t>(KILN_CHAR_EDITOR_ROW_DISABLED);
        assert(core.set_tab(7, &tab) == KILN_OK);
        FakeUi ui;
        ui.enable_art();
        assert(core.render_slot(KILN_CHAR_EDITOR_MODE_BARBER, 10, ui));
        assert(!ui.click_calls && !ui.sounds && !ui.hover_tests && ui.texts.back() == "Light");
    }
    row.item_count = 0;
    assert(core.set_tab(7, &tab) == KILN_ERR_INVALID_ARGUMENT);
    row.item_count = 3;
    row.selected_index = 3;
    assert(core.set_tab(7, &tab) == KILN_ERR_INVALID_ARGUMENT);
    row.selected_index = 0;
    items[1].label = {};
    assert(core.set_tab(7, &tab) == KILN_ERR_INVALID_ARGUMENT);
}

void test_slider_track() {
    Core core;
    KilnCharEditorRow row{sizeof(KilnCharEditorRow), KILN_CHAR_EDITOR_ROW_SLIDER, 12, ks("Width"), 0x123456ffu,
                          0, 0, -1, -5, 5, 0.5f, 0, 0, 0, nullptr, 0, 0};
    KilnCharEditorTab tab{};
    tab.size = sizeof(tab);
    tab.tab_id = 19;
    tab.rows = &row;
    tab.row_count = 1;
    assert(core.set_tab(7, &tab) == KILN_OK);
    auto frame = [&](FakeUi& ui, int count, float expected) {
        assert(core.render_slot(KILN_CHAR_EDITOR_MODE_BARBER, 10, ui) && ui.open_frames.empty());
        KilnCharEditorEvent ev[2]{};
        uint32_t n = 0;
        assert(core.poll_events(ev, 2, &n) == KILN_OK && n == static_cast<uint32_t>(count));
        if (n) assert(ev[0].row_id == 12 && std::fabs(ev[0].slider_value - expected) < 1e-4f);
        assert(ui.fitted_texts.front().text == "Width" && ui.fitted_texts.back().align == 0x0203u && ui.bold.back());
    };
    for (int i = 0; i < 5; ++i) {
        FakeUi ui;
        ui.enable_art();
        ui.bounds = {10, 0, 600, 84};
        ui.pointer_available = true;
        ui.press = i == 0 ? 1 : 2;
        ui.cursor = i < 2 ? 451 : (i == 2 ? 310 : (i == 3 ? 900 : -100));
        frame(ui, i == 1 ? 0 : 1, i < 2 ? 2.5f : (i == 2 ? 0.0f : (i == 3 ? 5.0f : -5.0f)));
        assert(ui.track_tests == 1 && ui.click_calls == 2 && ui.child_heights.front() == 84);
        assert(ui.slices.size() == (i == 4 ? 5u : 6u) && ui.slices[3].texture == 8 && ui.slices[3].rect.h == 3);
        assert(ui.slices[3].tint.abgr == 0xff563412u && ui.slices.back().texture == 9 && ui.slices.back().rect.w == 20);
    }
    for (int missing = 0; missing < 6; ++missing) {
        assert(core.set_tab(7, &tab) == KILN_OK);
        FakeUi ui;
        ui.enable_art();
        if (missing == 1) ui.skin.rail = {};
        if (missing == 2) ui.skin.knob = {};
        if (missing == 3) ui.decorated = false;
        if (missing == 4) ui.rect_ready = false;
        if (missing == 5) ui.can_draw = false;
        ui.click_on_test_num = {7};  // minus, then the sixth stop at 25%
        frame(ui, 1, -2.5f);
        assert(!ui.track_tests && ui.click_calls == 23);
        assert(!missing || !ui.fills.empty());
    }
    row.step = 0;
    row.flags = KILN_CHAR_EDITOR_ROW_SMALL;
    assert(core.set_tab(7, &tab) == KILN_OK);
    FakeUi free;
    free.pointer_available = true;
    free.cursor = 53;
    free.press = 1;
    frame(free, 1, -1.7f);
    assert(free.child_heights.front() == 56);
    FakeUi minus;
    minus.click_on_test_num = {1};
    frame(minus, 1, -2.7f);
    row.flags = KILN_CHAR_EDITOR_ROW_DISABLED;
    assert(core.set_tab(7, &tab) == KILN_OK);
    FakeUi off;
    off.enable_art();
    off.pointer_available = true;
    off.press = 1;
    frame(off, 0, 0);
    assert(!off.hover_tests && !off.click_calls && !off.track_tests);
}

void test_row_style_copy_and_cache() {
    // Mirrors keen::UiCharacterStyle (88 B): identifier BlobString at +0, activeProperties at +8
    // (size +9, variant +11, uppercase +12), font GUID at +0x10, fontSize at +0x20, bold +0x28, uppercase +0x2a.
    RowStyleLayout layout{};
    layout.ident = 0x00;
    layout.use_size = 0x09;
    layout.use_variant = 0x0b;
    layout.use_upper = 0x0c;
    layout.size = 0x20;
    layout.bold = 0x28;
    layout.upper = 0x2a;
    layout.has_ident = true;
    layout.has_size = true;

    // Source bytes as copied from FbUiBundle.namedStyles.defaultStyle: its BlobString offset points
    // tens of kilobytes past the 88-byte struct into the bundle's string pool.
    uint8_t src[StyleCopy::kStyleBytes]{};
    const int32_t bundle_rel = 0x10000;
    const uint32_t bundle_len = 37;
    std::memcpy(src + layout.ident, &bundle_rel, sizeof(bundle_rel));
    std::memcpy(src + layout.ident + 4, &bundle_len, sizeof(bundle_len));
    src[0x08] = 1;  // activeProperties.font
    for (size_t i = 0; i < 16; ++i) src[0x10 + i] = static_cast<uint8_t>(0x30 + i);
    const float base_size = 22.0f;
    std::memcpy(src + layout.size, &base_size, sizeof(base_size));
    src[layout.upper] = 1;

    // Resolve BlobString identically to RegisterCharacterStyle (0x11c1738) / PushCharacterStyleByName (0x11ff15d).
    const auto resolve_ident = [](const uint8_t* style_ptr, size_t ident_off) -> std::string_view {
        int32_t rel = 0;
        uint32_t len = 0;
        std::memcpy(&rel, style_ptr + ident_off, sizeof(rel));
        std::memcpy(&len, style_ptr + ident_off + 4, sizeof(len));
        // Reject the old bundle displacement before forming an out-of-bounds pointer.
        assert(rel > 0 && ident_off + static_cast<size_t>(rel) == offsetof(StyleCopy, ident_storage));
        assert(len > 0 && len < StyleCopy::kIdentCap);
        const auto addr = reinterpret_cast<uintptr_t>(style_ptr) + ident_off + rel;
        const auto* str = reinterpret_cast<const char*>(addr);
        assert(str[len] == '\0');
        return std::string_view(str, len);
    };
    const auto style_hash = [](std::string_view name) {
        uint32_t hash = 0x811c9dc5u;
        for (unsigned char c : name) hash = (hash ^ c) * 0x1000193u;
        return hash;
    };

    RowStyleCache cache;
    const uintptr_t cfg_a = 0x100000u;
    // RegisterCharacterStyle compares only the 32-bit hash, not the strings.
    std::set<uint32_t> seen_hashes{style_hash("bold"), style_hash("italic"),
                                   style_hash("namedStyles/defaultStyle/defaultStyle")};
    const uint8_t* ptrs[4]{};

    for (int v = 0; v < 4; ++v) {
        const bool bold = (v & 1) != 0;
        const bool small = (v & 2) != 0;
        bool small_applied = false;
        const uint8_t* p = cache.get(cfg_a, src, layout, bold, small, 16.0f, &small_applied);
        assert(p != nullptr);
        assert((reinterpret_cast<uintptr_t>(p) % alignof(StyleCopy)) == 0);
        assert(small_applied == small);
        ptrs[v] = p;

        const std::string_view id = resolve_ident(p, layout.ident);
        assert(id == kRowStyleIdents[v]);
        assert(seen_hashes.insert(style_hash(id)).second);

        // Font GUID and activeProperties.font preserved; variant/uppercase/size overrides applied.
        assert(p[0x08] == 1);
        assert(std::memcmp(p + 0x10, src + 0x10, 16) == 0);
        assert(p[layout.use_variant] == 1 && p[layout.bold] == (bold ? 1 : 0));
        assert(p[layout.use_upper] == 1 && p[layout.upper] == 0);
        float got_size = 0.0f;
        std::memcpy(&got_size, p + layout.size, sizeof(got_size));
        if (small) {
            assert(p[layout.use_size] == 1 && got_size == 16.0f);
        } else {
            assert(p[layout.use_size] == 0 && got_size == base_size);
        }
    }

    // Repeated frames keep exact fixed addresses (no per-frame heap churn or TextCache pointer misses).
    for (int frame = 0; frame < 60; ++frame) {
        for (int v = 0; v < 4; ++v) {
            bool small_applied = false;
            const uint8_t* p = cache.get(cfg_a, src, layout, (v & 1) != 0, (v & 2) != 0, 16.0f, &small_applied);
            assert(p == ptrs[v]);
            assert(small_applied == ((v & 2) != 0));
            assert(resolve_ident(p, layout.ident) == kRowStyleIdents[v]);
        }
    }

    // A new size must miss the old shape cache without changing an outstanding style or its identifier.
    bool small_applied = false;
    const uint8_t* p_small = cache.get(cfg_a, src, layout, false, true, 14.0f, &small_applied);
    assert(p_small && p_small != ptrs[2] && small_applied);
    float updated_size = 0.0f;
    std::memcpy(&updated_size, p_small + layout.size, sizeof(updated_size));
    assert(updated_size == 14.0f);
    std::memcpy(&updated_size, ptrs[2] + layout.size, sizeof(updated_size));
    assert(updated_size == 16.0f);
    assert(cache.get(cfg_a, src, layout, false, false, 0.0f) == ptrs[0]);
    assert(cache.get(cfg_a, src, layout, false, true, 16.0f) == ptrs[2]);
    assert(cache.get(cfg_a, src, layout, false, true, 14.0f) == p_small);
    assert(resolve_ident(p_small, layout.ident) == kRowStyleIdents[2]);

    // Invalid / NaN small font size reports !small_applied, preserves base fontSize, and keeps a valid identifier.
    const uint8_t* p_nan = cache.get(cfg_a, src, layout, true, true, std::numeric_limits<float>::quiet_NaN(), &small_applied);
    assert(p_nan && p_nan != ptrs[3] && !small_applied);
    std::memcpy(&updated_size, p_nan + layout.size, sizeof(updated_size));
    assert(updated_size == base_size);
    assert(resolve_ident(p_nan, layout.ident) == kRowStyleIdents[3]);

    // A replacement bundle and a font change within the same bundle each need their own shape key.
    const uintptr_t cfg_b = cfg_a + 0x100;
    const uint8_t* p_other = cache.get(cfg_b, src, layout, false, false, 0.0f);
    assert(p_other && p_other != ptrs[0]);
    src[0x10] = 0x99;
    const uint8_t* p_new = cache.get(cfg_b, src, layout, false, false, 0.0f);
    assert(p_new && p_new != p_other && p_new[0x10] == 0x99);
    assert(p_other[0x10] == 0x30 && ptrs[0][0x10] == 0x30);
    assert(cache.get(cfg_b, src, layout, false, false, 0.0f) == p_new);
    assert(resolve_ident(p_new, layout.ident) == kRowStyleIdents[0]);

    // Non-zero identifier offset still computes rel_offset from the field's own address.
    RowStyleLayout shifted = layout;
    shifted.ident = 0x10;
    StyleCopy shifted_copy{};
    assert(build_row_style(src, shifted, true, false, 0.0f, shifted_copy));
    assert(resolve_ident(shifted_copy.bytes, shifted.ident) == kRowStyleIdents[1]);

    // Missing or out-of-bounds identifier layout is refused instead of copying a broken BlobString.
    RowStyleLayout no_ident = layout;
    no_ident.has_ident = false;
    StyleCopy refused{};
    assert(!build_row_style(src, no_ident, false, true, 16.0f, refused));
    RowStyleLayout oob_ident = layout;
    oob_ident.ident = StyleCopy::kStyleBytes - 4;
    assert(!build_row_style(src, oob_ident, false, true, 16.0f, refused));
}

void test_text_tabs() {
    Core core;
    KilnCharEditorItem items[2] = {{sizeof(KilnCharEditorItem), 0, 55, ks("Local")},
                                  {sizeof(KilnCharEditorItem), 0, 56, ks("STEAM")}};
    KilnCharEditorRow row{sizeof(KilnCharEditorRow), KILN_CHAR_EDITOR_ROW_TILES, 5, {}, 0, 1, 6,
                          1, 0, 0, 0, 0, 0, KILN_CHAR_EDITOR_ROW_TEXT_TABS, items, 2, 0};
    KilnCharEditorTab tab{};
    tab.size = sizeof(tab);
    tab.tab_id = 9;
    tab.rows = &row;
    tab.row_count = 1;
    for (int i = 0; i < 3; ++i) {
        if (i == 2) row.flags |= KILN_CHAR_EDITOR_ROW_DISABLED;
        assert(core.set_tab(7, &tab) == KILN_OK);
        FakeUi ui;
        if (i != 1) ui.enable_art();
        ui.click_on_test_num = {1};
        assert(core.render_slot(KILN_CHAR_EDITOR_MODE_CREATOR, 10, ui));
        assert(ui.grids.size() == 1 && ui.grids.front().cols == 2 && ui.grids.front().direct_children == 2);
        assert(ui.child_heights[0] == 40 && ui.child_heights[1] == 40);
        assert(ui.fills.empty() && ui.slices.empty() && ui.images_drawn.empty());
        assert(ui.texts.size() == 2 && ui.texts[0] == "Local" && ui.texts[1] == "STEAM");
        assert(!ui.bold[0] && ui.bold[1] && ui.fitted_texts[1].align == 0x0202u);
        KilnCharEditorEvent ev[2]{};
        uint32_t n = 0;
        assert(core.poll_events(ev, 2, &n) == KILN_OK);
        if (i == 2) {
            assert(!n && !ui.click_calls && ui.fitted_texts[1].abgr != 0xffffffffu);
        } else {
            assert(n == 1 && ev[0].item_index == 0 && ui.click_calls == 2);
            assert(ui.fitted_texts[0].abgr == 0xabd5cdc0u && ui.fitted_texts[1].abgr == 0xffffffffu);
        }
    }
    items[0].label = {};
    assert(core.set_tab(7, &tab) == KILN_ERR_INVALID_ARGUMENT);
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
    kpw::mark(recs.data(), pl.stride, {kpw::Kind::Creator, 2}, 7);
    auto copied = recs;
    const auto editor = [&](uint32_t mode, uint16_t slot) { return kpw::editor_mark(copied.data(), pl.stride, mode, slot); };
    assert(editor(KILN_CHAR_EDITOR_MODE_CREATOR, 2));
    assert(!editor(KILN_CHAR_EDITOR_MODE_CREATOR, 3));
    kpw::mark(copied.data(), pl.stride, {kpw::Kind::Selection, 2}, 7);
    assert(!editor(KILN_CHAR_EDITOR_MODE_CREATOR, 2));
    kpw::mark(copied.data(), pl.stride, {kpw::Kind::Barber}, 7);
    assert(editor(KILN_CHAR_EDITOR_MODE_BARBER, 0));
    kpw::mark(copied.data(), pl.stride, {}, 0);
    assert(!editor(KILN_CHAR_EDITOR_MODE_BARBER, 0));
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

void test_evicted_image_retry() {
    Core core;
    uint8_t px[16]{1, 2, 3, 4};
    uint64_t key = 0;
    assert(core.supply_image(10, 1, 2, 2, px, 8, &key) == KILN_OK);
    assert(core.supply_image(10, 2, 2, 2, px, 8) == KILN_OK);
    const auto batch = core.take_pending_image_uploads(5, 1);
    assert(batch.size() == 2);
    for (uint64_t frame = 2; frame <= 2 + kImageDeferMinFrames; ++frame)
        core.defer_image_uploads(&key, 1, frame, false, 5);
    assert(!core.has_pending_image_uploads(5, 1 + kImageDeferMinFrames));
    const auto retry = core.take_pending_image_uploads(5, 2 + kImageDeferMinFrames);
    assert(retry.size() == 1 && retry[0].pool_key == key && retry[0].rgba8 == batch[0].rgba8);
    px[0] = 2;
    assert(core.supply_image(10, 1, 2, 2, px, 8) == KILN_OK);
    assert(core.lookup_image_pool_key(10, 1) != key && (*retry[0].rgba8)[0] == 1);
    core.defer_image_uploads(&key, 1, 20, false, 5);
    const auto replacement = core.take_pending_image_uploads(5, 20);
    assert(replacement.size() == 1 && (*replacement[0].rgba8)[0] == 2);
    const uint64_t newer = replacement[0].pool_key;
    assert(core.refuse_image_upload(newer));
    core.defer_image_uploads(&newer, 1, 21, false, 5);
    assert(!core.has_pending_image_uploads(5, 1000));
}

void test_grid_columns_strip_title_scroll_and_height() {
    Core core;

    KilnCharEditorItem swatches[2]{};
    swatches[0] = {sizeof(KilnCharEditorItem), 0xff0000ffu, 0, ks("Red")};
    swatches[1] = {sizeof(KilnCharEditorItem), 0x00ff00ffu, 0, ks("Green")};

    KilnCharEditorItem partial_tiles[2]{};
    partial_tiles[0] = {sizeof(KilnCharEditorItem), 0x334455ffu, 55, ks("A")};
    partial_tiles[1] = {sizeof(KilnCharEditorItem), 0x667788ffu, 0, ks("Very long portrait name that must not widen")};

    KilnCharEditorItem multi_tiles[5]{};
    for (int i = 0; i < 5; ++i) multi_tiles[i] = {sizeof(KilnCharEditorItem), 0x223344ffu, 55, ks("")};

    KilnCharEditorItem short_tiles[1]{};
    short_tiles[0] = {sizeof(KilnCharEditorItem), 0x112233ffu, 55, ks("Tiny")};

    KilnCharEditorItem tall_tiles[1]{};
    tall_tiles[0] = {sizeof(KilnCharEditorItem), 0x112233ffu, 0, ks("Tall")};

    KilnCharEditorRow rows[6]{};
    rows[0] = {sizeof(KilnCharEditorRow), KILN_CHAR_EDITOR_ROW_LABEL, 1, ks("Section"), 0, 0, 0, -1, 0, 0, 0, 0, 0, 0, nullptr, 0, 0};
    rows[1] = {sizeof(KilnCharEditorRow), KILN_CHAR_EDITOR_ROW_SWATCHES, 2, ks(""), 0, 4, 0, 0, 0, 0, 0, 0, 0, 0, swatches, 2, 0};
    rows[2] = {sizeof(KilnCharEditorRow), KILN_CHAR_EDITOR_ROW_TILES, 3, ks(""), 0, 3, 3.61f, 0, 0, 0, 0, 0, 0, 0, partial_tiles, 2, 0};
    rows[3] = {sizeof(KilnCharEditorRow), KILN_CHAR_EDITOR_ROW_TILES, 4, ks(""), 0, 3, 1.0f, -1, 0, 0, 0, 0, 0, 0, multi_tiles, 5, 0};
    rows[4] = {sizeof(KilnCharEditorRow), KILN_CHAR_EDITOR_ROW_TILES, 5, ks(""), 0, 2, 0.1f, -1, 0, 0, 0, 0, 0, 0, short_tiles, 1, 0};
    rows[5] = {sizeof(KilnCharEditorRow), KILN_CHAR_EDITOR_ROW_TILES, 6, ks(""), 0, 2, 9.0f, -1, 0, 0, 0, 0, 0, 0, tall_tiles, 1, 0};

    KilnCharEditorTab tab{};
    tab.size = sizeof(tab);
    tab.tab_id = 77;
    tab.modes = KILN_CHAR_EDITOR_SHOW_BOTH;
    tab.title = ks("Figure");
    tab.rows = rows;
    tab.row_count = 6;
    assert(core.set_tab(7, &tab) == KILN_OK);

    // 1. With pictures resolved: no duplicate tab title, equal padded columns, bottom strips only on pictured labeled tiles,
    //    tile_aspect clamped to 0.4..6.0, and scroll wrapper balanced around the root VStack.
    FakeUi ui;
    assert(core.render_slot(KILN_CHAR_EDITOR_MODE_CREATOR, 10, ui));
    assert(ui.open_frames.empty() && !ui.scroll_open && ui.scroll_begins == 1 && ui.scroll_ends == 1);

    // Duplicate gold tab title ("Figure") is not repeated inside the tab body.
    for (const auto& t : ui.texts) assert(t != "Figure");
    assert(ui.unfitted_texts.empty() && ui.fitted_texts[0].text == "Section" && ui.fitted_texts[0].align == 0x0101u);

    // Partial grids pad to exact column count; full/multi-row grids do not add extra cells; placeholders are not clickable.
    assert(ui.grids.size() == 5);
    assert(ui.grids[0].cols == 4 && ui.grids[0].direct_children == 4);  // 2 swatches + 2 placeholders
    assert(ui.grids[1].cols == 3 && ui.grids[1].direct_children == 3);  // 2 tiles + 1 placeholder
    assert(ui.grids[2].cols == 3 && ui.grids[2].direct_children == 5);  // 5 tiles >= 3 cols -> no padding
    assert(ui.grids[3].cols == 2 && ui.grids[3].direct_children == 2);  // 1 tile + 1 placeholder
    assert(ui.grids[4].cols == 2 && ui.grids[4].direct_children == 2);  // 1 tile + 1 placeholder
    assert(ui.click_calls == 2 + 2 + 5 + 1 + 1);

    // All tile captions use draw_text_fitted (mode 3, pref_w = 0, clipped).
    assert(ui.fitted_texts.size() == 5);
    assert(ui.fitted_texts[1].text == "A" && ui.fitted_texts[1].align == 0x0202u);
    assert(ui.fitted_texts[2].text == "Very long portrait name that must not widen" && ui.fitted_texts[2].align == 0x0202u);
    assert(ui.fitted_texts[3].text == "Tiny" && ui.fitted_texts[3].align == 0x0202u);
    assert(ui.fitted_texts[4].text == "Tall" && ui.fitted_texts[4].align == 0x0202u);

    // Bottom label strips: drawn ONLY on pictured tiles that have a non-empty label (partial_tiles[0] at 30u, short_tiles[0]
    // clamped to inner_h = 28.8 - 4 = 24.8u; multi_tiles have pictures but empty labels so no strips!).
    assert(ui.bottom_strip_heights.size() == 2);
    assert(std::fabs(ui.bottom_strip_heights[0] - kTileLabelStripHeight) < 1e-4f);
    assert(std::fabs(ui.bottom_strip_heights[1] - (72.0f * 0.4f - 4.0f)) < 1e-4f);
    int strip_fills = 0;
    for (uint32_t c : ui.fills)
        if (c == kColorLabelStripBg) ++strip_fills;
    assert(strip_fills == 2);

    // Tile heights reflect 0.4..6.0 clamp (3.61 -> ~260u, 0.1 -> 0.4 = 28.8u, 9.0 -> 6.0 = 432u).
    bool saw_260 = false, saw_min = false, saw_max = false;
    for (float h : ui.child_heights) {
        if (std::fabs(h - 72.0f * 3.61f) < 1e-2f) saw_260 = true;
        if (std::fabs(h - 72.0f * 0.4f) < 1e-2f) saw_min = true;
        if (std::fabs(h - 72.0f * 6.0f) < 1e-2f) saw_max = true;
    }
    assert(saw_260 && saw_min && saw_max);

    // 2. While pictures are still uploading (resolve_image returns 0): no strip drawn, captions stay centered via draw_text_fitted.
    FakeUi uploading;
    uploading.fake_image_id = 0;
    assert(core.render_slot(KILN_CHAR_EDITOR_MODE_CREATOR, 10, uploading));
    assert(uploading.open_frames.empty() && uploading.bottom_strip_heights.empty() && uploading.images_drawn.empty());
    for (uint32_t c : uploading.fills) assert(c != kColorLabelStripBg);
    assert(uploading.fitted_texts.size() == 5 && uploading.fitted_texts[1].text == "A");

    // 3. Scroll fallback & unwind: when scroll is unavailable, tabs still render; if root vstack fails, scroll still closes.
    FakeUi no_scroll;
    no_scroll.scroll_enabled = false;
    assert(core.render_slot(KILN_CHAR_EDITOR_MODE_CREATOR, 10, no_scroll));
    assert(no_scroll.scroll_begins == 0 && no_scroll.scroll_ends == 0 && no_scroll.open_frames.empty());

    FakeUi unwind_scroll;
    unwind_scroll.fail_next_begin = true;  // fails begin_vstack right after begin_scroll succeeded
    assert(core.render_slot(KILN_CHAR_EDITOR_MODE_CREATOR, 10, unwind_scroll));
    assert(unwind_scroll.scroll_begins == 1 && unwind_scroll.scroll_ends == 1 && !unwind_scroll.scroll_open &&
           unwind_scroll.open_frames.empty());
}

void test_preset_tile_caption_and_main_menu_picture() {
    // 1. NativeTextLine mode/wrap contract: fitted captions use mode 3 + wrap 0 (pref_w = 0, clipped), never widening Body type.
    assert(native_text_line_mode(true) == 3u && native_text_wrap_flag(true) == 0u);
    assert(native_text_line_mode(false) == 1u && native_text_wrap_flag(false) == 1u);

    FakeUi ui;
    assert(render_preset_tile_caption("Orc Hunter", false, ui));
    assert(ui.unfitted_texts.empty());
    assert(ui.fitted_texts.size() == 1 && ui.fitted_texts[0].text == "Orc Hunter" && ui.fitted_texts[0].small_text &&
           ui.fitted_texts[0].align == 0x0302u);
    // Once a custom picture replaced the base preset picture, no fallback caption is drawn.
    assert(!render_preset_tile_caption("Orc Hunter", true, ui));
    assert(!render_preset_tile_caption("", false, ui));
    assert(ui.fitted_texts.size() == 1);

    // 2. Preset tile picture flow at the main menu: base picture stays until custom picture is ready, then replaces it,
    //    and re-supplies across menu -> world -> menu epoch moves.
    Core core;
    KilnCharEditorPresetTile def{};
    def.size = sizeof(def);
    def.key = 1001;
    def.base_preset = 0x12345678u;
    def.image_key = 900;
    def.name = ks("Orc Hunter");
    assert(core.presets().set(10, &def, 1) == KILN_OK);
    const auto list = core.presets().list();
    assert(list.size() == 1 && core.presets().owner() == 10);

    uint8_t px[16]{};
    uint64_t pool_key = 0;
    assert(core.supply_image(10, 900, 2, 2, px, 8, &pool_key) == KILN_OK && pool_key != 0);

    // Deferred once (e.g. before native images finished ready), then accepted on retry at main menu (epoch 0).
    int attempts = 0;
    core.pump_image_uploads(
        0, 1,
        [&](const ImageAsset& a, uint32_t* st, uint32_t* why) -> KilnResult {
            ++attempts;
            assert(a.pool_key == pool_key);
            *st = kNativeImageSupplyDeferred;
            *why = 4u;
            return KILN_OK;
        },
        [](const ImageAsset&, uint32_t) { assert(false); });
    assert(attempts == 1 && !core.has_pending_image_uploads(0, 1 + kImageDeferMinFrames - 1));
    assert(core.has_pending_image_uploads(0, 1 + kImageDeferMinFrames));
    core.pump_image_uploads(
        0, 1 + kImageDeferMinFrames,
        [&](const ImageAsset& a, uint32_t* st, uint32_t* why) -> KilnResult {
            ++attempts;
            assert(a.pool_key == pool_key);
            *st = kNativeImageSupplyAccepted;
            *why = 0u;
            return KILN_OK;
        },
        [](const ImageAsset&, uint32_t) { assert(false); });
    assert(attempts == 2 && !core.has_pending_image_uploads(0, 1 + kImageDeferMinFrames));

    // While GPU upload is still pending: base preset's picture stays untouched, fallback caption draws fitted.
    uint32_t tile_image_id = 0xba5e0001u;
    const bool replaced_pending = apply_preset_tile_picture(
        core.presets().owner(), &list[0], &tile_image_id,
        [&](KilnOwner owner, uint64_t key) -> uint32_t {
            assert(core.lookup_image_pool_key(owner, key) == pool_key);
            return 0u;  // PENDING
        });
    assert(!replaced_pending && tile_image_id == 0xba5e0001u);
    FakeUi pending_ui;
    assert(render_preset_tile_caption(list[0].name, replaced_pending, pending_ui));
    assert(pending_ui.fitted_texts.size() == 1 && pending_ui.fitted_texts[0].text == "Orc Hunter");

    // Once READY: custom picture replaces base preset's picture and fallback caption is omitted.
    const bool replaced_ready = apply_preset_tile_picture(
        core.presets().owner(), &list[0], &tile_image_id,
        [&](KilnOwner owner, uint64_t key) -> uint32_t {
            assert(core.lookup_image_pool_key(owner, key) == pool_key);
            return 0xc0570042u;  // READY
        });
    assert(replaced_ready && tile_image_id == 0xc0570042u);
    FakeUi ready_ui;
    assert(!render_preset_tile_caption(list[0].name, replaced_ready, ready_ui));
    assert(ready_ui.texts.empty());

    // After menu -> world -> menu (epoch moved): preset tile picture is immediately re-queued for upload.
    core.note_image_epoch_moved(2);
    assert(core.has_pending_image_uploads(2, 50));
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

    // A slot past the remaining tabs falls back to a game page.
    Core core;
    KilnCharEditorTab t{};
    t.size = sizeof(t);
    t.tab_id = 1;
    t.title = ks("One");
    assert(core.set_tab(7, &t) == KILN_OK);
    for (auto mode : {KILN_CHAR_EDITOR_MODE_CREATOR, KILN_CHAR_EDITOR_MODE_BARBER}) {
        const auto slots = core.compute_slots(mode);
        assert(core.reconcile_selected_tab(mode, 10, slots) == 10);
        assert(core.reconcile_selected_tab(mode, 11, slots) == fallback_tab_index(mode));
        assert(core.reconcile_selected_tab(mode, 8, slots) == 8);
    }
}

void test_tab_order_permutation_and_places() {
    Core core;
    std::vector<std::string> logs;
    core.set_logger([&](std::string_view m) { logs.emplace_back(m); });

    TabBarEntryRaw vanilla[10]{};
    static const char* kNames[10] = {"Body", "Skin", "Hair", "HairColor", "Beard", "BeardColor", "Eyes", "EyeBrows", "Voice", "Name"};
    for (uint8_t i = 0; i < 10; ++i) {
        vanilla[i].tab_index = i;
        vanilla[i].icon[0] = static_cast<uint8_t>(0xa0 + i);
        vanilla[i].label = {kNames[i], std::strlen(kNames[i]), fnv1a64(kNames[i])};
    }

    auto make_game_ref = [](uint32_t g) {
        KilnCharEditorTabRef r{};
        r.size = sizeof(r);
        r.kind = KILN_CHAR_EDITOR_TAB_REF_GAME;
        r.game_tab = g;
        return r;
    };
    auto make_mod_ref = [](const char* mod_id, uint64_t tab_id, const char* tab_name) {
        KilnCharEditorTabRef r{};
        r.size = sizeof(r);
        r.kind = KILN_CHAR_EDITOR_TAB_REF_MOD;
        r.tab_id = tab_id;
        r.mod_id = ks(mod_id);
        r.tab_name = ks(tab_name);
        return r;
    };

    // 1. Legacy v1/v2 caller passing 72-byte KilnCharEditorTab still succeeds.
    KilnCharEditorTab legacy{};
    legacy.size = static_cast<uint32_t>(offsetof(KilnCharEditorTab, mod_id));
    legacy.tab_id = 1;
    legacy.modes = KILN_CHAR_EDITOR_SHOW_BOTH;
    legacy.title = ks("Legacy");
    assert(core.set_tab(10, &legacy) == KILN_OK);
    assert(core.remove_tab(10, 1) == KILN_OK);

    // 2. Reordering vanilla tabs alone (0 mod tabs): width stays 50, bar is permuted both ways.
    {
        KilnCharEditorTabRef seq[3] = {make_game_ref(kVanillaTabHair), make_game_ref(kVanillaTabSkin),
                                       make_game_ref(kVanillaTabBody)};
        KilnCharEditorTabOrder ord{};
        ord.size = sizeof(ord);
        ord.modes = KILN_CHAR_EDITOR_SHOW_CREATOR;
        ord.order_id = 1;
        ord.mod_id = ks("mod.pack");
        ord.tabs = seq;
        ord.tab_count = 3;
        assert(core.set_tab_order(20, &ord) == KILN_OK);

        std::vector<SlotAssignment> slots;
        TabBarLayout layout{};
        core.compute_bar_layout(KILN_CHAR_EDITOR_MODE_CREATOR, &slots, &layout);
        assert(slots.empty() && layout.vanilla == 10 && layout.count == 10 && !layout.is_identity());
        assert(layout.icon_side() == 50.0f);
        assert(layout.page_index(0) == kVanillaTabHair);
        assert(layout.page_index(1) == kVanillaTabSkin);
        assert(layout.page_index(2) == kVanillaTabBody);
        for (size_t b = 0; b < layout.count; ++b) {
            const uint64_t p = layout.page_index(b);
            assert(layout.button_index(p) == b);
            assert(!layout.is_mod_button(b));
        }
        std::vector<TabBarEntryRaw> out;
        std::vector<std::string> labels;
        assert(Core::build_tab_bar(layout, slots, vanilla, 10, &out, &labels));
        assert(out.size() == 10);
        assert(out[0].tab_index == 0 && out[0].icon[0] == 0xa2);  // Hair
        assert(out[1].tab_index == 1 && out[1].icon[0] == 0xa1);  // Skin
        assert(out[2].tab_index == 2 && out[2].icon[0] == 0xa0);  // Body
        assert(layout.next_page(kVanillaTabHair, KILN_CHAR_EDITOR_MODE_CREATOR) == kVanillaTabSkin);
        assert(layout.next_page(kVanillaTabSkin, KILN_CHAR_EDITOR_MODE_CREATOR) == kVanillaTabBody);
        assert(core.remove_tab_order(20, 1) == KILN_OK);
    }

    // 3. Race first, Subrace after Race (case-insensitive mod_id), Extras before Name, Tail last.
    KilnCharEditorTab race{};
    race.size = sizeof(race);
    race.tab_id = 101;
    race.modes = KILN_CHAR_EDITOR_SHOW_BOTH;
    race.title = ks("Race");
    race.icon = KILN_CHAR_EDITOR_ICON_BODY;
    race.mod_id = ks("My-Race-Mod");
    race.tab_name = ks("race");
    race.place_kind = KILN_CHAR_EDITOR_PLACE_FIRST;
    assert(core.set_tab(1, &race) == KILN_OK);

    KilnCharEditorTab subrace{};
    subrace.size = sizeof(subrace);
    subrace.tab_id = 102;
    subrace.modes = KILN_CHAR_EDITOR_SHOW_BOTH;
    subrace.title = ks("Subrace");
    subrace.icon = KILN_CHAR_EDITOR_ICON_SKIN;
    subrace.mod_id = ks("mod.subrace");
    subrace.tab_name = ks("subrace");
    subrace.place_kind = KILN_CHAR_EDITOR_PLACE_AFTER;
    subrace.place_target = make_mod_ref("my-race-mod", 101, "race");  // different case matches
    assert(core.set_tab(2, &subrace) == KILN_OK);

    KilnCharEditorTab extras{};
    extras.size = sizeof(extras);
    extras.tab_id = 103;
    extras.modes = KILN_CHAR_EDITOR_SHOW_BOTH;
    extras.title = ks("Extras");
    extras.icon = KILN_CHAR_EDITOR_ICON_EYES;
    extras.mod_id = ks("mod.extras");
    extras.tab_name = ks("extras");
    extras.place_kind = KILN_CHAR_EDITOR_PLACE_BEFORE;
    extras.place_target = make_game_ref(kVanillaTabName);
    assert(core.set_tab(3, &extras) == KILN_OK);

    KilnCharEditorTab tail{};
    tail.size = sizeof(tail);
    tail.tab_id = 104;
    tail.modes = KILN_CHAR_EDITOR_SHOW_BOTH;
    tail.title = ks("Tail");
    tail.mod_id = ks("mod.tail");
    tail.tab_name = ks("tail");
    tail.place_kind = KILN_CHAR_EDITOR_PLACE_LAST;
    assert(core.set_tab(4, &tail) == KILN_OK);

    std::vector<SlotAssignment> slots;
    TabBarLayout layout{};
    core.compute_bar_layout(KILN_CHAR_EDITOR_MODE_CREATOR, &slots, &layout);
    assert(logs.empty());
    assert(slots.size() == 4 && layout.count == 14);
    // Expected Creator button order: Race(10), Subrace(11), Body(0)..Voice(8), Extras(12), Name(9), Tail(13).
    assert(layout.page_index(0) == 10 && slots[0].title == "Race");
    assert(layout.page_index(1) == 11 && slots[1].title == "Subrace");
    assert(layout.page_index(2) == kVanillaTabBody);
    assert(layout.page_index(10) == kVanillaTabVoice);
    assert(layout.page_index(11) == 12 && slots[2].title == "Extras");
    assert(layout.page_index(12) == kVanillaTabName);
    assert(layout.page_index(13) == 13 && slots[3].title == "Tail");

    // Bidirectional check, Next order, heading/icon classification, and identical width budget.
    for (size_t b = 0; b < layout.count; ++b) {
        const uint64_t p = layout.page_index(b);
        assert(layout.button_index(p) == b);
        assert(layout.is_mod_button(b) == (p >= kVanillaTabCount));
    }
    assert(layout.next_page(10, KILN_CHAR_EDITOR_MODE_CREATOR) == 11);
    assert(layout.next_page(11, KILN_CHAR_EDITOR_MODE_CREATOR) == kVanillaTabBody);
    assert(layout.next_page(kVanillaTabVoice, KILN_CHAR_EDITOR_MODE_CREATOR) == 12);
    assert(layout.next_page(12, KILN_CHAR_EDITOR_MODE_CREATOR) == kVanillaTabName);
    assert(layout.next_page(13, KILN_CHAR_EDITOR_MODE_CREATOR) == kVanillaTabName);  // past last -> Name in Creator
    assert(layout.icon_side() == TabBarLayout::identity(10, 14).icon_side());

    std::vector<TabBarEntryRaw> out;
    std::vector<std::string> labels;
    assert(Core::build_tab_bar(layout, slots, vanilla, 10, &out, &labels));
    assert(out.size() == 14);
    for (size_t b = 0; b < out.size(); ++b) assert(static_cast<size_t>(out[b].tab_index) == b);
    assert(std::string(out[0].label.ptr, out[0].label.len) == "Race");
    assert(std::string(out[1].label.ptr, out[1].label.len) == "Subrace");
    assert(std::string(out[2].label.ptr, out[2].label.len) == "Body");
    assert(std::string(out[11].label.ptr, out[11].label.len) == "Extras");
    assert(std::string(out[12].label.ptr, out[12].label.len) == "Name");
    assert(std::string(out[13].label.ptr, out[13].label.len) == "Tail");

    // get_tab_order(NONE) returns 0 when closed, active editor's order when open.
    KilnCharEditorTabOrderEntry entries[20]{};
    uint32_t total = 99;
    assert(core.get_tab_order(KILN_CHAR_EDITOR_MODE_NONE, entries, 20, &total) == KILN_OK && total == 0);
    core.on_creator_begin(0, nullptr, nullptr, "Hero");
    assert(core.take_opening_tab_pending(KILN_CHAR_EDITOR_MODE_CREATOR));
    assert(!core.take_opening_tab_pending(KILN_CHAR_EDITOR_MODE_CREATOR));
    assert(core.get_tab_order(KILN_CHAR_EDITOR_MODE_NONE, entries, 20, &total) == KILN_OK && total == 14);
    assert(entries[0].kind == KILN_CHAR_EDITOR_TAB_REF_MOD && std::string(entries[0].mod_id) == "My-Race-Mod" &&
           std::string(entries[0].tab_name) == "race" && entries[0].in_more == 0);
    assert(entries[2].kind == KILN_CHAR_EDITOR_TAB_REF_GAME && entries[2].game_tab == kVanillaTabBody);
    assert(entries[12].kind == KILN_CHAR_EDITOR_TAB_REF_GAME && entries[12].game_tab == kVanillaTabName);
}

void test_tab_order_partial_conflicts_cycles_unknown_and_barber() {
    auto game = [](uint32_t g) {
        KilnCharEditorTabRef r{};
        r.size = sizeof(r);
        r.kind = KILN_CHAR_EDITOR_TAB_REF_GAME;
        r.game_tab = g;
        return r;
    };
    auto mod_ref = [](const char* m, uint64_t id, const char* name) {
        KilnCharEditorTabRef r{};
        r.size = sizeof(r);
        r.kind = KILN_CHAR_EDITOR_TAB_REF_MOD;
        r.tab_id = id;
        r.mod_id = ks(m);
        r.tab_name = ks(name);
        return r;
    };

    // 1. Partial list preserves neighbours; cannot hide any tab.
    {
        Core core;
        KilnCharEditorTab cos{};
        cos.size = sizeof(cos);
        cos.tab_id = 1;
        cos.modes = KILN_CHAR_EDITOR_SHOW_BOTH;
        cos.title = ks("Cosmetics");
        cos.mod_id = ks("mod.cos");
        cos.tab_name = ks("cos");
        cos.place_kind = KILN_CHAR_EDITOR_PLACE_AFTER;
        cos.place_target = game(kVanillaTabHair);
        assert(core.set_tab(1, &cos) == KILN_OK);

        KilnCharEditorTabRef partial[4] = {game(kVanillaTabEye), game(kVanillaTabEyeBrow),
                                           game(kVanillaTabHair), game(kVanillaTabHairColor)};
        KilnCharEditorTabOrder ord{};
        ord.size = sizeof(ord);
        ord.modes = KILN_CHAR_EDITOR_SHOW_CREATOR;
        ord.order_id = 1;
        ord.mod_id = ks("mod.ord");
        ord.tabs = partial;
        ord.tab_count = 4;
        assert(core.set_tab_order(2, &ord) == KILN_OK);

        TabBarLayout l{};
        std::vector<SlotAssignment> slots;
        core.compute_bar_layout(KILN_CHAR_EDITOR_MODE_CREATOR, &slots, &l);
        // Body, Skin, Eyes, EyeBrows, Hair, Cosmetics(10), HairColor, Beard, BeardColor, Voice, Name.
        const uint64_t want[11] = {0, 1, 6, 7, 2, 10, 3, 4, 5, 8, 9};
        assert(l.count == 11);
        for (size_t i = 0; i < 11; ++i) assert(l.page_index(i) == want[i]);
    }

    // 2. Conflicts: later caller wins; removing later caller restores earlier order.
    {
        Core core;
        KilnCharEditorTabRef r1[2] = {game(kVanillaTabHair), game(kVanillaTabSkin)};
        KilnCharEditorTabOrder o1{sizeof(o1), KILN_CHAR_EDITOR_SHOW_BOTH, 1, ks("mod.a"), r1, 2, 0};
        KilnCharEditorTabRef r2[2] = {game(kVanillaTabSkin), game(kVanillaTabHair)};
        KilnCharEditorTabOrder o2{sizeof(o2), KILN_CHAR_EDITOR_SHOW_BOTH, 1, ks("mod.b"), r2, 2, 0};
        assert(core.set_tab_order(10, &o1) == KILN_OK);
        assert(core.set_tab_order(20, &o2) == KILN_OK);

        TabBarLayout l{};
        core.compute_bar_layout(KILN_CHAR_EDITOR_MODE_CREATOR, nullptr, &l);
        assert(l.button_index(kVanillaTabSkin) < l.button_index(kVanillaTabHair));

        // Revoking mod.b drops its wish; mod.a's Hair < Skin takes effect.
        core.mark_owner_revoked(20);
        core.compute_bar_layout(KILN_CHAR_EDITOR_MODE_CREATOR, nullptr, &l);
        assert(l.button_index(kVanillaTabHair) < l.button_index(kVanillaTabSkin));
    }

    // 3. Cycles in Place (2-cycle + self-cycle) and unknown targets: skipped, logged once with both names.
    {
        Core core;
        std::vector<std::string> logs;
        core.set_logger([&](std::string_view m) { logs.emplace_back(m); });

        KilnCharEditorTab a{};
        a.size = sizeof(a);
        a.tab_id = 1;
        a.order = 1;
        a.title = ks("Alpha");
        a.mod_id = ks("mod.a");
        a.tab_name = ks("alpha");
        a.place_kind = KILN_CHAR_EDITOR_PLACE_BEFORE;
        a.place_target = mod_ref("mod.b", 2, "beta");
        assert(core.set_tab(1, &a) == KILN_OK);

        KilnCharEditorTab b{};
        b.size = sizeof(b);
        b.tab_id = 2;
        b.order = 2;
        b.title = ks("Beta");
        b.mod_id = ks("mod.b");
        b.tab_name = ks("beta");
        b.place_kind = KILN_CHAR_EDITOR_PLACE_BEFORE;
        b.place_target = mod_ref("mod.a", 1, "alpha");
        assert(core.set_tab(2, &b) == KILN_OK);

        KilnCharEditorTab c{};
        c.size = sizeof(c);
        c.tab_id = 3;
        c.order = 3;
        c.title = ks("Gamma");
        c.mod_id = ks("mod.c");
        c.tab_name = ks("gamma");
        c.place_kind = KILN_CHAR_EDITOR_PLACE_AFTER;
        c.place_target = mod_ref("mod.missing", 99, "ghost");
        assert(core.set_tab(3, &c) == KILN_OK);

        // Indirect 3-mod cycle across SetTabOrder lists + unknown tab + duplicate.
        KilnCharEditorTabRef w1[4] = {game(kVanillaTabBody), game(kVanillaTabSkin),
                                      mod_ref("mod.absent", 7, "nope"), game(kVanillaTabBody)};
        KilnCharEditorTabRef w2[2] = {game(kVanillaTabSkin), game(kVanillaTabHair)};
        KilnCharEditorTabRef w3[2] = {game(kVanillaTabHair), game(kVanillaTabBody)};
        KilnCharEditorTabOrder o1{sizeof(o1), KILN_CHAR_EDITOR_SHOW_CREATOR, 1, ks("mod.o1"), w1, 4, 0};
        KilnCharEditorTabOrder o2{sizeof(o2), KILN_CHAR_EDITOR_SHOW_CREATOR, 1, ks("mod.o2"), w2, 2, 0};
        KilnCharEditorTabOrder o3{sizeof(o3), KILN_CHAR_EDITOR_SHOW_CREATOR, 1, ks("mod.o3"), w3, 2, 0};
        assert(core.set_tab_order(11, &o1) == KILN_OK);
        assert(core.set_tab_order(12, &o2) == KILN_OK);
        assert(core.set_tab_order(13, &o3) == KILN_OK);

        TabBarLayout l{};
        std::vector<SlotAssignment> slots;
        core.compute_bar_layout(KILN_CHAR_EDITOR_MODE_CREATOR, &slots, &l);
        assert(l.count == 13);
        // Newer two lists win: Skin < Hair < Body.
        assert(l.button_index(kVanillaTabSkin) < l.button_index(kVanillaTabHair));
        assert(l.button_index(kVanillaTabHair) < l.button_index(kVanillaTabBody));

        // Verify all 5 warnings appeared once with both names, and a second frame emits 0 new logs!
        const size_t first_count = logs.size();
        assert(first_count == 5);
        auto has_log = [&](std::string_view n1, std::string_view n2) {
            return std::any_of(logs.begin(), logs.end(), [&](const std::string& s) {
                return s.find(n1) != std::string::npos && s.find(n2) != std::string::npos;
            });
        };
        assert(has_log("mod.b/beta", "mod.a/alpha"));
        assert(has_log("mod.c/gamma", "mod.missing/ghost"));
        assert(has_log("mod.o1", "mod.absent/nope"));
        assert(has_log("mod.o1", "Body"));
        assert(has_log("Body", "Skin"));

        core.compute_bar_layout(KILN_CHAR_EDITOR_MODE_CREATOR, &slots, &l);
        assert(logs.size() == first_count);  // logged once only
    }

    // 4. Barber omits Name: wishes naming Name are ignored quietly (0 logs).
    {
        Core core;
        std::vector<std::string> logs;
        core.set_logger([&](std::string_view m) { logs.emplace_back(m); });

        KilnCharEditorTab t{};
        t.size = sizeof(t);
        t.tab_id = 1;
        t.modes = KILN_CHAR_EDITOR_SHOW_BOTH;
        t.title = ks("BeforeName");
        t.mod_id = ks("mod.bn");
        t.tab_name = ks("bn");
        t.place_kind = KILN_CHAR_EDITOR_PLACE_BEFORE;
        t.place_target = game(kVanillaTabName);
        assert(core.set_tab(1, &t) == KILN_OK);

        KilnCharEditorTabRef refs[3] = {game(kVanillaTabHair), game(kVanillaTabName), game(kVanillaTabBody)};
        KilnCharEditorTabOrder ord{sizeof(ord), KILN_CHAR_EDITOR_SHOW_BOTH, 1, ks("mod.ord"), refs, 3, 0};
        assert(core.set_tab_order(2, &ord) == KILN_OK);

        TabBarLayout barber{};
        std::vector<SlotAssignment> bslots;
        core.compute_bar_layout(KILN_CHAR_EDITOR_MODE_BARBER, &bslots, &barber);
        assert(logs.empty());  // completely quiet in Barber!
        assert(barber.vanilla == 9 && barber.count == 10 && bslots.size() == 1);
        assert(barber.button_index(kVanillaTabName) == barber.count);  // absent
        assert(barber.button_index(kVanillaTabHair) < barber.button_index(kVanillaTabBody));
        assert(barber.next_page(barber.page_index(9), KILN_CHAR_EDITOR_MODE_BARBER) == barber.page_index(0));

        KilnCharEditorTabOrderEntry entries[16]{};
        uint32_t total = 0;
        assert(core.get_tab_order(KILN_CHAR_EDITOR_MODE_BARBER, entries, 16, &total) == KILN_OK && total == 10);
        for (uint32_t i = 0; i < total; ++i)
            assert(!(entries[i].kind == KILN_CHAR_EDITOR_TAB_REF_GAME && entries[i].game_tab == kVanillaTabName));
    }
}

void test_tab_order_more_selection_kept_and_owner_lost() {
    auto game = [](uint32_t g) {
        KilnCharEditorTabRef r{};
        r.size = sizeof(r);
        r.kind = KILN_CHAR_EDITOR_TAB_REF_GAME;
        r.game_tab = g;
        return r;
    };
    auto mod_ref = [](const char* m, uint64_t id, const char* name) {
        KilnCharEditorTabRef r{};
        r.size = sizeof(r);
        r.kind = KILN_CHAR_EDITOR_TAB_REF_MOD;
        r.tab_id = id;
        r.mod_id = ks(m);
        r.tab_name = ks(name);
        return r;
    };

    // 1. More with 8 mod tabs: Race(tab 8) is First -> inline slot 10 at button 0; tabs 5..7 fold into More standing
    //    where its first tab stands; reordering More tabs moves More and reorders pills inside More.
    {
        Core core;
        for (int i = 1; i <= 8; ++i) {
            std::string title = "M" + std::to_string(i);
            std::string tname = "m" + std::to_string(i);
            KilnCharEditorTab t{};
            t.size = sizeof(t);
            t.tab_id = static_cast<uint64_t>(i);
            t.modes = KILN_CHAR_EDITOR_SHOW_BOTH;
            t.order = i * 10;
            t.title = ks(title.c_str());
            t.mod_id = ks("mod.many");
            t.tab_name = ks(tname.c_str());
            if (i == 8) t.place_kind = KILN_CHAR_EDITOR_PLACE_FIRST;
            if (i == 5) {
                t.place_kind = KILN_CHAR_EDITOR_PLACE_BEFORE;
                t.place_target = game(kVanillaTabName);
            }
            assert(core.set_tab(10, &t) == KILN_OK);
        }

        // Resolved: M8(inline 10), Body..Voice, M5(inline 11), Name, M1(12), M2(13), M3(14), More(15: M4, M6, M7).
        std::vector<SlotAssignment> slots;
        TabBarLayout layout{};
        core.compute_bar_layout(KILN_CHAR_EDITOR_MODE_CREATOR, &slots, &layout);
        assert(slots.size() == 6 && layout.count == 16);
        assert(layout.page_index(0) == 10 && slots[0].title == "M8");
        assert(layout.page_index(10) == 11 && slots[1].title == "M5");
        assert(layout.page_index(11) == kVanillaTabName);
        assert(slots[5].is_overflow_pager && slots[5].tab_id == 4);
        assert(layout.icon_side() == TabBarLayout::identity(10, 16).icon_side());

        // Order list puts M7 before M4 before M6, AND puts M7 before Voice -> More moves before Voice holding [M7, M4, M6]!
        KilnCharEditorTabRef refs[4] = {mod_ref("mod.many", 7, "m7"), game(kVanillaTabVoice),
                                        mod_ref("mod.many", 4, "m4"), mod_ref("mod.many", 6, "m6")};
        KilnCharEditorTabOrder ord{sizeof(ord), KILN_CHAR_EDITOR_SHOW_CREATOR, 1, ks("mod.ord"), refs, 4, 0};
        assert(core.set_tab_order(11, &ord) == KILN_OK);

        core.compute_bar_layout(KILN_CHAR_EDITOR_MODE_CREATOR, &slots, &layout);
        // First 5 mod tabs in resolved order are now M8(10), M7(11), M5(12), M1(13), M2(14); More(15) holds [M3, M4, M6].
        assert(slots[1].tab_id == 7 && layout.button_index(11) < layout.button_index(kVanillaTabVoice));
        assert(slots[5].is_overflow_pager && slots[5].tab_id == 3);

        // Verify get_tab_order marks More tabs with in_more == 1 at More's slot_index.
        KilnCharEditorTabOrderEntry entries[20]{};
        uint32_t total = 0;
        assert(core.get_tab_order(KILN_CHAR_EDITOR_MODE_CREATOR, entries, 20, &total) == KILN_OK && total == 18);
        int in_more_count = 0;
        for (uint32_t i = 0; i < total; ++i)
            if (entries[i].in_more) ++in_more_count;
        assert(in_more_count == 3);

        // Pager-only fallback: all 8 tabs inside one More slot standing at M8's position (button 0).
        core.use_pager_only();
        core.compute_bar_layout(KILN_CHAR_EDITOR_MODE_CREATOR, &slots, &layout);
        assert(slots.size() == 1 && slots[0].is_overflow_pager && layout.page_index(0) == 10 && slots[0].tab_id == 8);

        // Default-tab-order fallback (missing optional hook): mods' tabs return to the end in default order.
        core.use_default_tab_order_only();
        core.compute_bar_layout(KILN_CHAR_EDITOR_MODE_CREATOR, &slots, &layout);
        assert(slots.size() == 1 && layout.is_identity() && layout.page_index(0) == kVanillaTabBody &&
               layout.page_index(10) == 10 && slots[0].tab_id == 1);
    }

    // 2. Selection kept on live reorder (inline slot shift, inline -> More, inside More) AND owner lost -> Name/Body!
    {
        for (auto mode : {KILN_CHAR_EDITOR_MODE_CREATOR, KILN_CHAR_EDITOR_MODE_BARBER}) {
            Core core;
            KilnCharEditorTab a{};
            a.size = sizeof(a);
            a.tab_id = 10;
            a.modes = KILN_CHAR_EDITOR_SHOW_BOTH;
            a.order = 10;
            a.title = ks("A");
            a.mod_id = ks("mod.a");
            a.tab_name = ks("a");
            assert(core.set_tab(1, &a) == KILN_OK);

            // Open on A (slot 10).
            core.on_customization_page(mode, nullptr, {}, 10, 1);

            // Add B as First while open -> B takes slot 10, A shifts to slot 11!
            KilnCharEditorTab b{};
            b.size = sizeof(b);
            b.tab_id = 20;
            b.modes = KILN_CHAR_EDITOR_SHOW_BOTH;
            b.title = ks("B");
            b.mod_id = ks("mod.b");
            b.tab_name = ks("b");
            b.place_kind = KILN_CHAR_EDITOR_PLACE_FIRST;
            assert(core.set_tab(2, &b) == KILN_OK);

            std::vector<SlotAssignment> slots;
            TabBarLayout layout{};
            core.compute_bar_layout(mode, &slots, &layout);
            assert(slots[0].owner == 2 && slots[1].owner == 1);
            // Reconcile keeps A selected by moving page index from 10 -> 11!
            const uint64_t kept = core.reconcile_selected_tab(mode, 10, slots);
            assert(kept == 11);
            FakeUi ui;
            assert(core.render_slot(mode, 11, ui, &slots[1]) && ui.scroll_owner == 1 && ui.scroll_tab == 10);

            core.on_customization_page(mode, nullptr, {}, 11, 2, &slots);

            // Reorder so fallback (Name in Creator, Body in Barber) is NOT at its stock position, then revoke A's owner!
            KilnCharEditorTabRef move_fb[2] = {
                game(mode == KILN_CHAR_EDITOR_MODE_CREATOR ? kVanillaTabName : kVanillaTabHair),
                game(kVanillaTabBody)};
            KilnCharEditorTabOrder ord{sizeof(ord), KILN_CHAR_EDITOR_SHOW_BOTH, 1, ks("mod.b"), move_fb, 2, 0};
            assert(core.set_tab_order(2, &ord) == KILN_OK);
            core.mark_owner_revoked(1);

            core.compute_bar_layout(mode, &slots, &layout);
            const uint64_t after_loss = core.reconcile_selected_tab(mode, 11, slots);
            const uint32_t expected_fb = fallback_tab_index(mode);
            assert(after_loss == expected_fb);
            assert(layout.page_index(layout.button_index(expected_fb)) == expected_fb);
            // Fallback moved from its stock button position (Name moved before Body in Creator; Body moved after Hair in Barber).
            assert(layout.button_index(expected_fb) != expected_fb);
        }

        // Inline tab pushed into More at index 1 stays selected!
        Core core;
        for (int i = 1; i <= 6; ++i) {
            std::string title = "T" + std::to_string(i);
            KilnCharEditorTab t{};
            t.size = sizeof(t);
            t.tab_id = static_cast<uint64_t>(i);
            t.order = i * 10;
            t.title = ks(title.c_str());
            t.mod_id = ks("mod.s");
            t.tab_name = ks(title.c_str());
            assert(core.set_tab(7, &t) == KILN_OK);
        }
        // Select T6 (slot 15).
        core.on_customization_page(KILN_CHAR_EDITOR_MODE_CREATOR, nullptr, {}, 15, 1);
        // Add T0 with order 5 -> T1..T4 + T0 are slots 10..14; More(15) holds [T5, T6] (T6 is at overflow index 1!).
        KilnCharEditorTab t0{};
        t0.size = sizeof(t0);
        t0.tab_id = 99;
        t0.order = 5;
        t0.title = ks("T0");
        t0.mod_id = ks("mod.s");
        t0.tab_name = ks("T0");
        assert(core.set_tab(7, &t0) == KILN_OK);

        std::vector<SlotAssignment> slots;
        TabBarLayout layout{};
        core.compute_bar_layout(KILN_CHAR_EDITOR_MODE_CREATOR, &slots, &layout);
        const uint64_t kept = core.reconcile_selected_tab(KILN_CHAR_EDITOR_MODE_CREATOR, 15, slots);
        assert(kept == 15 && slots[5].is_overflow_pager && slots[5].tab_id == 6);
        FakeUi ui;
        assert(core.render_slot(KILN_CHAR_EDITOR_MODE_CREATOR, 15, ui, &slots[5]) && ui.scroll_tab == 6);
    }
}

KilnCharEditorTabRef game_ref(uint32_t page) {
    KilnCharEditorTabRef ref{};
    ref.size = sizeof(ref);
    ref.kind = KILN_CHAR_EDITOR_TAB_REF_GAME;
    ref.game_tab = page;
    return ref;
}

void test_navigation_and_reopening() {
    Core core;
    constexpr auto creator = KILN_CHAR_EDITOR_MODE_CREATOR;
    constexpr auto barber = KILN_CHAR_EDITOR_MODE_BARBER;
    // All 120 placements of five game tabs, including Name first and Voice last at the barber.
    uint32_t pages[]{0, 1, 2, 8, 9};
    do {
        KilnCharEditorTabRef refs[5];
        for (size_t i = 0; i < 5; ++i) refs[i] = game_ref(pages[i]);
        KilnCharEditorTabOrder order{sizeof(order), KILN_CHAR_EDITOR_SHOW_BOTH, 1, ks("pack"), refs, 5, 0};
        assert(core.set_tab_order(1, &order) == KILN_OK);
        for (auto mode : {creator, barber}) {
            TabBarLayout bar;
            core.compute_bar_layout(mode, nullptr, &bar);
            assert(bar.count == (mode == creator ? 10 : 9));
            size_t seen = 0;
            for (size_t b = 0; b < bar.count; ++b) {
                const auto p = bar.page_index(b);
                assert(p < bar.count && bar.button_index(p) == b);
                if (p <= 2 || p >= 8) {
                    if (mode == barber && pages[seen] == 9) ++seen;
                    assert(p == pages[seen++]);
                }
                // The bar can itself land on the previous page + 1. No second advance.
                assert(bar.after_page(p, p, mode, false) == p);
                if (p == kVanillaTabName) continue;  // Name finishes even in the first position
                const auto next = b + 1 < bar.count ? bar.page_index(b + 1)
                                  : mode == creator ? kVanillaTabName : bar.page_index(0);
                assert(bar.after_page(p, p + 1, mode, false) == next);
                assert(bar.after_page(p, p + 1, mode, true) == fallback_tab_index(mode));
            }
        }
    } while (std::next_permutation(std::begin(pages), std::end(pages)));

    TabBarLayout bar;
    core.compute_bar_layout(creator, nullptr, &bar);
    assert(bar.page_index(0) == kVanillaTabName);
    core.on_creator_begin(1, nullptr, nullptr, "One");
    assert(core.take_opening_tab_pending(creator));
    core.on_customization_page(creator, nullptr, {}, kVanillaTabName, 1);
    core.on_creator_cancel(1, nullptr, false);
    core.on_creator_begin(2, nullptr, nullptr, "Two");
    core.on_ui_frame_tick(1000);
    assert(core.current_mode() == creator && core.take_opening_tab_pending(creator));
    assert(!core.take_opening_tab_pending(creator));
}

void test_frame_identity() {
    for (auto mode : {KILN_CHAR_EDITOR_MODE_CREATOR, KILN_CHAR_EDITOR_MODE_BARBER}) {
        Core core;
        KilnCharEditorTab tab{};
        tab.size = sizeof(tab);
        tab.tab_id = 1;
        tab.title = ks("Race");
        tab.mod_id = ks("races");
        tab.camera = KILN_CHAR_EDITOR_CAM_EYES;
        assert(core.set_tab(1, &tab) == KILN_OK);
        tab.title = ks("Build");
        tab.mod_id = ks("build");
        tab.camera = KILN_CHAR_EDITOR_CAM_HEAD;
        tab.order = 2;
        assert(core.set_tab(2, &tab) == KILN_OK);
        auto frame = core.compute_slots(mode);
        assert(frame[0].owner == 1);
        // Place changes on another thread after the bar, before the grid.
        tab.place_kind = KILN_CHAR_EDITOR_PLACE_FIRST;
        std::thread change([&] { assert(core.set_tab(2, &tab) == KILN_OK); });
        change.join();
        FakeUi ui;
        assert(core.render_slot(mode, 10, ui, &frame[0]));
        assert(ui.scroll_owner == 1 && frame[0].camera == KILN_CHAR_EDITOR_CAM_EYES);
        assert(core.on_customization_page(mode, nullptr, {}, 10, 1, &frame) == 10);
        KilnCharEditorState state{};
        state.size = sizeof(state);
        core.fill_state(0, &state);
        assert(state.active_mod_tab_owner == 1);
        frame = core.compute_slots(mode);
        assert(core.reconcile_selected_tab(mode, 10, frame) == 11);
        // The same tab in a new slot is not another player selection.
        assert(core.on_customization_page(mode, nullptr, {}, 11, 2, &frame) == 11);
        KilnCharEditorEvent events[4]{};
        uint32_t count = 0;
        assert(core.poll_events(events, 4, &count) == KILN_OK && count == 2);
        assert(events[0].kind == KILN_CHAR_EDITOR_EV_OPENED && events[1].kind == KILN_CHAR_EDITOR_EV_TAB_CHANGED);
        core.fill_state(0, &state);
        assert(state.active_tab_index == 11 && state.active_mod_tab_owner == 1);
        // The selected tab goes away during the draw. Its old slot never gets a new owner in this frame.
        core.mark_owner_revoked(1);
        assert(core.on_customization_page(mode, nullptr, {}, 11, 3, &frame) == fallback_tab_index(mode));
        core.fill_state(0, &state);
        assert(state.active_mod_tab_owner == 0);
    }
}

void test_pill_identity() {
    Core core;
    constexpr auto creator = KILN_CHAR_EDITOR_MODE_CREATOR;
    constexpr auto barber = KILN_CHAR_EDITOR_MODE_BARBER;
    KilnCharEditorTab t{};
    t.size = sizeof(t);
    t.tab_id = 1;
    for (int i = 1; i <= 8; ++i) {
        t.order = i;
        t.camera = i == 8 ? KILN_CHAR_EDITOR_CAM_EYES : KILN_CHAR_EDITOR_CAM_HEAD;
        assert(core.set_tab(i, &t) == KILN_OK);
    }
    core.on_creator_begin(1, nullptr, nullptr, "Hero");
    auto frame = core.compute_slots(creator);
    assert(frame.back().owner == 6);
    // While the bar is up, move the last pill to an inline button and retire
    // the middle pill. The old third cell must still select owner 8.
    t.place_kind = KILN_CHAR_EDITOR_PLACE_FIRST;
    assert(core.set_tab(8, &t) == KILN_OK);
    core.mark_owner_revoked(7);
    FakeUi ui;
    ui.click_on_test_num = {2};  // only the two live pills test clicks
    assert(core.render_slot(creator, 15, ui, &frame.back()));
    assert(ui.grids.front().direct_children == 3 && ui.click_calls == 2);
    assert(frame.back().owner == 8 && frame.back().camera == KILN_CHAR_EDITOR_CAM_EYES);
    assert(core.on_customization_page(creator, nullptr, {}, 15, 1, &frame) == 15);
    frame = core.compute_slots(creator);
    assert(core.reconcile_selected_tab(creator, 15, frame) == 10 && frame.front().owner == 8);
    core.on_customization_page(creator, nullptr, {}, 10, 2, &frame);
    t.place_kind = KILN_CHAR_EDITOR_PLACE_NONE;
    assert(core.set_tab(8, &t) == KILN_OK);
    frame = core.compute_slots(creator);
    assert(core.reconcile_selected_tab(creator, 10, frame) == 15 && frame.back().owner == 8);
    assert(core.compute_slots(barber).back().owner == 6);
    core.mark_owner_revoked(8);
    assert(core.on_customization_page(creator, nullptr, {}, 15, 3, &frame) == kVanillaTabName);
}

void test_order_limits_and_ownership() {
    constexpr auto mode = KILN_CHAR_EDITOR_MODE_CREATOR;
    Core core;
    KilnCharEditorTab t{};
    t.size = sizeof(t);
    t.tab_id = 1;
    std::string id(KILN_CHAR_EDITOR_ID_CAP, 'a');
    t.tab_name = t.mod_id = ks(id.c_str());
    assert(core.set_tab(5, &t) == KILN_OK);
    id.back() = 'b';
    t.tab_id = 2;
    t.mod_id = ks(id.c_str());
    t.tab_name = {nullptr, 1};
    assert(core.set_tab(5, &t) == KILN_ERR_INVALID_ARGUMENT);
    t.tab_name = {};
    ++t.mod_id.len;
    assert(core.set_tab(5, &t) == KILN_ERR_INVALID_ARGUMENT);
    t.mod_id = ks("other");
    for (size_t i = 2; i <= KILN_CHAR_EDITOR_MAX_REGISTERED_TABS; ++i) {
        t.tab_id = i;
        assert(core.set_tab(5, &t) == KILN_OK);
    }
    assert(core.set_tab(5, &t) == KILN_OK);  // replacement at capacity
    ++t.tab_id;
    assert(core.set_tab(5, &t) == KILN_ERR_BUFFER_TOO_SMALL);
    KilnCharEditorTabOrderEntry entries[KILN_CHAR_EDITOR_MAX_ORDER_ENTRIES]{};
    uint32_t total = 0;
    assert(core.get_tab_order(mode, entries, 11, &total) == KILN_OK);
    assert(total == std::size(entries) && entries[11].size == 0);
    assert(entries[10].mod_id_len == 64 && entries[10].mod_id[63] == 'a');
    assert(entries[10].tab_name_len == 64 && entries[10].tab_name[63] == 'a');

    KilnCharEditorTabRef refs[]{game_ref(9), game_ref(0)};
    KilnCharEditorTabOrder order{sizeof(order), KILN_CHAR_EDITOR_SHOW_CREATOR, 1, ks("pack"), refs, UINT32_MAX, 0};
    assert(core.set_tab_order(6, &order) == KILN_ERR_INVALID_ARGUMENT);
    order.tab_count = 2;
    --refs[1].size;
    assert(core.set_tab_order(6, &order) == KILN_ERR_INVALID_ARGUMENT);
    ++refs[1].size;
    assert(core.set_tab_order(6, &order) == KILN_OK);
    refs[0] = game_ref(1);  // caller storage is no longer borrowed
    assert(core.get_tab_order(mode, entries, total, &total) == KILN_OK && entries[0].game_tab == 9);
    std::set<uint64_t> keys;
    for (const auto& entry : entries)
        if (entry.kind == KILN_CHAR_EDITOR_TAB_REF_MOD) keys.insert(entry.tab_id);
    assert(keys.size() == KILN_CHAR_EDITOR_MAX_REGISTERED_TABS);
    core.mark_owner_revoked(6);
    assert(core.get_tab_order(mode, entries, total, &total) == KILN_OK && entries[0].game_tab == 0);
    assert(core.set_tab_order(6, &order) == KILN_ERR_REVOKED);
}

// ---- Opening the barber screen: Core with a game that shows screens as the real one does ----
constexpr int64_t kInGame = 1, kChat = 43, kBarber = 46, kNoUi = 51;

struct FakeGame {
    static inline thread_local Core::Clock::time_point now{};
    Core core{[] { return now; }};
    int frame_ms = 40;
    int64_t hud = kInGame;
    bool in_play = true, readable = true, obeys = true;
    int64_t asked_for = 0;  // toggleHudScreen's queue: applied after the frame
    int asks = 0;
    uint64_t frame_no = 1000;
    std::vector<KilnCharEditorEvent> events;

    void frame() {
        now += std::chrono::milliseconds(frame_ms);
        ++frame_no;
        const uint8_t look[44]{1};
        if (in_play && hud == kBarber) core.on_barber_page(look, frame_no);
        if (core.open_waiting() && core.open_step({readable, in_play, in_play ? hud : 0, kInGame, kNoUi}, 1)) {
            ++asks;
            if (obeys) asked_for = kBarber;
        }
        core.on_ui_frame_tick(frame_no);
        if (asked_for) hud = asked_for, asked_for = 0;
        KilnCharEditorEvent evs[8]{};
        uint32_t n = 0;
        while (core.poll_events(evs, 8, &n) == KILN_OK && n) events.insert(events.end(), evs, evs + n);
    }
    void frames(int n) {
        while (n-- > 0) frame();
    }
    // The one result of request `id`; -1 while none came.
    int result(uint64_t id) const {
        int r = -1;
        for (const auto& e : events)
            if (e.kind == KILN_CHAR_EDITOR_EV_OPEN_RESULT && e.tab_id == id) {
                assert(r == -1);
                r = static_cast<int>(e.tab_index);
            }
        return r;
    }
    const KilnCharEditorEvent* last(uint32_t kind) const {
        const KilnCharEditorEvent* f = nullptr;
        for (const auto& e : events)
            if (e.kind == kind) f = &e;
        return f;
    }
};

uint64_t ask(FakeGame& g, KilnOwner owner) {
    uint64_t id = 0;
    assert(g.core.request_open(owner, &id, 1) == KILN_OK && id);
    return id;
}

void test_open_shows_and_names_the_opener() {
    FakeGame g;
    g.frames(3);
    assert(!g.core.open_waiting() && g.asks == 0);
    const KilnCharEditorHiddenTabs hide{sizeof(hide), KILN_CHAR_EDITOR_SHOW_BARBER, 1, 1u << kVanillaTabBody, 0};
    assert(g.core.set_hidden_tabs(7, &hide) == KILN_OK);
    const uint64_t id = ask(g, 9);
    g.frames(3);
    assert(g.asks == 1 && g.result(id) == KILN_CHAR_EDITOR_OPEN_SHOWN && !g.core.open_waiting());
    assert(g.events.size() == 2 && g.events[0].kind == KILN_CHAR_EDITOR_EV_OPENED);  // OPENED first, then the result
    assert(g.events[0].owner == 9 && g.events[0].tab_id == id);
    uint32_t mask = 0;
    assert(g.core.get_hidden_tabs(KILN_CHAR_EDITOR_MODE_NONE, &mask) == KILN_OK && mask == hide.tab_mask);
    TabBarLayout layout;
    g.core.compute_bar_layout(KILN_CHAR_EDITOR_MODE_BARBER, nullptr, &layout);
    assert(layout.page_index(0) == kVanillaTabSkin);
    // The player's Apply closes it: FINISHED names the opener too, and the next barber visit does not.
    const uint8_t look[44]{2};
    g.core.on_barber_apply(look);
    g.hud = kInGame;
    g.frames(5);
    const auto* fin = g.last(KILN_CHAR_EDITOR_EV_FINISHED);
    assert(fin && fin->applied == 1 && fin->owner == 9 && fin->tab_id == id);
    assert(g.core.get_hidden_tabs(KILN_CHAR_EDITOR_MODE_NONE, &mask) == KILN_OK && mask == 0);
    g.hud = kBarber;
    g.frames(2);
    const auto* own = g.last(KILN_CHAR_EDITOR_EV_OPENED);
    assert(own->owner == 0 && own->tab_id == 0);
    g.hud = kInGame;
    g.frames(5);
    const auto* left = g.last(KILN_CHAR_EDITOR_EV_CANCELLED);
    assert(left && left->owner == 0 && left->applied == 0);
}

void test_open_waits_for_the_plain_hud() {
    FakeGame g;
    g.hud = kChat;  // a chat command: the chat closes a moment later
    const uint64_t id = ask(g, 9);
    g.frames(4);
    assert(g.asks == 0 && g.result(id) == -1);
    g.hud = kInGame;
    g.frames(3);
    assert(g.asks == 1 && g.result(id) == KILN_CHAR_EDITOR_OPEN_SHOWN);
    // Asked again in the frame the player left it: never mistaken for the screen that just closed.
    g.hud = kInGame;
    const uint64_t again = ask(g, 8);
    g.frames(10);
    assert(g.asks == 2 && g.result(again) == KILN_CHAR_EDITOR_OPEN_SHOWN);
    assert(g.last(KILN_CHAR_EDITOR_EV_OPENED)->owner == 8 && g.last(KILN_CHAR_EDITOR_EV_CANCELLED)->owner == 9);
}

void test_open_refusals() {
    const auto refused = [](void (*set)(FakeGame&), int want, int asks) {
        FakeGame g;
        set(g);
        const uint64_t id = ask(g, 9);
        g.frames(static_cast<int>(KILN_CHAR_EDITOR_OPEN_FRAMES) * 2 + 3);
        assert(g.result(id) == want && g.asks == asks && !g.core.open_waiting());
        assert(!g.last(KILN_CHAR_EDITOR_EV_OPENED));
    };
    refused([](FakeGame& g) { g.in_play = false; }, KILN_CHAR_EDITOR_OPEN_NOT_IN_WORLD, 0);
    refused([](FakeGame& g) { g.hud = 9; }, KILN_CHAR_EDITOR_OPEN_OTHER_SCREEN, 0);
    refused([](FakeGame& g) { g.hud = kNoUi; }, KILN_CHAR_EDITOR_OPEN_HUD_HIDDEN, 0);
    refused([](FakeGame& g) { g.readable = false; }, KILN_CHAR_EDITOR_OPEN_UNAVAILABLE, 0);
    refused([](FakeGame& g) { g.obeys = false; }, KILN_CHAR_EDITOR_OPEN_NOT_SEEN, 1);

    // One request at a time; the second is answered at once and the first goes on.
    FakeGame g;
    const uint64_t first = ask(g, 9), second = ask(g, 8);
    g.frames(3);
    assert(g.result(second) == KILN_CHAR_EDITOR_OPEN_BUSY && g.result(first) == KILN_CHAR_EDITOR_OPEN_SHOWN);
    // The barber screen is up already.
    const uint64_t third = ask(g, 8);
    g.frames(static_cast<int>(KILN_CHAR_EDITOR_OPEN_FRAMES) + 2);
    assert(g.result(third) == KILN_CHAR_EDITOR_OPEN_OTHER_SCREEN && g.asks == 1);
}

void test_open_cancel_unload_and_world_end() {
    {   // taken back before the game was asked
        FakeGame g;
        g.hud = kChat;
        const uint64_t id = ask(g, 9);
        g.frame();
        assert(g.core.cancel_open(8, id) == KILN_ERR_NOT_FOUND);
        assert(g.core.cancel_open(9, id) == KILN_OK && !g.core.open_waiting());
        g.hud = kInGame;
        g.frames(40);
        assert(g.asks == 0 && g.result(id) == -1 && g.hud == kInGame);
    }
    {   // too late: the game was asked, the result comes
        FakeGame g;
        const uint64_t id = ask(g, 9);
        g.frame();
        assert(g.core.cancel_open(9, id) == KILN_ERR_NOT_FOUND);
        g.frames(2);
        assert(g.result(id) == KILN_CHAR_EDITOR_OPEN_SHOWN);
    }
    {   // the mod unloads: a waiting request goes, a shown screen stays the game's and still ends
        FakeGame g;
        g.hud = kChat;
        ask(g, 9);
        g.core.mark_owner_revoked(9);
        assert(!g.core.open_waiting());
        uint64_t id = 0;
        assert(g.core.request_open(9, &id, 1) == KILN_ERR_REVOKED);
        g.hud = kInGame;
        const uint64_t other = ask(g, 8);
        g.frames(3);
        g.core.mark_owner_revoked(8);
        g.frames(3);
        assert(g.result(other) == KILN_CHAR_EDITOR_OPEN_SHOWN && g.core.current_mode() == KILN_CHAR_EDITOR_MODE_BARBER);
        g.hud = kInGame;
        g.frames(5);
        assert(g.core.current_mode() == KILN_CHAR_EDITOR_MODE_NONE && g.last(KILN_CHAR_EDITOR_EV_CANCELLED));
    }
    {   // the world closes between the call and the screen, then while the screen shows
        FakeGame g;
        const uint64_t id = ask(g, 9);
        g.frame();
        g.in_play = false;
        g.frame();
        assert(g.result(id) == KILN_CHAR_EDITOR_OPEN_NOT_IN_WORLD && !g.core.open_waiting());
        g.in_play = true;
        g.hud = kInGame;
        const uint64_t next = ask(g, 9);
        g.frames(3);
        assert(g.result(next) == KILN_CHAR_EDITOR_OPEN_SHOWN);
        g.in_play = false;
        g.frames(5);
        assert(g.core.current_mode() == KILN_CHAR_EDITOR_MODE_NONE);
        assert(g.last(KILN_CHAR_EDITOR_EV_CANCELLED)->tab_id == next);
    }
    {   // a fault or a refused hook ends the waiting one
        FakeGame g;
        const uint64_t id = ask(g, 9);
        g.core.disable_open();
        uint64_t later = 0;
        assert(g.core.request_open(9, &later, 1) == KILN_ERR_UNAVAILABLE);
        g.frame();
        assert(g.result(id) == KILN_CHAR_EDITOR_OPEN_UNAVAILABLE && g.asks == 0);
    }
    uint64_t id = 0;
    Core core;
    assert(core.request_open(0, &id, 1) == KILN_ERR_INVALID_ARGUMENT && core.request_open(9, nullptr, 1) == KILN_ERR_INVALID_ARGUMENT);
}

void test_open_handoff() {
    FakeGame g;
    const uint64_t id = ask(g, 9);
    const OpenView view{true, true, kInGame, kInGame, kNoUi};
    assert(g.core.open_step(view, 1) == id);
    // Between handing the call to the UI and returning from the game, cancellation must already be too late.
    assert(g.core.cancel_open(9, id) == KILN_ERR_NOT_FOUND);
    g.core.mark_owner_revoked(9);
    assert(!g.core.open_step(view, 1));  // nested tap
    g.core.on_barber_page(nullptr, g.frame_no);  // even a synchronous page belongs to this request
    g.frame();
    assert(g.result(id) == KILN_CHAR_EDITOR_OPEN_SHOWN);
    assert(g.last(KILN_CHAR_EDITOR_EV_OPENED)->owner == 9);
}

void test_open_owner_retired_before_cancel() {
    FakeGame g;
    const auto id = ask(g, 9);
    g.core.mark_owner_revoked(9);
    assert(g.core.cancel_open(9, id) == KILN_ERR_NOT_FOUND);  // managed unload came second
    g.frame();
    assert(g.asks == 0 && g.result(id) == KILN_CHAR_EDITOR_OPEN_MOD_UNLOADED);
}

void test_open_event_pressure() {
    FakeGame g;
    const uint64_t id = ask(g, 9);
    std::vector<uint64_t> busy;
    for (size_t i = 0; i < kMaxEvents + 32; ++i) {
        uint64_t extra = 0;
        const auto rc = g.core.request_open(8, &extra, 1);
        if (rc == KILN_OK) busy.push_back(extra);
        else assert(rc == KILN_ERR_BUFFER_TOO_SMALL);
    }
    g.frame();
    for (auto extra : busy) assert(g.result(extra) == KILN_CHAR_EDITOR_OPEN_BUSY);
    g.core.on_barber_page(nullptr, g.frame_no);
    g.core.on_ui_frame_tick(g.frame_no + 5);
    // Right through the next visit, ordinary tab traffic must not displace the first result or its lifecycle.
    for (size_t i = 0; i < kMaxEvents + 32; ++i)
        g.core.on_customization_page(KILN_CHAR_EDITOR_MODE_BARBER, nullptr, "", 1 + i % 2, g.frame_no + 6);
    g.frame();
    assert(g.result(id) == KILN_CHAR_EDITOR_OPEN_SHOWN);
    assert(g.last(KILN_CHAR_EDITOR_EV_CANCELLED) && g.last(KILN_CHAR_EDITOR_EV_CANCELLED)->tab_id == id);
    assert(g.last(KILN_CHAR_EDITOR_EV_OPENED)->tab_id == 0);
}

void test_open_fast_frames() {
    FakeGame g;
    g.frame_ms = 4;  // 250 fps, both waits used to end after 124 ms
    g.hud = kChat;
    const uint64_t id = ask(g, 9);
    g.frames(249);
    assert(g.result(id) == -1 && g.asks == 0);
    g.hud = kInGame;
    g.obeys = false;
    g.frame();  // 1000 ms since the request, time for the second wait to start
    g.frames(249);
    assert(g.result(id) == -1 && g.asks == 1);
    g.frame();
    assert(g.result(id) == KILN_CHAR_EDITOR_OPEN_NOT_SEEN);
    // A visit after the answer is untagged. A new request waiting for this visit to end cannot claim it.
    g.hud = kBarber;
    const auto next = ask(g, 8);
    g.frame();
    assert(g.last(KILN_CHAR_EDITOR_EV_OPENED)->tab_id == 0 && g.result(next) == -1);
    g.frames(249);
    assert(g.result(next) == KILN_CHAR_EDITOR_OPEN_OTHER_SCREEN && g.asks == 1);
}

void test_open_slow_frames() {
    FakeGame g;
    g.frame_ms = 100;
    g.hud = kChat;
    const auto id = ask(g, 9);
    g.frames(29);
    assert(g.result(id) == -1);
    g.hud = kInGame;
    g.obeys = false;
    g.frame();
    g.frames(29);
    assert(g.result(id) == -1 && g.asks == 1);
    g.frame();
    assert(g.result(id) == KILN_CHAR_EDITOR_OPEN_NOT_SEEN);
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
            t.place_kind = i % 3 == 0 ? KILN_CHAR_EDITOR_PLACE_FIRST : KILN_CHAR_EDITOR_PLACE_LAST;
            core.set_tab(50, &t);
            KilnCharEditorTabRef refs[]{game_ref(8), game_ref(0)};
            KilnCharEditorTabOrder order{sizeof(order), KILN_CHAR_EDITOR_SHOW_CREATOR, 1, ks("pack"), refs, 2, 0};
            if (i % 2) core.set_tab_order(51, &order);
            else core.remove_tab_order(51, 0);
            KilnCharEditorHiddenTabs hide{sizeof(hide), KILN_CHAR_EDITOR_SHOW_BOTH, 1, 1u << kVanillaTabSkin, 0};
            if (i % 3) core.set_hidden_tabs(52, &hide);
            else core.remove_hidden_tabs(52, 0);

            KilnCharEditorPreview p{};
            p.size = sizeof(p);
            p.flags = KILN_CHAR_EDITOR_PREVIEW_SKIN_COLOR;
            p.skin_rgba = static_cast<uint32_t>(i);
            core.set_preview(50, KILN_CHAR_EDITOR_PREVIEW_LAYER_EDITOR, &p);
            if (i % 10 == 0) core.remove_tab(50, 1);
            uint64_t open_id = 0;
            core.request_open(50, &open_id, 1);
            if (i % 3 == 0) core.cancel_open(50, open_id);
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
            auto slots = core.compute_slots(KILN_CHAR_EDITOR_MODE_CREATOR);
            if (!slots.empty()) core.render_slot(KILN_CHAR_EDITOR_MODE_CREATOR, 10, ui, &slots[0]);
            KilnCharEditorTabOrderEntry entries[14]{};
            uint32_t total = 0;
            assert(core.get_tab_order(KILN_CHAR_EDITOR_MODE_CREATOR, entries, 14, &total) == KILN_OK);
            assert(total >= 9 && total <= 14);
            uint32_t hmask = 0;
            assert(core.get_hidden_tabs(KILN_CHAR_EDITOR_MODE_CREATOR, &hmask) == KILN_OK);
            assert((hmask & (1u << kVanillaTabName)) == 0);
            core.compose_preview_before(setup, out_s, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
            core.apply_preview_after(recs.data(), pl);
            if (core.open_waiting()) core.open_step({true, true, kInGame, kInGame, kNoUi}, 1);
            core.on_ui_frame_tick(1);
            KilnCharEditorEvent evs[8]{};
            uint32_t n = 0;
            core.poll_events(evs, 8, &n);
        }
    });
    writer.join();
    reader.join();
}

void test_selection_slots_tracking() {
    Core core;
    uint64_t gen = 99;
    uint32_t count = 99;
    uint16_t selected = 0;
    KilnCharEditorSlot out[8]{};
    assert(core.get_slots(&gen, &selected, out, 8, &count) == KILN_OK);
    assert(gen == 0 && selected == UINT16_MAX && count == 0);

    KilnCharEditorSlot rows[3]{};
    for (int i = 0; i < 3; ++i) {
        rows[i].size = sizeof(KilnCharEditorSlot);
        rows[i].slot = i == 2 ? 0x101 : i + 1;
        rows[i].state = 4;
        rows[i].has_guid = 1;
        rows[i].character_guid[0] = static_cast<uint8_t>(i + 1);
    }
    core.update_selection_slots(rows, 3, 1);
    assert(core.get_slots(&gen, &selected, out, 8, &count) == KILN_OK);
    assert(gen == 1 && selected == 1 && count == 3 && out[2].slot == 0x101);
    const auto first = out[0].display_id, cloud = out[2].display_id;
    assert(first && cloud && first != cloud);
    core.update_selection_slots(rows, 3, 1);
    assert(core.get_slots(&gen, &selected, out, 8, &count) == KILN_OK && gen == 1);

    rows[0].setup[8] = 50;
    core.update_selection_slots(rows, 3, UINT16_MAX);
    assert(core.get_slots(&gen, &selected, out, 8, &count) == KILN_OK);
    assert(gen == 2 && selected == UINT16_MAX && out[0].display_id == first && out[0].setup[8] == 50);

    // Same slot, same setup, new GUID. A pending managed decision must no longer match.
    rows[0].character_guid[0] = 42;
    core.update_selection_slots(rows, 3, 2);
    assert(core.get_slots(&gen, &selected, out, 8, &count) == KILN_OK);
    assert(gen == 3 && out[0].display_id != first && out[2].display_id == cloud);
    core.update_selection_slots(rows + 1, 2, 2);
    assert(core.get_slots(&gen, &selected, out, 8, &count) == KILN_OK);
    assert(gen == 4 && count == 2 && out[0].slot == 2 && out[1].display_id == cloud);

    // Capacity smaller than total returns KILN_ERR_BUFFER_TOO_SMALL and writes total count.
    assert(core.get_slots(&gen, &selected, out, 1, &count) == KILN_ERR_BUFFER_TOO_SMALL && count == 2);
}

void test_hidden_tabs_basic_name_refused_and_clean_game() {
    Core core;
    std::vector<std::string> logs;
    core.set_logger([&](std::string_view m) { logs.emplace_back(m); });

    TabBarEntryRaw vanilla[10]{};
    static const char* kNames[10] = {"Body", "Skin", "Hair", "HairColor", "Beard", "BeardColor", "Eyes", "EyeBrows", "Voice", "Name"};
    for (uint8_t i = 0; i < 10; ++i) {
        vanilla[i].tab_index = i;
        vanilla[i].icon[0] = static_cast<uint8_t>(0xa0 + i);
        vanilla[i].label = {kNames[i], std::strlen(kNames[i]), fnv1a64(kNames[i])};
    }

    // 1. Clean game (nothing hidden, no mod tabs): identity layout, build_tab_bar leaves vanilla untouched.
    uint32_t mask = 0xffffffffu;
    assert(core.get_hidden_tabs(KILN_CHAR_EDITOR_MODE_NONE, &mask) == KILN_OK && mask == 0);
    assert(core.get_hidden_tabs(KILN_CHAR_EDITOR_MODE_CREATOR, &mask) == KILN_OK && mask == 0);
    assert(core.get_hidden_tabs(KILN_CHAR_EDITOR_MODE_BARBER, &mask) == KILN_OK && mask == 0);
    {
        std::vector<SlotAssignment> slots;
        TabBarLayout layout{};
        core.compute_bar_layout(KILN_CHAR_EDITOR_MODE_CREATOR, &slots, &layout);
        assert(slots.empty() && layout.is_identity() && layout.hidden_mask == 0 && layout.count == 10);
        std::vector<TabBarEntryRaw> out;
        std::vector<std::string> labels;
        assert(!Core::build_tab_bar(layout, slots, vanilla, 10, &out, &labels));
    }

    // 2. Hiding nothing (tab_mask == 0): succeeds, leaves clean game untouched.
    KilnCharEditorHiddenTabs empty{sizeof(empty), KILN_CHAR_EDITOR_SHOW_BOTH, 1, 0u, 0};
    assert(core.set_hidden_tabs(1, &empty) == KILN_OK);
    {
        std::vector<SlotAssignment> slots;
        TabBarLayout layout{};
        core.compute_bar_layout(KILN_CHAR_EDITOR_MODE_CREATOR, &slots, &layout);
        assert(layout.is_identity() && layout.hidden_mask == 0);
    }

    // 3. Name (bit 9) and bits >= 10 are always refused; invalid args refused; tabs stay untouched.
    KilnCharEditorHiddenTabs bad{sizeof(bad), KILN_CHAR_EDITOR_SHOW_BOTH, 1, 1u << kVanillaTabName, 0};
    assert(core.set_hidden_tabs(1, &bad) == KILN_ERR_INVALID_ARGUMENT);
    bad.tab_mask = (1u << kVanillaTabBody) | (1u << kVanillaTabName);
    assert(core.set_hidden_tabs(1, &bad) == KILN_ERR_INVALID_ARGUMENT);
    bad.modes = KILN_CHAR_EDITOR_SHOW_BARBER;
    assert(core.set_hidden_tabs(1, &bad) == KILN_ERR_INVALID_ARGUMENT);
    bad.tab_mask = 1u << 10;
    assert(core.set_hidden_tabs(1, &bad) == KILN_ERR_INVALID_ARGUMENT);
    bad.tab_mask = 1u << kVanillaTabBody;
    bad.modes = 0;
    assert(core.set_hidden_tabs(1, &bad) == KILN_ERR_INVALID_ARGUMENT);
    bad.modes = 4;
    assert(core.set_hidden_tabs(1, &bad) == KILN_ERR_INVALID_ARGUMENT);
    bad.modes = KILN_CHAR_EDITOR_SHOW_BOTH;
    bad.hide_id = 0;
    assert(core.set_hidden_tabs(1, &bad) == KILN_ERR_INVALID_ARGUMENT);
    bad.hide_id = 1;
    bad.size = sizeof(bad) - 1;
    assert(core.set_hidden_tabs(1, &bad) == KILN_ERR_INVALID_ARGUMENT);
    bad.size = sizeof(bad);
    assert(core.set_hidden_tabs(0, &bad) == KILN_ERR_INVALID_ARGUMENT);
    assert(core.set_hidden_tabs(1, nullptr) == KILN_ERR_INVALID_ARGUMENT);
    assert(core.remove_hidden_tabs(0, 1) == KILN_ERR_INVALID_ARGUMENT);
    assert(core.get_hidden_tabs(KILN_CHAR_EDITOR_MODE_CREATOR, nullptr) == KILN_ERR_INVALID_ARGUMENT);
    assert(core.get_hidden_tabs(99, &mask) == KILN_ERR_INVALID_ARGUMENT);
    assert(core.get_hidden_tabs(KILN_CHAR_EDITOR_MODE_CREATOR, &mask) == KILN_OK && mask == 0);

    // 4. Hide Body and Voice in Creator only: Creator hides them, Barber stays untouched.
    KilnCharEditorHiddenTabs hide{sizeof(hide), KILN_CHAR_EDITOR_SHOW_CREATOR, 1,
                                  (1u << kVanillaTabBody) | (1u << kVanillaTabVoice), 0};
    assert(core.set_hidden_tabs(10, &hide) == KILN_OK);
    assert(core.get_hidden_tabs(KILN_CHAR_EDITOR_MODE_CREATOR, &mask) == KILN_OK && mask == hide.tab_mask);
    assert(core.get_hidden_tabs(KILN_CHAR_EDITOR_MODE_BARBER, &mask) == KILN_OK && mask == 0);
    assert(core.get_hidden_tabs(KILN_CHAR_EDITOR_MODE_NONE, &mask) == KILN_OK && mask == 0);

    std::vector<SlotAssignment> slots;
    TabBarLayout creator{};
    core.compute_bar_layout(KILN_CHAR_EDITOR_MODE_CREATOR, &slots, &creator);
    assert(slots.empty() && !creator.is_identity() && creator.vanilla == 10 && creator.visible_vanilla() == 8 &&
           creator.count == 8 && creator.icon_side() == 50.0f);
    assert(creator.button_index(kVanillaTabBody) == creator.count);
    assert(creator.button_index(kVanillaTabVoice) == creator.count);
    const uint64_t want_creator[8] = {1, 2, 3, 4, 5, 6, 7, 9};
    for (size_t b = 0; b < 8; ++b) {
        assert(creator.page_index(b) == want_creator[b]);
        assert(creator.button_index(want_creator[b]) == b);
    }
    std::vector<TabBarEntryRaw> out;
    std::vector<std::string> labels;
    assert(Core::build_tab_bar(creator, slots, vanilla, 10, &out, &labels));
    assert(out.size() == 8);
    for (size_t b = 0; b < 8; ++b) {
        assert(out[b].tab_index == b);
        assert(out[b].icon[0] == static_cast<uint8_t>(0xa0 + want_creator[b]));
    }
    KilnCharEditorTabOrderEntry entries[16]{};
    uint32_t total = 0;
    assert(core.get_tab_order(KILN_CHAR_EDITOR_MODE_CREATOR, entries, 16, &total) == KILN_OK && total == 8);
    for (uint32_t i = 0; i < total; ++i) assert(entries[i].game_tab == want_creator[i]);

    TabBarLayout barber{};
    core.compute_bar_layout(KILN_CHAR_EDITOR_MODE_BARBER, &slots, &barber);
    assert(barber.is_identity() && barber.count == 9);
    assert(!Core::build_tab_bar(barber, slots, vanilla, 9, &out, &labels));

    // 5. Hiding ONLY the trailing tab (Voice=8) in Barber with 0 mod tabs still builds a shortened bar.
    KilnCharEditorHiddenTabs hide_voice{sizeof(hide_voice), KILN_CHAR_EDITOR_SHOW_BARBER, 2, 1u << kVanillaTabVoice, 0};
    assert(core.set_hidden_tabs(10, &hide_voice) == KILN_OK);
    core.compute_bar_layout(KILN_CHAR_EDITOR_MODE_BARBER, &slots, &barber);
    assert(!barber.is_identity() && barber.vanilla == 9 && barber.visible_vanilla() == 8 && barber.count == 8);
    assert(Core::build_tab_bar(barber, slots, vanilla, 9, &out, &labels) && out.size() == 8);
    assert(barber.next_page(kVanillaTabEyeBrow, KILN_CHAR_EDITOR_MODE_BARBER) == kVanillaTabBody);

    // 6. Replacement mod tab placed Before(Body) with Body's icon lands in button 0 when Body is hidden, with 0 logs;
    //    SetTabOrder naming a hidden tab preserves relative order across it with 0 logs.
    KilnCharEditorTab face{};
    face.size = sizeof(face);
    face.tab_id = 50;
    face.modes = KILN_CHAR_EDITOR_SHOW_CREATOR;
    face.title = ks("Face");
    face.icon = KILN_CHAR_EDITOR_ICON_BODY;
    face.mod_id = ks("mod.face");
    face.tab_name = ks("face");
    face.place_kind = KILN_CHAR_EDITOR_PLACE_BEFORE;
    face.place_target = game_ref(kVanillaTabBody);
    assert(core.set_tab(10, &face) == KILN_OK);

    KilnCharEditorTabRef ord_refs[3] = {game_ref(kVanillaTabEye), game_ref(kVanillaTabVoice), game_ref(kVanillaTabSkin)};
    KilnCharEditorTabOrder ord{sizeof(ord), KILN_CHAR_EDITOR_SHOW_CREATOR, 1, ks("mod.face"), ord_refs, 3, 0};
    assert(core.set_tab_order(10, &ord) == KILN_OK);

    core.compute_bar_layout(KILN_CHAR_EDITOR_MODE_CREATOR, &slots, &creator);
    assert(logs.empty());
    assert(slots.size() == 1 && creator.count == 9);
    assert(creator.page_index(0) == 10 && slots[0].title == "Face");
    assert(creator.button_index(kVanillaTabEye) < creator.button_index(kVanillaTabSkin));
    assert(Core::build_tab_bar(creator, slots, vanilla, 10, &out, &labels));
    assert(out[0].icon[0] == 0xa0);  // reused Body's icon even though Body is hidden
}

void test_hidden_tabs_two_mods_unload_reload_and_limits() {
    Core core;
    KilnCharEditorHiddenTabs h1{sizeof(h1), KILN_CHAR_EDITOR_SHOW_BOTH, 1,
                                (1u << kVanillaTabBody) | (1u << kVanillaTabSkin), 0};
    KilnCharEditorHiddenTabs h2{sizeof(h2), KILN_CHAR_EDITOR_SHOW_BOTH, 1,
                                (1u << kVanillaTabSkin) | (1u << kVanillaTabHair), 0};
    assert(core.set_hidden_tabs(10, &h1) == KILN_OK);
    assert(core.set_hidden_tabs(20, &h2) == KILN_OK);

    uint32_t mask = 0;
    assert(core.get_hidden_tabs(KILN_CHAR_EDITOR_MODE_CREATOR, &mask) == KILN_OK);
    assert(mask == ((1u << kVanillaTabBody) | (1u << kVanillaTabSkin) | (1u << kVanillaTabHair)));

    // Unloading mod 10 brings Body back at once while Skin & Hair stay hidden (mod 20 still hides them).
    core.mark_owner_revoked(10);
    assert(core.get_hidden_tabs(KILN_CHAR_EDITOR_MODE_CREATOR, &mask) == KILN_OK);
    assert(mask == ((1u << kVanillaTabSkin) | (1u << kVanillaTabHair)));
    assert(core.set_hidden_tabs(10, &h1) == KILN_ERR_REVOKED);

    // Reload: fresh owner 11 hides Body again; disposing old owner 10's handle leaves owner 11 intact.
    KilnCharEditorHiddenTabs h1_reloaded{sizeof(h1_reloaded), KILN_CHAR_EDITOR_SHOW_BOTH, 1, 1u << kVanillaTabBody, 0};
    assert(core.set_hidden_tabs(11, &h1_reloaded) == KILN_OK);
    assert(core.remove_hidden_tabs(10, 1) == KILN_ERR_NOT_FOUND);
    assert(core.get_hidden_tabs(KILN_CHAR_EDITOR_MODE_CREATOR, &mask) == KILN_OK);
    assert(mask == ((1u << kVanillaTabBody) | (1u << kVanillaTabSkin) | (1u << kVanillaTabHair)));

    // Unloading mod 20 brings Skin & Hair back; clear_owner(11) brings Body back -> clean identity.
    core.mark_owner_revoked(20);
    assert(core.get_hidden_tabs(KILN_CHAR_EDITOR_MODE_CREATOR, &mask) == KILN_OK && mask == (1u << kVanillaTabBody));
    assert(core.clear_owner(11) == KILN_OK);
    assert(core.get_hidden_tabs(KILN_CHAR_EDITOR_MODE_CREATOR, &mask) == KILN_OK && mask == 0);

    // remove_hidden_tabs(owner, 0) clears only hidden tabs, leaving tabs and orders intact.
    KilnCharEditorTab t{};
    t.size = sizeof(t);
    t.tab_id = 1;
    t.title = ks("Keep");
    assert(core.set_tab(30, &t) == KILN_OK);
    KilnCharEditorTabRef refs[2] = {game_ref(kVanillaTabHair), game_ref(kVanillaTabSkin)};
    KilnCharEditorTabOrder ord{sizeof(ord), KILN_CHAR_EDITOR_SHOW_CREATOR, 1, ks("mod.k"), refs, 2, 0};
    assert(core.set_tab_order(30, &ord) == KILN_OK);
    KilnCharEditorHiddenTabs h3{sizeof(h3), KILN_CHAR_EDITOR_SHOW_BOTH, 1, 1u << kVanillaTabBeard, 0};
    KilnCharEditorHiddenTabs h4{sizeof(h4), KILN_CHAR_EDITOR_SHOW_BOTH, 2, 1u << kVanillaTabEye, 0};
    assert(core.set_hidden_tabs(30, &h3) == KILN_OK && core.set_hidden_tabs(30, &h4) == KILN_OK);
    assert(core.remove_hidden_tabs(30, 0) == KILN_OK);
    assert(core.get_hidden_tabs(KILN_CHAR_EDITOR_MODE_CREATOR, &mask) == KILN_OK && mask == 0);
    std::vector<SlotAssignment> slots;
    TabBarLayout l{};
    core.compute_bar_layout(KILN_CHAR_EDITOR_MODE_CREATOR, &slots, &l);
    assert(slots.size() == 1 && l.button_index(kVanillaTabHair) < l.button_index(kVanillaTabSkin));

    // Capacity limit (256): replacing at capacity succeeds, 257th returns BUFFER_TOO_SMALL, setting mask=0 frees a slot.
    Core cap_core;
    KilnCharEditorHiddenTabs row{sizeof(row), KILN_CHAR_EDITOR_SHOW_CREATOR, 1, 1u << kVanillaTabSkin, 0};
    for (uint64_t i = 1; i <= KILN_CHAR_EDITOR_MAX_HIDES; ++i) {
        row.hide_id = i;
        assert(cap_core.set_hidden_tabs(1, &row) == KILN_OK);
    }
    assert(cap_core.set_hidden_tabs(1, &row) == KILN_OK);  // replace existing at capacity
    row.hide_id = KILN_CHAR_EDITOR_MAX_HIDES + 1;
    assert(cap_core.set_hidden_tabs(1, &row) == KILN_ERR_BUFFER_TOO_SMALL);
    row.hide_id = 1;
    row.tab_mask = 0;
    assert(cap_core.set_hidden_tabs(1, &row) == KILN_OK);
    row.hide_id = KILN_CHAR_EDITOR_MAX_HIDES + 1;
    row.tab_mask = 1u << kVanillaTabSkin;
    assert(cap_core.set_hidden_tabs(1, &row) == KILN_OK);
}

void test_hidden_tabs_opening_live_hide_next_barber_all_and_draft_kept() {
    constexpr auto creator = KILN_CHAR_EDITOR_MODE_CREATOR;
    constexpr auto barber = KILN_CHAR_EDITOR_MODE_BARBER;

    // 1. Live hide of currently open tab moves to first visible tab; non-hidden open tab stays selected;
    //    choices already made in draft stay intact; Next skips hidden tabs cleanly.
    {
        Core core;
        uint8_t setup[KILN_CHAR_EDITOR_SETUP_BYTES]{};
        for (uint8_t i = 0; i < KILN_CHAR_EDITOR_SETUP_BYTES; ++i) setup[i] = static_cast<uint8_t>(i + 7);
        core.on_creator_begin(1, nullptr, setup, "Hero");
        assert(core.take_opening_tab_pending(creator));

        // Player visits Hair(2), then a mod hides Skin(1), Hair(2), Beard(4), Voice(8) while Creator is open.
        assert(core.on_customization_page(creator, setup, "Hero", kVanillaTabHair, 1) == kVanillaTabHair);
        KilnCharEditorHiddenTabs hide{sizeof(hide), KILN_CHAR_EDITOR_SHOW_CREATOR, 1,
                                      (1u << kVanillaTabSkin) | (1u << kVanillaTabHair) | (1u << kVanillaTabBeard) |
                                          (1u << kVanillaTabVoice),
                                      0};
        assert(core.set_hidden_tabs(5, &hide) == KILN_OK);

        uint32_t mask = 0;
        assert(core.get_hidden_tabs(KILN_CHAR_EDITOR_MODE_NONE, &mask) == KILN_OK && mask == hide.tab_mask);

        std::vector<SlotAssignment> slots;
        TabBarLayout l{};
        core.compute_bar_layout(creator, &slots, &l);
        // Open tab Hair(2) is now hidden -> reconcile moves to first visible tab Body(0)!
        assert(core.reconcile_selected_tab(creator, kVanillaTabHair, slots, &l) == kVanillaTabBody);
        // Open tab HairColor(3) is still visible -> stays on HairColor(3) even though its button shifted!
        assert(core.reconcile_selected_tab(creator, kVanillaTabHairColor, slots, &l) == kVanillaTabHairColor);

        // Walk Next from Body(0) all the way to Name(9): skips every hidden tab!
        const uint64_t expected_steps[6] = {kVanillaTabBody, kVanillaTabHairColor, kVanillaTabBeardColor,
                                            kVanillaTabEye,  kVanillaTabEyeBrow,   kVanillaTabName};
        uint64_t cur = l.page_index(0);
        for (size_t i = 0; i < 6; ++i) {
            assert(cur == expected_steps[i]);
            if (cur != kVanillaTabName) cur = l.after_page(cur, cur + 1, creator, false);
        }

        // Draft choices on hidden tabs stay untouched through state and creator finish!
        KilnCharEditorState st{};
        st.size = sizeof(st);
        core.fill_state(KILN_CHAR_EDITOR_AVAIL_NATIVE_TABS, &st);
        assert(std::memcmp(st.draft_setup, setup, sizeof(setup)) == 0);
        core.on_creator_finish(1, nullptr, false, nullptr, false, "Hero");
        KilnCharEditorEvent evs[8]{};
        uint32_t n = 0;
        assert(core.poll_events(evs, 8, &n) == KILN_OK && n >= 1);
        assert(evs[n - 1].kind == KILN_CHAR_EDITOR_EV_FINISHED &&
               std::memcmp(evs[n - 1].setup, setup, sizeof(setup)) == 0);
    }

    // 2. Creator with ALL 9 non-Name tabs hidden: Name is the sole tab (with 0 mod tabs), or [Mod, Name] with a mod tab.
    {
        Core core;
        KilnCharEditorHiddenTabs hide_all{sizeof(hide_all), KILN_CHAR_EDITOR_SHOW_BOTH, 1,
                                          KILN_CHAR_EDITOR_HIDEABLE_GAME_TABS, 0};
        assert(core.set_hidden_tabs(1, &hide_all) == KILN_OK);

        std::vector<SlotAssignment> slots;
        TabBarLayout l{};
        core.compute_bar_layout(creator, &slots, &l);
        assert(slots.empty() && l.count == 1 && l.page_index(0) == kVanillaTabName && l.button_index(kVanillaTabName) == 0);
        assert(core.reconcile_selected_tab(creator, kVanillaTabBody, slots, &l) == kVanillaTabName);

        // Barber with all 9 game tabs hidden and 0 mod tabs: keeps Body visible so Barber never has 0 tabs!
        std::vector<std::string> logs;
        core.set_logger([&](std::string_view m) { logs.emplace_back(m); });
        core.compute_bar_layout(barber, &slots, &l);
        assert(slots.empty() && l.count == 1 && l.page_index(0) == kVanillaTabBody);
        assert(l.hidden_mask == (KILN_CHAR_EDITOR_HIDEABLE_GAME_TABS & ~(1u << kVanillaTabBody)));
        assert(logs.size() == 1);
        uint32_t bmask = 0;
        assert(core.get_hidden_tabs(barber, &bmask) == KILN_OK && bmask == l.hidden_mask);

        // Add a Barber mod tab -> NOW all 9 game tabs hide and the mod tab is the sole tab in Barber!
        KilnCharEditorTab custom{};
        custom.size = sizeof(custom);
        custom.tab_id = 77;
        custom.modes = KILN_CHAR_EDITOR_SHOW_BOTH;
        custom.title = ks("AllInOne");
        assert(core.set_tab(2, &custom) == KILN_OK);
        core.compute_bar_layout(barber, &slots, &l);
        assert(slots.size() == 1 && l.count == 1 && l.page_index(0) == 10);
        assert(l.hidden_mask == KILN_CHAR_EDITOR_HIDEABLE_GAME_TABS);
        assert(l.after_page(10, 11, barber, false) == 10);  // Next wraps back to sole tab
        assert(core.reconcile_selected_tab(barber, kVanillaTabBody, slots, &l) == 10);

        // Creator with default placement puts mod tab after Name: [Name(9), AllInOne(10)].
        core.compute_bar_layout(creator, &slots, &l);
        assert(slots.size() == 1 && l.count == 2 && l.page_index(0) == kVanillaTabName && l.page_index(1) == 10);
        // With Place = First, Creator shows [AllInOne(10), Name(9)], and Next steps 10 -> Name(9).
        custom.place_kind = KILN_CHAR_EDITOR_PLACE_FIRST;
        assert(core.set_tab(2, &custom) == KILN_OK);
        core.compute_bar_layout(creator, &slots, &l);
        assert(slots.size() == 1 && l.count == 2 && l.page_index(0) == 10 && l.page_index(1) == kVanillaTabName);
        assert(l.after_page(10, 11, creator, false) == kVanillaTabName);
    }

    // 3. Barber with Body hidden + mod tab lost -> fallback moves to Skin (first visible tab), never hidden Body!
    {
        Core core;
        KilnCharEditorHiddenTabs hide_body{sizeof(hide_body), KILN_CHAR_EDITOR_SHOW_BARBER, 1, 1u << kVanillaTabBody, 0};
        assert(core.set_hidden_tabs(1, &hide_body) == KILN_OK);
        KilnCharEditorTab custom{};
        custom.size = sizeof(custom);
        custom.tab_id = 1;
        custom.modes = KILN_CHAR_EDITOR_SHOW_BARBER;
        custom.title = ks("Custom");
        custom.place_kind = KILN_CHAR_EDITOR_PLACE_FIRST;
        assert(core.set_tab(2, &custom) == KILN_OK);

        core.on_barber_page(nullptr, 1);
        auto slots = core.compute_slots(barber);
        assert(core.on_customization_page(barber, nullptr, {}, 10, 1, &slots) == 10);

        // Mod 2 unloads while player is on slot 10, while Mod 1 still hides Body!
        core.mark_owner_revoked(2);
        TabBarLayout l{};
        core.compute_bar_layout(barber, &slots, &l);
        assert(slots.empty() && l.count == 8 && l.page_index(0) == kVanillaTabSkin);
        assert(core.reconcile_selected_tab(barber, 10, slots, &l) == kVanillaTabSkin);
        assert(l.after_page(10, 10, barber, true) == kVanillaTabSkin);
        assert(core.on_customization_page(barber, nullptr, {}, 10, 2) == kVanillaTabSkin);
    }

    // 4. More overflow (8 mod tabs) + 3 hidden game tabs + default_order_only fallback.
    {
        Core core;
        for (int i = 1; i <= 8; ++i) {
            KilnCharEditorTab t{};
            t.size = sizeof(t);
            t.tab_id = static_cast<uint64_t>(i);
            t.order = i;
            t.title = ks("M");
            assert(core.set_tab(3, &t) == KILN_OK);
        }
        KilnCharEditorHiddenTabs hide3{sizeof(hide3), KILN_CHAR_EDITOR_SHOW_CREATOR, 1,
                                       (1u << kVanillaTabBody) | (1u << kVanillaTabSkin) | (1u << kVanillaTabHair), 0};
        assert(core.set_hidden_tabs(4, &hide3) == KILN_OK);

        std::vector<SlotAssignment> slots;
        TabBarLayout l{};
        core.compute_bar_layout(creator, &slots, &l);
        assert(slots.size() == 6 && l.visible_vanilla() == 7 && l.count == 13);
        assert(l.icon_side() == static_cast<float>(10 * 60 / 13 - 10));
        KilnCharEditorTabOrderEntry entries[20]{};
        uint32_t total = 0;
        assert(core.get_tab_order(creator, entries, 20, &total) == KILN_OK && total == 15);

        core.use_default_tab_order_only();
        assert(core.set_hidden_tabs(5, &hide3) == KILN_ERR_UNAVAILABLE);
        hide3.tab_mask = 0;
        assert(core.set_hidden_tabs(4, &hide3) == KILN_OK);
        assert(core.remove_hidden_tabs(4, hide3.hide_id) == KILN_ERR_NOT_FOUND);
        uint32_t mask = 99;
        assert(core.get_hidden_tabs(creator, &mask) == KILN_OK && mask == 0);
        core.compute_bar_layout(creator, &slots, &l);
        assert(l.visible_vanilla() == 10 && l.count == 16);
    }
}

void test_hidden_tabs_navigation_in_an_existing_order() {
    constexpr auto creator = KILN_CHAR_EDITOR_MODE_CREATOR;
    constexpr auto barber = KILN_CHAR_EDITOR_MODE_BARBER;
    TabBarEntryRaw vanilla[10]{};
    for (uint8_t i = 0; i < 10; ++i) vanilla[i].tab_index = i;
    for (bool with_mod : {false, true}) {
        Core core;
        if (with_mod) {
            KilnCharEditorTab tab{};
            tab.size = sizeof(tab);
            tab.tab_id = 1;
            tab.title = ks("Style");
            tab.place_kind = KILN_CHAR_EDITOR_PLACE_AFTER;
            tab.place_target = game_ref(kVanillaTabHair);
            assert(core.set_tab(1, &tab) == KILN_OK);
        }
        KilnCharEditorTabRef refs[] = {game_ref(8), game_ref(2), game_ref(9), game_ref(1), game_ref(0)};
        KilnCharEditorTabOrder order{sizeof(order), KILN_CHAR_EDITOR_SHOW_BOTH, 1, ks("pack"), refs, 5, 0};
        assert(core.set_tab_order(2, &order) == KILN_OK);
        for (auto mode : {creator, barber}) {
            TabBarLayout original;
            core.compute_bar_layout(mode, nullptr, &original);
            for (uint32_t mask = 0; mask <= KILN_CHAR_EDITOR_HIDEABLE_GAME_TABS; ++mask) {
                KilnCharEditorHiddenTabs hide{sizeof(hide), KILN_CHAR_EDITOR_SHOW_BOTH, 1, mask, 0};
                assert(core.set_hidden_tabs(3, &hide) == KILN_OK);
                std::vector<uint64_t> expected;
                for (size_t i = 0; i < original.count; ++i) {
                    const auto page = original.page_index(i);
                    if (!(mask & (1u << page))) expected.push_back(page);
                }
                if (expected.empty()) expected.push_back(kVanillaTabBody);

                std::vector<SlotAssignment> slots;
                TabBarLayout bar;
                core.compute_bar_layout(mode, &slots, &bar);
                std::vector<TabBarEntryRaw> buttons;
                std::vector<std::string> labels;
                assert(Core::build_tab_bar(bar, slots, vanilla, original.vanilla, &buttons, &labels));
                assert(buttons.size() == expected.size() && bar.count == expected.size());
                for (size_t i = 0; i < expected.size(); ++i) {
                    const auto page = expected[i];
                    // The original bar handles a click and directional steps in button space.
                    assert(buttons[i].tab_index == i && bar.button_index(page) == i);
                    assert(bar.page_index(buttons[i].tab_index) == page);
                    assert(bar.after_page(page, page, mode, false) == page);
                    if (page == kVanillaTabName) continue;
                    // Only Next increments the record after the bar returns.
                    const auto next = i + 1 < expected.size() ? expected[i + 1]
                                    : mode == creator ? kVanillaTabName : expected.front();
                    assert(bar.after_page(page, page + 1, mode, false) == next);
                }
                for (size_t p = 0; p < original.vanilla; ++p) {
                    const bool visible = std::find(expected.begin(), expected.end(), p) != expected.end();
                    assert(core.reconcile_selected_tab(mode, p, slots, &bar) == (visible ? p : expected.front()));
                }
            }
            assert(core.remove_hidden_tabs(3, 0) == KILN_OK);
            TabBarLayout restored;
            core.compute_bar_layout(mode, nullptr, &restored);
            assert(restored.button_to_page == original.button_to_page);
        }
    }
}

void test_hidden_barber_loses_replacement_during_draw() {
    constexpr auto barber = KILN_CHAR_EDITOR_MODE_BARBER;
    Core core;
    KilnCharEditorHiddenTabs all{sizeof(all), KILN_CHAR_EDITOR_SHOW_BARBER, 1, KILN_CHAR_EDITOR_HIDEABLE_GAME_TABS, 0};
    assert(core.set_hidden_tabs(1, &all) == KILN_OK);
    assert(core.set_hidden_tabs(2, &all) == KILN_OK);
    KilnCharEditorTab tab{};
    tab.size = sizeof(tab);
    tab.modes = KILN_CHAR_EDITOR_SHOW_BARBER;
    tab.title = ks("One");
    tab.tab_id = 41;
    assert(core.set_tab(1, &tab) == KILN_OK);
    tab.title = ks("Two");
    tab.tab_id = 42;
    assert(core.set_tab(2, &tab) == KILN_OK);

    // Both mods replace the game's tabs. The active first tab retires between the bar and its grid.
    core.on_barber_page(nullptr, 1);
    std::vector<SlotAssignment> frame;
    TabBarLayout bar;
    core.compute_bar_layout(barber, &frame, &bar);
    assert(bar.count == 2 && frame.size() == 2 && frame[0].owner == 1);
    assert(core.on_customization_page(barber, nullptr, {}, 10, 1, &frame) == 10);
    core.mark_owner_revoked(1);
    FakeUi ui;
    assert(!core.render_slot(barber, 10, ui, &frame[0]) && ui.scroll_owner == 0);
    const auto page = bar.after_page(10, 11, barber, true);
    assert(core.on_customization_page(barber, nullptr, {}, page, 2, &frame) == 10);
    KilnCharEditorState state{};
    state.size = sizeof(state);
    core.fill_state(0, &state);
    assert(state.active_tab_index == 10 && state.active_mod_tab_owner == 2 && state.active_mod_tab_id == 42);

    // One change to Two, even when its slot number changes again before the next frame.
    tab.title = ks("First");
    tab.tab_id = 43;
    tab.place_kind = KILN_CHAR_EDITOR_PLACE_FIRST;
    assert(core.set_tab(3, &tab) == KILN_OK);
    core.compute_bar_layout(barber, &frame, &bar);
    assert(core.reconcile_selected_tab(barber, 10, frame, &bar) == 11);
    assert(core.on_customization_page(barber, nullptr, {}, 11, 3, &frame) == 11);
    KilnCharEditorEvent events[8]{};
    uint32_t n = 0;
    assert(core.poll_events(events, 8, &n) == KILN_OK && n == 3);
    assert(events[2].kind == KILN_CHAR_EDITOR_EV_TAB_CHANGED && events[2].owner == 2 && events[2].tab_id == 42);

    // Removing the last two replacements while the hide is still held restores Body.
    core.mark_owner_revoked(3);
    assert(core.remove_tab(2, 42) == KILN_OK);
    assert(core.on_customization_page(barber, nullptr, {}, 11, 4, &frame) == kVanillaTabBody);
    core.compute_bar_layout(barber, &frame, &bar);
    assert(frame.empty() && bar.count == 1 && bar.page_index(0) == kVanillaTabBody);
}

}  // namespace

int main() {
    test_color_and_slider_math();
    test_tab_bar_and_overflow_paging();
    test_bar_width_and_indices();
    test_tab_order_permutation_and_places();
    test_tab_order_partial_conflicts_cycles_unknown_and_barber();
    test_tab_order_more_selection_kept_and_owner_lost();
    test_hidden_tabs_basic_name_refused_and_clean_game();
    test_hidden_tabs_two_mods_unload_reload_and_limits();
    test_hidden_tabs_opening_live_hide_next_barber_all_and_draft_kept();
    test_hidden_tabs_navigation_in_an_existing_order();
    test_hidden_barber_loses_replacement_during_draw();
    test_stale_tab_index();
    test_all_row_widgets_and_actions();
    test_controller_rows();
    test_controller_tab_retirement();
    test_tile_art_and_fallbacks();
    test_switch_panel();
    test_action_panel();
    test_choice_cycle();
    test_slider_track();
    test_row_style_copy_and_cache();
    test_text_tabs();
    test_lifecycle_and_preview_auto_clear();
    test_owner_retirement_and_images();
    test_open_shows_and_names_the_opener();
    test_open_waits_for_the_plain_hud();
    test_open_refusals();
    test_open_cancel_unload_and_world_end();
    test_open_handoff();
    test_open_owner_retired_before_cancel();
    test_open_event_pressure();
    test_open_fast_frames();
    test_open_slow_frames();
    test_image_upload_retry_and_refusal();
    test_evicted_image_retry();
    test_grid_columns_strip_title_scroll_and_height();
    test_preset_tile_caption_and_main_menu_picture();
    test_navigation_and_reopening();
    test_frame_identity();
    test_pill_identity();
    test_order_limits_and_ownership();
    test_selection_slots_tracking();
    test_concurrent_stress();
    std::printf("character_editor_core_test: ALL PASSED\n");
    return 0;
}
