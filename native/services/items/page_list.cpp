// SPDX-License-Identifier: MIT
// gate: binder inventoryState (the game's page collectors: Kiln's bounded allocator in fresh 16-page stack lists)
// gate: raw-function reads the address of items/PageListGrow via api->symbol to verify the list's grow pointer without calling or hooking it
// kiln.items: lets the game's 16-page stack list grow past 128 backpack slots (kiln#533; logic in page_list.h,
// game details in docs/re/items.md).
//
// Two entry hooks (items.collectAddPages, items.collectAllPages; mode before) on both server and client. When the
// incoming list matches the exact fresh 16-entry inline vector (data == &inline_room, count == 0, capacity == 16,
// grow == items/PageListGrow, allocator == 0), Kiln writes its tagged bounded allocator into the allocator field.
// Lists of 16 pages or fewer never allocate; larger lists grow and are freed by the game's own resize and caller
// cleanup. The allocator lives for the whole process (trivially destructible) and the hooks are never removed.
// Feature items.page_list_growth; KILN_PAGE_LIST_GROWTH=0 turns it off.
#include <windows.h>
#include <malloc.h>

#include <atomic>
#include <cstring>
#include <filesystem>
#include <type_traits>

#include "game_functions/items.g.h"
#include "page_list.h"
#include "xfer.h"

namespace kitems {
namespace {

namespace gf = kiln::gate::functions;
namespace ba = kiln::bounded_allocator;

struct Runtime {
    void* table[page_list::kTableSlots]{};
    struct alignas(16) Obj {
        void** table;
    } obj{table};
    std::atomic<size_t> min_align{0};
    ba::AllocatorStats stats{};
};
Runtime g_rt;
static_assert(std::is_trivially_destructible_v<Runtime>);

page_list::Layout g_l{};
uintptr_t g_tagged = 0;
std::atomic<bool> g_said_used{false};
bool g_lab_trace = false;
uint64_t g_last_allocs = 0, g_last_frees = 0, g_last_refused_allocs = 0, g_last_refused_frees = 0;

void* __fastcall alloc_fn(void*, size_t bytes, size_t alignment, uintptr_t, uint8_t) {
    void* p = ba::bounded_alloc(bytes, alignment, page_list::kMaxBufferBytes,
                                g_rt.min_align.load(std::memory_order_acquire), &g_rt.stats,
                                [](size_t n, size_t a) { return _aligned_malloc(n, a); });
    if (p && !g_said_used.exchange(true, std::memory_order_acq_rel)) {
        items_log(KILN_LOG_INFO,
                  "page_list: a page list grew past %llu pages (%zu bytes) with Kiln's bounded allocator (said once)",
                  static_cast<unsigned long long>(g_l.inline_cap), bytes);
    }
    return p;
}

void __fastcall free_fn(void*, void* data, uintptr_t) {
    ba::bounded_free(data, &g_rt.stats, [](void* p) { _aligned_free(p); });
}

void* __fastcall none_fn(void*) { return nullptr; }

constexpr uintptr_t kMinUserAddr = 0x10000;  // kiln-game-value: not a game value: Win64 null-guard page floor

__declspec(noinline) void seh_arm(uintptr_t list_ptr) {
    if (list_ptr < kMinUserAddr) return;
    __try {
        (void)page_list::arm(reinterpret_cast<uint8_t*>(list_ptr), g_l, g_tagged);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void on_collect_add(gf::items::collectAddPages::BeforeEvent& ev) {
    seh_arm(reinterpret_cast<uintptr_t>(ev.list));
}

void on_collect_all(gf::items::collectAllPages::BeforeEvent& ev) {
    seh_arm(reinterpret_cast<uintptr_t>(ev.list));
}

int env_switch(const char* name) {
    char b[8];
    const DWORD n = GetEnvironmentVariableA(name, b, sizeof b);
    if (n != 1) return -1;
    return b[0] == '0' ? 0 : b[0] == '1' ? 1 : -1;
}

}  // namespace

void page_list_init() {
    const KilnApi* api = items_api();
    const int forced = env_switch("KILN_PAGE_LIST_GROWTH");
    if (forced == 0) {
        items_log(KILN_LOG_INFO, "page_list: inventories past 16 pages keep the game's own list (KILN_PAGE_LIST_GROWTH=0)");
        return;
    }
    static const char kFeature[] = "items.page_list_growth";
    if (!api->feature(KilnStr{kFeature, sizeof kFeature - 1})) {
        items_log(KILN_LOG_INFO,
                  "page_list: inventories past 16 pages keep the game's own list on this build (feature %s is off)",
                  kFeature);
        return;
    }
    if (!gf::items::collectAddPages::is_resolved() || !gf::items::collectAllPages::is_resolved()) {
        items_log(KILN_LOG_INFO,
                  "page_list: inventories past 16 pages keep the game's own list on this build (page collector hook is off)");
        return;
    }
    static const char kGrowSym[] = "items/PageListGrow";
    uintptr_t grow_fn = 0;
    if (api->symbol(KilnStr{kGrowSym, sizeof kGrowSym - 1}, &grow_fn) != KILN_OK || !grow_fn) {
        items_log(KILN_LOG_INFO,
                  "page_list: inventories past 16 pages keep the game's own list on this build (%s did not resolve)",
                  kGrowSym);
        return;
    }
    const auto constant = [api](const char* name, int64_t* out) {
        return api->constant(KilnStr{name, std::strlen(name)}, out) == KILN_OK;
    };
    if (const char* why = page_list::resolve_layout(constant, grow_fn, &g_l)) {
        items_log(KILN_LOG_WARN, "page_list: inventories past 16 pages keep the game's own list: %s", why);
        return;
    }
    g_rt.min_align.store(g_l.alloc_align, std::memory_order_release);
    for (void*& slot : g_rt.table) slot = reinterpret_cast<void*>(&none_fn);
    g_rt.table[g_l.alloc_slot / sizeof(void*)] = reinterpret_cast<void*>(&alloc_fn);
    g_rt.table[g_l.free_slot / sizeof(void*)] = reinterpret_cast<void*>(&free_fn);
    g_tagged = reinterpret_cast<uintptr_t>(&g_rt.obj) | g_l.alloc_tag;

    auto sub_add = gf::items::collectAddPages::before(items_owner(), &on_collect_add, 0, 0, "items/PageListGrowthAdd");
    auto sub_all = gf::items::collectAllPages::before(items_owner(), &on_collect_all, 0, 0, "items/PageListGrowthAll");
    if (!sub_add || !sub_all) {
        items_log(KILN_LOG_WARN,
                  "page_list: hooking the game's page collectors failed (add status %d, all status %d)",
                  static_cast<int>(sub_add.status()), static_cast<int>(sub_all.status()));
        return;
    }
    sub_add.detach();  // never removed: an in-flight caller may hold a buffer of Kiln's allocator until it exits
    sub_all.detach();

    char data_buf[1024];
    size_t data_len = 0;
    if (api->path(KILN_PATH_DATA, data_buf, sizeof data_buf, &data_len) == KILN_OK) {
        std::error_code ec;
        const auto marker =
            std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(data_buf), data_len)) /
            "kiln.items" / "page-list-lab";
        g_lab_trace = std::filesystem::exists(marker, ec);
    }

