// SPDX-License-Identifier: MIT
#pragma once
#include "kiln_api.h"

namespace kiln::tools {
// Same-build services only. The pager must apply mod build materials and the held tool's policy to the
// whole gather before choosing a page. The selector frame owns both.
inline constexpr char material_paging_service[] = "kiln.internal.tools.material_paging";
struct MaterialPaging {
    KilnServiceHeader header;
    void (KILN_CALL* enable)(bool);
    bool (KILN_CALL* filter_terrain)(uintptr_t frame, void* groups);
    // Added for client.build_materials: apply mod-added materials onto the expanded gather before paging,
    // preserve mod-added zero-stock rows in modes 0 and 2, and reserve extra backing room for them.
    bool (KILN_CALL* apply_materials)(uintptr_t frame, void* groups);
    bool (KILN_CALL* keep_zero_stock)(uint32_t group, uint32_t item);
    uint32_t (KILN_CALL* extra_count)(uint32_t group);
};
const MaterialPaging* material_paging_api() noexcept;
}  // namespace kiln::tools
