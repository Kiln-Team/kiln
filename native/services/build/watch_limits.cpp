// SPDX-License-Identifier: MIT
// gate: binder worldState (counts LIMITS.md rows 75 animation.graph.bytes and 89 water.display.messages; writes no game memory)
#include "watch_limits.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <atomic>
#include <cstddef>
#include <cstdint>

#include "internal.h"
#include "store_growth.h"

namespace kb {
namespace {
using namespace kb::vstore_dyn;
using kiln::limits::EverySecond;
using kiln::limits::Watch;
using kiln::limits::WatchHost;
using kiln::limits::WatchSample;
using kiln::limits::WatchText;

constexpr uint64_t kBudgetCacheMs = 2000;

constexpr WatchText heap_text(const char* what) {
    return {what, " MiB", 1u << 20, "If it fills up, the game can crash. Fewer creatures at once help.",
            "The game can crash now. Fewer creatures at once help."};
}

struct Heap {
    Watch watch;
    std::string_view name;
    uint64_t size = 0;  // the game's own, 0: unknown build
    uint32_t grown_session = 0;  // the last world whose heap body_store.cpp grows
};
Heap g_world_heap{{"animation.graph.bytes", KILN_LIMIT_SCOPE_WORLD, KILN_WORLD_SERVER, 0,
                   heap_text("the world's animation memory")},
                  "AnimationGraph_Server"};
Heap g_shown_heap{{"animation.graph.bytes", KILN_LIMIT_SCOPE_WORLD, KILN_WORLD_CLIENT, 0,
                   heap_text("the animation memory of what you see")},
                  "AnimationGraph_Client"};
Heap g_predicted_heap{{"animation.graph.bytes", KILN_LIMIT_SCOPE_WORLD, KILN_WORLD_CLIENT, 1,
                       heap_text("your own character's animation memory")},
                      "AnimationGraph_Prediction"};
watch::HeapLayout g_heap_l{};
int64_t g_system_alloc = -1;      // AnimationSystem: its allocator
int64_t g_predicted_offset = -1;  // from the display's allocator to the prediction's
bool g_heaps_on = false;          // plugin main only, before the first tick, as everything above

// No line of its own: water_store_dynamic.cpp says it once when the game refuses a message.
Watch g_water_watch{"water.display.messages", KILN_LIMIT_SCOPE_WORLD, KILN_WORLD_CLIENT};
watch::QueueLayout g_queue_l{};
bool g_queue_on = false;
std::atomic<uint64_t> g_water_refused{0};

EverySecond g_server_second, g_client_second;

WatchHost host(bool warn = true) noexcept {
    return {kiln::limits::watch_api(g_api), g_owner,
            warn ? +[](const char* line) { KB_W("%s", line); } : nullptr};
}

bool guarded(void* dst, uintptr_t src, size_t n) noexcept { return seh_copy(dst, reinterpret_cast<const void*>(src), n); }

// body_store.cpp adds memory to a heap it grows whenever that is full, so 95% of it is no news while the machine has memory
// to give. With less than one piece left it runs full like the game's own heap, and the line must come before it does: the
// game can end inside the call that gets nothing. Remembered for the world: a heap that closes can't be pinned any more.
bool still_grows(Heap& heap, uintptr_t alloc, uint32_t session) noexcept {
    SlotPin pin;
    const InstanceSlot* slot = store_growth_pin(reinterpret_cast<void*>(alloc), pin);
    if (slot && slot->kind == StoreKind::Bodies) heap.grown_session = session;
    return heap.grown_session == session && store_growth_os_budget(kBudgetCacheMs).safe_headroom >= kMinStepBytes;
}

// The live world of this kind and its session since boot.
bool live_world(uint32_t kind, uintptr_t* world, uint32_t* session) noexcept {
    KilnSessionInfo s{};
    s.size = sizeof s;
    if (g_api->session(&s) != KILN_OK || !s.worlds[kind]) return false;
    *world = s.worlds[kind];
    *session = s.sessions[kind];
    return true;
}

uintptr_t animation_heap(uintptr_t world) noexcept {
    const uintptr_t system = g_api->singleton(world, kstr("AnimationSystem"));
    uintptr_t alloc = 0;
    return system && guarded(&alloc, system + static_cast<uintptr_t>(g_system_alloc), sizeof alloc) ? alloc : 0;
}

bool count_heap(Heap& heap, uintptr_t alloc, uint32_t session, uint64_t now, bool may_report) {
    WatchSample s;
    if (!heap.size || !watch::read_heap(&guarded, alloc, g_heap_l, heap.name, heap.size, &s)) return false;
    return heap.watch.note(host(!still_grows(heap, alloc, session)), session, s, now, may_report);
}

// The player's water display, held open by the registry's pin while its queue is read.
bool read_queue(WatchSample* out) noexcept {
    for (size_t i = 0; i < store_growth_slots(); ++i) {
        InstanceSlot& slot = store_growth_slot(i);
        SlotPin pin;
        void* display = slot.alloc_ptr.load(std::memory_order_acquire);  // the heap is the object's first member
        if (pin.acquire(slot, display) && slot.kind == StoreKind::Water &&
            slot.side.load(std::memory_order_acquire) == StoreSide::Client)
            return watch::read_water_queue(&guarded, reinterpret_cast<uintptr_t>(display), g_queue_l, out);
    }
    return false;
}

void KILN_CALL on_client_pre(const KilnTickInfo*, void*) {
    const uint64_t now = GetTickCount64();
    if (!g_client_second.due(now)) return;
    try {
        uintptr_t world = 0;
        uint32_t session = 0;
        if (!live_world(KILN_WORLD_CLIENT, &world, &session)) return;
        bool reported = false;
        if (g_heaps_on) {
            if (const uintptr_t alloc = animation_heap(world)) {
                reported = count_heap(g_shown_heap, alloc, session, now, true);
                reported |= count_heap(g_predicted_heap, alloc + static_cast<uintptr_t>(g_predicted_offset), session, now, !reported);
            }
        }
        WatchSample s;
        if (g_queue_on && read_queue(&s)) {
            s.lost = g_water_refused.load(std::memory_order_relaxed);
            g_water_watch.note(host(), session, s, now, !reported);
        }
    } catch (...) {
    }
}

void KILN_CALL on_world(const KilnWorldEvent* e, void*) {
    if (e->event != KILN_WORLD_STOPPING) return;
    try {
        if (e->kind == KILN_WORLD_SERVER) g_world_heap.watch.end(host(), e->session);
        if (e->kind != KILN_WORLD_CLIENT) return;
        g_shown_heap.watch.end(host(), e->session);
        g_predicted_heap.watch.end(host(), e->session);
        g_water_watch.end(host(), e->session);
        g_water_refused.store(0, std::memory_order_relaxed);
    } catch (...) {
    }
}

bool cst(const char* name, int64_t* out) noexcept { return g_api->constant(kstr(name), out) == KILN_OK; }

// The heap's statistics lie as AllocatorStatsSnapshot has them on this build.
bool stats_as_measured() noexcept {
    int64_t heap = 0, used = 0, live = 0, pools = 0, committed = 0, capacity = 0;
    return cst("build/tlsf.heap", &heap) && cst("build/tlsf.stats_used", &used) && cst("build/tlsf.stats_live_count", &live) &&
           cst("build/heap.pool_count", &pools) && cst("build/heap.committed", &committed) &&
           cst("build/heap.capacity", &capacity) && used > 0 &&
           live == used + static_cast<int64_t>(offsetof(AllocatorStatsSnapshot, live_alloc_count)) &&
           heap + pools == used + static_cast<int64_t>(offsetof(AllocatorStatsSnapshot, pool_count)) &&
           heap + committed == used + static_cast<int64_t>(offsetof(AllocatorStatsSnapshot, committed_pool_bytes)) &&
           heap + capacity == used + static_cast<int64_t>(offsetof(AllocatorStatsSnapshot, total_capacity_bytes));
}

void install_heaps(bool client) noexcept {
    int64_t heap = 0, size = 0;
    watch::HeapLayout l{};
    if (!g_api->feature(kstr("qualified/build.watch_anim_graph")) || !stats_as_measured() || !cst("build/tlsf.heap", &heap) ||
        !cst("build/heap.name_ptr", &l.name_ptr) || !cst("build/heap.name_len", &l.name_len) ||
        !cst("build/tlsf.stats_used", &l.stats) || !cst("build/anim_sys.alloc", &g_system_alloc) ||
        !cst("build/anim_graph.server_size", &size))
        return;
    l.name_ptr += heap;
    l.name_len += heap;
    g_heap_l = l;
    g_world_heap.size = static_cast<uint64_t>(size);
    int64_t shown = 0, shown_size = 0, predicted = 0, predicted_size = 0;
    if (client && cst("build/anim_graph.client_off", &shown) && cst("build/anim_graph.client_size", &shown_size) &&
        cst("build/anim_graph.pred_off", &predicted) && cst("build/anim_graph.pred_size", &predicted_size) && predicted > shown) {
        g_predicted_offset = predicted - shown;
        g_shown_heap.size = static_cast<uint64_t>(shown_size);
        g_predicted_heap.size = static_cast<uint64_t>(predicted_size);
    }
    g_heaps_on = true;
}

}  // namespace

// In kiln_plugin_main, after water_store_install.
void watch_limits_install() noexcept {
    if (g_api->size < offsetof(KilnApi, session) + sizeof(g_api->session)) return;
    const bool client = g_api->side() == KILN_SIDE_CLIENT;
    install_heaps(client);
    int64_t stock = 0;
    g_queue_on = client && g_api->feature(kstr("qualified/build.watch_water_display")) &&
                 cst("build/water.msg_queue_cap", &g_queue_l.capacity) && cst("build/water.msg_queue_write", &g_queue_l.write) &&
                 cst("build/water.msg_queue_read", &g_queue_l.read) && cst("build/water.msg_queue_stock", &stock) && stock > 0;
    g_queue_l.stock = static_cast<uint64_t>(stock);
    if (!g_heaps_on && !g_queue_on) return;
    KilnHandle h = 0;
    (void)g_api->subscribe_world(g_owner, &on_world, nullptr, &h);
    if (client) (void)g_api->subscribe_world_tick(g_owner, KILN_WORLD_CLIENT, KILN_TICK_PRE, &on_client_pre, nullptr, &h);
}

void watch_limits_server_pre() noexcept {
    if (!g_heaps_on) return;
    const uint64_t now = GetTickCount64();
    if (!g_server_second.due(now)) return;
    try {
        uintptr_t world = 0;
        uint32_t session = 0;
        if (live_world(KILN_WORLD_SERVER, &world, &session)) count_heap(g_world_heap, animation_heap(world), session, now, true);
    } catch (...) {
    }
}

void watch_limits_water_refused() noexcept { g_water_refused.fetch_add(1, std::memory_order_relaxed); }

}  // namespace kb
