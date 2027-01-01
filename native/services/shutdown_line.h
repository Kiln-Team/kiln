// SPDX-License-Identifier: MIT
// The game's own line when its shutdown begins: "[app] Trigger gameflow shutdown, exit: Ctrl_C" (as KilnApi.subscribe_log
// hands it over, without level and time). The words count only where the game writes them, at the line's start behind its
// "[part] ": other lines carry text the game did not write, and that text may say anything.
#pragma once
#include <string_view>

namespace kiln {

constexpr bool is_shutdown_line(std::string_view line) {
    if (line.starts_with('[')) {
        const std::size_t end = line.find("] ");
        if (end == std::string_view::npos) return false;
        line.remove_prefix(end + 2);
    }
    return line.starts_with("Trigger gameflow shutdown");
}

}  // namespace kiln
