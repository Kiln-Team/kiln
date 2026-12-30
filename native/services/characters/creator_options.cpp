// SPDX-License-Identifier: MIT
// gate: binder localUi (client creator/barber BaseDynamicArray<Option56, 64> growth via pooled tagged allocator; never reaches another player)
// creator.options (LIMITS.md row 4, DESIGN.md "Creator and barber choices", PLAN-1.md §1d):
// Overrides ui/OptionArrayResize on clients where feature ui.creator_options resolves (all 7 measured clients,
// independent of ui.character_editor.native). Clean games (<= 64 options per tab) pass through untouched.
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>

#include "creator_options.h"
#include "creator_options_core.h"
#include "game_functions/ui.g.h"

namespace kiln::creatoropts {
namespace {

namespace gf = kiln::gate::functions;

constexpr uintptr_t kMinUserAddr = 0x10000;  // kiln-game-value: not a game value: Win64 null-guard page floor

const KilnApi* g_api = nullptr;
KilnOwner g_owner = 0;
Layout g_layout{};
PooledAllocator g_alloc{};  // trivially destructible static; lives for process duration so freed tabs never dangle
OptionsController& g_ctrl = *new OptionsController();
gf::Subscription& g_resize_sub = *new gf::Subscription();

std::atomic<bool> g_active{false};
std::atomic<bool> g_logged_expanded{false};
std::atomic<bool> g_logged_refused{false};
std::atomic<bool> g_logged_oom{false};
thread_local bool t_in_direct_resize = false;

KilnStr ks(const char* s) noexcept { return KilnStr{s, s ? std::strlen(s) : 0}; }

void logf(int level, const char* fmt, ...) {
    if (!g_api || !g_api->log) return;
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    const int n = std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n > 0)
        g_api->log(g_owner, level, KilnStr{buf, static_cast<size_t>(std::min<int>(n, static_cast<int>(sizeof(buf) - 1)))});
}

bool cst(const char* name, int64_t* out) { return g_api && g_api->constant && g_api->constant(ks(name), out) == KILN_OK; }

const KilnGateFunctionsApi* gf_api() noexcept {
    if (const auto* t = gf::bound()) return t;
    if (g_api && g_api->size >= offsetof(KilnApi, service) + sizeof(g_api->service) && g_api->service)
        return gf::bind_from(g_api);
    return nullptr;
}

const KilnLimitsInternalApi* query_limits_api() noexcept {
    if (!g_api || g_api->size < offsetof(KilnApi, service) + sizeof(g_api->service) || !g_api->service) return nullptr;
    return static_cast<const KilnLimitsInternalApi*>(
        g_api->service(KilnStr{KILN_LIMITS_INTERNAL_SERVICE, sizeof(KILN_LIMITS_INTERNAL_SERVICE) - 1},
                       KILN_LIMITS_INTERNAL_VERSION));
}

__declspec(noinline) bool seh_read(uintptr_t addr, void* dst, size_t n, void*) {
    if (addr < kMinUserAddr || !dst) return false;
    __try {
        std::memcpy(dst, reinterpret_cast<const void*>(addr), n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

__declspec(noinline) bool seh_write(uintptr_t addr, const void* src, size_t n, void*) {
    if (addr < kMinUserAddr || !src) return false;
    __try {
        std::memcpy(reinterpret_cast<void*>(addr), src, n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

uint8_t op_call_original(void* user) {
    auto* ev = static_cast<gf::ui::optionArrayResize::OverrideEvent*>(user);
    return (ev && ev->call_original() == KILN_OK) ? ev->result() : 0u;
}

void hk_option_array_resize(gf::ui::optionArrayResize::OverrideEvent& ev) {
    // Every tab the game takes down comes through here with 0, ten or more a frame while the page is open.
    if (!ev.list || t_in_direct_resize || ev.newCapacity <= static_cast<uint64_t>(g_layout.room)) {
        (void)ev.call_original();
        return;
    }
    if (const auto* lim = query_limits_api()) g_ctrl.attach_limits(lim, g_owner);

    MemoryOps ops{};
    ops.read_mem = &seh_read;
    ops.write_mem = &seh_write;
    ops.call_original = &op_call_original;
    ops.user = &ev;

    const ResizeStats st =
        g_ctrl.on_resize(reinterpret_cast<uintptr_t>(ev.list), ev.newCapacity, ev.canFail, g_layout, g_alloc, ops);
    ev.set_result(st.result);

    switch (st.outcome) {
        case ResizeOutcome::InstalledAndGrew:
        case ResizeOutcome::GrewExistingKiln:
            if (!g_logged_expanded.exchange(true, std::memory_order_relaxed)) {
                logf(KILN_LOG_INFO,
                     "creator.options: extended creator/barber tab option list %lld -> %llu options via pooled allocator",
                     static_cast<long long>(g_layout.room), static_cast<unsigned long long>(st.new_cap));
            }
            break;
        case ResizeOutcome::RefusedByLimits:
        case ResizeOutcome::RefusedNoLimits:
        case ResizeOutcome::RefusedMax:
            if (!g_logged_refused.exchange(true, std::memory_order_relaxed)) {
                logf(KILN_LOG_WARN,
                     "creator.options: refused option-list growth to %llu (outcome %u, code %u); keeping stock %lld options",
                     static_cast<unsigned long long>(st.new_cap), static_cast<unsigned>(st.outcome), st.refusal_code,
                     static_cast<long long>(g_layout.room));
            }
            break;
        case ResizeOutcome::RefusedOom:
            if (!g_logged_oom.exchange(true, std::memory_order_relaxed)) {
                logf(KILN_LOG_WARN,
                     "creator.options: pooled allocation failed growing option list to %llu; keeping previous options intact",
                     static_cast<unsigned long long>(st.new_cap));
            }
            break;
        default:
            break;
    }
}

bool load_layout(Layout* out) {
    Layout L{};
    int64_t room8 = -1;
    if (!cst("ui/optarr.cap", &L.cap) || !cst("ui/optarr.alloc", &L.alloc) || !cst("ui/optarr.room", &L.room) ||
        !cst("ui/optarr.room8", &room8) || !cst("ui/optarr.buf", &L.buf) || !cst("ui/optarr.stride", &L.stride) ||
        !cst("ui/optarr.alloc_slot", &L.alloc_slot) || !cst("ui/optarr.free_slot", &L.free_slot))
        return false;
    if (room8 != L.room || !L.valid()) return false;
    *out = L;
    return true;
}

}  // namespace

void initialize(const KilnApi* api, KilnOwner owner) {
    g_api = api;
    g_owner = owner;
    if (!api || !api->feature || api->size < offsetof(KilnApi, side) + sizeof(api->side) || !api->side ||
        api->side() != KILN_SIDE_CLIENT)
        return;

    if (!api->feature(ks("ui.creator_options"))) return;
    Layout L{};
    if (!load_layout(&L)) {
        logf(KILN_LOG_WARN, "creator.options: feature ui.creator_options layout mismatch; keeping stock 64-option tabs");
        return;
    }

    const KilnGateFunctionsApi* gf = gf_api();
    if (!gf || !gf::ui::optionArrayResize::is_resolved(gf)) {
        logf(KILN_LOG_WARN, "creator.options: ui.optionArrayResize unresolved; keeping stock 64-option tabs");
        return;
    }

    if (!init_allocator(g_alloc, L)) {
        logf(KILN_LOG_WARN, "creator.options: pooled allocator init failed; keeping stock 64-option tabs");
        return;
    }

    g_layout = L;
    if (const auto* lim = query_limits_api()) g_ctrl.attach_limits(lim, owner);

    g_resize_sub = gf::ui::optionArrayResize::override_fn(gf, owner, &hk_option_array_resize, 0, KILN_GF_SUB_CHECKED,
                                                          "ui.optionArrayResize");
    if (!g_resize_sub.ok()) {
        g_resize_sub.reset();
        logf(KILN_LOG_WARN, "creator.options: failed to install checked OptionArrayResize hook; keeping stock 64-option tabs");
        return;
    }
    g_active.store(true, std::memory_order_release);
    logf(KILN_LOG_INFO, "creator.options: dynamic creator/barber option-list room active (stock %lld options per tab)",
         static_cast<long long>(g_layout.room));
}

void shutdown() {
    g_active.store(false, std::memory_order_release);
    g_resize_sub.reset();
    g_ctrl.on_menu_ended();
    (void)drain_idle(g_alloc);
}

bool active() noexcept { return g_active.load(std::memory_order_acquire); }

bool grow_option_list(uintptr_t options_arr_addr, uint64_t min_cap) noexcept {
    if (!active() || !options_arr_addr || min_cap > kMaxOptionsCapacity) return false;
    uint64_t cur_cap = 0;
    if (!seh_read(options_arr_addr + static_cast<uintptr_t>(g_layout.cap), &cur_cap, sizeof(cur_cap), nullptr))
        return false;
    if (cur_cap >= min_cap) return true;
    uint64_t target = std::max<uint64_t>(cur_cap, static_cast<uint64_t>(g_layout.room));
    while (target < min_cap) {
        if (target >= kMaxOptionsCapacity) {
            target = kMaxOptionsCapacity;
            break;
        }
        target *= 2;
    }
    if (target < min_cap) return false;
    const KilnGateFunctionsApi* gf = gf_api();
    if (!gf) return false;
    if (const auto* lim = query_limits_api()) g_ctrl.attach_limits(lim, g_owner);

    struct DirectCtx {
        const KilnGateFunctionsApi* gf;
        uintptr_t list;
        uint64_t target;
    } dctx{gf, options_arr_addr, target};

    MemoryOps ops{};
    ops.read_mem = &seh_read;
    ops.write_mem = &seh_write;
    ops.call_original = [](void* u) -> uint8_t {
        auto* c = static_cast<DirectCtx*>(u);
        t_in_direct_resize = true;
        const auto r =
            gf::ui::optionArrayResize::call_unhooked(c->gf, g_owner, reinterpret_cast<void*>(c->list), c->target, uint8_t{1});
        t_in_direct_resize = false;
        return (r.ok() && r.value != 0) ? 1u : 0u;
    };
    ops.user = &dctx;

    const ResizeStats st = g_ctrl.on_resize(options_arr_addr, target, 1u, g_layout, g_alloc, ops);
    return st.result != 0;
}

void observe_tab_peak(uint64_t peak_emitted, uint64_t peak_cap) noexcept {
    if (!active()) return;
    if (const auto* lim = query_limits_api()) g_ctrl.attach_limits(lim, g_owner);
    g_ctrl.observe_peak(peak_emitted, peak_cap, static_cast<uint64_t>(g_layout.room));
}

void on_menu_ended() noexcept {
    if (!active()) return;
    g_ctrl.on_menu_ended();
}

}  // namespace kiln::creatoropts
