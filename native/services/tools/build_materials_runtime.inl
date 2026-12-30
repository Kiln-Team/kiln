// SPDX-License-Identifier: MIT
// Included in presentation.cpp right after ammo_runtime.inl: shares its one checked selector tap pair
// (tools/MaterialSelectorBody / Done), its layout of the game's lists, its guarded reads and its owner retirement.
// Each pass of the game's list builder starts without Kiln's rows (before) and gets them at its end (apply), so the game
// itself only ever works on its own rows. With no mod listing a material, a pass costs two atomic loads.
namespace build_materials {
using namespace kiln::tools;
using Frame = kiln::tools::BuildMaterialsFrame;

BuildMaterialRegistry registry;
std::atomic<bool> ready{}, faulted{}, fault_reported{};
std::atomic<bool> rows_out{};  // one of the game's lists may hold rows of ours
std::array<std::atomic<uint32_t>, KILN_BUILD_SHAPE_COUNT> left_out{};
std::array<bool, KILN_BUILD_SHAPE_COUNT> left_out_said{};  // the post tick's
std::atomic<bool> left_out_pending{};

bool failed() noexcept { return faulted.load(std::memory_order_acquire); }
bool take_fault_report() noexcept { return failed() && !fault_reported.exchange(true, std::memory_order_acq_rel); }
bool available() noexcept { return ready.load(std::memory_order_acquire) && !failed(); }

struct List {
    SelectorRow* data{};
    uint64_t capacity{}, selected{};
    uint8_t valid{};
    std::vector<SelectorRow> rows;
    std::vector<uint32_t> items;
};
thread_local List scratch;

bool read_list(const SelectorGroup* group, List& out) {
    uint64_t count = 0;
    if (!ammo::read(out.data, &group->data) || !ammo::read(count, &group->count) ||
        !ammo::read(out.capacity, &group->capacity) || count > out.capacity || out.capacity > 65535u ||
        (!out.data && count) || !ammo::read(out.selected, ammo::selected_cell(group)) ||
        !ammo::read(out.valid, ammo::valid_cell(group)))
        return false;
    out.rows.resize(static_cast<size_t>(count));
    return !count || copy_game_value(out.rows.data(), out.data, out.rows.size() * sizeof(SelectorRow));
}

// Rows from first on, then how many of them count.
bool write_list(SelectorGroup* group, const List& list, size_t first, size_t count) {
    const uint64_t n = count;
    return (first >= list.rows.size() || copy_game_value(list.data + first, list.rows.data() + first,
                                                         (list.rows.size() - first) * sizeof(SelectorRow))) &&
           copy_game_value(&group->count, &n, sizeof n) &&
           copy_game_value(ammo::selected_cell(group), &list.selected, sizeof list.selected) &&
           copy_game_value(ammo::valid_cell(group), &list.valid, sizeof list.valid);
}

void before(Frame& frame, SelectorGroup* groups, uint8_t current_only) noexcept try {
    if (!rows_out.load(std::memory_order_acquire) && !registry.has_any()) return;
    if (!available() || !groups) return;
    uint8_t active = 7;
    if (current_only && !ammo::read(active, reinterpret_cast<const uint8_t*>(groups) + ammo::layout.active)) return;
    bool clean = !current_only;
    for (uint32_t shape = 0; shape < KILN_BUILD_SHAPE_COUNT; ++shape) {
        if (current_only && active != kBuildShapeGroup[shape]) continue;
        auto* group = ammo::group_at(groups, kBuildShapeGroup[shape]);
        if (!read_list(group, scratch)) {
            clean = false;
            continue;
        }
        size_t count = 0;
        const size_t first = take_added_rows(scratch.rows, count, scratch.selected, scratch.valid, frame.selected[shape]);
        if (first < scratch.rows.size() && !write_list(group, scratch, first, count)) {
            faulted.store(true, std::memory_order_release);
            return;
        }
        frame.rebuild[shape] = true;
    }
    if (clean) rows_out.store(false, std::memory_order_release);
} catch (...) {
    faulted.store(true, std::memory_order_release);
}

bool apply(Frame& frame, SelectorGroup* groups) noexcept try {
    if (frame.applied) return true;
    frame.applied = true;
    if (!groups || !registry.has_any() || !available()) return true;
    for (uint32_t shape = 0; shape < KILN_BUILD_SHAPE_COUNT; ++shape) {
        if (!frame.rebuild[shape]) continue;
        const auto items = registry.snapshot(shape);
        auto* group = ammo::group_at(groups, kBuildShapeGroup[shape]);
        if (!items || !read_list(group, scratch)) continue;
        const size_t first = scratch.rows.size();
        const size_t missing = add_material_rows(scratch.rows, scratch.capacity, *items, scratch.items, scratch.selected,
                                                 scratch.valid, frame.selected[shape]);
        if (missing && left_out[shape].exchange(static_cast<uint32_t>(missing), std::memory_order_acq_rel) != missing)
            left_out_pending.store(true, std::memory_order_release);
        if (first == scratch.rows.size() && !frame.selected[shape]) continue;
        if (first < scratch.rows.size()) rows_out.store(true, std::memory_order_release);
        if (!write_list(group, scratch, first, scratch.rows.size())) {
            faulted.store(true, std::memory_order_release);
            return false;
        }
    }
    return true;
} catch (...) {
    faulted.store(true, std::memory_order_release);
    return false;
}

// From the client's post tick, never from the list builder: once per list, that not everything fits.
void report_left_out() {
    if (!left_out_pending.load(std::memory_order_acquire) || !left_out_pending.exchange(false) || !api || !api->log) return;
    constexpr const char* names[KILN_BUILD_SHAPE_COUNT] = {"terrain", "wall", "roof"};
    for (uint32_t shape = 0; shape < KILN_BUILD_SHAPE_COUNT; ++shape) {
        const uint32_t n = left_out[shape].load(std::memory_order_acquire);
        if (!n || std::exchange(left_out_said[shape], true)) continue;
        char line[256];
        const int len = std::snprintf(line, sizeof line,
            "tools: the build menu's %s list is full: %u of the materials mods added to it are not shown. The player's own "
            "materials come first, then the added ones in the order they were added.", names[shape], n);
        if (len > 0) api->log(parent_owner, KILN_LOG_WARN, {line, std::min<size_t>(static_cast<size_t>(len), sizeof line - 1)});
    }
}

bool keep_zero_stock(uint32_t group_index, uint32_t item) noexcept {
    uint32_t shape = 0;
    return available() && build_shape_from_group(group_index, shape) && registry.contains(shape, item);
}

uint32_t extra_count(uint32_t group_index) noexcept {
    uint32_t shape = 0;
    return available() && registry.has_any() && build_shape_from_group(group_index, shape) ? registry.merged_count(shape) : 0;
}

void retire(KilnOwner owner) {
    if (registry.has_any()) registry.retire(owner);
}

KilnResult KILN_CALL api_add(KilnOwner owner, uint32_t shape, uint32_t item) {
    if (!owner || !item || shape >= KILN_BUILD_SHAPE_COUNT) return KILN_ERR_INVALID_ARGUMENT;
    if (!ammo::live_owner(owner)) return KILN_ERR_REVOKED;
    if (!available()) return KILN_ERR_UNAVAILABLE;
    try {
        const KilnResult rc = registry.add(owner, shape, item);
        if (rc != KILN_OK || ammo::live_owner(owner)) return rc;
        registry.retire(owner);  // the mod unloaded meanwhile
        return KILN_ERR_REVOKED;
    } catch (...) {
        return KILN_ERR_UNAVAILABLE;
    }
}

KilnResult KILN_CALL api_remove(KilnOwner owner, uint32_t shape, uint32_t item) {
    try {
        return registry.remove(owner, shape, item);
    } catch (...) {
        return KILN_ERR_UNAVAILABLE;
    }
}

KilnResult KILN_CALL api_get(KilnOwner owner, uint32_t shape, uint32_t* out_items, uint32_t capacity,
                             uint32_t* out_count) {
    return registry.get(owner, shape, out_items, capacity, out_count);
}

void start() {
    faulted.store(false, std::memory_order_release);
    fault_reported.store(false, std::memory_order_release);
    left_out_said = {};
    for (auto& n : left_out) n.store(0, std::memory_order_relaxed);
    ready.store(true, std::memory_order_release);
}

void stop() {
    ready.store(false, std::memory_order_release);
    rows_out.store(false, std::memory_order_release);
    registry.clear();
}

const KilnBuildMaterialsApi table{{sizeof(KilnBuildMaterialsApi), KILN_BUILD_MATERIALS_VERSION}, &api_add,
                                  &api_remove, &api_get};
}  // namespace build_materials
