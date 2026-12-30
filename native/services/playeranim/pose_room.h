// SPDX-License-Identifier: MIT
// gate: exempt kiln record (portable per-lane pose-stack buffer pool and JointStackInit replacement interface; game memory bindings live in pose_room.cpp)
// Per-lane enlarged animation pose-stack memory pool (LIMITS.md row 2, animation.pose.bytes, since 0.2.0-dev.33.45).
//
// Design & concurrency invariants:
//   - Clean games or mod sets whose peak scratch need fits <= 131,072 B never allocate a generation and never install
//     the JointStackInit detour (bit-for-bit identical stock path, 0 ns overhead, 0 extra bytes).
//   - When an admitted graph requires > 131,072 B, PoseRoomPool reserves `total_lanes` 64-byte aligned, non-moving
//     buffers outside worker execution (TaskSystem live worker count + kExtraSyncLanes + kReentryLanes).
//   - Each thread claims one primary lane index once from a lock-free 256-bit bitmap and caches it in thread-local
//     storage (auto-released on thread exit via FLS on Windows / thread_local destructor on host).
//   - Hot path acquire(): one acquire load of active_gen_, one thread-private seq_cst exchange on slot->active, and
//     one seq_cst re-check of active_gen_. Zero allocation, zero mutex, zero scan.
//   - Hot path release(): called via the lane's own IAllocator vtable[2] (stack->allocator->vtable[2]); never routed
//     to the engine's TLSF allocator. Stores slot->active = 0 (release).
//   - Live generation rebuild (e.g. a larger late graph): publishes new_gen via seq_cst exchange, waits until every
//     lane in old_gen has active == 0, then frees old_gen's pose buffers while retaining only the small LaneSlot
//     headers until shutdown() so preempted readers never dereference freed metadata (Dekker-proven zero UAF).
#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "kiln_api.h"
#include "pose_stack_cost.h"

namespace kpa::pose_room {

constexpr size_t kPoseRoomAlignment = 64;             // kiln-game-value: not a game value: cache-line / AVX-512 alignment for Kiln-owned lane buffers
constexpr uint32_t kExtraSyncLanes = 16;              // kiln-game-value: not a game value: spare primary lanes for non-worker synchronous evaluations
constexpr uint32_t kReentryLanes = 4;                 // kiln-game-value: not a game value: dedicated lanes for same-thread nested sync re-entry
constexpr uint32_t kMaxPoseLanes = 256;               // kiln-game-value: not a game value: 4 x 64-bit atomic lane binding bitmap capacity
constexpr uint64_t kMaxPoseStackBytes = 0x10000000ull;// kiln-game-value: not a game value: catalogue ceiling matching limits.def animation.pose.bytes
constexpr uint8_t kPosePoisonByte = 0xDE;             // kiln-game-value: not a game value: diagnostic poison pattern for returned buffers
constexpr uint8_t kPoseCanaryByte = 0xA5;             // kiln-game-value: not a game value: diagnostic canary guard byte around simulated storage
constexpr uint64_t kLaneMagic = 0x4b5041535441434bull;// kiln-game-value: not a game value: "KPASTACK" sanity sentinel for lane allocator ownership

// Engine IAllocator vtable subset: slot 2 (+0x10) is free(allocator, ptr, 0).
struct LaneAllocatorVtable {
    void* (*slot0_reserved)(void*, uint64_t, uint64_t, uint8_t);
    void* (*slot1_alloc)(void*, uint64_t, uint64_t, uint8_t);
    void (*slot2_free)(void*, void*, uint64_t);
    void* (*slot3_reserved)(void*, void*, uint64_t);
};
static_assert(offsetof(LaneAllocatorVtable, slot2_free) == 0x10,  // kiln-game-value: sigdb anim/alloc.free_vslot
              "LaneAllocatorVtable::slot2_free must match anim/alloc.free_vslot");

// All offsets derived from sigdb (or supplied explicitly by host unit tests).
struct StackOffsets {
    uint32_t allocator = 0;       // anim/stack.allocator (0x10)
    uint32_t buffer = 0;          // anim/stack.buffer (0x18)
    uint32_t capacity = 0;        // anim/stack.capacity (0x20)
    uint32_t default_pose = 0;    // anim/stack.default_pose (0x08)
    uint32_t depth = 0;           // anim/stack.depth (0x30)
    uint32_t frame = 0;           // anim/stack.frame (0x28)
    uint32_t joints = 0;          // anim/stack.joints (0x38)
    uint32_t valid = 0;           // anim/stack.valid (0x40)
    uint32_t desc_default_pose = 0;  // anim/desc.default_pose (0x08)
    uint32_t desc_push_default = 0;  // anim/desc.push_default (0x10)
    uint32_t dpose_joints = 0;       // anim/dpose.joints (0x08)
    uint32_t free_vslot = 0;         // anim/alloc.free_vslot (0x10)
};

class PoseRoomPool;

// One cache-line-aligned evaluation lane. `vtable` sits at offset 0 so `&slot` IS a valid IAllocator*.
struct alignas(kPoseRoomAlignment) LaneSlot {
    const LaneAllocatorVtable* vtable = nullptr;
    uint64_t magic = 0;
    PoseRoomPool* pool = nullptr;
    uint8_t* raw_alloc = nullptr;
    uint8_t* buf = nullptr;
    uint64_t capacity = 0;
    size_t canary_bytes = 0;
    uint32_t lane_index = 0;
    uint32_t generation_id = 0;
    bool poison_on_release = false;
    std::atomic<uint32_t> active{0};
    std::atomic<uint64_t> acquires{0};
    std::atomic<uint64_t> releases{0};
    std::atomic<uint64_t> bad_frees{0};
};

struct PoseGeneration {
    uint32_t id = 0;
    uint32_t primary_lanes = 0;
    uint32_t total_lanes = 0;
    uint64_t capacity_bytes = 0;
    size_t canary_bytes = 0;
    bool poison_on_release = false;
    std::unique_ptr<LaneSlot[]> slots;

