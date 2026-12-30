// SPDX-License-Identifier: MIT
// gate: binder playerAnimation (per-lane enlarged animation pose-stack buffers and JointStackInit binding, LIMITS.md row 2)
// gate: raw-function RawHook on anim/PoseStackInit and sigdb symbol lookups for anim/PoseStackInit and anim/PoseWorkerCount (exact 2 callers and 3 release sites proved across all 13 builds)
#include "pose_room.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <new>
#include <thread>

#include "services/kiln_limits_util.hpp"

#ifdef _WIN32
#include <malloc.h>
#include <windows.h>

#include "../../core/src/limits_internal.h"
#include "kiln_hook.hpp"
#endif

namespace kpa::pose_room {
namespace {

std::atomic<uint64_t> g_next_pool_id{1};
thread_local uint32_t t_active_depth = 0;

uint8_t* alloc_aligned(size_t bytes, size_t alignment) noexcept {
    if (bytes == 0) return nullptr;
#ifdef _WIN32
    return static_cast<uint8_t*>(_aligned_malloc(bytes, alignment));
#else
    void* p = nullptr;
    if (posix_memalign(&p, alignment, bytes) != 0) return nullptr;
    return static_cast<uint8_t*>(p);
#endif
}

void free_aligned(void* p) noexcept {
    if (!p) return;
#ifdef _WIN32
    _aligned_free(p);
#else
    std::free(p);
#endif
}

// Engine IAllocator vtable callbacks for LaneSlot (offset 0 = vtable pointer, vtable[2] = free).
void* lane_alloc_unsupported(void*, uint64_t, uint64_t, uint8_t) { return nullptr; }
void* lane_realloc_unsupported(void*, void*, uint64_t) { return nullptr; }
void lane_free_thunk(void* allocator, void* ptr, uint64_t) {
    if (!allocator) return;
    auto* slot = static_cast<LaneSlot*>(allocator);
    if (slot->magic != kLaneMagic || !slot->pool) return;
    slot->pool->release(slot, ptr);
}

const LaneAllocatorVtable kLaneVtable = {
    &lane_alloc_unsupported,
    &lane_alloc_unsupported,
    &lane_free_thunk,
    &lane_realloc_unsupported,
};

// Thread-local primary lane cache (up to 4 distinct pools per thread for host tests; single hot slot in production).
struct ThreadLaneCache {
    struct Entry {
        PoseRoomPool* pool = nullptr;
        uint64_t pool_id = 0;
        int32_t lane = -1;
    };
    Entry entries[4]{};
    uint32_t count = 0;

    ~ThreadLaneCache() {
        for (uint32_t i = 0; i < count; ++i) {
            if (entries[i].pool && entries[i].lane >= 0)
                entries[i].pool->release_thread_lane(static_cast<uint32_t>(entries[i].lane));
        }
    }

    int32_t find(uint64_t id) const noexcept {
        for (uint32_t i = 0; i < count; ++i)
            if (entries[i].pool_id == id) return entries[i].lane;
        return -1;
    }

    void remember(PoseRoomPool* pool, uint64_t id, int32_t lane) noexcept {
        for (uint32_t i = 0; i < count; ++i) {
            if (entries[i].pool_id == id) {
                entries[i].pool = pool;
                entries[i].lane = lane;
                return;
            }
        }
        if (count < 4) entries[count++] = {pool, id, lane};
    }

