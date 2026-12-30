// SPDX-License-Identifier: MIT
#pragma once
#include "kiln_api.h"

namespace kiln::tools {
// Same-build services only. The pager must apply mod build materials and the held tool's policy to the
// whole gather before choosing a page. The selector frame owns both.
// Rows left empty at the end of one of the game's lists. Sample Material (the input writer, client 27410447 at 0x3b4791)
// adds the material under the cursor to the list itself when it is not in it, and a full list has no allocator to grow
// with: the game stops. One row is enough, because each pass of the list builder makes the list anew.
inline constexpr uint32_t kRowsLeftForGame = 4;
inline constexpr char material_paging_service[] = "kiln.internal.tools.material_paging";
struct MaterialPaging {
    KilnServiceHeader header;
    void (KILN_CALL* enable)(bool);
    bool (KILN_CALL* filter_terrain)(uintptr_t frame, void* groups);
    // client.build_materials: puts the mods' materials into the whole gather, says which rows without stock stay in the
    // lists that show only what the player has, and how much room the gather needs for them.
    bool (KILN_CALL* apply_materials)(uintptr_t frame, void* groups);
    bool (KILN_CALL* keep_zero_stock)(uint32_t group, uint32_t item);
    uint32_t (KILN_CALL* extra_count)(uint32_t group);
};
const MaterialPaging* material_paging_api() noexcept;
}  // namespace kiln::tools
