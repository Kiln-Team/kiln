// SPDX-License-Identifier: MIT
// gate: binder localRender (the game's own "Hide HUD" switch as this client's HUD draws it; read only, through the caller's guarded reads)
// GameUiData reader for kiln.ui (after GameUiFrame) and kiln.map (inside PlayStateUi).
// The layout is optional. A missing probe, a read failure or an invalid bool leaves the HUD visible.
#pragma once
#include <cstdint>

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
        // The revision immediately follows the snapshot. Both are 8-byte aligned and the boolean must be inside.
        opts > 0 && opts < rev && rev <= 0x100000 && (opts | rev) % 8 == 0 &&
        rev - opts <= 0x10000 && flag > 0 && flag < rev - opts) {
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
           rd8(data + static_cast<uintptr_t>(layout.data_options + layout.options_hide_hud), hidden) && hidden == 1;
}

}  // namespace kui::hide_hud
