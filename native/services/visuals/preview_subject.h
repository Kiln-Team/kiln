// SPDX-License-Identifier: MIT
// kiln.visuals: whose figure the game's own character preview shows (docs/re/bone-layer.md, "The character preview"). Two
// characters can look alike in the same preview, so the records of the figure that is meant carry a mark. Shared by its
// shape (preview_shape.cpp), its parts (preview_parts.cpp) and its strands (strand_figure.cpp).
#pragma once

#include <cstdint>

#include "kiln_api.h"
#include "services/kiln_character_editor.h"

namespace kpw {

enum User : uint32_t { kShape, kParts, kStrands, kUsers };
using Lost = void (*)();  // the mark can't be made any more; on a thread of the game's

enum class Kind : uint8_t {
    None = 0,
    Own = 1,       // local player (inventory, character/backpack, item tinting, local Ui.CreateCharacterPreview)
    Barber = 2,    // in-game barber draft
    Creator = 3,   // active character creator save slot
    Selection = 4, // main-menu character list save slot (non-creating slot in ui/CharacterSelectionPreviews)
};

struct Subject {
    Kind kind = Kind::None;
    uint16_t slot = 0;     // Creator save slot or Selection display_id; 0 for Own / Barber
    bool tinting = false;  // true only in produced() when caller == ui/TintingAppearancePrefixRet
    bool operator==(const Subject&) const = default;
};

// False if the shared layout or every producer is missing on this build. Each user asks once, before it links anything.
bool ready(const KilnApi* api, KilnOwner owner);
// The link that marks is in while one of them uses it. What was marked before it went out counts for nobody. KILN_OK, or why
// it could not be made.
KilnResult use(User user, bool on, Lost lost);

// Whether the call that returns to `caller` fills the records of a Kiln-covered player figure (local equipment, item
// tinting, barber, creator slot, or main-menu selection slot). Leaves Journal NPC directory and entity previews unmarked.
bool produced(uintptr_t caller, const void* records, Subject* out, KilnCharEditorState* state);
// Whether these records (the start of the preview's options) carry a current-round mark matching the live editor state.
// Reads them guarded; `faulted`: it could not.
bool shows(const void* records, Subject* out, KilnCharEditorState* state, bool* faulted);
// Current subject-marker link round (bumps whenever the last user releases the AppearancePrefix mark hook).
uint32_t current_round();

}  // namespace kpw
