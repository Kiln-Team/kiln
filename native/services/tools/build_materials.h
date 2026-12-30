// SPDX-License-Identifier: MIT
#pragma once
// client.build_materials without the game: which materials each mod lists, and how their rows go into and out of a copy
// of one of the game's lists. build_materials_runtime.inl does the same on the game's own lists; host tests call both.
#include "material_paging.h"
#include "presentation.h"
#include "services/kiln_build_materials.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace kiln::tools {

inline constexpr uint32_t kBuildShapeGroup[KILN_BUILD_SHAPE_COUNT] = {2u, 3u, 4u};  // Terrain, Wall, Roof

struct BuildMaterialsFrame {
    std::array<bool, KILN_BUILD_SHAPE_COUNT> rebuild{};
    std::array<uint32_t, KILN_BUILD_SHAPE_COUNT> selected{};  // the item of an added row the player had selected
    bool applied{};
};

inline bool build_shape_from_group(uint32_t group_index, uint32_t& out_shape) noexcept {
    if (group_index < 2u || group_index > 4u) return false;
    out_shape = group_index - 2u;
    return true;
}

class BuildMaterialRegistry {
    struct Entry {
        KilnOwner owner = 0;
        uint32_t item = 0;
    };
    using Items = std::vector<uint32_t>;

    mutable std::mutex mu_;
    std::array<std::vector<Entry>, KILN_BUILD_SHAPE_COUNT> entries_{};
    std::array<std::shared_ptr<const Items>, KILN_BUILD_SHAPE_COUNT> merged_{};  // each item once, in the order added
    std::atomic<bool> any_{false};

    void publish_locked(uint32_t shape, std::shared_ptr<const Items> next) {
        merged_[shape] = std::move(next);
        any_.store(std::any_of(merged_.begin(), merged_.end(), [](const auto& m) { return m != nullptr; }),
                   std::memory_order_release);
    }

    bool erase_locked(uint32_t shape, KilnOwner owner, uint32_t item) {
        auto& list = entries_[shape];
        if (!std::erase_if(list, [&](const Entry& e) { return e.owner == owner && (!item || e.item == item); }))
            return false;
        auto next = std::make_shared<Items>();
        for (uint32_t kept : *merged_[shape])  // what stays keeps its place
            if (std::any_of(list.begin(), list.end(), [&](const Entry& e) { return e.item == kept; })) next->push_back(kept);
        publish_locked(shape, next->empty() ? nullptr : std::move(next));
        return true;
    }

public:
    bool has_any() const noexcept { return any_.load(std::memory_order_acquire); }

    KilnResult add(KilnOwner owner, uint32_t shape, uint32_t item) {
        if (!owner || !item || shape >= KILN_BUILD_SHAPE_COUNT) return KILN_ERR_INVALID_ARGUMENT;
        std::lock_guard lock(mu_);
        auto& list = entries_[shape];
        bool listed = false;
        for (const auto& e : list) {
            if (e.item != item) continue;
            if (e.owner == owner) return KILN_OK;  // this mod lists it already
            listed = true;
        }
        std::shared_ptr<Items> next;
        if (!listed) {
            next = merged_[shape] ? std::make_shared<Items>(*merged_[shape]) : std::make_shared<Items>();
            next->push_back(item);
        }
        list.push_back({owner, item});
        if (next) publish_locked(shape, std::move(next));
        return KILN_OK;
    }

    // item 0: every material of this mod in that list.
    KilnResult remove(KilnOwner owner, uint32_t shape, uint32_t item) {
        if (!owner || shape >= KILN_BUILD_SHAPE_COUNT) return KILN_ERR_INVALID_ARGUMENT;
        std::lock_guard lock(mu_);
        return erase_locked(shape, owner, item) ? KILN_OK : KILN_ERR_NOT_FOUND;
    }

    void retire(KilnOwner owner) {
        std::lock_guard lock(mu_);
        for (uint32_t shape = 0; owner && shape < KILN_BUILD_SHAPE_COUNT; ++shape) erase_locked(shape, owner, 0);
    }

    void clear() {
        std::lock_guard lock(mu_);
        for (uint32_t shape = 0; shape < KILN_BUILD_SHAPE_COUNT; ++shape) {
            entries_[shape].clear();
            publish_locked(shape, nullptr);
        }
    }

