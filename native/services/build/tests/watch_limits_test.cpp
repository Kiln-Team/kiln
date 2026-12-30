// SPDX-License-Identifier: MIT
// The animation heaps and the water messages (watch_limits.h, LIMITS.md rows 75 and 89) read from laid-out memory.
#include "../watch_limits.h"
#include "limits_watch_check.h"

using namespace kb::watch;
using kiln::limits::Watch;
using kiln::limits::WatchSample;
using watchtest::Memory;

namespace {

constexpr uintptr_t kHeap = 0x100000, kName = 0x200000, kDisplay = 0x300000;
constexpr uint64_t kMiB = 1u << 20, kSize = 44 * kMiB;
const HeapLayout kHeapLayout{0x10, 0x18, 0x40};
const QueueLayout kQueueLayout{0x20, 0x28, 0x30, 1024};

Memory heap(std::string_view name, const kb::vstore_dyn::AllocatorStatsSnapshot& stats) {
    Memory m;
    m.block(kHeap, 0x200);
    m.block(kName, name.size());
    std::memcpy(m.find(kName, name.size()), name.data(), name.size());
    m.put<uint64_t>(kHeap + 0x10, kName);
    m.put<uint64_t>(kHeap + 0x18, name.size());
    m.put(kHeap + 0x40, stats);
    return m;
}

void animation_heaps() {
    kb::vstore_dyn::AllocatorStatsSnapshot st{};
    st.used_bytes = 10 * kMiB;
    st.peak_used_bytes = 14 * kMiB;
    st.total_capacity_bytes = kSize;
    constexpr std::string_view kServer = "AnimationGraph_Server";
    WatchSample s;
    Memory m = heap(kServer, st);
    CHECK(read_heap(m, kHeap, kHeapLayout, kServer, kSize, &s));
    CHECK(s.capacity == kSize && s.used == 10 * kMiB && s.peak == 14 * kMiB && s.lost == 0);
    CHECK(!read_heap(m, kHeap, kHeapLayout, "AnimationGraph_Client", kSize, &s));   // same length, another heap
    CHECK(!read_heap(m, kHeap, kHeapLayout, "AnimationGraph", kSize, &s));
    CHECK(!read_heap(m, 0, kHeapLayout, kServer, kSize, &s));
    CHECK(!read_heap(m, 0x900000, kHeapLayout, kServer, kSize, &s));

    // A heap that grew since (Kiln's 1.0 body_store or another loader gave it more) is counted at its new size, keeps the
    // game's stock size in stock_capacity, never warns at 95% of stock, and speaks of the real size if it fills.
    st.total_capacity_bytes = 2 * kSize;
    st.used_bytes = 43 * kMiB;
    st.peak_used_bytes = 43 * kMiB;
    m = heap(kServer, st);
    CHECK(read_heap(m, kHeap, kHeapLayout, kServer, kSize, &s) && s.capacity == 2 * kSize && s.stock_capacity == kSize);
    {
        watchtest::Host h;
        Watch w("animation.graph.bytes", KILN_LIMIT_SCOPE_WORLD, KILN_WORLD_SERVER, 0,
                {"the world's animation memory", " MiB", kMiB, "Near.", "Full."});
        CHECK(w.note(h, 1, s, 1000));
        CHECK(h.lines.empty());  // 43 of 88 MiB is well under 95% of the real size
        CHECK(h.has("\"stockCapacity\":" + std::to_string(kSize)));
        CHECK(h.has("\"effectiveCapacity\":" + std::to_string(2 * kSize)));
        CHECK(h.has("\"expanded\":true"));
        st.used_bytes = 84 * kMiB;
        st.peak_used_bytes = 84 * kMiB;
        m = heap(kServer, st);
        CHECK(read_heap(m, kHeap, kHeapLayout, kServer, kSize, &s));
        w.note(h, 1, s, 2000);
        CHECK(h.lines.size() == 1 && h.lines[0] == "the world's animation memory is 95% full (84 of 88 MiB). Near.");
        CHECK(h.refused == 0);
    }
    st.used_bytes = 10 * kMiB;
    st.peak_used_bytes = 14 * kMiB;
    st.total_capacity_bytes = kSize - 1;
    m = heap(kServer, st);
    CHECK(!read_heap(m, kHeap, kHeapLayout, kServer, kSize, &s));
    st.total_capacity_bytes = kSize;
    st.used_bytes = kSize + 1;
    m = heap(kServer, st);
    CHECK(!read_heap(m, kHeap, kHeapLayout, kServer, kSize, &s));

    // The game allocates between the two copies: no count this second.
    st.used_bytes = 10 * kMiB;
    m = heap(kServer, st);
    int copies = 0;
    const auto moving = [&](void* out, uintptr_t at, size_t n) {
        if (at == kHeap + 0x40 && ++copies == 2) m.put<uint64_t>(kHeap + 0x40, 11 * kMiB);
        return m(out, at, n);
    };
    CHECK(!read_heap(moving, kHeap, kHeapLayout, kServer, kSize, &s));

    st.fallback_used_bytes = 4096;
    m = heap(kServer, st);
    CHECK(read_heap(m, kHeap, kHeapLayout, kServer, kSize, &s) && s.lost == 4096);

    // The three heaps of a hosted game are three rows of the file.
    watchtest::Host h;
    Watch server("animation.graph.bytes", KILN_LIMIT_SCOPE_WORLD, KILN_WORLD_SERVER);
    Watch shown("animation.graph.bytes", KILN_LIMIT_SCOPE_WORLD, KILN_WORLD_CLIENT, 0);
    Watch own("animation.graph.bytes", KILN_LIMIT_SCOPE_WORLD, KILN_WORLD_CLIENT, 1);
    CHECK(server.note(h, 1, {kSize, 1111, 0, 0, 0}, 1000));
    CHECK(shown.note(h, 1, {25 * kMiB, 2222, 0, 0, 0}, 1000));
    CHECK(own.note(h, 1, {16 * kMiB, 3333, 0, 0, 0}, 1000));
    CHECK(h.has("\"peakUsed\":1111") && h.has("\"peakUsed\":2222") && h.has("\"peakUsed\":3333") && h.refused == 0);
}

// count_heap of watch_limits.cpp over a heap of the real registry slot: what it writes depends on whether body_store.cpp
// grows the heap and whether the machine has memory to give.
namespace counted {
using namespace kb::vstore_dyn;
using kiln::limits::WatchHost;
using kiln::limits::WatchText;
Memory game;
SlotTable slots;
OsMemBudget machine;
std::vector<std::string> lines;
const KilnApi* const g_api = nullptr;  // log lines only
constexpr KilnOwner g_owner = watchtest::kOwner;
const HeapLayout g_heap_l = kHeapLayout;
bool guarded(void* out, uintptr_t at, size_t n) { return game(out, at, n); }
InstanceSlot* store_growth_pin(void* alloc, SlotPin& pin) {
    InstanceSlot* slot = slots.find(alloc);
    return slot && pin.acquire(*slot, alloc) ? slot : nullptr;
}
OsMemBudget store_growth_os_budget(uint64_t) { return machine; }
namespace watch = kb::watch;
#define KB_W(format, line) lines.emplace_back(line)
#include "watch_limits_count.inc"
#undef KB_W

Heap server_heap() {
    return {{"animation.graph.bytes", KILN_LIMIT_SCOPE_WORLD, KILN_WORLD_SERVER, 0,
             {"the world's animation memory", " MiB", kMiB, "Near.", "Full."}},
            "AnimationGraph_Server",
            kSize};
}
void use(uint64_t used, uint64_t capacity) {
    AllocatorStatsSnapshot st{};
    st.used_bytes = st.peak_used_bytes = used;
    st.total_capacity_bytes = capacity;
    game = heap("AnimationGraph_Server", st);
}

void lines_of_a_heap_kiln_grows() {
    auto* alloc = reinterpret_cast<void*>(kHeap);
    machine.safe_headroom = 1ull << 30;
    use(43 * kMiB, kSize);
    Heap stock = server_heap();  // no mod asked for more: the game's own fixed heap
    count_heap(stock, kHeap, 1, 1000, true);
    CHECK(lines.size() == 1 && lines[0] == "the world's animation memory is 97% full (43 of 44 MiB). Near.");
    lines.clear();

    slots[0].kind = StoreKind::Bodies;
    slots[0].publish(alloc);
    Heap grown = server_heap();
    count_heap(grown, kHeap, 1, 1000, true);  // about to get another piece
    use(74 * kMiB, 76 * kMiB);
    count_heap(grown, kHeap, 1, 2000, true);
    CHECK(lines.empty());
    machine.safe_headroom = kMinStepBytes - 1;  // the machine's memory is used up: nothing comes after this piece
    count_heap(grown, kHeap, 1, 3000, true);
    count_heap(grown, kHeap, 1, 4000, true);
    CHECK(lines.size() == 1 && lines[0] == "the world's animation memory is 97% full (74 of 76 MiB). Near.");
    lines.clear();
    use(30 * kMiB, 76 * kMiB);  // a next world with room says nothing, however little the machine has
    count_heap(grown, kHeap, 2, 5000, true);
    CHECK(lines.empty());

    machine.safe_headroom = 1ull << 30;
    use(43 * kMiB, kSize);
    count_heap(grown, kHeap, 3, 6000, true);
    slots[0].close_and_drain(nullptr);  // the world closes: no pin any more, and still no line
    count_heap(grown, kHeap, 3, 7000, true);
    CHECK(lines.empty());
    count_heap(grown, kHeap, 4, 8000, true);  // a world made after the last mod that asked is gone
    CHECK(lines.size() == 1);
}
}  // namespace counted

void water_messages() {
    Memory m;
    m.block(kDisplay, 0x100);
    m.put<uint64_t>(kDisplay + 0x20, 1024);
    m.put<uint64_t>(kDisplay + 0x28, 620);
    m.put<uint64_t>(kDisplay + 0x30, 500);
    WatchSample s;
    CHECK(read_water_queue(m, kDisplay, kQueueLayout, &s) && s.capacity == 1024 && s.used == 120);
    CHECK(!read_water_queue(m, 0, kQueueLayout, &s));
    CHECK(!read_water_queue(m, 0x900000, kQueueLayout, &s));

    int reads = 0;
    const auto moving = [&](void* out, uintptr_t at, size_t n) {
        const bool ok = m(out, at, n);
        if (at == kDisplay + 0x30 && ++reads == 1) m.put<uint64_t>(kDisplay + 0x30, 501);
        return ok;
    };
    CHECK(!read_water_queue(moving, kDisplay, kQueueLayout, &s));  // the game took one meanwhile

    m.put<uint64_t>(kDisplay + 0x30, 621);  // read past written
    CHECK(!read_water_queue(m, kDisplay, kQueueLayout, &s));
    m.put<uint64_t>(kDisplay + 0x28, 621 + 1025);  // more than there is room for
    CHECK(!read_water_queue(m, kDisplay, kQueueLayout, &s));
    m.put<uint64_t>(kDisplay + 0x28, 621 + 1024);
    CHECK(read_water_queue(m, kDisplay, kQueueLayout, &s) && s.used == 1024);
    m.put<uint64_t>(kDisplay + 0x20, 2048);
    CHECK(!read_water_queue(m, kDisplay, kQueueLayout, &s));
}

}  // namespace

int main() {
    animation_heaps();
    counted::lines_of_a_heap_kiln_grows();
    water_messages();
    return watchtest::done("watch_limits_test");
}
