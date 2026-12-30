// SPDX-License-Identifier: MIT
// gate: binder definitions (the limits registry arms and owns the client altar list guard and row-96a inner-list expansion)
// gate: raw-function branch-target address limits/AltarUiNext for pre-install instruction verification
#include "altar_ui_guard.h"
#include "altar_ui_rows_core.h"

#include "game_functions/limits.g.h"
#include "services/kiln_caps.h"
#include "services/kiln_hooks.h"
#include <windows.h>
#include <atomic>
#include <cstring>
#include <string>

namespace kc::registry::altar_ui {
namespace {
namespace gf = kiln::gate::functions;
constexpr char kSite[] = "limits/AltarUiFill";
constexpr char kGuard[] = "limits.altar_ui_guard";
constexpr char kLayout[] = "limits.altar_ui_layout";
constexpr char kPagingFeature[] = "qualified/ui.altar_paging";
struct AltarUiSubs {
    gf::Subscription fill;
};
AltarUiSubs& altar_subs() {
    static auto* s = new AltarUiSubs;
    return *s;
}
AltarRowsController& rows_controller() {
    static AltarRowsController c;
    return c;
}
Layout layout{};
std::atomic<bool> active{false};
std::atomic<bool> paging_active{false};
std::atomic_flag paging_checked{};
uintptr_t guard_site = 0;
unsigned long main_thread = 0;
const KilnApi* notice_api = nullptr;
KilnOwner notice_owner = 0;
std::atomic_flag notice_posted{};

KilnStr str(const char* s) { return {s, std::strlen(s)}; }

#if defined(_MSC_VER) || (defined(__clang__) && defined(_WIN32))
__declspec(noinline)
#endif
bool seh_read(uintptr_t addr, void* dst, size_t n, void*) noexcept {
    if (addr < kMinUserAddr || !dst) return false;
    __try {
        std::memcpy(dst, reinterpret_cast<const void*>(addr), n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

#if defined(_MSC_VER) || (defined(__clang__) && defined(_WIN32))
__declspec(noinline)
#endif
bool seh_write(uintptr_t addr, const void* src, size_t n, void*) noexcept {
    if (addr < kMinUserAddr || !src) return false;
    __try {
        std::memcpy(reinterpret_cast<void*>(addr), src, n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

#if defined(_MSC_VER) || (defined(__clang__) && defined(_WIN32))
__declspec(noinline)
#endif
bool seh_checked_base(const Layout& l, uintptr_t ui, uintptr_t index, uintptr_t* out) noexcept {
    __try {
        *out = checked_base(l, ui, index);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool try_arm_paging(const KilnApi*, KilnOwner, const Layout&, std::string*);

void fill(gf::limits::altarUiFill::tap_fillGuard::ModifyEvent& ev) {
    // The game loaded an 8-bit base index and copied it to EAX. The comparison
    // uses R15 and the following array lookup uses RAX.
    if (!active.load(std::memory_order_acquire) || ev.index > UINT8_MAX || ev.index != ev.count) return;
    const auto ui = reinterpret_cast<uintptr_t>(ev.altarList);
    uintptr_t base = static_cast<uintptr_t>(ev.index);
    // Until the first actual overflow, take exactly the existing guard path. The game's programs that fill and rebuild
    // these lists are pinned to the client world's thread (docs/re/world.md), the main thread on_ready runs on. Anywhere
    // else the guard's skip is all that happens.
    if (!paging_active.load(std::memory_order_acquire)) {
        if (!seh_checked_base(layout, ui, base, &base) || base == ev.index) return;
        if (GetCurrentThreadId() == main_thread && rows_controller().world_gen() &&
            !paging_checked.test_and_set(std::memory_order_acq_rel)) {
            std::string why;
            if (try_arm_paging(notice_api, notice_owner, layout, &why)) paging_active.store(true, std::memory_order_release);
            else notice_api->log(notice_owner, KILN_LOG_INFO, str(("registry: the base menus keep 32 altars per base: " + why).c_str()));
        }
    }
    if (paging_active.load(std::memory_order_acquire)) {
        const MemoryOps mem{&seh_read, &seh_write, nullptr};
        base = rows_controller().handle_fill(ui, ev.index, mem, GetCurrentThreadId() == main_thread).index;
    }
    if (base == ev.index) return;
    ev.index = static_cast<uint64_t>(base);
    // Kiln's native logger queues the line for its writer thread. A joined client can
    // report its first skip even when this process has no authoritative server tick.
    if (!notice_posted.test(std::memory_order_relaxed) && !notice_posted.test_and_set(std::memory_order_relaxed))
        notice_api->log(notice_owner, KILN_LOG_WARN, str("registry: a base holds more Flame Altars than its menu list has room for. "
                                                       "Surplus altars were left out of the menu"));
}

constexpr size_t next_step_size = 35;  // iterator call, loop branch and restore of R15

bool code_state_is(const KilnHooksApi* hooks, uintptr_t address, size_t size, uint32_t expected) {
    uint32_t state = KILN_CODE_UNKNOWN;
    uint64_t generation = 0;
    return hooks->code_state(address, size, &state, &generation) == KILN_OK && state == expected;
}

bool verified_fill(const KilnHooksApi* hooks, uintptr_t site, uintptr_t next, const Layout& l) {
    // Verify the callback's instruction ABI independently of a regenerated search pattern.
    // cmp r15,[r13+count]; jae next; mov r14,[r13+array]; imul rsi,rax,stride
    uint8_t code[27]{};
    if (!hooks || hooks->header.size < offsetof(KilnHooksApi, code_state) + sizeof(hooks->code_state) ||
        !hooks->read_original || !hooks->code_state || next <= site || next - site < sizeof code ||
        next - site > KILN_HOOKS_CODE_RANGE_MAX - next_step_size ||
        hooks->read_original(site, code, sizeof code) != KILN_OK) return false;
    const auto d32 = [&](size_t pos) {
        int32_t value;
        std::memcpy(&value, code + pos, sizeof value);
        return value;
    };
    if (std::memcmp(code, "\x4d\x3b\xbd", 3) || d32(3) != l.count ||
        std::memcmp(code + 7, "\x0f\x83", 2) || d32(9) != static_cast<int64_t>(next - site - 13) ||
        std::memcmp(code + 13, "\x4d\x8b\xb5", 3) || d32(16) != l.array ||
        std::memcmp(code + 20, "\x48\x69\xf0", 3) || d32(23) != l.stride) return false;
    return code_state_is(hooks, site, next - site + next_step_size, KILN_CODE_ORIGINAL);
}

// Independently qualifies row 96a (ui.altar.rows) over the already-active 32.14 backstop.
// Never queries or depends on ui.altar_borders; failure leaves the 32.14 skip guard intact.
bool try_arm_paging(const KilnApi* api, KilnOwner owner, const Layout& l, std::string* why) {
    if (!api || !api->feature || !api->symbol || !api->constant || !api->service) {
        if (why) *why = "the core API is incomplete";
        return false;
    }
    if (!api->feature(str(kPagingFeature))) {
        if (why) *why = "feature ui.altar_paging is not qualified on this build";
        return false;
    }
    const auto* limits = static_cast<const KilnLimitsInternalApi*>(
        api->service(str(KILN_LIMITS_INTERNAL_SERVICE), KILN_LIMITS_INTERNAL_VERSION));
    if (!limits || limits->header.size < sizeof(KilnLimitsInternalApi) ||
        limits->header.version != KILN_LIMITS_INTERNAL_VERSION) {
        if (why) *why = "kiln.internal.limits v1 is unavailable";
        return false;
    }
    const auto cst = [&](const char* name, int64_t& v) { return api->constant(str(name), &v) == KILN_OK; };
    const auto sym = [&](const char* name, uintptr_t& v) { return api->symbol(str(name), &v) == KILN_OK && v != 0; };

    RowLayout rl{};
    if (!cst("ui/altararr.cap", rl.cap) || !cst("ui/altararr.alloc", rl.alloc) ||
        !cst("ui/altararr.room", rl.room) || !cst("ui/altararr.room8", rl.room8) ||
        !cst("ui/altararr.buf", rl.buf) || !cst("ui/altararr.alloc_slot", rl.alloc_slot) ||
        !cst("ui/altararr.free_slot", rl.free_slot) || !rl.valid(l)) {
        if (why) *why = "altar row layout constants did not match limits.altar_ui_layout";
        return false;
    }

    uintptr_t fill_site = 0, grow = 0, guard_grow = 0, resize = 0, guard_resize = 0;
    if (!sym("ui/AltarRowsWrite", fill_site) || fill_site != guard_site ||
        !sym("ui/AltarRowsGrow", grow) || !sym("limits/AltarUiGrow", guard_grow) || grow != guard_grow ||
        !sym("ui/AltarRowsResize", resize) || !sym("limits/AltarUiGrowTail", guard_resize) || resize != guard_resize) {
        if (why) *why = "altar grow/resize symbols did not match limits.altar_ui_layout";
        return false;
    }
    for (const char* name : {"ui/AltarRowsInit", "ui/AltarRowsCopy", "ui/AltarRowsAssign", "ui/AltarRowsSort",
                             "ui/AltarRowsSwap", "ui/AltarRowsLookup", "ui/AltarRowsJournal"}) {
        uintptr_t probe = 0;
        if (!sym(name, probe)) {
            if (why) *why = std::string("missing altar path symbol ") + name;
            return false;
        }
    }

    AltarRowsController::Qualification q{};
    q.guard_layout = l;
    q.row_layout = rl;
    q.expected_grow = grow;
    q.expected_resize = resize;
    return rows_controller().qualify(q, limits, owner, {}, why);
}

struct Status {
    uint32_t reason;
    std::string text;
};

Status install(const KilnApi* api, KilnOwner owner, const KilnCapsApi* caps) {
    if (api->side() != KILN_SIDE_CLIENT) return {KILN_CAP_REASON_WRONG_SIDE, "base menus are client-only"};
    if (kiln_caps_held(caps, str(kGuard))) return {KILN_CAP_REASON_POLICY, "the base-menu guard is held"};
    if (altar_subs().fill.ok()) return {KILN_CAP_REASON_NONE, "a full base-menu altar list skips surplus entries"};
    for (const char* name : {"kiln.hooks", "hooks.read_original", "hooks.code_state", kLayout}) {
        KilnCapRow row{};
        row.size = sizeof row;
        if (caps->find(str(name), &row) != KILN_OK)
            return {KILN_CAP_REASON_SERVICE_MISSING, std::string("missing capability ") + name};
        if (row.state != KILN_CAP_AVAILABLE) {
            std::string why = std::string(name) + " is unavailable";
            if (row.text.ptr && row.text.len) why += ": " + std::string(row.text.ptr, row.text.len);
            return {row.reason, why};
        }
    }
    const auto* gf_api = static_cast<const KilnGateFunctionsApi*>(
        api->service(str(KILN_GATE_FUNCTIONS_SERVICE), KILN_GATE_FUNCTIONS_VERSION));
    if (!gf_api) return {KILN_CAP_REASON_SERVICE_MISSING, "missing service kiln.gate.functions"};
    const uintptr_t site = gf::limits::altarUiFill::tap_fillGuard::address(gf_api);
    uintptr_t next = 0;
    Layout l{};
    int64_t used = 0, capacity = 0, grow = 0;
    const auto cst = [&](const char* name, int64_t& value) { return api->constant(str(name), &value) == KILN_OK; };
    if (!api->feature(str(kLayout)) || !site ||
        api->symbol(str("limits/AltarUiNext"), &next) != KILN_OK || !next ||
        !cst("limits/ui.array", l.array) || !cst("limits/ui.count", l.count) ||
        !cst("limits/ui.stride", l.stride) || !cst("limits/ui.list", l.list) ||
        !cst("limits/ui.used", used) || !cst("limits/ui.capacity", capacity) ||
        !cst("limits/ui.grow", grow) || !cst("limits/ui.allocator", l.allocator) || !l.valid(used, capacity, grow))
        return {KILN_CAP_REASON_SYMBOL_MISSING, "the base-menu altar fill or its layout could not be verified"};
    const auto* hooks = static_cast<const KilnHooksApi*>(api->service(str(KILN_HOOKS_SERVICE), 2));
    if (!hooks || hooks->header.size < offsetof(KilnHooksApi, code_state) + sizeof(hooks->code_state) ||
        hooks->header.version < 2)
        return {KILN_CAP_REASON_FAULTED, "kiln.hooks v2 is unavailable"};
    if (!verified_fill(hooks, site, next, l))
        return {KILN_CAP_REASON_FAULTED, "the original base-menu comparison, array lookup or skip path could not be verified"};
    notice_api = api;
    notice_owner = owner;
    layout = l;
    main_thread = GetCurrentThreadId();
    guard_site = site;
    paging_active.store(false, std::memory_order_release);
    altar_subs().fill = gf::limits::altarUiFill::tap_fillGuard::modify(gf_api, owner, &fill, 0, 0, kSite);
    if (!altar_subs().fill.ok())
        return {KILN_CAP_REASON_FAULTED, "the base-menu altar guard tap could not be installed"};
    // A writer can run between code_state and checked tap install. Keep the callback inert
    // until the patch is accounted for and the rest of the fill still reads original.
    // A 5- or 14-byte detour can replace 7 or 20 bytes of these complete instructions.
    const auto span = next - site + next_step_size;
    if (!code_state_is(hooks, site, span, KILN_CODE_MANAGED) ||
        !code_state_is(hooks, site + 20, span - 20, KILN_CODE_ORIGINAL)) {
        altar_subs().fill.reset();
        return {KILN_CAP_REASON_FAULTED, "the base-menu fill changed during guard installation"};
    }
    active.store(true, std::memory_order_release);
    return {KILN_CAP_REASON_NONE, "a full base-menu altar list skips surplus entries"};
}
} // namespace

void arm(const KilnApi* api, KilnOwner owner) {
    const auto* caps = static_cast<const KilnCapsApi*>(api->service(str(KILN_CAPS_SERVICE), KILN_CAPS_VERSION));
    if (!caps || caps->header.size < offsetof(KilnCapsApi, report) + sizeof(caps->report) || !caps->find || !caps->report) {
        api->log(owner, KILN_LOG_WARN, str("registry: altar UI guard unavailable: kiln.caps is missing"));
        return;
    }
    const auto status = install(api, owner, caps);
    const bool installed = status.reason == KILN_CAP_REASON_NONE;
    const auto text = str(status.text.c_str());
    if (caps->report(owner, str(kGuard), installed ? KILN_CAP_AVAILABLE : KILN_CAP_UNAVAILABLE, status.reason, text) != KILN_OK)
        api->log(owner, KILN_LOG_WARN, str("registry: could not publish limits.altar_ui_guard"));
    if (status.reason != KILN_CAP_REASON_WRONG_SIDE) {
        const auto line = std::string("registry: altar UI guard: ") + status.text;
        api->log(owner, installed ? KILN_LOG_INFO : KILN_LOG_WARN, str(line.c_str()));
    }
}

void on_world_event(uint32_t event, uint32_t session) {
    if (!active.load(std::memory_order_acquire)) return;
    if (event == KILN_WORLD_STARTED && GetCurrentThreadId() != main_thread) return;
    rows_controller().on_world_event(event, session);
}

void flush_peak() {
    if (paging_active.load(std::memory_order_acquire)) rows_controller().flush_peak();
}
} // namespace kc::registry::altar_ui