    void free_buffers() noexcept;
    bool canaries_intact() const noexcept;
    ~PoseGeneration();
};

struct PoolStats {
    bool expanded = false;
    uint32_t generation = 0;
    uint32_t worker_count = 0;
    uint32_t primary_lanes = 0;
    uint32_t total_lanes = 0;
    uint64_t capacity_bytes = kStockPoseStackBytes;
    uint64_t reserved_bytes = 0;
    uint64_t acquires = 0;
    uint64_t releases = 0;
    uint64_t reentry_acquires = 0;
    uint64_t exhaustions = 0;
    uint64_t bad_frees = 0;
    std::string reason;
};

// Portable, lock-free-on-hot-path pool of non-moving per-lane pose buffers.
class PoseRoomPool {
public:
    PoseRoomPool();
    ~PoseRoomPool();
    PoseRoomPool(const PoseRoomPool&) = delete;
    PoseRoomPool& operator=(const PoseRoomPool&) = delete;

    // Allocates a complete generation outside worker execution. Returns nullptr on OOM or bad arguments,
    // leaving any currently active generation completely untouched.
    std::unique_ptr<PoseGeneration> prepare_generation(uint64_t capacity_bytes, uint32_t primary_lanes,
                                                       uint32_t reentry_lanes = kReentryLanes,
                                                       size_t canary_bytes = 0, bool poison_on_release = false);

    // Atomically publishes `gen`, waits for every in-flight lane of the previous generation to finish,
    // and frees the previous generation's pose buffers (retaining only its tiny LaneSlot headers until shutdown).
    void publish_generation(std::unique_ptr<PoseGeneration> gen);

    // Hot path: returns a borrowed LaneSlot* or nullptr on exhaustion / inactive pool.
    // Zero allocation, zero mutex, zero scan in the steady state.
    LaneSlot* acquire() noexcept;

    // Hot path release invoked via LaneAllocatorVtable::slot2_free. Verifies ownership and pointer equality.
    void release(LaneSlot* slot, void* ptr) noexcept;

