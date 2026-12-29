// SPDX-License-Identifier: MIT
// Pure logic for reading the game's Esc-menu "Hide HUD" toggle (GameplaySettings.hideHUD mirrored in GameUiData;
// docs/re/game-ui.md "The Esc-menu Hide HUD toggle", 0.2.0-dev.33.43). Header-only so game.cpp and Linux host tests
// share the exact same layout validation, guarded read, and in-play state transitions.
#pragma once
#include <atomic>
#include <cstdint>

#include "services/kiln_ui.h"
#include "../../core/src/services/ui_hide_hud.h"

namespace kui::hide_hud {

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
