// SPDX-License-Identifier: MIT
#pragma once
// Portable per-owner build-menu material registry and SelectorGroup list operations.
// No engine pointers or hooks: driven by build_materials_runtime.inl in production and directly by host tests.
#include "presentation.h"
#include "services/kiln_build_materials.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <unordered_set>
#include <vector>

namespace kiln::tools {

inline constexpr uint32_t kBuildShapeGroup[KILN_BUILD_SHAPE_COUNT] = {2u, 3u, 4u};  // Terrain, Wall, Roof
inline constexpr uint32_t kBuildMaterialsMaxMerged = 4096u;

struct BuildMaterialsFrame {
    std::array<bool, KILN_BUILD_SHAPE_COUNT> rebuild{};
    std::array<uint32_t, KILN_BUILD_SHAPE_COUNT> entry_selected{};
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

    mutable std::mutex mu_;
    std::array<std::vector<Entry>, KILN_BUILD_SHAPE_COUNT> entries_{};
    std::array<std::shared_ptr<const std::vector<uint32_t>>, KILN_BUILD_SHAPE_COUNT> merged_{};
    std::atomic<bool> any_{false};

    void rebuild_locked(uint32_t shape) {
        auto next = std::make_shared<std::vector<uint32_t>>();
        std::unordered_set<uint32_t> seen;
        const auto& list = entries_[shape];
        next->reserve(std::min<size_t>(list.size(), kBuildMaterialsMaxMerged));
        for (const auto& e : list) {
            if (next->size() >= kBuildMaterialsMaxMerged) break;
            if (seen.insert(e.item).second) next->push_back(e.item);
        }
        merged_[shape] = next->empty() ? nullptr : std::move(next);
        bool has = false;
        for (const auto& s : entries_) {
            if (!s.empty()) {
                has = true;
                break;
            }
        }
        any_.store(has, std::memory_order_release);
    }

public:
    bool has_any() const noexcept { return any_.load(std::memory_order_acquire); }

    KilnResult add(KilnOwner owner, uint32_t shape, uint32_t item) {
        if (!owner || !item || shape >= KILN_BUILD_SHAPE_COUNT) return KILN_ERR_INVALID_ARGUMENT;
        std::lock_guard lock(mu_);
        auto& list = entries_[shape];
        uint32_t owned = 0;
        for (const auto& e : list) {
            if (e.owner != owner) continue;
            if (e.item == item) return KILN_OK;  // idempotent
            ++owned;
        }
        if (owned >= KILN_BUILD_MATERIALS_MAX_PER_OWNER) return KILN_ERR_BUFFER_TOO_SMALL;
        list.push_back({owner, item});
        rebuild_locked(shape);
        return KILN_OK;
    }

    KilnResult remove(KilnOwner owner, uint32_t shape, uint32_t item) {
        if (!owner || shape >= KILN_BUILD_SHAPE_COUNT) return KILN_ERR_INVALID_ARGUMENT;
        std::lock_guard lock(mu_);
        auto& list = entries_[shape];
        const size_t before = list.size();
        list.erase(std::remove_if(list.begin(), list.end(), [&](const Entry& e) {
            return e.owner == owner && (item == 0 || e.item == item);
        }), list.end());
        if (list.size() == before) return KILN_ERR_NOT_FOUND;
        rebuild_locked(shape);
        return KILN_OK;
    }

    void retire(KilnOwner owner) {
        if (!owner) return;
        std::lock_guard lock(mu_);
        for (uint32_t shape = 0; shape < KILN_BUILD_SHAPE_COUNT; ++shape) {
            auto& list = entries_[shape];
            const size_t before = list.size();
            list.erase(std::remove_if(list.begin(), list.end(), [&](const Entry& e) {
                return e.owner == owner;
            }), list.end());
            if (list.size() != before) rebuild_locked(shape);
        }
    }

    void clear() {
        std::lock_guard lock(mu_);
        for (uint32_t shape = 0; shape < KILN_BUILD_SHAPE_COUNT; ++shape) {
            entries_[shape].clear();
            merged_[shape].reset();
        }
        any_.store(false, std::memory_order_release);
    }