    items_log(KILN_LOG_INFO,
              "page_list: inventories past %llu pages grow with Kiln's bounded allocator (up to %zu bytes a buffer; "
              "KILN_PAGE_LIST_GROWTH=0 turns it off)",
              static_cast<unsigned long long>(g_l.inline_cap), page_list::kMaxBufferBytes);
}

void page_list_world_stop() {
    const uint64_t allocs = g_rt.stats.total_allocs.load(std::memory_order_acquire);
    const uint64_t frees = g_rt.stats.total_frees.load(std::memory_order_acquire);
    const uint64_t live = g_rt.stats.live_blocks.load(std::memory_order_acquire);
    const uint64_t ra = g_rt.stats.refused_allocs.load(std::memory_order_acquire);
    const uint64_t rf = g_rt.stats.refused_frees.load(std::memory_order_acquire);
    if (allocs || live || ra || rf) {
        items_log(KILN_LOG_INFO,
                  "page_list: world stop summary: %llu alloc(s), %llu free(s), %llu live, %llu refused alloc(s), %llu refused free(s)",
                  static_cast<unsigned long long>(allocs), static_cast<unsigned long long>(frees),
                  static_cast<unsigned long long>(live), static_cast<unsigned long long>(ra),
                  static_cast<unsigned long long>(rf));
    }
}

void page_list_lab_tick() {
    if (!g_lab_trace) return;
    const uint64_t allocs = g_rt.stats.total_allocs.load(std::memory_order_acquire);
    const uint64_t frees = g_rt.stats.total_frees.load(std::memory_order_acquire);
    const uint64_t live = g_rt.stats.live_blocks.load(std::memory_order_acquire);
    const uint64_t ra = g_rt.stats.refused_allocs.load(std::memory_order_acquire);
    const uint64_t rf = g_rt.stats.refused_frees.load(std::memory_order_acquire);
    if (allocs == g_last_allocs && frees == g_last_frees && ra == g_last_refused_allocs && rf == g_last_refused_frees)
        return;
    g_last_allocs = allocs;
    g_last_frees = frees;
    g_last_refused_allocs = ra;
    g_last_refused_frees = rf;
    items_log(KILN_LOG_INFO,
              "page_list-lab: allocs=%llu frees=%llu live=%llu refused_allocs=%llu refused_frees=%llu",
              static_cast<unsigned long long>(allocs), static_cast<unsigned long long>(frees),
              static_cast<unsigned long long>(live), static_cast<unsigned long long>(ra),
              static_cast<unsigned long long>(rf));
}

}  // namespace kitems
