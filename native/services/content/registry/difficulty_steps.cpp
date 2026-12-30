// SPDX-License-Identifier: MIT
// gate: binder definitions (client difficulty slider step-list backing and verified Copy entry hook; never reaches another player)
// gate: raw-function checked mid-hook on ui/DifficultyStepsCopy (installed only when a verified slider exceeds 32 steps)
#include "difficulty_steps.h"
#include "difficulty_steps_core.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "kiln_hook.hpp"
#include "services/kiln_caps.h"
#include "services/kiln_hooks.h"

namespace kc::registry::difficulty_steps {
namespace {

constexpr char kFeature[] = "ui.difficulty_steps";

const KilnApi* g_api = nullptr;
KilnOwner g_owner = 0;
const KilnHooksApi* g_hooks = nullptr;
std::atomic<bool> g_staging{false};
std::atomic<bool> g_warned_once{false};

// Process-lifetime controller & hook: trivially destructible / leaked on purpose so active slabs and tags
// outlive every game release, including process shutdown.
Controller& controller() {
    static auto* c = new Controller();
    return *c;
}

kiln::MidHook2& copy_hook() {
    static auto* h = new kiln::MidHook2();
    return *h;
}

KilnStr ks(const char* s) noexcept { return KilnStr{s, s ? std::strlen(s) : 0}; }

void logf(int level, const char* fmt, ...) {
    if (!g_api || !g_api->log) return;
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    const int n = std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n > 0) {
        g_api->log(g_owner, level,
                   KilnStr{buf, static_cast<size_t>(std::min<int>(n, static_cast<int>(sizeof(buf) - 1)))});
    }
}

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

bool op_read_original(uintptr_t addr, void* dst, size_t n, void*) {
    return g_hooks && g_hooks->header.size >= offsetof(KilnHooksApi, read_original) + sizeof(void*) &&
           g_hooks->read_original && g_hooks->read_original(addr, dst, n) == KILN_OK;
}

bool op_code_state_is(uintptr_t addr, size_t n, uint32_t expected, void*) {
    if (!g_hooks || g_hooks->header.size < offsetof(KilnHooksApi, code_state) + sizeof(void*) || !g_hooks->code_state)
        return false;
    uint32_t state = KILN_CODE_UNKNOWN;
    uint64_t gen = 0;
    return g_hooks->code_state(addr, n, &state, &gen) == KILN_OK && state == expected;
}

void on_difficulty_steps_copy(KilnRegisters& regs) {
    // Capture the game's exact return PC from kiln.hooks' entry stub (stored before any forwarding wrapper).
    const uintptr_t caller_pc = copy_hook().caller();
    if (!caller_pc) return;
    MemoryOps mem{&seh_read, &seh_write, nullptr};
    (void)controller().handle_copy_entry(caller_pc, regs.rcx, mem);
}

bool op_install_copy_hook(uintptr_t target, void*) {
    return copy_hook().install_checked(g_api, g_owner, target, &on_difficulty_steps_copy, "ui/DifficultyStepsCopy");
}

void op_revoke_copy_hook(void*) { copy_hook().revoke(); }

bool load_qualification(const KilnApi* api, Controller::Qualification* out, std::string* why) {
    if (!api || !api->feature || !api->symbol || !api->constant) {
        if (why) *why = "core API symbol/constant lookup is unavailable";
        return false;
    }
    if (!api->feature(ks(kFeature))) {
        if (why) *why = "feature ui.difficulty_steps is not qualified on this build";
        return false;
    }
    const auto cst = [&](const char* name, int64_t& v) { return api->constant(ks(name), &v) == KILN_OK; };
    const auto sym = [&](const char* name, uintptr_t& v) {
        return api->symbol(ks(name), &v) == KILN_OK && v != 0;
    };

    Layout L{};
    if (!cst("ui/diffarr.cfg_steps", L.cfg_steps) || !cst("ui/diffarr.cap", L.cap) ||
        !cst("ui/diffarr.alloc", L.alloc) || !cst("ui/diffarr.room", L.room) || !cst("ui/diffarr.room8", L.room8) ||
        !cst("ui/diffarr.buf", L.buf) || !cst("ui/diffarr.alloc_slot", L.alloc_slot) ||
        !cst("ui/diffarr.free_slot", L.free_slot) || !L.valid()) {
        if (why) *why = "difficulty slider layout constants could not be verified";
        return false;
    }

    uintptr_t copy_addr = 0, grow_addr = 0, resize_addr = 0;
    if (!sym("ui/DifficultyStepsCopy", copy_addr) || !sym("ui/DifficultyStepsGrow", grow_addr) ||
        !sym("ui/DifficultyStepsResize", resize_addr)) {
        if (why) *why = "difficulty slider copy/grow/resize symbols could not be resolved";
        return false;
    }

    Controller::Qualification q{};
    q.layout = L;
    q.copy_addr = copy_addr;
    q.grow_addr = grow_addr;
    q.serialized_ui_owner = true;
    for (size_t i = 0; i < kVerifiedFields.size(); ++i) {
        const std::string name = std::string("ui/DifficultyRead.") + std::string(kVerifiedFields[i]);
        if (!sym(name.c_str(), q.call_sites[i])) {
            if (why) *why = "missing verified slider call site " + name;
            return false;
        }
    }
    *out = q;
    return true;
}

bool check_caps(const KilnApi* api, std::string* why) {
    const auto* caps = static_cast<const KilnCapsApi*>(
        api->service(ks(KILN_CAPS_SERVICE), KILN_CAPS_VERSION));
    if (!caps || caps->header.size < offsetof(KilnCapsApi, find) + sizeof(void*) || !caps->find) return true;
    for (const char* name : {"kiln.hooks", "hooks.read_original", "hooks.code_state"}) {
        KilnCapRow row{};
        row.size = sizeof row;
        if (caps->find(ks(name), &row) != KILN_OK || row.state != KILN_CAP_AVAILABLE) {
            if (why) *why = std::string("capability ") + name + " is unavailable";
            return false;
        }
    }
    return true;
}

PlanOutcome expand_runtime(const PlanRequest& req) {
    // Hold no local lock across kiln.internal.limits or kiln.hooks calls; fail fast on concurrent re-entry.
    if (g_staging.exchange(true, std::memory_order_acq_rel)) {
        return PlanOutcome{false, kStockMaxSteps, KILN_LIMIT_REFUSAL_BUSY,
                           "concurrent difficulty slider staging refused"};
    }
    struct Release {
        ~Release() { g_staging.store(false, std::memory_order_release); }
    } release;

    StageRequest sreq{};
    sreq.max_steps = req.max_steps;
    sreq.external_unknown = req.external_unknown;
    sreq.contributors.reserve(req.contributors.size());
    for (const auto& [name, qty] : req.contributors) sreq.contributors.push_back({name, qty});

    const StageResult sr = controller().stage_and_commit(sreq);
    if (!sr.ok && !g_warned_once.exchange(true, std::memory_order_relaxed)) {
        logf(KILN_LOG_WARN,
             "registry: difficulty slider expansion to %llu steps refused (%s); keeping stock 32-step cap",
             static_cast<unsigned long long>(req.max_steps), sr.reason.c_str());
    } else if (sr.ok && sr.capacity > kStockSteps) {
        logf(KILN_LOG_INFO,
             "registry: difficulty slider slab active (capacity %llu steps, peak %llu, 4 x %llu B pre-reserved)",
             static_cast<unsigned long long>(sr.capacity), static_cast<unsigned long long>(req.max_steps),
             static_cast<unsigned long long>(sr.capacity * kStepStride));
    }
    return PlanOutcome{sr.ok, sr.capacity, sr.refusal_code, sr.reason};
}

}  // namespace

