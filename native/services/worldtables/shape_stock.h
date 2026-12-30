// SPDX-License-Identifier: MIT
#pragma once
#include "../../core/src/services/shape_stock.h"
#include "merge.h"
#include "terrain.h"

namespace kwt {
// A game shape names its material pool by GUID. The game looks up the hash of those bytes in poolId
// (docs/re/building.md 1.2). A scaled copy keeps its original pool, including on roofs.
inline void publish_shape_stock(const kiln::building_input::ShapeStockApi& client,
                                const std::map<uint32_t, std::string>& pools,
                                const std::vector<GameShape>& game, const std::vector<Shape>& added) {
    using kiln::building_input::Stock;
    const auto stock = [&](const GameShape& g) {
        const auto it = pools.find(item_id_of(g.pool));
        if (g.pool.zero() || it == pools.end()) return Stock::Unknown;
        return it->second == kWallPool ? Stock::Wall : it->second == kRoofPool ? Stock::Roof :
               it->second == kTerrainPool ? Stock::Terrain : Stock::Unknown;
    };
    for (const GameShape& g : game) client.add(g.entry.item_id, stock(g));
    for (const Shape& s : added) {
        if (s.scaled()) {
            for (const GameShape& g : game)
                if (g.entry.item_id == s.base_item_id) client.add(s.item_id, stock(g));
        } else {
            // The compiler uses terrain brushes or the wall/roof starter. A custom pool must agree on roof.
            client.add(s.item_id, s.terrain_brush ? Stock::Terrain : s.roof ? Stock::Roof : Stock::Wall);
        }
    }
}
}  // namespace kwt
