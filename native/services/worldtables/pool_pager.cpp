// SPDX-License-Identifier: MIT
// gate: binder materials (pages building-material pools past 64/105 on clients via kiln.gate.functions; never entry-hooks MaterialSelector; armed only when a served pool exceeds native_width)
#include "pool_pager.h"

#ifdef _WIN32
#include <windows.h>
#endif
#include "../tools/material_paging.h"
#include "services/kiln_client.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <mutex>
#include <optional>
#include <utility>

#include "game_functions/build.g.h"
#include "game_functions/tools.g.h"
#include "game_functions/ui.g.h"
#include "kiln_mid_frames.hpp"
#include "services/kiln_hooks.h"

namespace kwt::pool_pager {
namespace {

namespace gf = kiln::gate::functions;

struct PoolSpan {
    const uint32_t* data;
    uint64_t count;
};
// kiln-game-value: sigdb build/MaterialPoolLookup return span ({const uint32_t*, uint64_t})
static_assert(sizeof(PoolSpan) == 16);

struct GroupHeader {
    SelectorRow* data;
    uint64_t count;
    uint64_t capacity;
};
// kiln-game-value: sigdb build/pool.selector_inline (BaseDynamicArray header data/count/capacity)
static_assert(sizeof(GroupHeader) == 24);

struct CycleResult {
    uint8_t status;
    uint8_t pad[3];
    uint32_t zero;
    uint32_t item;
};
// kiln-game-value: sigdb ui/AmmoCycle return struct ({u8 status, pad, u32 item})
static_assert(sizeof(CycleResult) == 12);

struct ManualSub {
    const KilnGateFunctionsApi* api{};
    KilnHandle handle{};
    void assign(const KilnGateFunctionsApi* a, gf::Subscription&& s) noexcept {
        reset();
        if (s.ok()) {
            api = a;
            handle = s.detach();
        }
    }
    void reset() noexcept {
        if (api && handle && api->unsubscribe) api->unsubscribe(handle);
        api = nullptr;
        handle = 0;
    }
    explicit operator bool() const noexcept { return handle != 0; }
};

std::mutex g_mu;
Pager g_pager, g_current;  // input and current-only HUD passes have independent rows and order
const KilnClientApi* g_client{};
const kiln::tools::MaterialPaging* g_tools{};
uint32_t g_generation{};
pool_room::Layout g_layout{};
int64_t g_group_active_off = 0;
std::array<uintptr_t, 2> g_bases{};  // address tokens only; never dereferenced outside hooks
std::atomic<bool> g_armed{false};
std::atomic<bool> g_warned{false};
std::atomic<uint32_t> g_native_width{pool_room::kFallbackCapacity};
const KilnApi* g_api = nullptr;
KilnOwner g_owner = 0;

// Installed subscriptions in arm order; disarmed in reverse order.
ManualSub g_lookup_after_sub;
ManualSub g_preview_before_sub;
ManualSub g_preview_after_sub;
ManualSub g_pick_observe_sub;
ManualSub g_cycle_before_sub;
ManualSub g_selector_done_sub;
ManualSub g_selector_body_sub;
ManualSub g_row_add_before_sub;

thread_local std::array<uint32_t, kMaxActiveSlice + 1> t_lookup_slice{};
thread_local std::vector<uint32_t> t_lookup_copy;

KilnStr ks(const char* s) noexcept { return KilnStr{s, std::strlen(s)}; }

void log_fault_once(const char* where) noexcept {
    if (g_warned.exchange(true, std::memory_order_acq_rel)) return;
    if (!g_api || !g_api->log || !g_owner) return;
    char buf[256];
    const int n = std::snprintf(
        buf, sizeof buf,
        "worldtables: some building materials may be missing (%s). Keeping the menu within its page size.", where);
    if (n > 0) g_api->log(g_owner, KILN_LOG_WARN, KilnStr{buf, std::min<size_t>(size_t(n), sizeof buf - 1)});
}

bool safe_copy(void* dst, const void* src, size_t len) noexcept {
    if (!dst || !src) return false;
#ifdef _WIN32
    __try {
#endif
        std::memcpy(dst, src, len);
        return true;
#ifdef _WIN32
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
#endif
}

template <class T>
bool safe_read(T& out, const void* addr) noexcept {
    return safe_copy(&out, addr, sizeof(T));
}

template <class T>
bool safe_write(void* addr, const T& val) noexcept {
    return safe_copy(addr, &val, sizeof(T));
}

uint8_t* group_ptr(uintptr_t base, uint32_t g) noexcept {
    return reinterpret_cast<uint8_t*>(base + static_cast<uintptr_t>(g) * static_cast<uintptr_t>(g_layout.selector_stride));
}

bool group_index_from_ptr(uintptr_t group_addr, uintptr_t base, uint32_t* out_group) noexcept {
    const uintptr_t stride = static_cast<uintptr_t>(g_layout.selector_stride);
    if (!base || !stride || group_addr < base) return false;
    const uintptr_t diff = group_addr - base;
    if ((diff % stride) != 0) return false;
    const uintptr_t idx = diff / stride;
    if (idx >= kSelectorGroups) return false;
    *out_group = static_cast<uint32_t>(idx);
    return true;
}

bool code_clean(const KilnHooksApi* hooks, uintptr_t addr, size_t span) noexcept {
    if (!hooks || !hooks->code_state || !addr) return false;
    uint32_t state = KILN_CODE_UNKNOWN;
    uint64_t gen = 0;
    if (hooks->code_state(addr, span, &state, &gen) != KILN_OK) return false;
    return state == KILN_CODE_ORIGINAL || state == KILN_CODE_MANAGED;
}

// The selector and its finalizer work on a dynamic array. Lend them room for
// the whole gather, including station stock and other mods' rows. Restore the
// caller's actual storage before the parent copies the list or renders it.
struct Source {
    uintptr_t caller;
    uint32_t group, item, container;
    uint64_t slot;
    bool operator==(const Source&) const = default;
};
struct Work {
    GatherFrame frame;
    std::vector<Source> sources;
};
thread_local std::array<Work, 4> t_work;
struct GatherSlot;
thread_local GatherSlot* t_head{};
struct GatherSlot {
    GatherSlot* prev = t_head;
    size_t level = prev ? prev->level + 1 : 0;
    Work& work = t_work[level];
    std::array<GroupHeader, kSelectorGroups> saved{};
    GatherSlot(uintptr_t ptr, bool current) noexcept {
        work.frame.reset(ptr, current);
        work.sources.clear();
        t_head = this;
    }
    ~GatherSlot() noexcept {
        // A dropped mid-frame (unwind) must not leave a pointer into scratch.
        auto& f = work.frame;
        for (uint32_t g = kFirstMaterialGroup; g <= kLastMaterialGroup; ++g) {
            if (!f.rebuilding[g]) continue;
            auto* grp = group_ptr(f.groups_ptr, g);
            GroupHeader live{};
            if (safe_read(live, grp) && live.data == f.staged[g].data()) safe_write(grp, saved[g]);
        }
        t_head = prev;
    }
};
thread_local kiln::MidFrames<GatherSlot, 4> t_gather;

bool read_selection(uint8_t* group, const GroupHeader& h, uint32_t& item) noexcept {
    uint64_t sel{};
    uint8_t valid{};
    item = 0;
    if (!safe_read(sel, group + g_layout.selector_selected) || !safe_read(valid, group + g_layout.selector_valid))
        return false;
    return !valid || sel >= h.count || safe_read(item, &h.data[sel].item);
}

bool write_slice(uint8_t* group, const GroupHeader& h, const SelectorRow* rows, uint32_t count,
                 uint64_t sel, uint8_t valid) noexcept {
    if (count > h.capacity || (count && !safe_copy(h.data, rows, count * sizeof(SelectorRow)))) return false;
    return safe_write(group + g_layout.selector_selected, sel) && safe_write(group + g_layout.selector_valid, valid) &&
           safe_write(&reinterpret_cast<GroupHeader*>(group)->count, uint64_t(count));
}

// A new hosted world can fill caches before the first selector pass. Sample
// the client service before taking g_mu, including for a pre-gather pick.
std::optional<uint32_t> world_generation() noexcept {
    KilnClientState state{};
    state.size = sizeof state;
    if (!g_client || g_client->state(&state) != KILN_OK) return {};
    return state.generation;
}

void reset_world_locked(std::optional<uint32_t> generation) {
    if (!generation || *generation == g_generation) return;
    g_generation = *generation;
    g_pager.reset_selection();
    g_current.reset_selection();
    g_bases = {};
}

void on_lookup_after(gf::build::materialPoolLookup::AfterEvent& ev) {
    if (!g_armed.load(std::memory_order_acquire) || ev.unwinding()) return;
    // MaterialPoolCacheFill ignores RAX and reads the span at its own out
    // argument. This is still the caller's buffer if an override returns another.
    auto* span = static_cast<PoolSpan*>(ev.out);
    PoolSpan raw{};
    if (!span || !safe_read(raw, span)) return;
    const auto width = g_native_width.load(std::memory_order_relaxed);
    if (raw.data && raw.count <= width) return;
    // The caller is about to copy to its stack. Bound the original first, even
    // on cancelled calls and even when a previous gather or this copy failed.
    if (!safe_write(&span->count, raw.data ? uint64_t(width) : uint64_t(0))) {
        log_fault_once("MaterialPoolLookup");
        return;
    }
    if (!raw.data || raw.count > kMaxBackingRows) return;
    try {
        t_lookup_copy.resize(size_t(raw.count));
    } catch (...) { log_fault_once("MaterialPoolLookup_room"); return; }
    if (!safe_copy(t_lookup_copy.data(), raw.data, size_t(raw.count) * sizeof(uint32_t))) {
        log_fault_once("MaterialPoolLookup_read");
        return;
    }
    const auto generation = world_generation();
    PoolSpan bounded{t_lookup_slice.data(), 0};
    {
        std::lock_guard lock(g_mu);
        reset_world_locked(generation);
        if (!g_pager.slice_for_pool_lookup(t_lookup_copy.data(), raw.count, t_lookup_slice.data(), width,
                                           &bounded.count)) return;
    }
    if (!safe_write(span, bounded)) log_fault_once("MaterialPoolLookup_write");
}

void on_selector_body(const gf::tools::materialSelector::tap_body::Event& ev) {
    if (!g_armed.load(std::memory_order_acquire) || !ev.groups) return;
    const auto base = reinterpret_cast<uintptr_t>(ev.groups);
    auto* slot = t_gather.enter(reinterpret_cast<uintptr_t>(ev.frameRsp), base, ev.currentOnly != 0);
    if (!slot) return;
    auto& f = slot->work.frame;
    uint8_t active{};
    if (!safe_read(active, reinterpret_cast<uint8_t*>(base) + g_group_active_off)) return;
    const auto generation = world_generation();
    bool failed = false;
    try {
        std::lock_guard lock(g_mu);
        reset_world_locked(generation);
        auto& pager = f.current_only ? g_current : g_pager;
        auto& prior = g_bases[f.current_only];
        if (prior && prior != base) pager.reset_selection();
        prior = base;
        for (uint32_t g = kFirstMaterialGroup; g <= kLastMaterialGroup; ++g) {
            if (!pager.is_group_paged(g) || (f.current_only && g != active)) continue;
            auto* grp = group_ptr(base, g);
            auto& h = slot->saved[g];
            uint8_t mode{};
            uint32_t item{};
            if (!safe_read(h, grp) || !h.data || h.capacity < pager.page_size() || h.count > h.capacity ||
                h.count > kMaxBackingRows || !safe_read(mode, grp + g_layout.selector_mode) ||
                !read_selection(grp, h, item)) { failed = true; continue; }
            const auto& st = pager.group(g);
            auto& rows = f.staged[g];
            // Full passes keep the All Materials list and the active bag list
            // between calls. Only expand a previous page if it is still ours.
            const size_t start = size_t(st.active_page) * pager.page_size();
            bool resume = !f.current_only && (mode == 3 || (mode == 0 && active == g)) &&
                          mode == st.last_mode && h.count && start + h.count <= st.backing.size() &&
                          h.count == std::min<size_t>(pager.page_size(), st.backing.size() - start);
            const size_t room = std::min<size_t>(kMaxBackingRows, st.room + std::max<size_t>(h.count, pager.page_size()));
            rows.resize(std::max(room, st.backing.size()));
            if (h.count && !safe_copy(rows.data(), h.data, size_t(h.count) * sizeof(SelectorRow))) {
                failed = true; continue;
            }
            for (size_t i = 0; resume && i < h.count; ++i) resume = rows[i].item == st.backing[start+i].item;
            if (resume) std::copy(st.backing.begin(), st.backing.end(), rows.begin());
            const GroupHeader full{rows.data(), resume ? st.backing.size() : h.count, rows.size()};
            if (!safe_write(grp, full)) { failed = true; continue; }
            f.rebuilding[g] = true;
            f.mode[g] = mode;
            f.entry_selected_item[g] = item ? item : st.remembered_item;
            // A page-local index is meaningless until the game's finalizer
            // locates the equipped item by ID in this full, newly sorted list.
            safe_write(grp + g_layout.selector_valid, uint8_t(0));
        }
    } catch (...) { failed = true; }
    if (failed) log_fault_once("MaterialSelectorBody");
}

void on_row_add_before(gf::build::clientMaterialRowAdd::BeforeEvent& ev) {
    if (!g_armed.load(std::memory_order_acquire) || !ev.group || !ev.record || ev.cancelled()) return;
    GroupHeader h{};
    if (!safe_read(h, ev.group)) return;
    uint32_t g{}, item{};
    auto* slot = t_head;
    const bool known = slot && group_index_from_ptr(reinterpret_cast<uintptr_t>(ev.group),
                                                    slot->work.frame.groups_ptr, &g);
    if (known && (g < kFirstMaterialGroup || g > kLastMaterialGroup)) return;
    const bool paged = known && slot->work.frame.rebuilding[g];
    if (!paged && h.count < h.capacity) return;
    if (!safe_read(item, ev.record)) { ev.cancel(); return; }
    if (paged && ev.caller() && !ev.poolRow) {
        // Two pools may name the same item. The native inventory and chest
        // loops revisit it with the same source. Distinct slots still add.
        const Source source{ev.caller(), g, item, ev.containerKey, static_cast<uint8_t>(ev.slot)};
        auto& seen = slot->work.sources;
        if (std::find(seen.begin(), seen.end(), source) != seen.end()) { ev.cancel(); return; }
        try { seen.push_back(source); } catch (...) { log_fault_once("MaterialRowAdd"); }
    }
    if (h.count < h.capacity) return;
    // Includes missed body taps and a group already full at entry. A merge
    // needs no new storage, an append would call the null allocator.
    if (h.data && h.count == h.capacity && h.count <= kMaxBackingRows) {
        for (size_t i = 0; i < h.count; ++i) {
            uint32_t id{};
            if (safe_read(id, &h.data[i].item) && id == item) return;
        }
    }
    ev.cancel();
}

void on_selector_done(const gf::tools::materialSelector::tap_done::Event& ev) {
    const auto frame = reinterpret_cast<uintptr_t>(ev.frameRsp);
    auto* slot = t_gather.leave(frame);
    if (!slot) return;
    auto& f = slot->work.frame;
    const bool match = f.groups_ptr == reinterpret_cast<uintptr_t>(ev.selectorState);
    bool failed = !match;
    if (match && g_armed.load(std::memory_order_acquire)) {
        const bool filtered = f.rebuilding[2] && g_tools && g_tools->filter_terrain(frame, ev.selectorState);
        std::lock_guard lock(g_mu);
        auto& pager = f.current_only ? g_current : g_pager;
        std::array<SelectorRow, kMaxActiveSlice> slice;
        for (uint32_t g = kFirstMaterialGroup; g <= kLastMaterialGroup; ++g) {
            if (!f.rebuilding[g]) continue;
            auto* grp = group_ptr(f.groups_ptr, g);
            auto& rows = f.staged[g];
            const auto& original = slot->saved[g];
            GroupHeader live{};
            uint32_t selected{};
            if (!safe_read(live, grp) || live.count > live.capacity || live.count > rows.size() ||
                (live.count && !live.data) || !read_selection(grp, live, selected) ||
                (live.data != rows.data() && live.count && !safe_copy(rows.data(), live.data, live.count * sizeof(SelectorRow))) ||
                !safe_write(grp, original)) { failed = true; continue; }
            f.rebuilding[g] = false;
            rows.resize(size_t(live.count));
            if (!selected && !(g == 2 && filtered)) selected = f.entry_selected_item[g];
            uint32_t count{};
            uint64_t sel{};
            uint8_t valid{};
            pager.finish(g, f.mode[g], rows, selected, g == 2 && filtered, slice.data(), pager.page_size(),
                         &count, &sel, &valid);
            if (!write_slice(grp, original, slice.data(), count, sel, valid)) failed = true;
        }
    }
    t_gather.pop();
    if (failed) log_fault_once("MaterialSelectorDone");
}

void on_cycle_before(gf::ui::ammoCycle::BeforeEvent& ev) {
    if (!g_armed.load(std::memory_order_acquire) || !ev.out || !ev.group || ev.cancelled()) return;
    auto* grp = static_cast<uint8_t*>(ev.group);
    std::array<SelectorRow, kMaxActiveSlice> slice;
    uint32_t g{};
    std::unique_lock lock(g_mu);
    if (!group_index_from_ptr(reinterpret_cast<uintptr_t>(grp), g_bases[0], &g) || !g_pager.is_group_paged(g)) return;
    GroupHeader h{};
    uint64_t sel{};
    uint8_t valid{};
    if (!safe_read(h, grp) || h.capacity < g_pager.page_size() || !safe_read(sel, grp + g_layout.selector_selected) ||
        !safe_read(valid, grp + g_layout.selector_valid)) return;
    const auto result = g_pager.cycle_group(g, ev.delta, sel, valid && sel < h.count, slice.data(), g_pager.page_size());
    const CycleResult res{result.status, {0, 0, 0}, 0, result.item};
    if ((result.status == kCycleStatusOk && !write_slice(grp, h, slice.data(), result.slice_count,
                                                        result.local_selected, result.has_selected)) ||
        !safe_write(ev.out, res)) {
        lock.unlock();
        log_fault_once("AmmoCycle");
        return;
    }
    ev.cancel(ev.out);
}

void on_pick_observe(const gf::ui::ammoPick::Event& ev) {
    if (!g_armed.load(std::memory_order_acquire) || ev.cancelled() || !ev.groups || !ev.item) return;
    if (ev.category < kFirstMaterialGroup || ev.category > kLastMaterialGroup) return;
    const auto generation = world_generation();
    std::lock_guard lock(g_mu);
    reset_world_locked(generation);
    const auto base = reinterpret_cast<uintptr_t>(ev.groups);
    const uint32_t g = ev.category;
    if (!g_pager.is_group_paged(g) || (g_bases[0] && base != g_bases[0])) return;
    if (!g_pager.on_pick(g, ev.item) || !g_bases[0]) return;
    auto* grp = group_ptr(base, g);
    GroupHeader h{};
    if (!safe_read(h, grp) || h.capacity < g_pager.page_size()) return;
    std::array<SelectorRow, kMaxActiveSlice> slice;
    uint32_t count{};
    uint64_t sel{};
    uint8_t valid{};
    g_pager.set_page(g, g_pager.group(g).active_page, slice.data(), g_pager.page_size(), &count, &sel, &valid);
    write_slice(grp, h, slice.data(), count, sel, valid);
}

struct PreviewClamp { void* group; uint64_t count; };
thread_local std::array<PreviewClamp, 8> t_preview{};
thread_local size_t t_depth{};
void on_preview_before(gf::tools::materialPreview::BeforeEvent& ev) {
    if (!g_armed.load(std::memory_order_acquire)) return;
    auto* save = t_depth < t_preview.size() ? &t_preview[t_depth] : nullptr;
    ++t_depth;
    if (save) *save = {ev.group, 0};
    auto* h = static_cast<GroupHeader*>(ev.group);
    uint64_t count{};
    if (!h || !safe_read(count, &h->count)) return;
    const uint64_t bound = g_pager.bound_preview_count(count);
    if (bound < count && safe_write(&h->count, bound) && save) save->count = count;
}

void on_preview_after(gf::tools::materialPreview::AfterEvent& ev) {
    if (!t_depth || --t_depth >= t_preview.size()) return;
    const auto& save = t_preview[t_depth];
    if (save.group == ev.group && save.count) safe_write(&static_cast<GroupHeader*>(ev.group)->count, save.count);
}

void reset_all_subs() noexcept {
    g_row_add_before_sub.reset();
    g_selector_body_sub.reset();
    g_selector_done_sub.reset();
    g_cycle_before_sub.reset();
    g_pick_observe_sub.reset();
    g_preview_after_sub.reset();
    g_preview_before_sub.reset();
    g_lookup_after_sub.reset();
}

}  // namespace

HookProbe probe_hooks(const KilnApi* api, const pool_room::Probe& room) {
    HookProbe out;
    if (!api || !api->side || !api->feature || !api->constant || !api->service) {
        out.reason = "KilnApi query interfaces unavailable for pool paging";
        return out;
    }
    if (api->side() != KILN_SIDE_CLIENT) {
        out.reason = "dedicated server never installs pool paging hooks";
        return out;
    }
    if (!room.resolved.qualified) {
        out.reason = room.resolved.reason.empty() ? "native pool room layout did not qualify" : room.resolved.reason;
        return out;
    }
    if (!api->feature(ks("worldtables.material_pool_room")) || !api->feature(ks("ui.ammo.list")) ||
        !api->feature(ks("crafting.build_ui"))) {
        out.reason = "required sigdb features (material_pool_room, ui.ammo.list, crafting.build_ui) did not resolve";
        return out;
    }
    int64_t active_off = 0;
    if (api->constant(ks("ui/ammo.group_active"), &active_off) != KILN_OK ||
        active_off != room.layout.selector_stride * static_cast<int64_t>(kSelectorGroups)) {
        out.reason = "ui/ammo.group_active disagrees with selector stride * 7";
        return out;
    }

    const KilnGateFunctionsApi* gf_api = gf::bound() ? gf::bound() : gf::bind_from(api);
    if (!gf_api) {
        out.reason = "kiln.gate.functions is unavailable";
        return out;
    }

    const uintptr_t lookup = gf::build::materialPoolLookup::address(gf_api);
    const uintptr_t cache_fill = gf::build::materialPoolCacheFill::address(gf_api);
    const uintptr_t row_add = gf::build::clientMaterialRowAdd::address(gf_api);
    const uintptr_t sel_body = gf::tools::materialSelector::tap_body::address(gf_api);
    const uintptr_t sel_done = gf::tools::materialSelector::tap_done::address(gf_api);
    const uintptr_t preview = gf::tools::materialPreview::address(gf_api);
    const uintptr_t pick = gf::ui::ammoPick::address(gf_api);
    const uintptr_t cycle = gf::ui::ammoCycle::address(gf_api);

    if (!lookup || !cache_fill || !row_add || !sel_body || !sel_done || !preview || !pick || !cycle) {
        out.reason = "one or more paging hook symbols did not resolve through kiln.gate.functions";
        return out;
    }

    const auto* hooks =
        static_cast<const KilnHooksApi*>(api->service(ks(KILN_HOOKS_SERVICE), KILN_HOOKS_VERSION));
    if (!hooks || hooks->header.size < offsetof(KilnHooksApi, code_state) + sizeof(hooks->code_state) ||
        !hooks->code_state) {
        out.reason = "kiln.hooks code_state is unavailable";
        return out;
    }

    const std::pair<uintptr_t, size_t> checks[] = {
        {lookup, 32},    {cache_fill, 32}, {row_add, 32}, {sel_body, 7}, {sel_done, 8},
        {preview, 32},   {pick, 32},    {cycle, 32},
    };
    for (const auto& [addr, span] : checks) {
        if (!code_clean(hooks, addr, span)) {
            out.reason = "foreign code detected on one of the material pool paging hook sites";
            return out;
        }
    }

    out.ready = true;
    out.group_active_offset = active_off;
    return out;
}

bool arm(const KilnApi* api, KilnOwner owner, const pool_room::Probe& room, const HookProbe& hooks_probe,
         std::vector<PagedPoolConfig> paged_pools, std::string* why) {
    if (g_armed.load(std::memory_order_acquire)) return true;
    if (!api || !owner || !hooks_probe.ready || !room.resolved.qualified) {
        if (why) *why = hooks_probe.reason.empty() ? "pool paging prerequisites not met" : hooks_probe.reason;
        return false;
    }

    const KilnGateFunctionsApi* gf_api = gf::bound() ? gf::bound() : gf::bind_from(api);
    if (!gf_api) {
        if (why) *why = "kiln.gate.functions is unavailable";
        return false;
    }

    {
        std::lock_guard lock(g_mu);
        g_layout = room.layout;
        g_group_active_off = hooks_probe.group_active_offset;
        g_bases = {0, 0};
        if (!g_pager.configure(room.resolved.native_width, room.resolved.preview_width, std::move(paged_pools))) {
            // No pool exceeds native_width: clean/unpressured path installs zero hooks.
            return true;
        }
        g_current = g_pager;
        g_native_width.store(g_pager.native_width(), std::memory_order_relaxed);
    }

    g_client = static_cast<const KilnClientApi*>(api->service(ks(KILN_CLIENT_SERVICE), KILN_CLIENT_VERSION));
    if (g_client && (g_client->header.size < sizeof(KilnClientApi) || !g_client->state)) g_client = nullptr;
    g_tools = static_cast<const kiln::tools::MaterialPaging*>(api->service(ks(kiln::tools::material_paging_service), 1));
    if (g_tools && (g_tools->header.size < sizeof(*g_tools) || !g_tools->enable || !g_tools->filter_terrain)) g_tools = nullptr;
    g_api = api;
    g_owner = owner;
    g_warned.store(false, std::memory_order_release);

    auto fail = [&](const char* what) {
        reset_all_subs();
        {
            std::lock_guard lock(g_mu);
            g_pager.clear();
            g_current.clear();
            g_bases = {0, 0};
        }
        g_armed.store(false, std::memory_order_release);
        if (why) *why = std::string("failed to subscribe ") + what;
        return false;
    };

    // Install in safe order (consumer/exit hooks before entry/cancel hooks); roll back in reverse on any failure.
    g_lookup_after_sub.assign(
        gf_api, gf::build::materialPoolLookup::after(gf_api, owner, &on_lookup_after, 0, 0, "worldtables/PoolLookup"));
    if (!g_lookup_after_sub) return fail("build.materialPoolLookup");

    g_preview_after_sub.assign(
        gf_api, gf::tools::materialPreview::after(gf_api, owner, &on_preview_after, 50, 0, "worldtables/PoolPreview"));
    if (!g_preview_after_sub) return fail("tools.materialPreview (after)");

    g_preview_before_sub.assign(
        gf_api, gf::tools::materialPreview::before(gf_api, owner, &on_preview_before, 50, 0, "worldtables/PoolPreview"));
    if (!g_preview_before_sub) return fail("tools.materialPreview (before)");

    g_pick_observe_sub.assign(
        gf_api, gf::ui::ammoPick::observe(gf_api, owner, &on_pick_observe, 0, 0, "worldtables/PoolPick"));
    if (!g_pick_observe_sub) return fail("ui.ammoPick");

    g_cycle_before_sub.assign(
        gf_api, gf::ui::ammoCycle::before(gf_api, owner, &on_cycle_before, 0, 0, "worldtables/PoolCycle"));
    if (!g_cycle_before_sub) return fail("ui.ammoCycle");

    // NEVER entry-hook tools/MaterialSelector! Always use its checked RSP-paired mid-function taps.
    g_selector_done_sub.assign(gf_api, gf::tools::materialSelector::tap_done::observe(
                                           gf_api, owner, &on_selector_done, 100, KILN_GF_SUB_CHECKED,
                                           "worldtables/PoolSelectorDone"));
    if (!g_selector_done_sub) return fail("tools.materialSelector.done");

    g_selector_body_sub.assign(gf_api, gf::tools::materialSelector::tap_body::observe(
                                           gf_api, owner, &on_selector_body, 100, KILN_GF_SUB_CHECKED,
                                           "worldtables/PoolSelectorBody"));
    if (!g_selector_body_sub) return fail("tools.materialSelector.body");

    g_row_add_before_sub.assign(
        gf_api, gf::build::clientMaterialRowAdd::before(gf_api, owner, &on_row_add_before, 0, 0,
                                                        "worldtables/PoolRowAdd"));
    if (!g_row_add_before_sub) return fail("build.clientMaterialRowAdd");

    if (g_tools) g_tools->enable(true);
    g_armed.store(true, std::memory_order_release);
    return true;
}

void disarm() noexcept {
    g_armed.store(false, std::memory_order_release);
    reset_all_subs();
    if (g_tools) g_tools->enable(false);
    std::lock_guard lock(g_mu);
    g_pager.clear();
    g_current.clear();
    g_bases = {0, 0};
}

bool armed() noexcept { return g_armed.load(std::memory_order_acquire); }

}  // namespace kwt::pool_pager
