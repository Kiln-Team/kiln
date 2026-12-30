// SPDX-License-Identifier: MIT
#pragma once
#include "kiln_api.h"

namespace kiln::tools {
// Same-build services only. The pager must apply the held tool's policy to the
// whole gather before choosing a page. The selector frame owns the policy.
inline constexpr char material_paging_service[] = "kiln.internal.tools.material_paging";
struct MaterialPaging {
    KilnServiceHeader header;
    void (KILN_CALL* enable)(bool);
    bool (KILN_CALL* filter_terrain)(uintptr_t frame, void* groups);
};
const MaterialPaging* material_paging_api() noexcept;
}  // namespace kiln::tools