void arm(const KilnApi* api, KilnOwner owner) {
    set_runtime(false, {});
    if (!api || !api->side || api->side() != KILN_SIDE_CLIENT) return;
    if (!api->service) return;
    g_api = api;
    g_owner = owner;

    std::string why;
    if (!check_caps(api, &why)) {
        logf(KILN_LOG_INFO, "registry: difficulty slider expansion stays at stock 32 (%s)", why.c_str());
        return;
    }
    const KilnHooksApi* hooks = kiln::hooks_v2(api);
    if (!hooks || hooks->header.size < offsetof(KilnHooksApi, code_state) + sizeof(void*) || !hooks->mid2_checked ||
        !hooks->caller || !hooks->read_original || !hooks->code_state) {
        return;
    }
    const auto* limits = static_cast<const KilnLimitsInternalApi*>(
        api->service(ks(KILN_LIMITS_INTERNAL_SERVICE), KILN_LIMITS_INTERNAL_VERSION));
    if (!limits || limits->header.size < sizeof(KilnLimitsInternalApi)) return;

    Controller::Qualification q{};
    if (!load_qualification(api, &q, &why)) {
        logf(KILN_LOG_INFO, "registry: difficulty slider expansion unavailable on this build (%s); keeping stock 32",
             why.c_str());
        return;
    }

    g_hooks = hooks;

    HookOps hops{};
    hops.read_original = &op_read_original;
    hops.code_state_is = &op_code_state_is;
    hops.install_copy_hook = &op_install_copy_hook;
    hops.revoke_copy_hook = &op_revoke_copy_hook;

    if (!controller().qualify(q, hops, limits, owner, {}, &why)) {
        logf(KILN_LOG_WARN, "registry: difficulty slider qualification failed (%s); keeping stock 32", why.c_str());
        return;
    }
    // Qualified ONLY: zero hooks installed and zero memory reserved until composed sliders exceed 32 steps.
    set_runtime(true, &expand_runtime);
}

void mark_published() { controller().mark_readers_started(); }

}  // namespace kc::registry::difficulty_steps
