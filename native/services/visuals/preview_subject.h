// SPDX-License-Identifier: MIT
// kiln.visuals: whose figure the game's own character preview shows (docs/re/bone-layer.md, "The character preview"). Two
// characters can look alike in the same preview, so the records of the figure that is meant carry a mark. Shared by its
// shape (preview_shape.cpp), its parts (preview_parts.cpp) and its strands (strand_figure.cpp).
#pragma once

#include <cstdint>
#include <cstring>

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

// Two unused bytes after the flag of each of six records survive the game's copies. The editor uses the
// same mark even when no shape, parts or strands need visuals' link. Callers guard reads and writes.
inline constexpr char kMark[] = "Kiln";
inline uint16_t read16(const uint8_t* at) {
    uint16_t v;
    std::memcpy(&v, at, sizeof v);
    return v;
}
inline bool marked(const uint8_t* records, uint32_t stride) {
    return !std::memcmp(records + 5 * stride - 2, kMark, 2) && !std::memcmp(records + 6 * stride - 2, kMark + 2, 2);
}
inline uint64_t marker(const uint8_t* records, uint32_t stride) {
    uint64_t value = 0;
    for (unsigned i = 1; i <= 4; ++i) value = (value << 16) | read16(records + i * stride - sizeof(uint16_t));
    return value;
}
inline void mark(uint8_t* records, uint32_t stride, Subject sub, uint32_t round) {
    const bool clear = sub.kind == Kind::None;
    if (clear && !marked(records, stride)) return;
    const uint64_t flags = sub.tinting ? 1u : 0u;
    uint64_t value = clear ? 0 : (uint64_t{round} << 32) | (flags << 24) |
        (uint64_t{static_cast<uint8_t>(sub.kind)} << 16) | sub.slot;
    std::memcpy(records + 5 * stride - 2, clear ? "\0\0" : kMark, 2);
    std::memcpy(records + 6 * stride - 2, clear ? "\0\0" : kMark + 2, 2);
    for (unsigned i = 4; i; --i, value >>= 16) {
        const auto part = static_cast<uint16_t>(value);
        std::memcpy(records + i * stride - sizeof part, &part, sizeof part);
    }
}
inline bool editor_mark(const uint8_t* records, uint32_t stride, uint32_t mode, uint16_t slot) {
    if (!records || !marked(records, stride)) return false;
    const auto value = marker(records, stride);
    const auto kind = static_cast<Kind>((value >> 16) & 0xffu);
    return (mode == KILN_CHAR_EDITOR_MODE_BARBER && kind == Kind::Barber) ||
           (mode == KILN_CHAR_EDITOR_MODE_CREATOR && kind == Kind::Creator && slot != UINT16_MAX &&
            slot == static_cast<uint16_t>(value));
}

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