    // True when a generation > stock is published.
    bool is_expanded() const noexcept { return active_gen_.load(std::memory_order_acquire) != nullptr; }

    // Current published byte capacity (0 if not expanded).
    uint64_t active_capacity() const noexcept {
        const PoseGeneration* g = active_gen_.load(std::memory_order_acquire);
        return g ? g->capacity_bytes : 0;
    }

    // Active generation pointer (read-only diagnostics/tests).
    const PoseGeneration* active_generation() const noexcept { return active_gen_.load(std::memory_order_acquire); }

    // Verify all canary guard zones across the active generation (for tests).
    bool active_canaries_intact() const noexcept {
        const PoseGeneration* g = active_gen_.load(std::memory_order_acquire);
        return !g || g->canaries_intact();
    }

    // True if the calling thread currently holds a borrowed lane (guards against self-deadlock on quiescent swap).
    static bool current_thread_holds_lane() noexcept;

    // Releases a primary lane bit back to the bitmap on thread exit.
    void release_thread_lane(uint32_t lane) noexcept;

    // Retire active generation, wait for in-flight lanes, and free all buffers.
    void shutdown();

    // Aggregate counters across active and retired generations (for status/tests, not hot path).
    PoolStats stats() const;

    uint64_t pool_id() const noexcept { return pool_id_; }

private:
    int32_t bind_thread_lane(uint32_t limit) noexcept;
    int32_t thread_lane_for(uint32_t limit) noexcept;

    uint64_t pool_id_ = 0;
    std::atomic<PoseGeneration*> active_gen_{nullptr};
    std::atomic<uint32_t> primary_lanes_{0};
    std::atomic<uint64_t> lane_bitmap_[4]{};
    std::atomic<uint64_t> reentry_acquires_{0};
    std::atomic<uint64_t> exhaustions_{0};

    mutable std::mutex publish_mu_;
    uint32_t next_gen_id_ = 1;
    std::vector<std::unique_ptr<PoseGeneration>> owned_gens_;  // metadata kept until shutdown(); buffers freed on retire
};

// Portable implementation of the enlarged JointStackInit sequence (used by both Windows detour and host tests).
// Calls `free_old(old_alloc, old_buf)` if stack->buffer is non-null, acquires a lane from `pool`, writes
// stack->allocator, stack->buffer, and stack->capacity BEFORE copying the default pose (when pushDefaultPose != 0).
// Returns true on success; on lane exhaustion or stride > capacity, fails closed (buffer=0, capacity=0, depth=0,
// valid=0) and returns false without ever falling through to undersized storage.
using OldFreeFn = void (*)(void* old_alloc, void* old_buf, uint32_t free_vslot);
bool init_stack_into_lane(PoseRoomPool& pool, uint8_t* stack, const StackOffsets& off, const uint8_t* desc,
                          OldFreeFn free_old) noexcept;

// ---- Process runtime integration (playeranim service) ----

// True if this process has a qualified anim.pose_stack build and readable TaskSystem worker counts.
bool can_expand(const KilnApi* api, std::string* why = nullptr);

// Ensure the runtime pose-stack room is at least `need_bytes` (> 131,072 B, <= kMaxPoseStackBytes).
// Coordinates with kiln.internal.limits v1 (prepare -> allocate -> publish/hook -> commit; cancel on failure).
// If kiln.internal.limits is absent/refuses, the build is unqualified, TaskSystem is unreadable, or OOM occurs,
// returns false without raising capacity so Part A's refusal applies cleanly.
bool ensure_capacity(const KilnApi* api, KilnOwner owner, uint64_t need_bytes, std::string_view mod,
                     std::string_view graph_label, const char* phase, uint64_t* out_capacity, std::string* why);

// Current live runtime status for status.json and diagnostics.
PoolStats runtime_status();

// Orderly service unload: unhooks JointStackInit (if installed) and drains/frees all generations.
void shutdown_runtime();

}  // namespace kpa::pose_room
