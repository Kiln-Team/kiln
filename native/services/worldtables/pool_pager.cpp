// SPDX-License-Identifier: MIT
// gate: binder materials (pages building-material pools past 64/105 on clients via kiln.gate.functions; never entry-hooks MaterialSelector; armed only when a served pool exceeds native_width)
// See pool_pager.h.
// Hook topology (client-only, installed ONLY when at least one served building-material pool exceeds native_width):
//  - build.materialPoolLookup (after): rewrites {data, count} span before MaterialPoolCacheFill's stack loop to a
//    thread_local active-page slice (<= native_width).
//  - tools.materialSelector (tap_body / tap_done paired by RSP; NEVER entry-hooked so Building Tools 0.34.0/0.35.2
//    sees original entry bytes): brackets gather frames and syncs selection after AmmoFinalizer.
//  - build.clientMaterialRowAdd (before + cancel): intercepts all appends/stock merges into paged groups 2..5 before
//    SelectorGroup's inline overflow trap (including stations.cpp linked building stock via StockRowsRet).
//  - ui.ammoFinalizer (before): finalizes staged rows for rebuilt paged groups 2..5 and writes the active page slice.
//  - ui.ammoCycle (before + cancel): steps across the full backing list across page boundaries and returns the real
//    unchanged ItemId in {status=0, 0, item}.
//  - ui.ammoPick (observe): tracks direct picks (including crosshair eyedropper) and flips active_page to that item.
//  - tools.materialPreview (before / after): defensively bounds group->count to preview_cap if any caller passes more.
#include "pool_pager.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <mutex>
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

struct RowRecord {
    uint32_t item;
    uint32_t count;
    uint32_t has_instance;
};
// kiln-game-value: sigdb build/client.MaterialRowAdd record ({item, count, has_instance})
static_assert(sizeof(RowRecord) == 12);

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
Pager g_pager;
pool_room::Layout g_layout{};
int64_t g_group_active_off = 0;
std::array<uintptr_t, 2> g_known_bases{};  // address tokens only; never dereferenced outside hooks
std::atomic<bool> g_armed{false};
std::atomic<bool> g_faulted{false};
std::atomic<uint32_t> g_native_width{pool_room::kFallbackCapacity};
const KilnApi* g_api = nullptr;
KilnOwner g_owner = 0;

// Installed subscriptions in arm order; disarmed in reverse order.
ManualSub g_lookup_after_sub;
ManualSub g_preview_before_sub;
ManualSub g_preview_after_sub;
ManualSub g_pick_observe_sub;
ManualSub g_cycle_before_sub;
ManualSub g_finalizer_before_sub;
ManualSub g_selector_done_sub;
ManualSub g_selector_body_sub;
ManualSub g_row_add_before_sub;

struct GatherSlot;
thread_local GatherSlot* t_gather_head = nullptr;

struct GatherSlot {
    GatherFrame frame;
    GatherSlot* prev = nullptr;

    GatherSlot(uintptr_t ptr, bool cur_only) noexcept : prev(t_gather_head) {
        frame.reset(ptr, cur_only);
        t_gather_head = this;
    }
    ~GatherSlot() noexcept {
        if (t_gather_head == this) t_gather_head = prev;
    }
    GatherSlot(const GatherSlot&) = delete;
    GatherSlot& operator=(const GatherSlot&) = delete;
};

thread_local kiln::MidFrames<GatherSlot> t_gather;
thread_local std::array<uint32_t, kMaxActiveSlice + 1> t_lookup_slice{};
thread_local std::vector<uint32_t> t_lookup_copy;

struct PreviewClamp {
    void* group{};
    uint64_t saved_count{};
};
struct PreviewClampStack {
    std::array<PreviewClamp, 8> items{};
    size_t depth = 0;
    void push(void* g, uint64_t c) noexcept {
        if (depth < items.size()) items[depth++] = {g, c};
    }
    PreviewClamp* top() noexcept { return depth ? &items[depth - 1] : nullptr; }
    void pop() noexcept {
        if (depth) --depth;
    }
};
thread_local PreviewClampStack t_preview_clamps;

KilnStr ks(const char* s) noexcept { return KilnStr{s, std::strlen(s)}; }

