// SPDX-License-Identifier: MIT
// Host test of hide_hud.h (the Esc-menu "Hide HUD" reader shared with game.cpp, 0.2.0-dev.33.43) over fake GameUiData
// memory: missing optional constants (graceful fallback), implausible offsets rejected, options_rev == 0 guard,
// guarded read failure, hidden in play, hidden while a game menu is open, shown again, transition detection, and
// world change (Play -> Load -> PreGame -> Load -> Play).
#include <cstdio>
#include <cstring>
#include <map>
#include <string>

#include "../hide_hud.h"

namespace {
int checks = 0, failed = 0;
void check(bool ok, const char* what) {
    ++checks;
    if (!ok) {
        ++failed;
        std::printf("FAIL %s\n", what);
    }
}

struct FakeGameUiData {
    alignas(16) uint8_t bytes[0x1000]{};
    static constexpr int64_t kOptionsRev = 0x8f8;
    static constexpr int64_t kOptions = 0x500;
    static constexpr int64_t kHideHud = 0x2d0;

    void set(uint64_t rev, uint8_t hide_hud) {
        std::memcpy(bytes + kOptionsRev, &rev, sizeof rev);
        std::memcpy(bytes + kOptions + kHideHud, &hide_hud, sizeof hide_hud);
    }

    uintptr_t ptr() const { return reinterpret_cast<uintptr_t>(bytes); }
};

bool rd64_ok(uintptr_t a, uint64_t& out) {
    std::memcpy(&out, reinterpret_cast<const void*>(a), sizeof out);
    return true;
}
bool rd8_ok(uintptr_t a, uint8_t& out) {
    std::memcpy(&out, reinterpret_cast<const void*>(a), sizeof out);
    return true;
}
}  // namespace

