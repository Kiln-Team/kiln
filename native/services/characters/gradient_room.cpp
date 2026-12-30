// SPDX-License-Identifier: MIT
// gate: binder localRender (client hair/beard ColorGradientRegistry map sizing and replacement; never reaches another player)
// body.gradients (LIMITS.md row 3, DESIGN.md "The 32 colour gradients", PLAN-1.md §1d):
// Hooks body/GradientRefill (override) and body/GradientDestroy (before) on the game client via kiln.gate.functions
// when feature body.gradient_room resolves. Clean games (<=32 distinct eligible colours, no duplicates) run the game's
// original GradientRefill bit-for-bit; larger colour sets build a complete replacement map through the game's own
// GradientMapCreateFallible, allocator and linear-probe rule, checking RenderTextureLoader / TexHandlePool room first,
// rolling back every handle on failure, and publishing the new version last.
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <vector>

#include "game_functions/characters.g.h"
#include "gradient_room.h"
#include "gradient_room_core.h"

namespace kiln::gradroom {
namespace {

namespace gf = kiln::gate::functions;

constexpr uintptr_t kMinUserAddr = 0x10000;  // kiln-game-value: not a game value: Win64 null-guard page floor

const KilnApi* g_api = nullptr;
KilnOwner g_owner = 0;
Layout g_layout{};
RefillEngine& g_engine = *new RefillEngine();

struct Subs {
    gf::Subscription refill;
    gf::Subscription destroy;
    void reset() noexcept {
        destroy.reset();
        refill.reset();
    }
};
Subs& g_subs = *new Subs();

std::atomic<bool> g_logged_expanded{false};
std::atomic<bool> g_logged_refused{false};
std::atomic<bool> g_logged_failed{false};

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

struct RefillCtx {
    const KilnGateFunctionsApi* gf = nullptr;
    gf::characters::gradientRefill::OverrideEvent* ev = nullptr;
    std::vector<std::array<uint8_t, 16>> resident_guids;
};

bool op_get_rows(uintptr_t source, ColorRowSpan* out_span, uint32_t* out_version, void* user) {
    auto* ctx = static_cast<RefillCtx*>(user);
    struct {
        uintptr_t data;
        uint64_t count;
    } raw_span{};
    uint32_t ver = 0;
    const auto r = gf::characters::gradientGetRows::call(ctx->gf, g_owner, &raw_span, &ver,
                                                         reinterpret_cast<const void*>(source));
    if (!r.ok() || !r.value) return false;
    out_span->data = raw_span.data;
    out_span->count = raw_span.count;
    *out_version = ver;
    return true;
}

bool op_map_create_fallible(uintptr_t map_addr, uintptr_t allocator, uint64_t request, uint8_t allow_grow, void* user) {
    auto* ctx = static_cast<RefillCtx*>(user);
    const auto r = gf::characters::gradientMapCreateFallible::call(
        ctx->gf, g_owner, reinterpret_cast<void*>(map_addr), reinterpret_cast<void*>(allocator), request, allow_grow);
    return r.ok() && r.value != 0;
}

void op_map_dtor(uintptr_t map_addr, void* user) {
    auto* ctx = static_cast<RefillCtx*>(user);
    (void)gf::characters::gradientMapDtor::call(ctx->gf, g_owner, reinterpret_cast<void*>(map_addr));
}

void op_reg_clear(uintptr_t reg_addr, void* user) {
    auto* ctx = static_cast<RefillCtx*>(user);
    (void)gf::characters::gradientClear::call(ctx->gf, g_owner, reinterpret_cast<void*>(reg_addr));
}

uint32_t op_tex_acquire(uintptr_t render_sys, const TexResourceKey& key, void* user) {
    auto* ctx = static_cast<RefillCtx*>(user);
    const auto r = gf::characters::gradientTexAcquire::call(ctx->gf, g_owner, reinterpret_cast<void*>(render_sys), &key);
    return r.ok() ? r.value : 0u;
}

void op_tex_release(uintptr_t render_sys, uint32_t* handle, void* user) {
    auto* ctx = static_cast<RefillCtx*>(user);
    (void)gf::characters::gradientTexRelease::call(ctx->gf, g_owner, reinterpret_cast<void*>(render_sys), handle);
}

bool op_call_original(void* user) {
    auto* ctx = static_cast<RefillCtx*>(user);
    return ctx->ev && ctx->ev->call_original() == KILN_OK;
}

bool is_resident_guid(const uint8_t guid[16], void* user) {
    const auto* list = static_cast<const std::vector<std::array<uint8_t, 16>>*>(user);
    if (!list) return false;
    for (const auto& g : *list) {
        if (std::memcmp(g.data(), guid, 16) == 0) return true;
    }
    return false;
}

bool op_query_texture_room(uintptr_t render_sys, const Layout& L, TextureRoom* out, void* user) {
    auto* ctx = static_cast<RefillCtx*>(user);
    Ops read_ops{};
    read_ops.read_mem = &seh_read;
    if (!read_texture_room(read_ops, L, render_sys, out, &ctx->resident_guids)) return false;
    out->is_guid_resident = &is_resident_guid;
    out->resident_user = &ctx->resident_guids;
    return true;
}

void hk_gradient_refill(gf::characters::gradientRefill::OverrideEvent& ev) {
    if (!ev.registry) {
        ev.call_original();
        return;
    }
    const KilnGateFunctionsApi* gf = gf_api();
    if (!gf) {
        ev.call_original();
        return;
    }
    // Re-bind limits lazily in case kiln.internal.limits registered after characters initialized.
    if (const auto* lim = query_limits_api()) g_engine.attach_limits(lim, g_owner);

    RefillCtx ctx{gf, &ev, {}};
    Ops ops{};
    ops.read_mem = &seh_read;
    ops.write_mem = &seh_write;
    ops.get_rows = &op_get_rows;
    ops.map_create_fallible = &op_map_create_fallible;
    ops.map_dtor = &op_map_dtor;
    ops.reg_clear = &op_reg_clear;
    ops.tex_acquire = &op_tex_acquire;
    ops.tex_release = &op_tex_release;
    ops.call_original = &op_call_original;
    ops.query_texture_room = &op_query_texture_room;
    ops.user = &ctx;

    const RefillStats st = g_engine.on_refill(reinterpret_cast<uintptr_t>(ev.registry), g_layout, ops);
    switch (st.outcome) {
        case RefillOutcome::UpToDate:
        case RefillOutcome::StockPassthrough:
            break;
        case RefillOutcome::Replaced:
            if (st.expanded && !g_logged_expanded.exchange(true, std::memory_order_relaxed)) {
                logf(KILN_LOG_INFO,
                     "body.gradients: extended colour gradient map %lld -> %llu colours (%llu buckets) for %llu distinct gradients",
                     static_cast<long long>(g_layout.init_request),
                     static_cast<unsigned long long>(st.installed_capacity),
                     static_cast<unsigned long long>(st.installed_buckets),
                     static_cast<unsigned long long>(st.distinct_eligible));
            }
            break;
        case RefillOutcome::RefusedByLimits:
        case RefillOutcome::RefusedNoLimits:
        case RefillOutcome::RefusedTextureRoom:
            if (!g_logged_refused.exchange(true, std::memory_order_relaxed)) {
                logf(KILN_LOG_WARN,
                     "body.gradients: refused gradient refill for %llu colours (outcome %u, code %u); keeping previous map usable",
                     static_cast<unsigned long long>(st.distinct_eligible), static_cast<unsigned>(st.outcome),
                     st.refusal_code);
            }
            break;
        case RefillOutcome::AllocationFailed:
        case RefillOutcome::TextureAcquireFailed:
        case RefillOutcome::Unreadable:
            if (!g_logged_failed.exchange(true, std::memory_order_relaxed)) {
                logf(KILN_LOG_WARN,
                     "body.gradients: gradient refill failed for %llu colours (outcome %u); rolled back and kept previous map usable",
                     static_cast<unsigned long long>(st.distinct_eligible), static_cast<unsigned>(st.outcome));
            }
            break;
    }
}

void hk_gradient_destroy(gf::characters::gradientDestroy::BeforeEvent& ev) {
    if (ev.registry) g_engine.on_destroy(reinterpret_cast<uintptr_t>(ev.registry));
}

bool load_layout(Layout* out) {
    Layout L{};
    int64_t bits_abs = -1, cap_abs = -1, keys_abs = -1, vals_abs = -1, type_hash = -1;
    if (!cst("body/gradient_reg.size", &L.reg_size) ||
        !cst("body/gradient_reg.render_system", &L.reg_render_system) ||
        !cst("body/gradient_reg.source", &L.reg_source) ||
        !cst("body/gradient_reg.map", &L.reg_map) ||
        !cst("body/gradient_reg.version", &L.reg_version) ||
        !cst("body/gradient_init.request", &L.init_request) ||
        !cst("body/gradient_map.bits", &bits_abs) ||
        !cst("body/gradient_map.capacity", &cap_abs) ||
        !cst("body/gradient_map.keys", &keys_abs) ||
        !cst("body/gradient_map.values", &vals_abs) ||
        !cst("body/gradient_map.cap_rel", &L.map_capacity) ||
        !cst("body/gradient_map.threshold_rel", &L.map_threshold) ||
        !cst("body/gradient_map.count_rel", &L.map_count) ||
        !cst("body/gradient_row.stride", &L.row_stride) ||
        !cst("body/gradient_row.guid", &L.row_guid) ||
        !cst("body/gradient_row.type_hash", &type_hash) ||
        !cst("body/render.tex_loader", &L.render_tex_loader) ||
        !cst("body/render.tex_handles", &L.render_tex_handles) ||
        !cst("body/tex_loader.free_count", &L.loader_free_count) ||
        !cst("body/tex_loader.map", &L.loader_map) ||
        !cst("body/tex_loader.key_shift", &L.loader_key_shift) ||
        !cst("body/tex_pool.max_chunks", &L.pool_max_chunks) ||
        !cst("body/tex_pool.slots_per_chunk", &L.pool_slots_per_chunk) ||
        !cst("body/tex_pool.live_count", &L.pool_live_count))
        return false;

    if (type_hash <= 0) return false;
    L.row_type_hash = static_cast<uint64_t>(static_cast<uint32_t>(type_hash));
    // Verify absolute registry-relative map offsets agree with reg_map + relative offsets.
    if (cap_abs != L.reg_map + L.map_capacity) return false;
    L.map_bits = bits_abs - L.reg_map;
    L.map_keys = keys_abs - L.reg_map;
    L.map_values = vals_abs - L.reg_map;
    if (!L.valid()) return false;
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

    if (!api->feature(ks("body.gradient_room"))) return;
    Layout L{};
    if (!load_layout(&L)) {
        logf(KILN_LOG_WARN, "body.gradients: feature body.gradient_room layout mismatch; keeping stock 32-colour map");
        return;
    }

    const KilnGateFunctionsApi* gf = gf_api();
    if (!gf || !gf::characters::gradientRefill::is_resolved(gf) ||
        !gf::characters::gradientDestroy::is_resolved(gf) ||
        !gf::characters::gradientGetRows::is_resolved(gf) ||
        !gf::characters::gradientMapCreateFallible::is_resolved(gf) ||
        !gf::characters::gradientMapDtor::is_resolved(gf) ||
        !gf::characters::gradientClear::is_resolved(gf) ||
        !gf::characters::gradientTexAcquire::is_resolved(gf) ||
        !gf::characters::gradientTexRelease::is_resolved(gf)) {
        logf(KILN_LOG_WARN, "body.gradients: required kiln.gate.functions entries unresolved; keeping stock 32-colour map");
        return;
    }

    g_layout = L;
    if (const auto* lim = query_limits_api()) g_engine.attach_limits(lim, owner);

    g_subs.destroy = gf::characters::gradientDestroy::before(gf, owner, &hk_gradient_destroy, 0, KILN_GF_SUB_CHECKED,
                                                             "characters.gradientDestroy");
    g_subs.refill = gf::characters::gradientRefill::override_fn(gf, owner, &hk_gradient_refill, 0, KILN_GF_SUB_CHECKED,
                                                                "characters.gradientRefill");
    if (!g_subs.destroy.ok() || !g_subs.refill.ok()) {
        g_subs.reset();
        logf(KILN_LOG_WARN, "body.gradients: failed to install checked hooks; keeping stock 32-colour map");
        return;
    }
    logf(KILN_LOG_INFO, "body.gradients: dynamic hair/beard colour gradient room active (stock %lld colours)",
         static_cast<long long>(g_layout.init_request));
}

void shutdown() {
    g_subs.reset();
    g_engine.reset_all();
}

}  // namespace kiln::gradroom