    void forget(uint64_t id) noexcept {
        for (uint32_t i = 0; i < count; ++i) {
            if (entries[i].pool_id == id) {
                entries[i].pool = nullptr;
                entries[i].lane = -1;
            }
        }
    }
};

#ifndef _WIN32
thread_local ThreadLaneCache t_lane_cache;
#endif

// Unaligned-safe reads/writes for JointStack / JointStackInitDesc layout fields.
template <typename T>
T load_val(const uint8_t* p) noexcept {
    T v{};
    std::memcpy(&v, p, sizeof v);
    return v;
}

template <typename T>
void store_val(uint8_t* p, T v) noexcept {
    std::memcpy(p, &v, sizeof v);
}

}  // namespace

void PoseGeneration::free_buffers() noexcept {
    if (!slots) return;
    for (uint32_t i = 0; i < total_lanes; ++i) {
        free_aligned(slots[i].raw_alloc);
        slots[i].raw_alloc = nullptr;
        slots[i].buf = nullptr;
        slots[i].capacity = 0;
    }
}

bool PoseGeneration::canaries_intact() const noexcept {
    if (!slots || canary_bytes == 0) return true;
    for (uint32_t i = 0; i < total_lanes; ++i) {
        const LaneSlot& s = slots[i];
        if (!s.raw_alloc || !s.buf) continue;
        for (size_t k = 0; k < canary_bytes; ++k) {
            if (s.raw_alloc[k] != kPoseCanaryByte) return false;
            if (s.buf[s.capacity + k] != kPoseCanaryByte) return false;
        }
    }
    return true;
}

PoseGeneration::~PoseGeneration() { free_buffers(); }

PoseRoomPool::PoseRoomPool() : pool_id_(g_next_pool_id.fetch_add(1, std::memory_order_relaxed)) {}

PoseRoomPool::~PoseRoomPool() { shutdown(); }

bool PoseRoomPool::current_thread_holds_lane() noexcept { return t_active_depth > 0; }

void PoseRoomPool::release_thread_lane(uint32_t lane) noexcept {
    if (lane >= kMaxPoseLanes) return;
    const uint32_t word = lane >> 6;
    const uint64_t mask = ~(uint64_t{1} << (lane & 63u));
    lane_bitmap_[word].fetch_and(mask, std::memory_order_release);
}

int32_t PoseRoomPool::bind_thread_lane(uint32_t limit) noexcept {
    const uint32_t cap = std::min(limit, kMaxPoseLanes);
    for (uint32_t lane = 0; lane < cap; ++lane) {
        const uint32_t word = lane >> 6;
        const uint64_t bit = uint64_t{1} << (lane & 63u);
        const uint64_t prev = lane_bitmap_[word].fetch_or(bit, std::memory_order_acq_rel);
        if ((prev & bit) == 0) return static_cast<int32_t>(lane);
    }
    return -1;
}

#ifdef _WIN32
// Windows FLS-backed per-thread lane slot for the process singleton pool so exiting worker threads release their bit.
struct WinFlsState {
    std::atomic<DWORD> fls_index{FLS_OUT_OF_INDEXES};
    std::atomic<PoseRoomPool*> singleton{nullptr};
};
WinFlsState g_win_fls;

void WINAPI win_fls_lane_cleanup(void* data) {
    if (!data) return;
    PoseRoomPool* pool = g_win_fls.singleton.load(std::memory_order_acquire);
    if (!pool) return;
    const uintptr_t encoded = reinterpret_cast<uintptr_t>(data);
    if (encoded > 0 && encoded <= kMaxPoseLanes) pool->release_thread_lane(static_cast<uint32_t>(encoded - 1));
}

DWORD ensure_win_fls(PoseRoomPool* pool) noexcept {
    g_win_fls.singleton.store(pool, std::memory_order_release);
    DWORD idx = g_win_fls.fls_index.load(std::memory_order_acquire);
    if (idx != FLS_OUT_OF_INDEXES) return idx;
    const DWORD created = FlsAlloc(&win_fls_lane_cleanup);
    if (created == FLS_OUT_OF_INDEXES) return FLS_OUT_OF_INDEXES;
    DWORD expected = FLS_OUT_OF_INDEXES;
    if (!g_win_fls.fls_index.compare_exchange_strong(expected, created, std::memory_order_acq_rel)) {
        FlsFree(created);
        return expected;
    }
    return created;
}
#endif

int32_t PoseRoomPool::thread_lane_for(uint32_t limit) noexcept {
#ifdef _WIN32
    thread_local int32_t t_win_lane = -1;
    thread_local uint64_t t_win_pool_id = 0;
    if (t_win_pool_id == pool_id_ && t_win_lane >= 0) return t_win_lane;
    const int32_t bound = bind_thread_lane(limit);
    if (bound >= 0) {
        t_win_pool_id = pool_id_;
        t_win_lane = bound;
        const DWORD fls = ensure_win_fls(this);
        if (fls != FLS_OUT_OF_INDEXES)
            FlsSetValue(fls, reinterpret_cast<void*>(static_cast<uintptr_t>(bound) + 1u));
    }
    return bound;
#else
    int32_t lane = t_lane_cache.find(pool_id_);
    if (lane >= 0) return lane;
    lane = bind_thread_lane(limit);
    if (lane >= 0) t_lane_cache.remember(this, pool_id_, lane);
    return lane;
#endif
}

std::unique_ptr<PoseGeneration> PoseRoomPool::prepare_generation(uint64_t capacity_bytes, uint32_t primary_lanes,
                                                                 uint32_t reentry_lanes, size_t canary_bytes,
                                                                 bool poison_on_release) {
    if (capacity_bytes == 0 || capacity_bytes > kMaxPoseStackBytes || primary_lanes == 0) return nullptr;
    uint64_t total64 = 0;
    if (!kiln::limits_util::checked_add(primary_lanes, reentry_lanes, &total64) || total64 == 0 ||
        total64 > kMaxPoseLanes)
        return nullptr;
    // Align canary_bytes up to kPoseRoomAlignment so `buf = raw_alloc + canary` stays 64-byte aligned!
    uint64_t aligned_canary = 0;
    if (canary_bytes > 0) {
        if (!kiln::limits_util::checked_align_up(canary_bytes, kPoseRoomAlignment, &aligned_canary)) return nullptr;
    }
    uint64_t alloc_each = 0;
    uint64_t guard_total = 0;
    if (!kiln::limits_util::checked_mul(aligned_canary, 2, &guard_total) ||
        !kiln::limits_util::checked_add(capacity_bytes, guard_total, &alloc_each) ||
        !kiln::limits_util::checked_align_up(alloc_each, kPoseRoomAlignment, &alloc_each))
        return nullptr;
    uint64_t total_mem = 0;
    if (!kiln::limits_util::checked_mul(alloc_each, total64, &total_mem) ||
        alloc_each > static_cast<uint64_t>(SIZE_MAX))
        return nullptr;

    auto gen = std::make_unique<PoseGeneration>();
    gen->primary_lanes = primary_lanes;
    gen->total_lanes = static_cast<uint32_t>(total64);
    gen->capacity_bytes = capacity_bytes;
    gen->canary_bytes = static_cast<size_t>(aligned_canary);
    gen->poison_on_release = poison_on_release;
    gen->slots = std::unique_ptr<LaneSlot[]>(new (std::nothrow) LaneSlot[gen->total_lanes]);
    if (!gen->slots) return nullptr;

    for (uint32_t i = 0; i < gen->total_lanes; ++i) {
        uint8_t* raw = alloc_aligned(static_cast<size_t>(alloc_each), kPoseRoomAlignment);
        if (!raw) {
            gen->free_buffers();
            return nullptr;  // OOM: active generation completely untouched
        }
        LaneSlot& s = gen->slots[i];
        s.vtable = &kLaneVtable;
        s.magic = kLaneMagic;
        s.pool = this;
        s.raw_alloc = raw;
        s.buf = raw + aligned_canary;
        s.capacity = capacity_bytes;
        s.canary_bytes = static_cast<size_t>(aligned_canary);
        s.lane_index = i;
        s.poison_on_release = poison_on_release;
        if (aligned_canary > 0) {
            std::memset(raw, kPoseCanaryByte, static_cast<size_t>(aligned_canary));
            std::memset(s.buf + capacity_bytes, kPoseCanaryByte, static_cast<size_t>(aligned_canary));
        }
    }
    return gen;
}

void PoseRoomPool::publish_generation(std::unique_ptr<PoseGeneration> gen) {
    if (!gen) return;
    std::lock_guard lock(publish_mu_);
    gen->id = next_gen_id_++;
    for (uint32_t i = 0; i < gen->total_lanes; ++i) gen->slots[i].generation_id = gen->id;

    PoseGeneration* next = gen.get();
    owned_gens_.push_back(std::move(gen));

    // Raise primary_lanes_ monotonically (never shrink below previously bound thread indices).
    uint32_t cur_primary = primary_lanes_.load(std::memory_order_acquire);
    while (next->primary_lanes > cur_primary &&
           !primary_lanes_.compare_exchange_weak(cur_primary, next->primary_lanes, std::memory_order_acq_rel)) {
    }

    // Dekker seq_cst publish: any acquire() that observes `old` after this either sees active_gen_ != old
    // and backs out without touching `old->slots[i].buf`, OR set slot->active = 1 before we inspect it below.
    PoseGeneration* old = active_gen_.exchange(next, std::memory_order_seq_cst);
    if (old) {
        for (uint32_t i = 0; i < old->total_lanes; ++i) {
            while (old->slots[i].active.load(std::memory_order_seq_cst) != 0) std::this_thread::yield();
        }
        old->free_buffers();
    }
}

LaneSlot* PoseRoomPool::acquire() noexcept {
    const uint32_t primary_limit = primary_lanes_.load(std::memory_order_acquire);
    const int32_t my_lane = thread_lane_for(primary_limit);
    for (;;) {
        PoseGeneration* gen = active_gen_.load(std::memory_order_acquire);
        if (!gen) return nullptr;

        if (my_lane >= 0 && static_cast<uint32_t>(my_lane) < gen->primary_lanes) {
            LaneSlot* slot = &gen->slots[my_lane];
            if (slot->active.exchange(1, std::memory_order_seq_cst) == 0) {
                if (active_gen_.load(std::memory_order_seq_cst) == gen) {
                    slot->acquires.fetch_add(1, std::memory_order_relaxed);
                    ++t_active_depth;
                    return slot;
                }
                slot->active.store(0, std::memory_order_release);
                continue;
            }
            // Same-thread nested sync re-entry: acquire from dedicated reentry slots.
            bool retried = false;
            for (uint32_t r = gen->primary_lanes; r < gen->total_lanes; ++r) {
                LaneSlot* rslot = &gen->slots[r];
                if (rslot->active.exchange(1, std::memory_order_seq_cst) == 0) {
                    if (active_gen_.load(std::memory_order_seq_cst) == gen) {
                        rslot->acquires.fetch_add(1, std::memory_order_relaxed);
                        reentry_acquires_.fetch_add(1, std::memory_order_relaxed);
                        ++t_active_depth;
                        return rslot;
                    }
                    rslot->active.store(0, std::memory_order_release);
                    retried = true;
                    break;
                }
            }
            if (retried || active_gen_.load(std::memory_order_seq_cst) != gen) continue;
            exhaustions_.fetch_add(1, std::memory_order_relaxed);
            return nullptr;
        }

        // Thread had no primary slot (more threads than primary_lanes): try reentry lanes cleanly.
        bool retried = false;
        for (uint32_t r = gen->primary_lanes; r < gen->total_lanes; ++r) {
            LaneSlot* rslot = &gen->slots[r];
            if (rslot->active.exchange(1, std::memory_order_seq_cst) == 0) {
                if (active_gen_.load(std::memory_order_seq_cst) == gen) {
                    rslot->acquires.fetch_add(1, std::memory_order_relaxed);
                    reentry_acquires_.fetch_add(1, std::memory_order_relaxed);
                    ++t_active_depth;
                    return rslot;
                }
                rslot->active.store(0, std::memory_order_release);
                retried = true;
                break;
            }
        }
        if (retried || active_gen_.load(std::memory_order_seq_cst) != gen) continue;
        exhaustions_.fetch_add(1, std::memory_order_relaxed);
        return nullptr;
    }
}

void PoseRoomPool::release(LaneSlot* slot, void* ptr) noexcept {
    if (!slot || slot->magic != kLaneMagic || slot->pool != this) return;
    if (ptr != slot->buf || slot->active.load(std::memory_order_acquire) == 0) {
        slot->bad_frees.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    if (slot->poison_on_release && slot->buf && slot->capacity > 0)
        std::memset(slot->buf, kPosePoisonByte, static_cast<size_t>(slot->capacity));
    slot->releases.fetch_add(1, std::memory_order_relaxed);
    if (t_active_depth > 0) --t_active_depth;
    slot->active.store(0, std::memory_order_release);
}

void PoseRoomPool::shutdown() {
    std::lock_guard lock(publish_mu_);
#ifdef _WIN32
    PoseRoomPool* expected = this;
    g_win_fls.singleton.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
#else
    t_lane_cache.forget(pool_id_);
#endif
    PoseGeneration* old = active_gen_.exchange(nullptr, std::memory_order_seq_cst);
    if (old) {
        for (uint32_t i = 0; i < old->total_lanes; ++i) {
            while (old->slots[i].active.load(std::memory_order_seq_cst) != 0) std::this_thread::yield();
        }
    }
    for (auto& g : owned_gens_) {
        if (g) g->free_buffers();
    }
    owned_gens_.clear();
    for (auto& w : lane_bitmap_) w.store(0, std::memory_order_release);
    primary_lanes_.store(0, std::memory_order_release);
}

PoolStats PoseRoomPool::stats() const {
    PoolStats st{};
    std::lock_guard lock(publish_mu_);
    const PoseGeneration* cur = active_gen_.load(std::memory_order_acquire);
    if (cur) {
        st.expanded = true;
        st.generation = cur->id;
        st.primary_lanes = cur->primary_lanes;
        st.total_lanes = cur->total_lanes;
        st.capacity_bytes = cur->capacity_bytes;
        uint64_t res = 0;
        if (kiln::limits_util::checked_mul(cur->capacity_bytes, cur->total_lanes, &res)) st.reserved_bytes = res;
    }
    for (const auto& g : owned_gens_) {
        if (!g || !g->slots) continue;
        for (uint32_t i = 0; i < g->total_lanes; ++i) {
            st.acquires += g->slots[i].acquires.load(std::memory_order_relaxed);
            st.releases += g->slots[i].releases.load(std::memory_order_relaxed);
            st.bad_frees += g->slots[i].bad_frees.load(std::memory_order_relaxed);
        }
    }
    st.reentry_acquires = reentry_acquires_.load(std::memory_order_relaxed);
    st.exhaustions = exhaustions_.load(std::memory_order_relaxed);
    return st;
}

bool init_stack_into_lane(PoseRoomPool& pool, uint8_t* stack, const StackOffsets& off, const uint8_t* desc,
                          OldFreeFn free_old) noexcept {
    if (!stack || !desc) return false;

    // 1. Free any existing buffer through its true owning allocator (TLSF or a Kiln lane).
    if (void* old_buf = load_val<void*>(stack + off.buffer)) {
        void* old_alloc = load_val<void*>(stack + off.allocator);
        if (old_alloc && free_old) free_old(old_alloc, old_buf, off.free_vslot);
    }
    store_val<void*>(stack + off.allocator, nullptr);
    store_val<void*>(stack + off.buffer, nullptr);
    store_val<uint64_t>(stack + off.capacity, 0);

    // 2. Read JointStackInitDesc and compute pose stride = 48 * alignedJointCount + 16.
    const uint8_t* hierarchy = load_val<const uint8_t*>(stack);
    (void)hierarchy;
    const uint8_t* desc_hier = load_val<const uint8_t*>(desc);
    const uint8_t* default_pose = load_val<const uint8_t*>(desc + off.desc_default_pose);
    const uint8_t push_default = load_val<uint8_t>(desc + off.desc_push_default);
    const uint32_t j32 = default_pose ? load_val<uint32_t>(default_pose + off.dpose_joints) : 0u;
    const uint64_t j = j32;
    uint64_t payload = 0, stride = 0;
    if (!kiln::limits_util::checked_mul(j, 48ull, &payload) ||
        !kiln::limits_util::checked_add(payload, 16ull, &stride)) {
        store_val<const uint8_t*>(stack, desc_hier);
        store_val<const uint8_t*>(stack + off.default_pose, default_pose);
        store_val<uint64_t>(stack + off.depth, 0);
        store_val<uint64_t>(stack + off.frame, 0);
        store_val<uint64_t>(stack + off.joints, 0);
        store_val<uint8_t>(stack + off.valid, 0);
        return false;
    }

    // 3. Acquire a Kiln-owned lane buffer. Never fall through to undersized 128 KiB stock storage.
    LaneSlot* slot = pool.acquire();
    if (!slot || !slot->buf || stride > slot->capacity) {
        if (slot) pool.release(slot, slot->buf);
        store_val<const uint8_t*>(stack, desc_hier);
        store_val<const uint8_t*>(stack + off.default_pose, default_pose);
        store_val<uint64_t>(stack + off.depth, 0);
        store_val<uint64_t>(stack + off.frame, stride);
        store_val<uint64_t>(stack + off.joints, j);
        store_val<uint8_t>(stack + off.valid, 0);
        return false;
    }

    // 4. Write allocator, buffer, and exact capacity BEFORE the initial default-pose copy.
    store_val<void*>(stack + off.allocator, static_cast<void*>(slot));
    store_val<void*>(stack + off.buffer, static_cast<void*>(slot->buf));
    store_val<uint64_t>(stack + off.capacity, slot->capacity);
    store_val<const uint8_t*>(stack, desc_hier);
    store_val<const uint8_t*>(stack + off.default_pose, default_pose);
    store_val<uint64_t>(stack + off.depth, 0);
    store_val<uint64_t>(stack + off.frame, stride);
    store_val<uint64_t>(stack + off.joints, j);
    store_val<uint8_t>(stack + off.valid, 1);

    // 5. Optional frame 0 default-pose copy (mirrors JointStackInit C 0x920723..0x9207a5).
    if (push_default != 0) {
        store_val<uint64_t>(stack + off.depth, 1);
        constexpr uint32_t kWeightOneBits = 0x3f800000u;  // 1.0f
        store_val<uint32_t>(slot->buf + payload, kWeightOneBits);
        if (default_pose && j > 0) {
            const int32_t rel = load_val<int32_t>(default_pose);
            if (rel != 0) {
                const uint8_t* src = default_pose + static_cast<ptrdiff_t>(rel);
                const size_t plane = static_cast<size_t>(j) * 16u;
                std::memcpy(slot->buf, src, plane);
                std::memcpy(slot->buf + plane, src + plane, plane);
                std::memcpy(slot->buf + 2 * plane, src + 2 * plane, plane);
            }
        }
    }
    return true;
}

// ---- Windows runtime glue (sigdb qualification, TaskSystem worker count, kiln.internal.limits, RawHook) ----

#ifdef _WIN32
namespace {

constexpr char kFeature[] = "anim.pose_stack";
constexpr char kQualifiedFeature[] = "qualified/anim.pose_stack";
constexpr char kLimitKey[] = "animation.pose.bytes";
constexpr uint64_t kMaxPlausibleWorkers = 220;  // kiln-game-value: not a game value: sanity bound leaving room for sync + reentry lanes within 256-bit bitmap

KilnStr ks(const char* s) noexcept { return KilnStr{s, std::strlen(s)}; }

struct ResolvedSites {
    bool ok = false;
    uintptr_t init_addr = 0;
    uintptr_t worker_root = 0;
    uint32_t task_system_off = 0;
    uint32_t pool0_off = 0;
    uint32_t pool1_off = 0;
    uint32_t pool2_off = 0;
    uint32_t side = KILN_SIDE_SERVER;
    StackOffsets stack{};
};

std::mutex g_rt_mu;
PoseRoomPool* g_rt_pool = nullptr;  // never destroyed at static teardown (matches core lifetime rules)
kiln::RawHook g_init_hook;
ResolvedSites g_sites;
uint32_t g_worker_count = 0;
std::string g_rt_reason;

PoseRoomPool& rt_pool() {
    if (!g_rt_pool) g_rt_pool = new PoseRoomPool();
    return *g_rt_pool;
}

bool read_const(const KilnApi* api, const char* name, int64_t* out) noexcept {
    return api && api->constant && api->constant(ks(name), out) == KILN_OK;
}

bool read_u32_const(const KilnApi* api, const char* name, uint32_t* out) noexcept {
    int64_t v = 0;
    if (!read_const(api, name, &v) || v < 0 || v > UINT32_MAX) return false;
    *out = static_cast<uint32_t>(v);
    return true;
}

bool resolve_sites(const KilnApi* api, ResolvedSites* out, std::string* why) {
    if (!api || !api->feature || !api->symbol || !api->constant || !api->side) {
        if (why) *why = "KilnApi is incomplete";
        return false;
    }
    if (!api->feature(ks(kFeature)) || !api->feature(ks(kQualifiedFeature))) {
        if (why) *why = "anim.pose_stack is not qualified on this game build";
        return false;
    }
    int64_t stock_alloc = 0, stock_cap = 0, stock_align = 0;
    if (!read_const(api, "anim/pose.alloc", &stock_alloc) ||
        !read_const(api, "anim/pose.capacity", &stock_cap) ||
        !read_const(api, "anim/pose.align", &stock_align) ||
        stock_alloc != static_cast<int64_t>(kStockPoseStackBytes) ||
        stock_cap != static_cast<int64_t>(kStockPoseStackBytes) ||
        stock_align != 16) {  // kiln-game-value: sigdb anim/pose.align
        if (why) *why = "anim.pose_stack stock allocation/capacity constants do not match expected 131072 B / 16 B align";
        return false;
    }

    ResolvedSites s{};
    s.side = api->side();
    if (api->symbol(ks("anim/PoseStackInit"), &s.init_addr) != KILN_OK || !s.init_addr ||
        api->symbol(ks("anim/PoseWorkerCount"), &s.worker_root) != KILN_OK || !s.worker_root) {
        if (why) *why = "anim/PoseStackInit or anim/PoseWorkerCount symbol missing";
        return false;
    }

    const char* ts_const = (s.side == KILN_SIDE_CLIENT) ? "anim/engine.task_system" : "anim/server.task_system";
    if (!read_u32_const(api, ts_const, &s.task_system_off) ||
        !read_u32_const(api, "anim/ts.pool0_count", &s.pool0_off) ||
        !read_u32_const(api, "anim/ts.pool1_count", &s.pool1_off) ||
        !read_u32_const(api, "anim/ts.pool2_count", &s.pool2_off) ||
        !read_u32_const(api, "anim/stack.allocator", &s.stack.allocator) ||
        !read_u32_const(api, "anim/stack.buffer", &s.stack.buffer) ||
        !read_u32_const(api, "anim/stack.capacity", &s.stack.capacity) ||
        !read_u32_const(api, "anim/stack.default_pose", &s.stack.default_pose) ||
        !read_u32_const(api, "anim/stack.depth", &s.stack.depth) ||
        !read_u32_const(api, "anim/stack.frame", &s.stack.frame) ||
        !read_u32_const(api, "anim/stack.joints", &s.stack.joints) ||
        !read_u32_const(api, "anim/stack.valid", &s.stack.valid) ||
        !read_u32_const(api, "anim/desc.default_pose", &s.stack.desc_default_pose) ||
        !read_u32_const(api, "anim/desc.push_default", &s.stack.desc_push_default) ||
        !read_u32_const(api, "anim/dpose.joints", &s.stack.dpose_joints) ||
        !read_u32_const(api, "anim/alloc.free_vslot", &s.stack.free_vslot)) {
        if (why) *why = "one or more anim.pose_stack layout constants are missing";
        return false;
    }
    if (s.stack.free_vslot != offsetof(LaneAllocatorVtable, slot2_free)) {
        if (why) *why = "anim/alloc.free_vslot does not match IAllocator vtable slot 2";
        return false;
    }
    s.ok = true;
    *out = s;
    return true;
}

bool seh_read_workers(const ResolvedSites& s, uint32_t* out_workers) noexcept {
    __try {
        const uint8_t* owner_obj = nullptr;
        if (s.side == KILN_SIDE_CLIENT) {
            owner_obj = reinterpret_cast<const uint8_t*>(s.worker_root);
        } else {
            owner_obj = *reinterpret_cast<const uint8_t* const*>(s.worker_root);
        }
        if (!owner_obj) return false;
        const uint8_t* ts = *reinterpret_cast<const uint8_t* const*>(owner_obj + s.task_system_off);
        if (!ts) return false;
        const uint64_t p0 = *reinterpret_cast<const uint64_t*>(ts + s.pool0_off);
        const uint64_t p1 = *reinterpret_cast<const uint64_t*>(ts + s.pool1_off);
        const uint64_t p2 = *reinterpret_cast<const uint64_t*>(ts + s.pool2_off);
        uint64_t sum = 0;
        if (!kiln::limits_util::checked_add3(p0, p1, p2, &sum) || sum == 0 || sum > kMaxPlausibleWorkers) return false;
        *out_workers = static_cast<uint32_t>(sum);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void call_engine_alloc_free(void* old_alloc, void* old_buf, uint32_t free_vslot) {
    if (!old_alloc || !old_buf) return;
    const auto* vtable = *reinterpret_cast<const uint8_t* const*>(old_alloc);
    if (!vtable) return;
    using FreeFn = void (*)(void*, void*, uint64_t);
    FreeFn fn = nullptr;
    std::memcpy(&fn, vtable + free_vslot, sizeof fn);
    if (fn) fn(old_alloc, old_buf, 0);
}

void hk_joint_stack_init(uint8_t* stack, void* allocator, const uint8_t* desc) {
    // Clean / inactive or invalid-argument fast path: preserve exact stock behavior (including null allocator assert).
    if (!g_rt_pool || !g_rt_pool->is_expanded() || !stack || !allocator || !desc) {
        g_init_hook.call<void>(stack, allocator, desc);
        return;
    }
    (void)init_stack_into_lane(*g_rt_pool, stack, g_sites.stack, desc, &call_engine_alloc_free);
}

bool install_hook_locked(const KilnApi* api, KilnOwner owner, std::string* why) {
    if (g_init_hook) return true;
    if (!g_init_hook.install(api, owner, g_sites.init_addr, reinterpret_cast<void*>(&hk_joint_stack_init),
                             "anim/PoseStackInit")) {
        if (why) *why = std::string("failed to hook anim/PoseStackInit: ") + (g_init_hook.error() ? g_init_hook.error() : "unknown");
        return false;
    }
    return true;
}

}  // namespace

bool can_expand(const KilnApi* api, std::string* why) {
    ResolvedSites s{};
    if (!resolve_sites(api, &s, why)) return false;
    uint32_t workers = 0;
    if (!seh_read_workers(s, &workers)) {
        if (why) *why = "TaskSystem worker thread count could not be read from live engine";
        return false;
    }
    return true;
}

bool ensure_capacity(const KilnApi* api, KilnOwner owner, uint64_t need_bytes, std::string_view mod,
                     std::string_view graph_label, const char* phase, uint64_t* out_capacity, std::string* why) {
    if (!out_capacity) return false;
    *out_capacity = kStockPoseStackBytes;
    if (need_bytes <= kStockPoseStackBytes) return true;
    if (need_bytes > kMaxPoseStackBytes) {
        if (why) *why = "requested pose-stack bytes exceed architectural maximum (256 MiB)";
        return false;
    }
    if (PoseRoomPool::current_thread_holds_lane()) {
        if (why) *why = "cannot rebuild pose-stack generation while this thread holds an active evaluation lane";
        return false;
    }

    std::lock_guard lock(g_rt_mu);
    const uint64_t live_cap = g_rt_pool ? g_rt_pool->active_capacity() : 0;
    if (live_cap >= need_bytes) {
        *out_capacity = live_cap;
        return true;
    }

    ResolvedSites s{};
    if (!resolve_sites(api, &s, why)) {
        g_rt_reason = why ? *why : "anim.pose_stack unqualified";
        return false;
    }
    uint32_t workers = 0;
    if (!seh_read_workers(s, &workers)) {
        if (why) *why = "TaskSystem worker thread count could not be read";
        g_rt_reason = why ? *why : "worker count unreadable";
        return false;
    }

    // Coordinate through kiln.internal.limits v1. If missing or refused, keep stock capacity (IMPL-1.md rule).
    const auto* limits = api && api->service ? static_cast<const KilnLimitsInternalApi*>(
        api->service(ks(KILN_LIMITS_INTERNAL_SERVICE), KILN_LIMITS_INTERNAL_VERSION)) : nullptr;
    if (!limits || limits->header.size < sizeof(KilnLimitsInternalApi) || !limits->prepare || !limits->commit ||
        !limits->cancel) {
        if (why) *why = "kiln.internal.limits v1 is unavailable";
        g_rt_reason = why ? *why : "limits unavailable";
        return false;
    }

    const std::string contrib_name = !mod.empty() ? std::string(mod) : std::string(graph_label);
    KilnLimitContribution contrib{};
    contrib.contributor = KilnStr{contrib_name.data(), contrib_name.size()};
    contrib.quantity = need_bytes;
    contrib.flags = mod.empty() ? static_cast<uint32_t>(KILN_LIMIT_CONTRIB_GAME)
                                : static_cast<uint32_t>(KILN_LIMIT_CONTRIB_CANDIDATE);

    KilnLimitPrepareRequest req{};
    req.size = sizeof req;
    req.flags = KILN_LIMIT_PREPARE_NONE;
    req.owner = owner;
    req.key = ks(kLimitKey);
    req.scope = {KILN_LIMIT_SCOPE_PROCESS, KILN_CAPACITY_NO_WORLD_KIND, 0, 0};
    req.stock_capacity = kStockPoseStackBytes;
    req.current_capacity = live_cap ? live_cap : kStockPoseStackBytes;
    req.floor_capacity = kStockPoseStackBytes;
    req.max_capacity = kMaxPoseStackBytes;
    req.game_used = 0;
    req.kiln_used = 0;
    req.reserved = 0;
    req.requested_add = need_bytes;
    req.contributions = &contrib;
    req.contribution_count = 1;
    req.phase = phase ? ks(phase) : ks("resources_ready");

    KilnLimitPrepareReply rep{};
    rep.size = sizeof rep;
    const KilnResult prc = limits->prepare(&req, &rep);
    if (prc != KILN_OK || !rep.admitted || rep.proposed_capacity < need_bytes) {
        const std::string msg = rep.reason[0] ? std::string(rep.reason) : "kiln.internal.limits refused pose-stack expansion";
        if (why) *why = msg;
        g_rt_reason = msg;
        return false;
    }

    const uint32_t primary_lanes = std::min<uint32_t>(workers + kExtraSyncLanes, kMaxPoseLanes - kReentryLanes);
    PoseRoomPool& pool = rt_pool();
    auto next_gen = pool.prepare_generation(rep.proposed_capacity, primary_lanes, kReentryLanes);
    if (!next_gen) {
        const std::string msg = "failed to allocate " + std::to_string(primary_lanes + kReentryLanes) + " x " +
                                std::to_string(rep.proposed_capacity) + " B aligned pose-stack lane buffers";
        limits->cancel(owner, rep.ticket, KILN_LIMIT_REFUSAL_BACKING_FAILED, KilnStr{msg.data(), msg.size()});
        if (why) *why = msg;
        g_rt_reason = msg;
        return false;
    }

    if (!g_sites.ok) g_sites = s;  // written once before hook install & generation publish; immutable thereafter
    std::string hook_why;
    if (!install_hook_locked(api, owner, &hook_why)) {
        next_gen->free_buffers();
        limits->cancel(owner, rep.ticket, KILN_LIMIT_REFUSAL_BACKING_FAILED, KilnStr{hook_why.data(), hook_why.size()});
        if (why) *why = hook_why;
        g_rt_reason = hook_why;
        return false;
    }

    pool.publish_generation(std::move(next_gen));
    g_worker_count = workers;
    g_rt_reason.clear();

    KilnLimitCommit commit{};
    commit.size = sizeof commit;
    commit.flags = KILN_LIMIT_COMMIT_EXPANDED;
    commit.owner = owner;
    commit.ticket = rep.ticket;
    commit.actual_capacity = rep.proposed_capacity;
    commit.actual_game_used = 0;
    commit.actual_kiln_used = need_bytes;
    commit.actual_reserved = 0;
    commit.peak_used = need_bytes;
    commit.phase = req.phase;
    uint64_t rev = 0;
    (void)limits->commit(&commit, &rev);

    *out_capacity = rep.proposed_capacity;
    return true;
}

PoolStats runtime_status() {
    std::lock_guard lock(g_rt_mu);
    PoolStats st = g_rt_pool ? g_rt_pool->stats() : PoolStats{};
    st.worker_count = g_worker_count;
    st.reason = g_rt_reason;
    return st;
}

// Orderly test/explicit teardown: unhooks JointStackInit and drains/frees all generations.
// Not wired to kiln_plugin_main's on_unload (kiln_api.h forbids restoring patched game code at process exit).
void shutdown_runtime() {
    std::lock_guard lock(g_rt_mu);
    g_init_hook.revoke();
    if (g_rt_pool) g_rt_pool->shutdown();
}

#else

bool can_expand(const KilnApi*, std::string* why) {
    if (why) *why = "host test build has no live game JointStackInit hook";
    return false;
}

bool ensure_capacity(const KilnApi*, KilnOwner, uint64_t need_bytes, std::string_view, std::string_view, const char*,
                     uint64_t* out_capacity, std::string* why) {
    if (out_capacity) *out_capacity = kStockPoseStackBytes;
    if (need_bytes <= kStockPoseStackBytes) return true;
    if (why) *why = "host test build has no live game JointStackInit hook";
    return false;
}

PoolStats runtime_status() { return PoolStats{}; }

// Orderly test/explicit teardown: unhooks JointStackInit and drains/frees all generations.
// Not wired to kiln_plugin_main's on_unload (kiln_api.h forbids restoring patched game code at process exit).
void shutdown_runtime() {}

#endif

}  // namespace kpa::pose_room
