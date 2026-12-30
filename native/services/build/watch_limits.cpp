// SPDX-License-Identifier: MIT
// gate: binder worldState (read-only watch of LIMITS.md row 75 animation.graph.bytes and row 89 water.display.messages; writes zero bytes to game memory)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string_view>

#include "../../core/src/limits_internal.h"
#include "animation_graph_watch.h"
#include "internal.h"
#include "store_growth.h"
#include "voxel_store_dynamic.h"
#include "water_display_watch.h"

namespace kb {
namespace {
using namespace kb::vstore_dyn;
using namespace kb::watch;

struct AnimWatchLayout {
    int64_t anim_sys_alloc = -1;
    uint64_t server_stock = 0;
    uint64_t client_stock = 0;
    uint64_t pred_stock = 0;
    int64_t pred_stride = 0;
    // Read-only TLSF stats offsets (from server.d/build.json; zero spinlock writes).
    int64_t tlsf_heap = -1;
    int64_t tlsf_stats_live_count = -1;
    int64_t tlsf_stats_used = -1;
    int64_t heap_name_ptr = -1;
    int64_t heap_name_len = -1;
    int64_t heap_pool_count = -1;
    int64_t heap_committed = -1;
    int64_t heap_capacity = -1;
    bool server_ok = false;
    bool client_ok = false;
};

AnimWatchLayout g_anim_l{};
std::atomic<bool> g_anim_watch_on{false};

std::mutex g_anim_mu;
AnimGraphWatchSlot g_srv_slot{AnimRole::Server};
AnimGraphWatchSlot g_cli_slot{AnimRole::ClientDisplay};
AnimGraphWatchSlot g_pred_slot{AnimRole::ClientPrediction};

struct WaterQueueWatchLayout {
    int64_t cap_off = -1;
    int64_t write_off = -1;
    int64_t read_off = -1;
    uint64_t stock = 0;
    bool ok = false;
};

WaterQueueWatchLayout g_water_q_l{};
std::atomic<bool> g_water_q_on{false};
std::mutex g_water_q_mu;
WaterDisplayWatch g_water_q_watch{};

KilnHandle g_client_tick_sub = 0;
KilnHandle g_world_sub = 0;

const KilnLimitsInternalApi* limits_internal() noexcept {
    if (!g_api || !g_api->service || !g_owner) return nullptr;
    const auto* lim = static_cast<const KilnLimitsInternalApi*>(
        g_api->service(kstr(KILN_LIMITS_INTERNAL_SERVICE), KILN_LIMITS_INTERNAL_VERSION));
    return (lim && lim->header.size >= sizeof(KilnLimitsInternalApi)) ? lim : nullptr;
}

bool read_cst(const char* name, int64_t& dst) noexcept {
    return g_api && g_api->constant && g_api->constant(kstr(name), &dst) == KILN_OK;
}

bool api_has_worlds() noexcept {
    return g_api && g_api->size >= offsetof(KilnApi, session) + sizeof(g_api->session);
}

bool verify_heap_name_ro(const void* alloc, std::string_view expected) noexcept {
    if (!alloc || expected.empty() || expected.size() > 64) return false;
    const auto* a = static_cast<const uint8_t*>(alloc);
    const char* name_ptr = nullptr;
    uint64_t name_len = 0;
    if (!seh_copy(&name_ptr, a + g_anim_l.tlsf_heap + g_anim_l.heap_name_ptr, sizeof(name_ptr)) ||
        !seh_copy(&name_len, a + g_anim_l.tlsf_heap + g_anim_l.heap_name_len, sizeof(name_len)) ||
        !name_ptr || name_len != expected.size()) {
        return false;
    }
    char buf[65]{};
    if (!seh_copy(buf, name_ptr, static_cast<size_t>(name_len))) return false;
    return std::string_view(buf, static_cast<size_t>(name_len)) == expected;
}

// 100% read-only stats snapshot: never acquires the TLSF spinlock and never writes a byte to game memory.
bool read_anim_heap_ro(const void* alloc, AnimRole role, uint64_t expected_stock, AnimGraphSample* out) noexcept {
    if (!alloc || !out || !verify_heap_name_ro(alloc, anim_expected_heap_name(role))) return false;
    const auto* stats_src = static_cast<const uint8_t*>(alloc) + g_anim_l.tlsf_stats_used;
    for (int tries = 0; tries < 2; ++tries) {
        AllocatorStatsSnapshot s1{}, s2{};
        if (!seh_copy(&s1, stats_src, sizeof(s1)) || !seh_copy(&s2, stats_src, sizeof(s2))) return false;
        if (anim_stats_consistent(s1, s2, expected_stock, out)) return true;
    }
    return false;
}

void deliver_anim_action(const AnimWatchAction& act) noexcept {
    const KilnLimitsInternalApi* lim = limits_internal();
    if (act.need_end_prev && lim && lim->end) {
        const KilnLimitScope prev = anim_scope(act.role, act.prev_generation);
        (void)lim->end(g_owner, kstr("animation.graph.bytes"), &prev);
    }
    if (act.warn_high) {
        const uint64_t peak = std::max(act.sample.used_bytes, act.sample.peak_bytes);
        KB_W("animation graph memory (%s): reached %llu MiB of %llu MiB (85%%); if it fills, character or creature "
             "animations may spill into fallback memory or fail to play",
             anim_role_name(act.role), static_cast<unsigned long long>(peak >> 20),
             static_cast<unsigned long long>(act.sample.capacity_bytes >> 20));
    }
    if (act.warn_full) {
        const uint64_t peak = std::max(act.sample.used_bytes, act.sample.peak_bytes);
        KB_W("animation graph memory (%s): %s (%llu MiB of %llu MiB, fallback %llu KiB); character or creature "
             "animations may glitch, freeze, or drop",
             anim_role_name(act.role), act.spilled ? "spilled to fallback memory" : "filled",
             static_cast<unsigned long long>(peak >> 20),
             static_cast<unsigned long long>(act.sample.capacity_bytes >> 20),
             static_cast<unsigned long long>(act.sample.fallback_bytes >> 10));
    }
    if (act.should_observe && lim && lim->observe) {
        char phase_buf[64]{};
        const KilnLimitObserve obs = AnimGraphWatchSlot::build_observe(g_owner, act, phase_buf);
        (void)lim->observe(&obs, nullptr);
    }
}

void end_anim_slot(AnimGraphWatchSlot& slot) noexcept {
    uint32_t prev = 0;
    AnimRole role = AnimRole::Server;
    {
        std::lock_guard<std::mutex> lk(g_anim_mu);
        role = slot.role();
        prev = slot.on_world_stop();
    }
    if (prev == 0) return;
    if (const KilnLimitsInternalApi* lim = limits_internal(); lim && lim->end) {
        const KilnLimitScope sc = anim_scope(role, prev);
        (void)lim->end(g_owner, kstr("animation.graph.bytes"), &sc);
    }
}

void sample_server_anim_graph() noexcept {
    if (!g_anim_watch_on.load(std::memory_order_acquire) || !g_anim_l.server_ok) return;
    if (!api_has_worlds() || !g_api->session || !g_api->singleton) return;

    KilnSessionInfo sess{};
    sess.size = sizeof sess;
    if (g_api->session(&sess) != KILN_OK) return;
    const uintptr_t sw = sess.worlds[KILN_WORLD_SERVER];
    const uint32_t gen = sw ? sess.sessions[KILN_WORLD_SERVER] : 0u;
    const uint64_t now = GetTickCount64();

    {
        std::lock_guard<std::mutex> lk(g_anim_mu);
        if (!g_srv_slot.due_to_read(gen, now)) return;
    }

    if (!sw || gen == 0) {
        AnimWatchAction act{};
        {
            std::lock_guard<std::mutex> lk(g_anim_mu);
            act = g_srv_slot.note_unreadable(0, now);
        }
        deliver_anim_action(act);
        return;
    }

    const uintptr_t sys = g_api->singleton(sw, kstr("AnimationSystem"));
    void* alloc = nullptr;
    AnimGraphSample sample{};
    const bool ok = sys != 0 &&
                    seh_copy(&alloc, reinterpret_cast<const void*>(sys + static_cast<uintptr_t>(g_anim_l.anim_sys_alloc)),
                             sizeof(alloc)) &&
                    read_anim_heap_ro(alloc, AnimRole::Server, g_anim_l.server_stock, &sample);

    AnimWatchAction act{};
    {
        std::lock_guard<std::mutex> lk(g_anim_mu);
        act = ok ? g_srv_slot.update(gen, g_anim_l.server_stock, sample, now) : g_srv_slot.note_unreadable(gen, now);
    }
    deliver_anim_action(act);
}

void sample_client_anim_graphs() noexcept {
    if (!g_anim_watch_on.load(std::memory_order_acquire) || !g_anim_l.client_ok) return;
    if (!api_has_worlds() || !g_api->session || !g_api->singleton) return;

    KilnSessionInfo sess{};
    sess.size = sizeof sess;
    if (g_api->session(&sess) != KILN_OK) return;
    const uintptr_t cw = sess.worlds[KILN_WORLD_CLIENT];
    const uint32_t gen = cw ? sess.sessions[KILN_WORLD_CLIENT] : 0u;
    const uint64_t now = GetTickCount64();

    bool due_cli = false, due_pred = false;
    {
        std::lock_guard<std::mutex> lk(g_anim_mu);
        due_cli = g_cli_slot.due_to_read(gen, now);
        due_pred = g_pred_slot.due_to_read(gen, now);
    }
    if (!due_cli && !due_pred) return;

    if (!cw || gen == 0) {
        AnimWatchAction a_cli{}, a_pred{};
        {
            std::lock_guard<std::mutex> lk(g_anim_mu);
            a_cli = g_cli_slot.note_unreadable(0, now);
            a_pred = g_pred_slot.note_unreadable(0, now);
        }
        deliver_anim_action(a_cli);
        deliver_anim_action(a_pred);
        return;
    }

    const uintptr_t sys = g_api->singleton(cw, kstr("AnimationSystem"));
    void* cli_alloc = nullptr;
    const bool have_cli_ptr =
        sys != 0 &&
        seh_copy(&cli_alloc, reinterpret_cast<const void*>(sys + static_cast<uintptr_t>(g_anim_l.anim_sys_alloc)),
                 sizeof(cli_alloc)) &&
        cli_alloc != nullptr;

    AnimGraphSample cli_sample{}, pred_sample{};
    const bool cli_ok = due_cli && have_cli_ptr &&
                        read_anim_heap_ro(cli_alloc, AnimRole::ClientDisplay, g_anim_l.client_stock, &cli_sample);
    const void* pred_alloc =
        (have_cli_ptr && g_anim_l.pred_stride > 0)
            ? static_cast<const void*>(static_cast<const uint8_t*>(cli_alloc) + g_anim_l.pred_stride)
            : nullptr;
    const bool pred_ok = due_pred && pred_alloc != nullptr &&
                         read_anim_heap_ro(pred_alloc, AnimRole::ClientPrediction, g_anim_l.pred_stock, &pred_sample);

    AnimWatchAction a_cli{}, a_pred{};
    {
        std::lock_guard<std::mutex> lk(g_anim_mu);
        if (due_cli) {
            a_cli = cli_ok ? g_cli_slot.update(gen, g_anim_l.client_stock, cli_sample, now)
                           : g_cli_slot.note_unreadable(gen, now);
        }
        if (due_pred) {
            a_pred = pred_ok ? g_pred_slot.update(gen, g_anim_l.pred_stock, pred_sample, now)
                             : g_pred_slot.note_unreadable(gen, now);
        }
    }
    deliver_anim_action(a_cli);
    deliver_anim_action(a_pred);
}

void deliver_water_queue_action(const WaterQueueAction& act) noexcept {
    const KilnLimitsInternalApi* lim = limits_internal();
    if (act.need_end_prev && lim && lim->end) {
        const KilnLimitScope prev = WaterDisplayWatch::scope(act.prev_generation);
        (void)lim->end(g_owner, kstr("water.display.messages"), &prev);
    }
    if (act.warn_high) {
        KB_W("water display message queue: reached %llu of %llu messages (85%%); if it fills, water updates from the "
             "server may be skipped until water changes or you rejoin",
             static_cast<unsigned long long>(act.peak), static_cast<unsigned long long>(act.capacity));
    }
    if (act.warn_full) {
        KB_W("water display message queue: %s (%llu of %llu messages); some water updates from the server may be "
             "skipped so water may look out of date until it changes or you rejoin",
             act.dropped ? "filled and dropped updates" : "filled", static_cast<unsigned long long>(act.peak),
             static_cast<unsigned long long>(act.capacity));
    }
    if (act.should_observe && lim && lim->observe) {
        const KilnLimitObserve obs = WaterDisplayWatch::build_observe(g_owner, act);
        (void)lim->observe(&obs, nullptr);
    }
}

void end_water_queue_watch() noexcept {
    uint32_t prev = 0;
    {
        std::lock_guard<std::mutex> lk(g_water_q_mu);
        prev = g_water_q_watch.on_world_stop();
    }
    if (prev == 0) return;
    if (const KilnLimitsInternalApi* lim = limits_internal(); lim && lim->end) {
        const KilnLimitScope sc = WaterDisplayWatch::scope(prev);
        (void)lim->end(g_owner, kstr("water.display.messages"), &sc);
    }
}

bool read_water_display_queue_ro(WaterQueueSample* out) noexcept {
    if (!out) return false;
    for (size_t i = 0, cap = store_growth_capacity(); i < cap; ++i) {
        InstanceSlot* sp = store_growth_slot(i);
        if (!sp) continue;
        InstanceSlot& slot = *sp;
        SlotPin pin;
        void* alloc = slot.alloc_ptr.load(std::memory_order_acquire);
        if (!pin.acquire(slot, alloc) || slot.kind != StoreKind::Water ||
            slot.side.load(std::memory_order_acquire) != StoreSide::Client) {
            continue;
        }
        const auto* base = static_cast<const uint8_t*>(alloc);
        for (int tries = 0; tries < 2; ++tries) {
            uint64_t qcap = 0, r1 = 0, w = 0, r2 = 0;
            if (!seh_copy(&qcap, base + g_water_q_l.cap_off, sizeof(qcap)) ||
                !seh_copy(&r1, base + g_water_q_l.read_off, sizeof(r1)) ||
                !seh_copy(&w, base + g_water_q_l.write_off, sizeof(w)) ||
                !seh_copy(&r2, base + g_water_q_l.read_off, sizeof(r2))) {
                return false;
            }
            if (water_queue_snapshot(qcap, r1, w, r2, g_water_q_l.stock, out)) return true;
        }
        return false;
    }
    return false;
}

void sample_water_display_queue() noexcept {
    if (!g_water_q_on.load(std::memory_order_acquire) || !g_water_q_l.ok) return;
    if (!api_has_worlds() || !g_api->session) return;

    KilnSessionInfo sess{};
    sess.size = sizeof sess;
    if (g_api->session(&sess) != KILN_OK) return;
    const uintptr_t cw = sess.worlds[KILN_WORLD_CLIENT];
    const uint32_t gen = cw ? sess.sessions[KILN_WORLD_CLIENT] : 0u;
    const uint64_t now = GetTickCount64();

    {
        std::lock_guard<std::mutex> lk(g_water_q_mu);
        if (!g_water_q_watch.due_to_read(gen, now)) return;
    }

    if (!cw || gen == 0) {
        WaterQueueAction act{};
        {
            std::lock_guard<std::mutex> lk(g_water_q_mu);
            act = g_water_q_watch.note_unreadable(0, now);
        }
        deliver_water_queue_action(act);
        return;
    }

    WaterQueueSample sample{};
    const bool ok = read_water_display_queue_ro(&sample);

    WaterQueueAction act{};
    {
        std::lock_guard<std::mutex> lk(g_water_q_mu);
        act = ok ? g_water_q_watch.update(gen, g_water_q_l.stock, sample, now)
                 : g_water_q_watch.note_unreadable(gen, now);
    }
    deliver_water_queue_action(act);
}

void KILN_CALL on_client_pre(const KilnTickInfo*, void*) {
    try {
        sample_client_anim_graphs();
        sample_water_display_queue();
    } catch (...) {
    }
}

void KILN_CALL on_watch_world(const KilnWorldEvent* e, void*) {
    if (!e || e->event != KILN_WORLD_STOPPING) return;
    try {
        if (e->kind == KILN_WORLD_SERVER) {
            end_anim_slot(g_srv_slot);
        } else if (e->kind == KILN_WORLD_CLIENT) {
            end_anim_slot(g_cli_slot);
            end_anim_slot(g_pred_slot);
            end_water_queue_watch();
        }
    } catch (...) {
    }
}

}  // namespace

void watch_limits_install() noexcept {
    try {
        if (!g_api || !g_api->feature || !g_api->constant) return;
        const bool has_worlds = api_has_worlds();
        const bool is_client = has_worlds && g_api->side && g_api->side() == KILN_SIDE_CLIENT;

        if (g_api->feature(kstr("qualified/build.watch_anim_graph"))) {
            AnimWatchLayout l{};
            int64_t srv_sz = 0;
            const bool base_ok =
                read_cst("build/anim_sys.alloc", l.anim_sys_alloc) && l.anim_sys_alloc >= 0 &&
                read_cst("build/anim_graph.server_size", srv_sz) && srv_sz > 0 &&
                read_cst("build/tlsf.heap", l.tlsf_heap) &&
                read_cst("build/tlsf.stats_live_count", l.tlsf_stats_live_count) &&
                read_cst("build/tlsf.stats_used", l.tlsf_stats_used) &&
                read_cst("build/heap.name_ptr", l.heap_name_ptr) &&
                read_cst("build/heap.name_len", l.heap_name_len) &&
                read_cst("build/heap.pool_count", l.heap_pool_count) &&
                read_cst("build/heap.committed", l.heap_committed) &&
                read_cst("build/heap.capacity", l.heap_capacity);
            const bool layout_ok =
                base_ok && l.tlsf_heap == static_cast<int64_t>(sizeof(void*)) && l.tlsf_stats_used > 0 &&
                l.tlsf_stats_live_count ==
                    l.tlsf_stats_used + static_cast<int64_t>(offsetof(AllocatorStatsSnapshot, live_alloc_count)) &&
                (l.tlsf_heap + l.heap_pool_count) ==
                    l.tlsf_stats_used + static_cast<int64_t>(offsetof(AllocatorStatsSnapshot, pool_count)) &&
                (l.tlsf_heap + l.heap_committed) ==
                    l.tlsf_stats_used + static_cast<int64_t>(offsetof(AllocatorStatsSnapshot, committed_pool_bytes)) &&
                (l.tlsf_heap + l.heap_capacity) ==
                    l.tlsf_stats_used + static_cast<int64_t>(offsetof(AllocatorStatsSnapshot, total_capacity_bytes));
            if (layout_ok) {
                l.server_stock = static_cast<uint64_t>(srv_sz);
                l.server_ok = true;
                if (is_client) {
                    int64_t c_off = 0, c_sz = 0, p_off = 0, p_sz = 0;
                    if (read_cst("build/anim_graph.client_off", c_off) &&
                        read_cst("build/anim_graph.client_size", c_sz) &&
                        read_cst("build/anim_graph.pred_off", p_off) &&
                        read_cst("build/anim_graph.pred_size", p_sz) &&
                        c_sz > 0 && p_sz > 0 && p_off > c_off && (p_off - c_off) <= 0x1000) {
                        l.client_stock = static_cast<uint64_t>(c_sz);
                        l.pred_stock = static_cast<uint64_t>(p_sz);
                        l.pred_stride = p_off - c_off;
                        l.client_ok = true;
                    }
                }
                g_anim_l = l;
                g_anim_watch_on.store(true, std::memory_order_release);
            }
        }

        if (is_client && g_api->feature(kstr("qualified/build.watch_water_display"))) {
            WaterQueueWatchLayout wl{};
            int64_t stock = 0;
            if (read_cst("build/water.msg_queue_cap", wl.cap_off) &&
                read_cst("build/water.msg_queue_write", wl.write_off) &&
                read_cst("build/water.msg_queue_read", wl.read_off) &&
                read_cst("build/water.msg_queue_stock", stock) && wl.cap_off > 0 && wl.write_off > wl.cap_off &&
                wl.read_off > wl.write_off && wl.read_off <= 0x2000 && stock > 0 && stock <= 65536) {
                wl.stock = static_cast<uint64_t>(stock);
                wl.ok = true;
                g_water_q_l = wl;
                g_water_q_on.store(true, std::memory_order_release);
            }
        }

        if (is_client && g_api->subscribe_world_tick && (g_anim_l.client_ok || g_water_q_l.ok)) {
            (void)g_api->subscribe_world_tick(g_owner, KILN_WORLD_CLIENT, KILN_TICK_PRE, &on_client_pre, nullptr,
                                              &g_client_tick_sub);
        }
        if (has_worlds && g_api->subscribe_world &&
            (g_anim_watch_on.load(std::memory_order_acquire) || g_water_q_on.load(std::memory_order_acquire))) {
            (void)g_api->subscribe_world(g_owner, &on_watch_world, nullptr, &g_world_sub);
        }
    } catch (...) {
    }
}

void watch_limits_server_pre() noexcept {
    try {
        sample_server_anim_graph();
    } catch (...) {
    }
}

void watch_limits_note_water_queue_dropped() noexcept { g_water_q_watch.note_dropped(); }

}  // namespace kb
