// SPDX-License-Identifier: MIT
// Pure logic for reading the game's Esc-menu "Hide HUD" toggle (GameplaySettings.hideHUD mirrored in GameUiData;
// docs/re/game-ui.md "The Esc-menu Hide HUD toggle", 0.2.0-dev.33.43). Header-only so game.cpp and Linux host tests
// share the exact same layout validation, guarded read, and in-play state transitions.
#pragma once
#include <atomic>
#include <cstdint>

#include "services/kiln_ui.h"

namespace kui::hide_hud {

struct Layout {
    int64_t data_options_rev = 0;  // GameUiData + ui/data.options_rev: u64 revision (> 0 once synced)
    int64_t data_options = 0;      // GameUiData + ui/data.options: combined options snapshot
    int64_t options_hide_hud = 0;  // options snapshot + ui/options.hide_hud: u8 GameplaySettings.hideHUD
    bool resolved = false;
};

template <typename ConstFn>
inline bool resolve(ConstFn&& cst, Layout& out) {
    out = Layout{};
    int64_t rev = 0, opts = 0, flag = 0;
    if (cst("ui/data.options_rev", &rev) && cst("ui/data.options", &opts) && cst("ui/options.hide_hud", &flag) &&
        rev > 0 && rev <= 0x100000 && opts > 0 && opts <= 0x100000 && flag >= 0 && flag <= 0x10000) {
        out.data_options_rev = rev;
        out.data_options = opts;
        out.options_hide_hud = flag;
        out.resolved = true;
        return true;
    }
    return false;
}

template <typename ReadU64, typename ReadU8>
inline bool read(const Layout& layout, uintptr_t data, ReadU64&& rd64, ReadU8&& rd8) {
    if (!layout.resolved || !data) return false;
    uint64_t rev = 0;
    uint8_t hidden = 0;
    return rd64(data + static_cast<uintptr_t>(layout.data_options_rev), rev) && rev > 0 &&
           rd8(data + static_cast<uintptr_t>(layout.data_options + layout.options_hide_hud), hidden) && hidden != 0;
}

inline bool is_in_play(bool hud_hidden, uint8_t ui_state, uint8_t hud_screen) noexcept {
    return hud_hidden && ui_state == KILN_UI_STATE_PLAY &&
           (hud_screen == KILN_UI_HUD_INGAME || hud_screen == KILN_UI_HUD_NO_UI);
}

struct State {
    std::atomic<bool> hidden{false};
    std::atomic<bool> in_play{false};

    // Updates published flags from the latest completed UI frame. Returns true when hidden changed.
    bool update(bool ok, bool raw_hidden, uint8_t ui_state, uint8_t hud_screen) noexcept {
        const bool now = ok && raw_hidden;
        const bool prev = hidden.exchange(now, std::memory_order_acq_rel);
        in_play.store(is_in_play(now, ui_state, hud_screen), std::memory_order_release);
        return prev != now;
    }

    bool is_hidden() const noexcept { return hidden.load(std::memory_order_acquire); }
    bool is_hidden_in_play() const noexcept { return in_play.load(std::memory_order_acquire); }
};

}  // namespace kui::hide_hud
