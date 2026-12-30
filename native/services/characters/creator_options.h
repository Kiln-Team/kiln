// SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>

#include "kiln_api.h"

namespace kiln::creatoropts {

// Initializes ui.creator_options on the client (independent of ui.character_editor.native so all 7 client builds work).
void initialize(const KilnApi* api, KilnOwner owner);

// Unhooks OptionArrayResize and releases idle pooled buffers.
void shutdown();

// True if ui.creator_options resolved and the OptionArrayResize override is active.
bool active() noexcept;

// Grows a tab's embedded BaseDynamicArray<Option56, 64> (at tab + 0x20) to at least `min_cap` entries via the hooked
// OptionArrayResize. Returns true if the option array now has capacity >= min_cap.
bool grow_option_list(uintptr_t options_arr_addr, uint64_t min_cap) noexcept;

// Reports the frame's maximum emitted option count and capacity across tabs (zero IPC on steady frames).
void observe_tab_peak(uint64_t peak_emitted, uint64_t peak_cap) noexcept;

// Ends the active menu instance in kiln.internal.limits (keeps pooled buffers warmed for zero-alloc re-open).
void on_menu_ended() noexcept;

}  // namespace kiln::creatoropts
