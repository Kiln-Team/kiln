// SPDX-License-Identifier: MIT
// Included in presentation.cpp right after ammo_runtime.inl: shares its one checked selector tap pair
// (tools/MaterialSelectorBody / Done), SelectorGroup layout, SEH-guarded copy_game_value, and owner retirement.
namespace build_materials {
using namespace kiln::tools;

constexpr size_t kMaxTrackedGroups = 16;

BuildMaterialRegistry registry;
std::atomic<bool> ready{}, faulted{}, fault_reported{};
std::mutex injected_mu;
struct TrackedGroup {
    std::vector<uint32_t> appended;
    uint64_t seen_removal_epoch = 0;
};
// Address tokens of SelectorGroup instances into which Kiln appended zero-stock rows on the previous build.
// Never dereferenced outside the live hook invocation. Cleared on client world stop and stop().
std::map<uintptr_t, TrackedGroup> injected;
std::array<std::vector<uint32_t>, KILN_BUILD_SHAPE_COUNT> ever_appended;
std::atomic<uint64_t> removal_epoch{};
std::atomic<bool> has_injected{};
KilnHandle lifecycle_handle{};

using Frame = kiln::tools::BuildMaterialsFrame;

bool failed() noexcept { return faulted.load(std::memory_order_acquire); }
bool take_fault_report() noexcept { return failed() && !fault_reported.exchange(true, std::memory_order_acq_rel); }
bool available() noexcept { return ready.load(std::memory_order_acquire) && !faulted.load(std::memory_order_acquire); }

void clear_injected() {
    std::lock_guard lock(injected_mu);
    injected.clear();
    for (auto& v : ever_appended) v.clear();
    has_injected.store(false, std::memory_order_release);
}

void note_removed() {
    if (has_injected.load(std::memory_order_acquire))
        removal_epoch.fetch_add(1, std::memory_order_acq_rel);
}

void KILN_CALL lifecycle(const KilnWorldEvent* e, void*) {
    if (e && e->kind == KILN_WORLD_CLIENT) clear_injected();
}

bool read_group(const SelectorGroup* group, SelectorRow*& data, uint64_t& count, uint64_t& capacity,
                uint64_t& selected, uint8_t& valid, std::vector<SelectorRow>& out) {
    data = nullptr;
    count = capacity = selected = 0;
    valid = 0;
    if (!group || !ammo::read(data, &group->data) || !ammo::read(count, &group->count) ||
        !ammo::read(capacity, &group->capacity) || count > capacity || capacity > 65535u || (!data && count) ||
        !ammo::read(selected, ammo::selected_cell(group)) || !ammo::read(valid, ammo::valid_cell(group)))
        return false;
    out.resize(static_cast<size_t>(count));
    if (count && !copy_game_value(out.data(), data, static_cast<size_t>(count) * sizeof(SelectorRow))) return false;
    return true;
}

bool write_group(SelectorGroup* group, SelectorRow* data, uint64_t capacity, const std::vector<SelectorRow>& rows,
                 uint64_t selected, uint8_t valid) {
    if (!group || rows.size() > capacity || (rows.size() && !data)) return false;
    if (!rows.empty() && !copy_game_value(data, rows.data(), rows.size() * sizeof(SelectorRow))) return false;
    const uint64_t n = static_cast<uint64_t>(rows.size());
    return copy_game_value(&group->count, &n, sizeof n) &&
           copy_game_value(ammo::selected_cell(group), &selected, sizeof selected) &&
           copy_game_value(ammo::valid_cell(group), &valid, sizeof valid);
}

void before(Frame& frame, SelectorGroup* groups, uint8_t current_only) noexcept try {
    frame = {};
    if (!available() || !groups) return;
    const bool active_work = registry.has_any() || has_injected.load(std::memory_order_acquire);
    if (!active_work) return;
    uint8_t active = 7;
    if (current_only && !ammo::read(active, reinterpret_cast<const uint8_t*>(groups) + ammo::layout.active)) return;
    const uint64_t epoch = removal_epoch.load(std::memory_order_acquire);
    std::vector<SelectorRow> rows;
    for (uint32_t shape = 0; shape < KILN_BUILD_SHAPE_COUNT; ++shape) {
        const uint32_t g = kBuildShapeGroup[shape];
        if (current_only && active != g) continue;
        frame.rebuild[shape] = true;
        SelectorGroup* grp = ammo::group_at(groups, g);
        const uintptr_t token = reinterpret_cast<uintptr_t>(grp);
        std::vector<uint32_t> prior;
        if (has_injected.load(std::memory_order_acquire)) {
            std::lock_guard lock(injected_mu);
            const auto it = injected.find(token);
            if (it != injected.end()) {
                prior = std::move(it->second.appended);
                if (it->second.seen_removal_epoch < epoch) {
                    prior.insert(prior.end(), ever_appended[shape].begin(), ever_appended[shape].end());
                    it->second.seen_removal_epoch = epoch;
                }
            } else if (epoch > 0 && !ever_appended[shape].empty()) {
                prior = ever_appended[shape];
                if (injected.size() >= kMaxTrackedGroups) injected.erase(injected.begin());
                injected[token] = {{}, epoch};
            }
        }
        SelectorRow* data = nullptr;
        uint64_t count = 0, capacity = 0, selected = 0;
        uint8_t valid = 0;
        if (!read_group(grp, data, count, capacity, selected, valid, rows)) continue;
        const size_t before_n = rows.size();
        strip_injected_build_rows(rows, prior, selected, valid, frame.entry_selected[shape]);
        if (rows.size() != before_n) {
            if (!write_group(grp, data, capacity, rows, selected, valid)) {
                faulted.store(true, std::memory_order_release);
                return;
            }
        }
    }
} catch (...) {
    faulted.store(true, std::memory_order_release);
}

bool apply(Frame& frame, SelectorGroup* groups) noexcept try {
    if (frame.applied || !available() || !groups) return false;
    frame.applied = true;
    if (!registry.has_any()) return true;
    const uint64_t epoch = removal_epoch.load(std::memory_order_acquire);
    std::vector<SelectorRow> rows;
    std::vector<uint32_t> appended;
    for (uint32_t shape = 0; shape < KILN_BUILD_SHAPE_COUNT; ++shape) {
        if (!frame.rebuild[shape]) continue;
        const auto snap = registry.snapshot(shape);
        if (!snap || snap->empty()) continue;
        SelectorGroup* grp = ammo::group_at(groups, kBuildShapeGroup[shape]);
        SelectorRow* data = nullptr;
        uint64_t count = 0, capacity = 0, selected = 0;
        uint8_t valid = 0;
        if (!read_group(grp, data, count, capacity, selected, valid, rows)) continue;
        const size_t before_n = rows.size();
        const uint64_t before_sel = selected;
        const uint8_t before_valid = valid;
        append_build_material_rows(rows, capacity, *snap, selected, valid, frame.entry_selected[shape], appended);
        if (rows.size() != before_n || selected != before_sel || valid != before_valid) {
            if (!write_group(grp, data, capacity, rows, selected, valid)) {
                faulted.store(true, std::memory_order_release);
                return false;
            }
        }
        if (!appended.empty()) {
            const uintptr_t token = reinterpret_cast<uintptr_t>(grp);
            std::lock_guard lock(injected_mu);
            auto& ever = ever_appended[shape];
            for (uint32_t id : appended) {
                if (ever.size() < kBuildMaterialsMaxMerged &&
                    std::find(ever.begin(), ever.end(), id) == ever.end())
                    ever.push_back(id);
            }
            if (injected.size() >= kMaxTrackedGroups && !injected.contains(token)) injected.erase(injected.begin());
            auto& entry = injected[token];
            entry.appended = std::move(appended);
            if (entry.seen_removal_epoch < epoch) entry.seen_removal_epoch = epoch;
            has_injected.store(true, std::memory_order_release);
        }
    }
    return true;
} catch (...) {
    faulted.store(true, std::memory_order_release);
    return false;
}

bool keep_zero_stock(uint32_t group_index, uint32_t item) noexcept {
    uint32_t shape = 0;
    return available() && build_shape_from_group(group_index, shape) && registry.contains(shape, item);
}

uint32_t extra_count(uint32_t group_index) noexcept {
    uint32_t shape = 0;
    return available() && build_shape_from_group(group_index, shape) ? registry.merged_count(shape) : 0;
}

void retire(KilnOwner owner) {
    registry.retire(owner);
    note_removed();
}

KilnResult KILN_CALL api_add(KilnOwner owner, uint32_t shape, uint32_t item) {
    if (!owner || !item || shape >= KILN_BUILD_SHAPE_COUNT) return KILN_ERR_INVALID_ARGUMENT;
    if (!ammo::live_owner(owner)) return KILN_ERR_REVOKED;
    if (!available()) return KILN_ERR_UNAVAILABLE;
    KilnResult rc = KILN_ERR_UNAVAILABLE;
    try {
        rc = registry.add(owner, shape, item);
    } catch (...) {
        return KILN_ERR_UNAVAILABLE;
    }
    if (rc == KILN_OK && !ammo::live_owner(owner)) {
        registry.retire(owner);
        note_removed();
        return KILN_ERR_REVOKED;
    }
    return rc;
}

KilnResult KILN_CALL api_remove(KilnOwner owner, uint32_t shape, uint32_t item) {
    if (!owner || shape >= KILN_BUILD_SHAPE_COUNT) return KILN_ERR_INVALID_ARGUMENT;
    const KilnResult rc = registry.remove(owner, shape, item);
    if (rc == KILN_OK) note_removed();
    return rc;
}

KilnResult KILN_CALL api_get(KilnOwner owner, uint32_t shape, uint32_t* out_items, uint32_t capacity,
                             uint32_t* out_count) {
    try {
        return registry.get(owner, shape, out_items, capacity, out_count);
    } catch (...) {
        if (out_count) *out_count = 0;
        return KILN_ERR_UNAVAILABLE;
    }
}

bool start() {
    if (api && api->subscribe_world && child) {
        if (api->subscribe_world(child, &lifecycle, nullptr, &lifecycle_handle) != KILN_OK) lifecycle_handle = 0;
    }
    faulted.store(false, std::memory_order_release);
    fault_reported.store(false, std::memory_order_release);
    ready.store(true, std::memory_order_release);
    return true;
}

void stop() {
    ready.store(false, std::memory_order_release);
    if (lifecycle_handle && api && api->unsubscribe) api->unsubscribe(lifecycle_handle);
    lifecycle_handle = 0;
    clear_injected();
    registry.clear();
}

const KilnBuildMaterialsApi table{{sizeof(KilnBuildMaterialsApi), KILN_BUILD_MATERIALS_VERSION}, &api_add,
                                  &api_remove, &api_get};
}  // namespace build_materials
