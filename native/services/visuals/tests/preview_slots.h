// SPDX-License-Identifier: MIT
#pragma once
#include "services/kiln_character_editor.h"

namespace preview_slots {
inline uint64_t generation = 1;
inline uint16_t first = 0;

inline KilnResult KILN_CALL get(uint64_t* gen, uint16_t*, KilnCharEditorSlot* slots, uint32_t cap, uint32_t* count) {
    if (gen) *gen = generation;
    if (count) *count = 3;
    if (slots && cap >= 3) {
        for (uint16_t i = 0; i < 3; ++i) {
            slots[i].slot = i;
            slots[i].display_id = i ? i : first;
        }
    }
    return KILN_OK;
}
}  // namespace preview_slots