    KilnResult get(KilnOwner owner, uint32_t shape, uint32_t* out_items, uint32_t capacity,
                   uint32_t* out_count) const {
        if (out_count) *out_count = 0;
        if (!out_count || shape >= KILN_BUILD_SHAPE_COUNT || (capacity > 0 && !out_items))
            return KILN_ERR_INVALID_ARGUMENT;
        std::vector<uint32_t> copy;
        {
            std::lock_guard lock(mu_);
            if (owner != 0) {
                for (const auto& e : entries_[shape]) {
                    if (e.owner == owner) copy.push_back(e.item);
                }
            } else if (merged_[shape]) {
                copy = *merged_[shape];
            }
        }
        const uint32_t total = static_cast<uint32_t>(std::min<size_t>(copy.size(), UINT32_MAX));
        *out_count = total;
        const uint32_t n = std::min(total, capacity);
        if (n) std::memcpy(out_items, copy.data(), static_cast<size_t>(n) * sizeof(uint32_t));
        return total > capacity ? KILN_ERR_BUFFER_TOO_SMALL : KILN_OK;
    }

    std::shared_ptr<const std::vector<uint32_t>> snapshot(uint32_t shape) const {
        if (shape >= KILN_BUILD_SHAPE_COUNT) return nullptr;
        std::lock_guard lock(mu_);
        return merged_[shape];
    }

    uint32_t merged_count(uint32_t shape) const {
        if (shape >= KILN_BUILD_SHAPE_COUNT) return 0;
        std::lock_guard lock(mu_);
        return merged_[shape] ? static_cast<uint32_t>(merged_[shape]->size()) : 0;
    }

    bool contains(uint32_t shape, uint32_t item) const {
        if (!item || shape >= KILN_BUILD_SHAPE_COUNT || !has_any()) return false;
        std::lock_guard lock(mu_);
        const auto& snap = merged_[shape];
        if (!snap) return false;
        return std::find(snap->begin(), snap->end(), item) != snap->end();
    }
};

inline bool selector_row_source_zero(const SelectorRow& r) noexcept {
    for (uint8_t b : r.source) {
        if (b != 0) return false;
    }
    return true;
}

// Strips zero-stock, zero-source rows previously appended by Kiln from `rows` before vanilla MaterialSelector runs, so
// modes that keep prior rows (mode 0 active group, mode 3) drop removed or retired mod materials cleanly without
// affecting any vanilla row (including recently spent mode 0 rows, which keep their container source). Preserves
// selection by item identity when it remains in `rows`.
inline void strip_injected_build_rows(std::vector<SelectorRow>& rows, const std::vector<uint32_t>& previously_added,
                                      uint64_t& selected, uint8_t& has_selected, uint32_t& out_entry_selected) {
    out_entry_selected = (has_selected && selected < rows.size()) ? rows[static_cast<size_t>(selected)].item : 0;
    if (previously_added.empty() || rows.empty()) return;
    size_t keep = 0;
    uint64_t next_sel = 0;
    uint8_t next_valid = 0;
    for (size_t i = 0; i < rows.size(); ++i) {
        const auto& r = rows[i];
        const bool was_ours = r.count == 0 && selector_row_source_zero(r) &&
            std::find(previously_added.begin(), previously_added.end(), r.item) != previously_added.end();
        if (was_ours) continue;
        if (keep != i) rows[keep] = r;
        if (out_entry_selected && r.item == out_entry_selected && !next_valid) {
            next_sel = keep;
            next_valid = 1;
        }
        ++keep;
    }
    rows.resize(keep);
    selected = next_sel;
    has_selected = next_valid;
}

// Appends missing mod materials (stock 0, empty source) into `rows` up to `capacity`. Existing vanilla rows keep their
// real stock, source, and position. Records only the newly appended items in `out_appended`. If no row is selected yet
// and `entry_selected` is now present, restores selection by identity (covers currentOnly/groups2 builds where the
// parent does not run AmmoFinalizer a second time).
inline void append_build_material_rows(std::vector<SelectorRow>& rows, uint64_t capacity,
                                       const std::vector<uint32_t>& items, uint64_t& selected, uint8_t& has_selected,
                                       uint32_t entry_selected, std::vector<uint32_t>& out_appended) {
    out_appended.clear();
    if (items.empty()) return;
    const uint64_t limit = std::min<uint64_t>(capacity, 65535u);
    for (uint32_t item : items) {
        if (!item) continue;
        const bool present = std::any_of(rows.begin(), rows.end(),
                                         [item](const SelectorRow& r) { return r.item == item; });
        if (present) continue;
        if (rows.size() >= limit) break;
        SelectorRow row{};
        row.item = item;
        row.count = 0;
        rows.push_back(row);
        out_appended.push_back(item);
    }
    if (!has_selected && entry_selected != 0) {
        for (size_t i = 0; i < rows.size(); ++i) {
            if (rows[i].item == entry_selected) {
                selected = static_cast<uint64_t>(i);
                has_selected = 1;
                break;
            }
        }
    }
}

}  // namespace kiln::tools