void log_fault_once(const char* where) noexcept {
    if (g_faulted.exchange(true, std::memory_order_acq_rel)) return;
    if (!g_api || !g_api->log || !g_owner) return;
    char buf[256];
    const int n = std::snprintf(
        buf, sizeof buf,
        "worldtables: material pool paging faulted in %s; falling back to native unpaged selector behavior", where);
    if (n > 0) g_api->log(g_owner, KILN_LOG_WARN, KilnStr{buf, std::min<size_t>(size_t(n), sizeof buf - 1)});
}

bool safe_copy(void* dst, const void* src, size_t len) noexcept {
    if (!dst || !src) return false;
    __try {
        std::memcpy(dst, src, len);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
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

void remember_base_locked(uintptr_t base) noexcept {
    if (!base) return;
    if (g_known_bases[0] == base || g_known_bases[1] == base) return;
    g_known_bases[1] = g_known_bases[0];
    g_known_bases[0] = base;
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

bool find_known_group_locked(uintptr_t group_addr, uint32_t* out_group) noexcept {
    for (uintptr_t base : g_known_bases) {
        if (group_index_from_ptr(group_addr, base, out_group)) return true;
    }
    return false;
}

bool read_selected_item(const uint8_t* grp, uint32_t* out_item, uint64_t* out_sel = nullptr,
                        uint8_t* out_valid = nullptr) noexcept {
    GroupHeader hdr{};
    uint64_t sel = 0;
    uint8_t valid = 0;
    if (!safe_read(hdr, grp) || !safe_read(sel, grp + g_layout.selector_selected) ||
        !safe_read(valid, grp + g_layout.selector_valid))
        return false;
    if (out_sel) *out_sel = sel;
    if (out_valid) *out_valid = valid;
    if (!valid || !hdr.data || sel >= hdr.count || hdr.count > 4096) {
        if (out_item) *out_item = 0;
        return true;
    }
    uint32_t item = 0;
    if (!safe_read(item, &hdr.data[sel].item)) return false;
    if (out_item) *out_item = item;
    return true;
}

bool write_group_slice(uint8_t* grp, const SelectorRow* rows, uint32_t count, uint64_t sel, uint8_t valid) noexcept {
    GroupHeader hdr{};
    if (!safe_read(hdr, grp)) return false;
    if (count > hdr.capacity || (count && !hdr.data)) return false;
    if (count && !safe_copy(hdr.data, rows, static_cast<size_t>(count) * sizeof(SelectorRow))) return false;
    const uint64_t cnt = count;
    return safe_write(&reinterpret_cast<GroupHeader*>(grp)->count, cnt) &&
           safe_write(grp + g_layout.selector_selected, sel) &&
           safe_write(grp + g_layout.selector_valid, valid);
}

void finalize_frame_locked(GatherFrame& f) noexcept {
    if (f.finalized || !f.groups_ptr) return;
    f.finalized = true;
    std::array<SelectorRow, kMaxActiveSlice + 1> slice{};
    for (uint32_t g = kFirstMaterialGroup; g <= kLastMaterialGroup; ++g) {
        if (!f.rebuilding[g]) continue;
        uint8_t* const grp = group_ptr(f.groups_ptr, g);
        GroupHeader hdr{};
        uint8_t mode = f.mode[g];
        if (!safe_read(hdr, grp)) {
            log_fault_once("finalize");
            return;
        }
        (void)safe_read(mode, grp + g_layout.selector_mode);
        const uint32_t cap = static_cast<uint32_t>(std::min<uint64_t>(hdr.capacity, kMaxActiveSlice));
        uint32_t written = 0;
        uint64_t sel = 0;
        uint8_t valid = 0;
        g_pager.finalize_group(f, g, mode, slice.data(), cap, &written, &sel, &valid);
        if (!write_group_slice(grp, slice.data(), written, sel, valid)) {
            log_fault_once("finalize_write");
            return;
        }
    }
}

bool code_clean(const KilnHooksApi* hooks, uintptr_t addr, size_t span) noexcept {
    if (!hooks || !hooks->code_state || !addr) return false;
    uint32_t state = KILN_CODE_UNKNOWN;
    uint64_t gen = 0;
    if (hooks->code_state(addr, span, &state, &gen) != KILN_OK) return false;
    return state == KILN_CODE_ORIGINAL || state == KILN_CODE_MANAGED;
}

// ---- hook callbacks -------------------------------------------------------------------------------------------------

void on_lookup_after(gf::build::materialPoolLookup::AfterEvent& ev) {
    if (!g_armed.load(std::memory_order_acquire) || g_faulted.load(std::memory_order_acquire)) return;
    if (ev.cancelled() || ev.unwinding()) return;
    auto* span = static_cast<PoolSpan*>(ev.result());
    if (!span) span = static_cast<PoolSpan*>(ev.out);
    if (!span) return;

    PoolSpan raw{};
    if (!safe_read(raw, span)) {
        log_fault_once("MaterialPoolLookup");
        return;
    }
    const uint32_t nw = g_native_width.load(std::memory_order_relaxed);
    if (!raw.data || raw.count <= nw) return;

    // Copy raw pool item IDs safely into reusable thread_local buffer (zero heap alloc after warmup).
    const size_t n_raw = static_cast<size_t>(std::min<uint64_t>(raw.count, kMaxBackingRows));
    t_lookup_copy.resize(n_raw);
    if (!safe_copy(t_lookup_copy.data(), raw.data, n_raw * sizeof(uint32_t))) {
        log_fault_once("MaterialPoolLookup_read");
        return;
    }

    uint64_t out_count = 0;
    bool sliced = false;
    {
        std::lock_guard lock(g_mu);
        sliced = g_pager.slice_for_pool_lookup(t_lookup_copy.data(), n_raw, t_lookup_slice.data(),
                                               static_cast<uint32_t>(t_lookup_slice.size()), &out_count);
    }
    if (!sliced) return;

    const PoolSpan bounded{t_lookup_slice.data(), out_count};
    if (!safe_write(span, bounded)) log_fault_once("MaterialPoolLookup_write");
}

void on_selector_body(const gf::tools::materialSelector::tap_body::Event& ev) {
    if (!g_armed.load(std::memory_order_acquire) || g_faulted.load(std::memory_order_acquire)) return;
    const uintptr_t groups_addr = reinterpret_cast<uintptr_t>(ev.groups);
    const uintptr_t frame_rsp = reinterpret_cast<uintptr_t>(ev.frameRsp);
    if (!groups_addr) return;

    uint8_t active = 7;
    if (ev.currentOnly) {
        if (!safe_read(active, reinterpret_cast<const uint8_t*>(groups_addr) + g_group_active_off)) {
            log_fault_once("MaterialSelectorBody_active");
            return;
        }
    }

    GatherSlot* slot = t_gather.enter(frame_rsp, groups_addr, ev.currentOnly != 0);
    if (!slot) return;
    GatherFrame* f = &slot->frame;

    std::lock_guard lock(g_mu);
    remember_base_locked(groups_addr);
    for (uint32_t g = kFirstMaterialGroup; g <= kLastMaterialGroup; ++g) {
        if (!g_pager.is_group_paged(g)) continue;
        if (ev.currentOnly && active != g) continue;
        uint8_t* const grp = group_ptr(groups_addr, g);
        uint8_t mode = 0;
        uint32_t cur_item = 0;
        if (!safe_read(mode, grp + g_layout.selector_mode) || !read_selected_item(grp, &cur_item)) {
            log_fault_once("MaterialSelectorBody_read");
            return;
        }
        g_pager.begin_group(*f, g, mode, cur_item);
        // Zero live count before vanilla gather so vanilla's pre-zero loop does nothing and stations.cpp sees room.
        const uint64_t zero_count = 0;
        if (!safe_write(&reinterpret_cast<GroupHeader*>(grp)->count, zero_count)) {
            log_fault_once("MaterialSelectorBody_zero");
            return;
        }
    }
}

void on_row_add_before(gf::build::clientMaterialRowAdd::BeforeEvent& ev) {
    if (!g_armed.load(std::memory_order_acquire) || g_faulted.load(std::memory_order_acquire)) return;
    GatherSlot* slot = t_gather_head;
    GatherFrame* f = slot ? &slot->frame : nullptr;
    if (!f || !f->groups_ptr || !ev.group || !ev.record) return;

    uint32_t g = 0;
    if (!group_index_from_ptr(reinterpret_cast<uintptr_t>(ev.group), f->groups_ptr, &g)) return;
    if (!f->rebuilding[g]) return;

    RowRecord rec{};
    uint8_t mode = f->mode[g];
    if (!safe_read(rec, ev.record)) {
        log_fault_once("MaterialRowAdd_read");
        return;
    }
    (void)safe_read(mode, reinterpret_cast<const uint8_t*>(ev.group) + g_layout.selector_mode);

    bool handled = false;
    {
        std::lock_guard lock(g_mu);
        handled = g_pager.record_row_add(*f, g, mode, rec.item, rec.count, rec.has_instance, ev.containerKey,
                                         static_cast<uint8_t>(ev.slot & 0xffu), ev.poolRow);
    }
    if (handled) ev.cancel();
}

void on_finalizer_before(gf::ui::ammoFinalizer::BeforeEvent& ev) {
    if (!g_armed.load(std::memory_order_acquire) || g_faulted.load(std::memory_order_acquire)) return;
    GatherSlot* slot = t_gather_head;
    GatherFrame* f = slot ? &slot->frame : nullptr;
    if (!f || !ev.groups || reinterpret_cast<uintptr_t>(ev.groups) != f->groups_ptr) return;
    std::lock_guard lock(g_mu);
    finalize_frame_locked(*f);
}

void on_selector_done(const gf::tools::materialSelector::tap_done::Event& ev) {
    const uintptr_t frame_rsp = reinterpret_cast<uintptr_t>(ev.frameRsp);
    GatherSlot* slot = t_gather.leave(frame_rsp);
    if (!slot) return;
    GatherFrame* f = &slot->frame;
    const uintptr_t groups_addr = reinterpret_cast<uintptr_t>(ev.selectorState);
    if (g_armed.load(std::memory_order_acquire) && !g_faulted.load(std::memory_order_acquire) &&
        groups_addr == f->groups_ptr) {
        std::lock_guard lock(g_mu);
        if (!f->finalized) {
            // Fallback when AmmoFinalizer was skipped or redirected (e.g. Building Tools).
            finalize_frame_locked(*f);
        } else {
            // Sync selection reconciled by ui/AmmoFinalizer.
            for (uint32_t g = kFirstMaterialGroup; g <= kLastMaterialGroup; ++g) {
                if (!f->rebuilding[g]) continue;
                uint32_t item = 0;
                uint8_t valid = 0;
                if (read_selected_item(group_ptr(groups_addr, g), &item, nullptr, &valid))
                    g_pager.sync_selection(g, item, valid != 0);
            }
        }
    }
    t_gather.pop();
}

void on_cycle_before(gf::ui::ammoCycle::BeforeEvent& ev) {
    if (!g_armed.load(std::memory_order_acquire) || g_faulted.load(std::memory_order_acquire)) return;
    if (!ev.out || !ev.group) return;
    const uintptr_t grp_addr = reinterpret_cast<uintptr_t>(ev.group);
    uint8_t* const grp = static_cast<uint8_t*>(ev.group);

    std::array<SelectorRow, kMaxActiveSlice + 1> slice{};
    CycleOutcome outcome{};
    bool handled = false;
    {
        std::lock_guard lock(g_mu);
        uint32_t g = 0;
        if (!find_known_group_locked(grp_addr, &g) || !g_pager.is_group_paged(g)) return;
        GroupHeader hdr{};
        uint64_t cur_sel = 0;
        uint8_t cur_valid = 0;
        if (!safe_read(hdr, grp) || !safe_read(cur_sel, grp + g_layout.selector_selected) ||
            !safe_read(cur_valid, grp + g_layout.selector_valid)) {
            log_fault_once("AmmoCycle_read");
            return;
        }
        const uint32_t cap = static_cast<uint32_t>(std::min<uint64_t>(hdr.capacity, kMaxActiveSlice));
        outcome = g_pager.cycle_group(g, ev.delta, cur_sel, cur_valid != 0, slice.data(), cap);
        handled = true;
    }
    if (!handled) return;

    if (outcome.status == kCycleStatusOk) {
        if (!write_group_slice(grp, slice.data(), outcome.slice_count, outcome.local_selected,
                               outcome.has_selected ? 1 : 0)) {
            log_fault_once("AmmoCycle_write");
            return;
        }
    }
    const CycleResult res{outcome.status, {0, 0, 0}, 0, outcome.item};
    if (!safe_write(ev.out, res)) {
        log_fault_once("AmmoCycle_out");
        return;
    }
    ev.cancel(ev.out);
}

void on_pick_observe(const gf::ui::ammoPick::Event& ev) {
    if (!g_armed.load(std::memory_order_acquire) || g_faulted.load(std::memory_order_acquire)) return;
    const uint32_t g = ev.category;
    if (g < kFirstMaterialGroup || g > kLastMaterialGroup || ev.item == 0) return;
    std::lock_guard lock(g_mu);
    if (ev.groups) remember_base_locked(reinterpret_cast<uintptr_t>(ev.groups));
    g_pager.on_pick(g, ev.item);
}

void on_preview_before(gf::tools::materialPreview::BeforeEvent& ev) {
    if (!g_armed.load(std::memory_order_acquire) || g_faulted.load(std::memory_order_acquire)) return;
    if (!ev.group) return;
    auto* hdr = static_cast<GroupHeader*>(ev.group);
    uint64_t cnt = 0;
    if (!safe_read(cnt, &hdr->count)) return;
    const uint64_t bounded = g_pager.bound_preview_count(cnt);
    if (cnt > bounded) {
        if (safe_write(&hdr->count, bounded)) t_preview_clamps.push(ev.group, cnt);
    }
}

void on_preview_after(gf::tools::materialPreview::AfterEvent& ev) {
    PreviewClamp* top = t_preview_clamps.top();
    if (!top || top->group != ev.group) return;
    auto* hdr = static_cast<GroupHeader*>(ev.group);
    (void)safe_write(&hdr->count, top->saved_count);
    t_preview_clamps.pop();
}

void reset_all_subs() noexcept {
    g_row_add_before_sub.reset();
    g_selector_body_sub.reset();
    g_selector_done_sub.reset();
    g_finalizer_before_sub.reset();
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
    const uintptr_t finalizer = gf::ui::ammoFinalizer::address(gf_api);
    const uintptr_t pick = gf::ui::ammoPick::address(gf_api);
    const uintptr_t cycle = gf::ui::ammoCycle::address(gf_api);

    if (!lookup || !cache_fill || !row_add || !sel_body || !sel_done || !preview || !finalizer || !pick || !cycle) {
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
        {preview, 32},   {finalizer, 32},  {pick, 32},    {cycle, 32},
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
        g_known_bases = {0, 0};
        if (!g_pager.configure(room.resolved.native_width, room.resolved.preview_width, std::move(paged_pools))) {
            // No pool exceeds native_width: clean/unpressured path installs zero hooks.
            return true;
        }
        g_native_width.store(g_pager.native_width(), std::memory_order_relaxed);
    }

    g_api = api;
    g_owner = owner;
    g_faulted.store(false, std::memory_order_release);

    auto fail = [&](const char* what) {
        reset_all_subs();
        {
            std::lock_guard lock(g_mu);
            g_pager.clear();
            g_known_bases = {0, 0};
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

    g_finalizer_before_sub.assign(
        gf_api, gf::ui::ammoFinalizer::before(gf_api, owner, &on_finalizer_before, 100, 0, "worldtables/PoolFinalizer"));
    if (!g_finalizer_before_sub) return fail("ui.ammoFinalizer");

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

    g_armed.store(true, std::memory_order_release);
    return true;
}

void disarm() noexcept {
    g_armed.store(false, std::memory_order_release);
    reset_all_subs();
    std::lock_guard lock(g_mu);
    g_pager.clear();
    g_known_bases = {0, 0};
}

bool armed() noexcept { return g_armed.load(std::memory_order_acquire) && !g_faulted.load(std::memory_order_acquire); }

}  // namespace kwt::pool_pager
