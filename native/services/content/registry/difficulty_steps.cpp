// SPDX-License-Identifier: MIT
// gate: binder definitions (client difficulty slider step-list backing and verified Copy entry hook; never reaches another player)
// gate: raw-function checked mid-hook on ui/DifficultyStepsCopy (installed only when a verified slider exceeds 32 steps)
#include "difficulty_steps.h"
#include "difficulty_steps_core.h"

#include <windows.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <type_traits>

#include "kiln_hook.hpp"
#include "services/kiln_caps.h"
#include "services/kiln_hooks.h"

namespace kc::registry::difficulty_steps {
namespace {

constexpr char kFeature[] = "qualified/ui.difficulty_steps";

const KilnApi* g_api = nullptr;
KilnOwner g_owner = 0;
const KilnHooksApi* g_hooks = nullptr;
bool g_asked = false;  // resources-ready thread only

Controller& controller() {
    static Controller c;
    return c;
}

kiln::MidHook2& copy_hook() {
    static kiln::MidHook2 h;
    return h;
}
// A list of the menu can hold the slab's address until the game closes, so neither object may go away at process exit.
static_assert(std::is_trivially_destructible_v<Controller> &&
              std::is_trivially_destructible_v<std::remove_reference_t<decltype(copy_hook())>>);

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
    if (!caps || caps->header.size < offsetof(KilnCapsApi, find) + sizeof(void*) || !caps->find) {
        if (why) *why = "hook capabilities are unavailable";
        return false;
    }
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

bool qualify_on_demand(const KilnApi* api, KilnOwner owner, std::string& why) {
    if (!check_caps(api, &why)) return false;
    const KilnHooksApi* hooks = kiln::hooks_v2(api);
    if (!hooks || hooks->header.size < offsetof(KilnHooksApi, code_state) + sizeof(void*) || !hooks->mid2_checked ||
        !hooks->caller || !hooks->revoke || !hooks->read_original || !hooks->code_state) {
        why = "the checked hook service is unavailable";
        return false;
    }
    const auto* limits = static_cast<const KilnLimitsInternalApi*>(
        api->service(ks(KILN_LIMITS_INTERNAL_SERVICE), KILN_LIMITS_INTERNAL_VERSION));
    if (!limits || limits->header.size < sizeof(KilnLimitsInternalApi)) {
        why = "the limits service is unavailable";
        return false;
    }

    Controller::Qualification q{};
    if (!load_qualification(api, &q, &why)) return false;

    g_hooks = hooks;

    HookOps hops{};
    hops.read_original = &op_read_original;
    hops.code_state_is = &op_code_state_is;
    hops.install_copy_hook = &op_install_copy_hook;
    hops.revoke_copy_hook = &op_revoke_copy_hook;

    return controller().qualify(q, hops, limits, owner, {}, &why);
}

PlanOutcome expand_runtime(const PlanRequest& req) {
    // The boot writer asks up to twice for the UI resource (gamedata_bootpatch.cpp compares two ways to write it): one line.
    const bool first = !g_asked;
    g_asked = true;
    PlanOutcome sr{};
    if (controller().qualified() || qualify_on_demand(g_api, g_owner, sr.why)) sr = controller().stage_and_commit(req);
    if (!first) return sr;
    if (sr.ok)
        logf(KILN_LOG_INFO, "registry: the world settings sliders have room for %llu steps (the longest list has %llu)",
             static_cast<unsigned long long>(sr.capacity), static_cast<unsigned long long>(req.max_steps));
    else
        logf(KILN_LOG_WARN, "registry: no room for %llu steps on a world settings slider (%s); 32 stay the most",
             static_cast<unsigned long long>(req.max_steps), sr.why.c_str());
    return sr;
}

}  // namespace

void arm(const KilnApi* api, KilnOwner owner) {
    if (!api || !api->side || api->side() != KILN_SIDE_CLIENT || !api->service ||
        !api->feature || !api->feature(ks(kFeature))) return;
    g_api = api;
    g_owner = owner;
    expander() = &expand_runtime;
}

void mark_published() {
    if (!qualified()) return;
    expander() = {};
    controller().mark_readers_started();
}

}  // namespace kc::registry::difficulty_steps