int main() {
    using namespace kui::hide_hud;

    std::map<std::string, int64_t> consts;
    auto cst = [&](const char* name, int64_t* out) -> bool {
        auto it = consts.find(name);
        if (it == consts.end()) return false;
        *out = it->second;
        return true;
    };

    FakeGameUiData data;
    Layout layout;
    State state;

    // 1. Missing optional constant -> resolves false; read returns false even if memory holds 1.
    consts["ui/data.options_rev"] = FakeGameUiData::kOptionsRev;
    consts["ui/data.options"] = FakeGameUiData::kOptions;
    // ui/options.hide_hud omitted
    check(!resolve(cst, layout) && !layout.resolved, "missing optional constant leaves layout unresolved");
    data.set(1, 1);
    check(!read(layout, data.ptr(), rd64_ok, rd8_ok), "unresolved layout always reads false");

    // 2. Implausible offset rejected cleanly.
    consts["ui/options.hide_hud"] = -4;
    check(!resolve(cst, layout) && !layout.resolved, "negative hide_hud offset is rejected");
    consts["ui/options.hide_hud"] = 0x20000;
    check(!resolve(cst, layout) && !layout.resolved, "out-of-range hide_hud offset is rejected");

    consts["ui/options.hide_hud"] = 0;
    check(!resolve(cst, layout), "zero flag offset rejected");
    consts["ui/options.hide_hud"] = FakeGameUiData::kOptionsRev - FakeGameUiData::kOptions;
    check(!resolve(cst, layout), "flag aliases the revision");
    consts["ui/options.hide_hud"] = FakeGameUiData::kHideHud;
    consts["ui/data.options_rev"] = 0x400;
    check(!resolve(cst, layout), "revision precedes snapshot");
    consts["ui/data.options_rev"] = FakeGameUiData::kOptionsRev + 1;
    check(!resolve(cst, layout), "unaligned revision rejected");
    consts["ui/data.options_rev"] = FakeGameUiData::kOptionsRev;

    // 3. Valid constants resolve cleanly.
    consts["ui/options.hide_hud"] = FakeGameUiData::kHideHud;
    check(resolve(cst, layout) && layout.resolved, "all three valid constants resolve");
    check(layout.data_options_rev == FakeGameUiData::kOptionsRev && layout.data_options == FakeGameUiData::kOptions &&
              layout.options_hide_hud == FakeGameUiData::kHideHud,
          "resolved offsets match");

    // 4. options_rev == 0 guard: snapshot not synced yet -> false even if hide byte is 1.
    data.set(0, 1);
    check(!read(layout, data.ptr(), rd64_ok, rd8_ok), "options_rev == 0 treated as not hidden");

    data.set(1, 0xff);
    check(!read(layout, data.ptr(), rd64_ok, rd8_ok), "invalid boolean keeps the HUD visible");

    // 5. Guarded read failure (SEH catch equivalent) -> false cleanly without crash.
    data.set(1, 1);
    check(!read(
              layout, data.ptr(), [](uintptr_t, uint64_t&) { return false; }, rd8_ok),
          "failed rev read returns false");
    check(!read(
              layout, data.ptr(), rd64_ok, [](uintptr_t, uint8_t&) { return false; }),
          "failed hide byte read returns false");
    check(!read(layout, 0, rd64_ok, rd8_ok), "null GameUiData pointer returns false");

    // 6. Hidden in play (options_rev > 0, hideHUD == 1) and steady-frame transition detection.
    const bool r1 = read(layout, data.ptr(), rd64_ok, rd8_ok);
    check(r1, "options_rev > 0 and hideHUD == 1 reads true");
    check(state.update(true, r1, KILN_UI_STATE_PLAY, KILN_UI_HUD_INGAME), "first transition to hidden reports change");
    check(state.is_hidden() && state.is_hidden_in_play(), "hidden in play sets both hidden and in_play");
    check(!state.update(true, r1, KILN_UI_STATE_PLAY, KILN_UI_HUD_INGAME), "steady hidden frame reports no transition");

    // 7. Hidden while a game menu is open (Esc SystemMenu, Map, TextChat).
    check(!state.update(true, r1, KILN_UI_STATE_PLAY, KILN_UI_HUD_SYSTEM_MENU), "opening Esc keeps hidden unchanged");
    check(state.is_hidden() && !state.is_hidden_in_play(), "hidden while SystemMenu open keeps hidden true, in_play false");
    check(!state.update(true, r1, KILN_UI_STATE_PLAY, KILN_UI_HUD_MAP), "opening Map keeps hidden unchanged");
    check(state.is_hidden() && !state.is_hidden_in_play(), "hidden while Map open keeps hidden true, in_play false");
    check(!state.update(true, r1, KILN_UI_STATE_PLAY, KILN_UI_HUD_TEXT_CHAT), "opening TextChat keeps hidden unchanged");
    check(state.is_hidden() && !state.is_hidden_in_play(), "hidden while TextChat open keeps hidden true, in_play false");

    // 8. Shown again in play (hideHUD == 0).
    check(!state.update(true, r1, KILN_UI_STATE_PLAY, KILN_UI_HUD_INGAME), "returning to InGame stays hidden");
    check(state.is_hidden() && state.is_hidden_in_play(), "closing menu restores hidden in_play");
    data.set(1, 0);  // a click changes the byte before the next sync
    const bool r2 = read(layout, data.ptr(), rd64_ok, rd8_ok);
    check(!r2, "hideHUD == 0 reads false");
    check(state.update(true, r2, KILN_UI_STATE_PLAY, KILN_UI_HUD_INGAME), "clearing hideHUD reports transition");
    check(!state.is_hidden() && !state.is_hidden_in_play(), "shown again clears both flags");

    // 9. World change (Play hidden -> Load -> PreGame -> Load -> Play hidden -> shown).
    data.set(3, 1);
    const bool r3 = read(layout, data.ptr(), rd64_ok, rd8_ok);
    check(state.update(true, r3, KILN_UI_STATE_PLAY, KILN_UI_HUD_INGAME), "hidden before world change");
    check(state.is_hidden() && state.is_hidden_in_play(), "hidden in play before leaving world");

    state.update(true, r3, KILN_UI_STATE_LOAD, 0);
    check(state.is_hidden() && !state.is_hidden_in_play(), "during Load, in_play is false");

    state.update(true, r3, KILN_UI_STATE_PREGAME, 0);
    check(state.is_hidden() && !state.is_hidden_in_play(), "at PreGame (MainMenu), in_play is false");

    state.update(true, r3, KILN_UI_STATE_LOAD, 0);
    state.update(true, r3, KILN_UI_STATE_PLAY, KILN_UI_HUD_INGAME);
    check(state.is_hidden() && state.is_hidden_in_play(), "entering new world keeps persisted Hide HUD active in play");

    data.set(4, 0);
    state.update(true, read(layout, data.ptr(), rd64_ok, rd8_ok), KILN_UI_STATE_PLAY, KILN_UI_HUD_INGAME);
    check(!state.is_hidden() && !state.is_hidden_in_play(), "toggling off in new world restores cleanly");

    // 10. Failed outer GameUiData read clears published state safely.
    state.update(true, true, KILN_UI_STATE_PLAY, KILN_UI_HUD_INGAME);
    check(state.update(false, true, KILN_UI_STATE_PLAY, KILN_UI_HUD_INGAME), "failed frame read clears hidden");
    check(!state.is_hidden() && !state.is_hidden_in_play(), "failed frame read leaves both flags false");

    std::printf("hud_hidden_host_test: %d checks, %d failed\n", checks, failed);
    return failed != 0;
}
