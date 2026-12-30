// SPDX-License-Identifier: MIT
// kiln.worldtables gives kiln.client the material slot of each shape once, at the boot merge.
// Only item ids cross the boundary. No game memory or service calls in the input hook.
#pragma once
#include "../../abi/kiln_api.h"

namespace kiln::building_input {
inline constexpr char kShapeStock[] = "kiln.internal.shape_stock";
enum class Stock : uint32_t { Unknown, Terrain, Wall, Roof };
struct ShapeStockApi {
    KilnServiceHeader header;
    void(KILN_CALL* add)(uint32_t item, Stock stock);
};
}  // namespace kiln::building_input