    // owner 0: every mod's, each item once.
    KilnResult get(KilnOwner owner, uint32_t shape, uint32_t* out_items, uint32_t capacity,
                   uint32_t* out_count) const {
        if (out_count) *out_count = 0;
        if (!out_count || shape >= KILN_BUILD_SHAPE_COUNT || (capacity > 0 && !out_items))
            return KILN_ERR_INVALID_ARGUMENT;
        std::lock_guard lock(mu_);
        uint32_t total = 0;
        const auto put = [&](uint32_t item) {
            if (total < capacity) out_items[total] = item;
            ++total;
        };
        if (!owner) {
            if (merged_[shape]) for (uint32_t item : *merged_[shape]) put(item);
        } else {
            for (const auto& e : entries_[shape]) if (e.owner == owner) put(e.item);
        }
        *out_count = total;
        return total > capacity ? KILN_ERR_BUFFER_TOO_SMALL : KILN_OK;
    }

    std::shared_ptr<const Items> snapshot(uint32_t shape) const {
        if (shape >= KILN_BUILD_SHAPE_COUNT) return nullptr;
        std::lock_guard lock(mu_);
        return merged_[shape];
    }

    uint32_t merged_count(uint32_t shape) const {
        const auto items = snapshot(shape);
        return items ? static_cast<uint32_t>(items->size()) : 0;
    }

    bool contains(uint32_t shape, uint32_t item) const {
        if (!item || !has_any()) return false;
        const auto items = snapshot(shape);
        return items && std::find(items->begin(), items->end(), item) != items->end();
    }
};

// What follows the item in a row Kiln added: no container, slot 0, then seven bytes the game leaves unused (row + 9 to
// + 0xf; build_materials_sigdb_test.py checks that on every client). Stock and container alone cannot tell an added row
// from the game's: Sample Material puts a row with neither into the list itself.
inline constexpr decltype(SelectorRow::source) kAddedRowSource{0, 0, 0, 0, 0, 'K', 'i', 'l', 'n', 'B', 'M', '1'};

inline bool added_row(const SelectorRow& row) noexcept {
    return row.count == 0 && row.source == kAddedRowSource;
}

// Takes Kiln's rows out and closes the gaps; what is left of the old length becomes empty rows, so no mark stays behind
// where the game writes its next row. The selection stays on the same row. If that row was an added one, nothing is
// selected and selected_item says which it was. Returns the first index that changed, or rows.size().
inline size_t take_added_rows(std::vector<SelectorRow>& rows, size_t& count, uint64_t& selected, uint8_t& valid,
                              uint32_t& selected_item) noexcept {
    selected_item = 0;
    const uint64_t was = valid ? selected : UINT64_MAX;
    size_t first = rows.size(), keep = 0;
    for (size_t i = 0; i < rows.size(); ++i) {
        if (!added_row(rows[i])) {
            if (i == was) selected = keep;
            if (keep != i) rows[keep] = rows[i];
            ++keep;
            continue;
        }
        if (first == rows.size()) first = i;
        if (i == was) {
            selected_item = rows[i].item;
            selected = 0;
            valid = 0;
        }
    }
    std::fill(rows.begin() + static_cast<std::ptrdiff_t>(keep), rows.end(), SelectorRow{});
    count = keep;
    return first;
}

// Puts a row with stock 0 behind the game's for each listed material the game does not show, as far as there is room.
// The game's rows stay as they are. Selects selected_item again if nothing is selected. Returns how many did not fit.
inline size_t add_material_rows(std::vector<SelectorRow>& rows, uint64_t capacity, const std::vector<uint32_t>& items,
                                std::vector<uint32_t>& shown, uint64_t& selected, uint8_t& valid,
                                uint32_t selected_item) {
    shown.clear();
    for (const auto& r : rows) shown.push_back(r.item);
    std::sort(shown.begin(), shown.end());
    size_t left_out = 0;
    for (uint32_t item : items) {
        if (std::binary_search(shown.begin(), shown.end(), item)) continue;
        if (rows.size() + kRowsLeftForGame >= capacity) {
            ++left_out;
            continue;
        }
        rows.push_back({item, kAddedRowSource, 0});
    }
    if (!valid && selected_item) {
        const auto it = std::find_if(rows.begin(), rows.end(), [&](const SelectorRow& r) { return r.item == selected_item; });
        if (it != rows.end()) {
            selected = static_cast<uint64_t>(it - rows.begin());
            valid = 1;
        }
    }
    return left_out;
}

}  // namespace kiln::tools
