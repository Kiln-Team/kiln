// SPDX-License-Identifier: MIT
// Host unit, canary, TSan concurrency, generation-swap, and -O2 microbenchmark tests for PoseRoomPool & init_stack_into_lane.
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <thread>
#include <vector>

#include "pose_room.h"

namespace {

int g_pass = 0, g_fail = 0;

void check(bool cond, const char* msg) {
    if (cond) {
        ++g_pass;
    } else {
        ++g_fail;
        std::cerr << "FAIL: " << msg << "\n";
    }
}

using namespace kpa::pose_room;

StackOffsets stock_offsets() {
    StackOffsets o{};
    o.allocator = 0x10;
    o.buffer = 0x18;
    o.capacity = 0x20;
    o.default_pose = 0x08;
    o.depth = 0x30;
    o.frame = 0x28;
    o.joints = 0x38;
    o.valid = 0x40;
    o.desc_default_pose = 0x08;
    o.desc_push_default = 0x10;
    o.dpose_joints = 0x08;
    o.free_vslot = 0x10;
    return o;
}

// Simulated engine TLSF allocator to verify Kiln lane buffers NEVER route to TLSF on release.
struct FakeTlsf {
    const LaneAllocatorVtable* vtable = nullptr;
    std::atomic<uint64_t> frees{0};
    void* last_freed = nullptr;
};

void tlsf_free(void* self, void* ptr, uint64_t) {
    auto* t = static_cast<FakeTlsf*>(self);
    t->last_freed = ptr;
    t->frees.fetch_add(1, std::memory_order_relaxed);
}

const LaneAllocatorVtable kTlsfVtable = {nullptr, nullptr, &tlsf_free, nullptr};

void dispatch_vtable_free(void* alloc, void* buf, uint32_t free_vslot) {
    if (!alloc || !buf) return;
    const auto* vt = *reinterpret_cast<const uint8_t* const*>(alloc);
    using FreeFn = void (*)(void*, void*, uint64_t);
    FreeFn fn = nullptr;
    std::memcpy(&fn, vt + free_vslot, sizeof fn);
    if (fn) fn(alloc, buf, 0);
}

void test_canaries_alignment_and_poison() {
    PoseRoomPool pool;
    auto gen = pool.prepare_generation(155648, 8, 4, 64, true);
    check(gen != nullptr, "prepare_generation(155648, 8, 4) succeeds");
    check(gen->total_lanes == 12, "total_lanes == 8 + 4");
    check(gen->canaries_intact(), "initial canaries intact");
    for (uint32_t i = 0; i < gen->total_lanes; ++i) {
        const auto addr = reinterpret_cast<uintptr_t>(gen->slots[i].buf);
        check((addr % 64) == 0, "lane buffer is 64-byte aligned");
    }
    pool.publish_generation(std::move(gen));
    check(pool.is_expanded(), "pool expanded after publish");
    check(pool.active_capacity() == 155648, "active_capacity == 155648");

    LaneSlot* slot = pool.acquire();
    check(slot != nullptr, "acquire returns slot");
    check(PoseRoomPool::current_thread_holds_lane(), "current_thread_holds_lane true while active");
    // Write every single usable byte [0 .. capacity - 1]
    std::memset(slot->buf, 0x5A, static_cast<size_t>(slot->capacity));
    check(pool.active_canaries_intact(), "writing full [0..capacity) preserves both end canaries");

    // Verify 1-byte underflow/overflow is caught by canaries
    slot->buf[-1] = 0x00;
    check(!pool.active_canaries_intact(), "1-byte underflow detected by leading canary");
    slot->buf[-1] = kPoseCanaryByte;
    slot->buf[slot->capacity] = 0x00;
    check(!pool.active_canaries_intact(), "1-byte overflow detected by trailing canary");
    slot->buf[slot->capacity] = kPoseCanaryByte;
    check(pool.active_canaries_intact(), "canaries restored");

    // Release via engine IAllocator vtable[2] (exact game free helper ABI!)
    uint8_t* ptr = slot->buf;
    dispatch_vtable_free(static_cast<void*>(slot), ptr, 0x10);
    check(!PoseRoomPool::current_thread_holds_lane(), "current_thread_holds_lane false after release");
    check(ptr[0] == kPosePoisonByte && ptr[slot->capacity - 1] == kPosePoisonByte,
          "returned buffer is poisoned with 0xDE");

    const PoolStats st = pool.stats();
    check(st.acquires == 1 && st.releases == 1 && st.bad_frees == 0 && st.exhaustions == 0,
          "stats count 1 acquire, 1 release, 0 bad frees");
    pool.shutdown();
    check(!pool.is_expanded(), "pool inactive after shutdown");
}

void test_init_stack_and_allocator_ownership() {
    PoseRoomPool pool;
    auto gen = pool.prepare_generation(155648, 4, 2, 64, true);
    pool.publish_generation(std::move(gen));

    const StackOffsets off = stock_offsets();
    FakeTlsf tlsf{&kTlsfVtable, 0, nullptr};
    uint8_t dummy_tlsf_buf[64]{};

    // Build JointStack with an existing TLSF buffer + a valid ModelPose default pose (J = 104).
    alignas(16) uint8_t stack[0x60]{};
    void* tlsf_ptr = &tlsf;
    void* old_buf = dummy_tlsf_buf;
    std::memcpy(stack + off.allocator, &tlsf_ptr, sizeof tlsf_ptr);
    std::memcpy(stack + off.buffer, &old_buf, sizeof old_buf);

    constexpr uint32_t J = 104;
    constexpr size_t plane = J * 16;
    std::vector<uint8_t> dpose(32 + 3 * plane, 0);
    const int32_t rel = 32;
    std::memcpy(dpose.data() + 0, &rel, sizeof rel);
    std::memcpy(dpose.data() + 8, &J, sizeof J);
    for (size_t i = 0; i < 3 * plane; ++i) dpose[32 + i] = static_cast<uint8_t>((i * 7 + 3) & 0xFF);

    alignas(16) uint8_t desc[0x20]{};
    uint64_t fake_hier = 0x12345678ull;
    const uint8_t* dp_ptr = dpose.data();
    uint8_t push_flag = 1;
    std::memcpy(desc + 0, &fake_hier, sizeof fake_hier);
    std::memcpy(desc + off.desc_default_pose, &dp_ptr, sizeof dp_ptr);
    std::memcpy(desc + off.desc_push_default, &push_flag, sizeof push_flag);

    // First init: frees old TLSF buffer to TLSF, installs Kiln lane allocator + 155,648 capacity + copies default pose!
    const bool ok1 = init_stack_into_lane(pool, stack, off, desc, &dispatch_vtable_free);
    check(ok1, "init_stack_into_lane succeeds");
    check(tlsf.frees.load() == 1 && tlsf.last_freed == dummy_tlsf_buf,
          "prior TLSF buffer freed to TLSF allocator");

    void* installed_alloc = nullptr;
    uint8_t* installed_buf = nullptr;
    uint64_t installed_cap = 0, installed_stride = 0, installed_depth = 0, installed_j = 0;
    uint8_t installed_valid = 0;
    std::memcpy(&installed_alloc, stack + off.allocator, sizeof installed_alloc);
    std::memcpy(&installed_buf, stack + off.buffer, sizeof installed_buf);
    std::memcpy(&installed_cap, stack + off.capacity, sizeof installed_cap);
    std::memcpy(&installed_stride, stack + off.frame, sizeof installed_stride);
    std::memcpy(&installed_depth, stack + off.depth, sizeof installed_depth);
    std::memcpy(&installed_j, stack + off.joints, sizeof installed_j);
    std::memcpy(&installed_valid, stack + off.valid, sizeof installed_valid);

    check(installed_alloc != &tlsf && installed_alloc != nullptr, "stack->allocator is Kiln lane allocator");
    check(installed_cap == 155648, "stack->capacity == 155648");
    check(installed_stride == 48 * J + 16, "stack->poseStride == 5008");
    check(installed_depth == 1 && installed_j == J && installed_valid == 1, "depth/joints/valid initialized");
    check(std::memcmp(installed_buf, dpose.data() + 32, 3 * plane) == 0, "default pose 3 planes copied verbatim");
    uint32_t weight_bits = 0;
    std::memcpy(&weight_bits, installed_buf + 3 * plane, sizeof weight_bits);
    check(weight_bits == 0x3f800000u, "frame 0 weight 1.0f written at buf + 48*J");

    // Simulate PoseWorkerFree / PoseSyncFree: calls stack->allocator->vtable[2](stack->allocator, stack->buffer, 0)
    dispatch_vtable_free(installed_alloc, installed_buf, off.free_vslot);
    check(tlsf.frees.load() == 1, "releasing Kiln lane buffer NEVER calls TLSF free");
    check(pool.active_canaries_intact(), "canaries intact after default pose copy and free");

    // Oversized skeleton (stride > capacity) must fail closed, never fall through!
    std::memset(stack, 0, sizeof stack);
    constexpr uint32_t huge_j = 4000;  // 48 * 4000 + 16 = 192,016 > 155,648
    std::vector<uint8_t> huge_dp(32, 0);
    std::memcpy(huge_dp.data() + 8, &huge_j, sizeof huge_j);
    const uint8_t* hdp = huge_dp.data();
    std::memcpy(desc + off.desc_default_pose, &hdp, sizeof hdp);
    const bool ok_huge = init_stack_into_lane(pool, stack, off, desc, &dispatch_vtable_free);
    check(!ok_huge, "oversized skeleton stride > capacity fails closed");
    std::memcpy(&installed_buf, stack + off.buffer, sizeof installed_buf);
    std::memcpy(&installed_cap, stack + off.capacity, sizeof installed_cap);
    std::memcpy(&installed_valid, stack + off.valid, sizeof installed_valid);
    check(installed_buf == nullptr && installed_cap == 0 && installed_valid == 0,
          "failed init zeroes buffer/capacity/valid without falling through");
    pool.shutdown();
}

void test_oom_and_reentry_and_concurrent_swap() {
    PoseRoomPool pool;
    auto g1 = pool.prepare_generation(155648, 12, 4, 64, false);
    check(g1 != nullptr, "g1 prepared");
    pool.publish_generation(std::move(g1));

    // OOM / invalid request must leave g1 intact.
    auto bad_oom = pool.prepare_generation(kMaxPoseStackBytes + 4096, 12, 4);
    check(bad_oom == nullptr && pool.active_capacity() == 155648, "oversized prepare fails without mutating active gen");

    // Nested same-thread sync re-entry (up to 1 primary + 4 reentry = 5 concurrent on one thread).
    std::vector<LaneSlot*> held;
    for (int i = 0; i < 5; ++i) {
        LaneSlot* s = pool.acquire();
        check(s != nullptr, "nested re-entry acquire succeeds within primary + reentry count");
        if (s) held.push_back(s);
    }
    // 6th simultaneous re-entry on same thread exhausts reentry slots cleanly (nullptr, no overwrite!).
    LaneSlot* over = pool.acquire();
    check(over == nullptr, "re-entry beyond reserve returns nullptr (no aliasing)");
    for (LaneSlot* s : held) dispatch_vtable_free(static_cast<void*>(s), s->buf, 0x10);
    held.clear();

    // Concurrent workers + sync threads + live generation swaps (TSan stress!).
    std::atomic<bool> stop{false};
    std::atomic<uint64_t> ops{0};
    std::atomic<uint64_t> bad_cap{0};
    std::vector<std::thread> workers;
    constexpr int kThreads = 8;
    for (int t = 0; t < kThreads; ++t) {
        workers.emplace_back([&, t]() {
            for (int iter = 0; iter < 4000; ++iter) {
                LaneSlot* s = pool.acquire();
                if (!s) {
                    bad_cap.fetch_add(1, std::memory_order_relaxed);
                    continue;
                }
                const uint64_t cap = s->capacity;
                if (cap < 155648) bad_cap.fetch_add(1, std::memory_order_relaxed);
                // Touch first, middle, and last cache lines to prove non-aliasing & live lifetime under TSan/ASan!
                const uint8_t tag = static_cast<uint8_t>((t * 17 + iter) & 0x7F);
                s->buf[0] = tag;
                s->buf[cap / 2] = tag;
                s->buf[cap - 1] = tag;
                if (s->buf[0] != tag || s->buf[cap / 2] != tag || s->buf[cap - 1] != tag)
                    bad_cap.fetch_add(1, std::memory_order_relaxed);
                // Every 128 iterations on thread 0, also exercise nested sync re-entry!
                if (t == 0 && (iter & 127) == 0) {
                    LaneSlot* nested = pool.acquire();
                    if (nested) {
                        nested->buf[0] = 0x33;
                        nested->buf[nested->capacity - 1] = 0x33;
                        dispatch_vtable_free(static_cast<void*>(nested), nested->buf, 0x10);
                    }
                }
                dispatch_vtable_free(static_cast<void*>(s), s->buf, 0x10);
                ops.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }

    // Quiescent live generation swaps while all 8 worker/sync threads run!
    for (int g = 0; g < 6; ++g) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        const uint64_t next_cap = 155648ull + static_cast<uint64_t>(g + 1) * 16384ull;
        auto ng = pool.prepare_generation(next_cap, 12, 4, 64, false);
        check(ng != nullptr, "live generation prepare succeeds");
        pool.publish_generation(std::move(ng));
    }

    for (auto& th : workers) th.join();
    check(ops.load() == static_cast<uint64_t>(kThreads) * 4000ull, "all 32,000 concurrent acquire/release ops completed");
    check(bad_cap.load() == 0, "zero capacity mismatches or buffer aliasing under concurrent swaps");
    check(pool.active_canaries_intact(), "all canaries intact after concurrent stress");
    const PoolStats st = pool.stats();
    check(st.acquires == st.releases && st.bad_frees == 0, "balanced acquires/releases across all generations");
    pool.shutdown();
}

void run_benchmark() {
    PoseRoomPool pool;
    auto g = pool.prepare_generation(155648, 8, 4, 0, false);
    pool.publish_generation(std::move(g));

    // Warm up thread-local binding
    for (int i = 0; i < 1000; ++i) {
        LaneSlot* s = pool.acquire();
        dispatch_vtable_free(static_cast<void*>(s), s->buf, 0x10);
    }

    constexpr uint64_t kIters = 1'000'000;
    volatile uint64_t sink = 0;

    // Measure enlarged acquire + release per evaluation
    const auto t0 = std::chrono::steady_clock::now();
    for (uint64_t i = 0; i < kIters; ++i) {
        LaneSlot* s = pool.acquire();
        sink = reinterpret_cast<uintptr_t>(s->buf);
        dispatch_vtable_free(static_cast<void*>(s), s->buf, 0x10);
    }
    const auto t1 = std::chrono::steady_clock::now();
    const double ns_per_eval = std::chrono::duration<double, std::nano>(t1 - t0).count() / static_cast<double>(kIters);

    // Measure clean fast-path check (is_expanded() == false)
    pool.shutdown();
    const auto t2 = std::chrono::steady_clock::now();
    for (uint64_t i = 0; i < kIters; ++i) {
        sink = pool.is_expanded() ? 1 : 0;
    }
    const auto t3 = std::chrono::steady_clock::now();
    const double ns_clean = std::chrono::duration<double, std::nano>(t3 - t2).count() / static_cast<double>(kIters);
    (void)sink;

    std::printf("BENCH pose_room: enlarged acquire+release = %.2f ns/eval (%.1f M/s), clean check = %.2f ns/eval (N=%llu)\n",
                ns_per_eval, 1000.0 / ns_per_eval, ns_clean, static_cast<unsigned long long>(kIters));
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--bench") == 0) {
        run_benchmark();
        return 0;
    }
    if (argc > 1 && std::strcmp(argv[1], "--concurrent") == 0) {
        test_oom_and_reentry_and_concurrent_swap();
        std::printf("pose_room_tsan: %d passed, %d failed\n", g_pass, g_fail);
        return g_fail ? 1 : 0;
    }
    test_canaries_alignment_and_poison();
    test_init_stack_and_allocator_ownership();
    test_oom_and_reentry_and_concurrent_swap();
    std::printf("test_pose_room: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
