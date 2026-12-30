// SPDX-License-Identifier: MIT
// gate: exempt kiln record (counts the rows of the merged pool blob, which are Kiln's own bytes; no game memory access)
#pragma once
#include "merge.h"
#include "pool_pager.h"
#include "terrain.h"

namespace kwt {
// Cache fill walks one pool at a time. Inventory and stock walk every pool of
// the same equipment slot into ONE selector. Count distinct items in that union,
// even if no single pool is full. pool_counts has already checked the blob.
inline std::vector<pool_pager::PagedPoolConfig> extract_paged_pools(
    const Bytes& bytes, const Layouts& l, uint32_t width) {
    using namespace pool_pager;
    ArrayView rows;
    if (!array_at(bytes, l.pools, l.pool_stride, &rows) || !rows.count || width > kMaxActiveSlice) return {};
    const auto row = [&](size_t i) { return size_t(rows.base - bytes.data()) + i * l.pool_stride; };
    const auto name = [&](size_t rec) {
        ArrayView s;
        if (!array_at(bytes, uint32_t(rec + l.pool_name), 1, &s) || !s.count) return std::string_view{};
        return std::string_view(reinterpret_cast<const char*>(s.base), s.count);
    };
    const auto builtin = [](std::string_view n) -> uint8_t {
        if (n == kTerrainPool) return 2;
        if (n == kWallPool) return 3;
        if (n == kRoofPool) return 4;
        if (n == "OvergrowthMaterials") return 5;
        return 0;
    };
    // Optional custom fields are UINT32_MAX when reflection did not find them.
    // A stock registry still works by name in that case.
    std::array<uint8_t,256> slots{};
    if (l.pool_slot < l.pool_stride) {
        for (size_t i=0; i<rows.count; ++i) {
            const auto rec=row(i);
            if (auto g=builtin(name(rec))) slots[bytes[rec + l.pool_slot]]=g;
        }
    }
    const auto group = [&](size_t rec) -> uint8_t {
        if (auto g=builtin(name(rec))) return g;
        return l.pool_slot < l.pool_stride ? slots[bytes[rec + l.pool_slot]] : 0;
    };
    std::array<std::array<uint32_t,kMaxActiveSlice>,kSelectorGroups> seen;
    std::array<size_t,kSelectorGroups> count{};
    std::vector<PagedPoolConfig> out;
    for (size_t i=0; i<rows.count; ++i) {
        const auto rec=row(i);
        auto g=group(rec);
        ArrayView items;
        if (!array_at(bytes,uint32_t(rec+l.pool_materials),4,&items)) return {};
        if (!g || count[g]>width) continue;
        if (items.count>width) { count[g]=width+1; continue; }
        for (size_t j=0;j<items.count;++j) {
            uint32_t item;
            std::memcpy(&item,items.base+4*j,4);
            auto first=seen[g].begin(), last=first+count[g];
            if (std::find(first,last,item)!=last) continue;
            if (++count[g]>width) break;
            *last=item;
        }
    }
    for (size_t i=0; i<rows.count; ++i) {
        const auto rec=row(i);
        auto g=group(rec);
        if (count[g]<=width) continue;
        ArrayView items;
        if (!array_at(bytes,uint32_t(rec+l.pool_materials),4,&items)) return {};
        if (!items.count) continue;
        auto& p=out.emplace_back();
        p.name=name(rec);
        p.group_index=g;
        p.shared_group_full=true;
        if (uint64_t(l.pool_id)+4<=l.pool_stride) std::memcpy(&p.pool_id,bytes.data()+rec+l.pool_id,4);
        p.items.resize(items.count);
        std::memcpy(p.items.data(),items.base,size_t(items.count)*4);
    }
    return out;
}

// A refused hook must not turn off unrelated world tables. Charge each
// distinct custom item against the same native selector as the game's rows.
// A rejected pool releases its materials for ordinary per-block admission.
inline std::map<std::string, uint32_t> unpaged_counts(
    const Bytes& game, const Layouts& l, uint32_t width, const std::map<std::string, uint32_t>& game_counts,
    const std::vector<Material>& materials, PoolResolution& resolution) {
    auto counts = game_counts;
    std::array<std::set<uint32_t>, 2> used;
    for (const auto& p : extract_paged_pools(game, l, 0)) {
        if (p.group_index == 3 || p.group_index == 4)
            used[p.group_index - 3].insert(p.items.begin(), p.items.end());
    }
    std::set<uint32_t> accepted;
    std::erase_if(resolution.pools, [&](const MaterialPool& p) {
        if (p.tool) return false;
        auto& items = used[p.roof];
        const auto extra = std::count_if(p.items.begin(), p.items.end(), [&](uint32_t i) { return !items.count(i); });
        if (extra && items.size() + extra > width) {
            const auto colon = p.name.find(':');
            resolution.errors.push_back("block buildingMaterialPool " + p.name.substr(colon + 1) +
                " (mod " + p.name.substr(0, colon) + "): refused: the " + (p.roof ? "roof" : "wall") +
                " menu has room for " + std::to_string(width) + " different materials and extra pages are unavailable");
            return true;
        }
        items.insert(p.items.begin(), p.items.end());
        accepted.insert(p.items.begin(), p.items.end());
        return false;
    });
    for (const auto& m : materials)
        if (!accepted.count(m.item_id)) resolution.grouped.erase(m.guid);
    for (size_t i = 0; i < used.size(); ++i) {
        auto& n = counts[i ? kRoofPool : kWallPool];
        n = std::max<uint32_t>(n, static_cast<uint32_t>(used[i].size()));
    }
    return counts;
}
}  // namespace kwt
