// SPDX-License-Identifier: MIT
// Runtime integration test for effect_room_runtime.{h,cpp} wired against the real core LimitsEngine
// (native/core/src/services/limits_engine.h) AND a DescActiveWriter transaction shim AND unrelated VFX expansion coexistence:
// - Clean / exact-fit (16 sounds, 16 curves, 8,192 B) zero-touch (zero patches, zero hooks).
// - Sound-only growth (3 patches, VfxInitResources hook only — zero GpuBufferCreate/OffsetAllocatorInit hooks).
// - Curve-only growth (N=65 -> initializes curve records 16..64 past unrolled 16-record init, zeroes partial last word!).
// - Curve-bytes-only growth (ONLY 2 byte sites patched).
// - Independent GPU buffer failure -> retries stock 0x2000, clamps allocator, retracts oversized curves.
// - Independent OffsetAllocator failure (GPU succeeded, allocator failed) -> retracts oversized curves!
// - Second renderer unchanged & same-address renderer reuse -> retracts before enumeration.
// - when_resources_ready curve-bytes refinement before VfxCreateSystem runs.
// - DescActiveWriter full prepare/commit/cancel + expired-ticket retraction.
// - Coexistence: expand (2048->4096) + data_store (512 KiB) + mesh_room (17 MiB) + effect_room all sharing
//   GpuBufferCreate, OffsetAllocatorInit, and VfxInitResources simultaneously with ZERO cross-caller interference!
#include "effect_room_runtime.h"
#include "mesh_room_runtime.h"

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "../../assets/kiln_assets_internal.h"
#include "../../../core/src/hooks_protect_internal.h"
#include "../../../core/src/limits_internal.h"
#include "../../../core/src/services/limits_engine.h"
#include "kiln_hook.hpp"
#include "services/kiln_assets.h"

namespace kvx {
void vlog(int, const char*, ...) {}
}  // namespace kvx

namespace {

using namespace kvx::effect_room;

int passes = 0, failures = 0;
void check(bool ok, const std::string& what) {
    if (ok) {
        ++passes;
        return;
    }
    ++failures;
    std::fprintf(stderr, "FAIL: %s\n", what.c_str());
}

constexpr uintptr_t kImage = 0x140000000ull;
constexpr uintptr_t kCs = kImage + 0x19a8a0;
constexpr uintptr_t kMeshGpuSite = kCs + 0x0816;
constexpr uintptr_t kMeshBufRet = kCs + 0x085b;
constexpr uintptr_t kMeshStoreSite = kCs + 0x0893;
constexpr uintptr_t kMeshStoreRet = kCs + 0x08b6;

constexpr uintptr_t kCurveMapSite = kCs + 0x08c0;
constexpr uintptr_t kCurveRecSite = kCs + 0x08f4;
constexpr uintptr_t kCurvePendFast = kCs + 0x0b04;
constexpr uintptr_t kCurvePendAlloc = kCs + 0x0b34;
constexpr uintptr_t kCurveGpuSite = kCs + 0x0bc8;
constexpr uintptr_t kCurveBufRet = kCs + 0x0c0b;
constexpr uintptr_t kCurveAllocSite = kCs + 0x0c34;
constexpr uintptr_t kCurveAllocRet = kCs + 0x0c52;
constexpr uintptr_t kSoundMapSite = kCs + 0x0c5c;
constexpr uintptr_t kSoundRecSite = kCs + 0x0c90;

constexpr uintptr_t kDataStoreBufRet = kCs + 0x0f00;
constexpr uintptr_t kDataStoreAllocRet = kCs + 0x0f40;

constexpr uintptr_t kGpuCreate = kImage + 0xff7770;
constexpr uintptr_t kOaInit = kImage + 0x8c4ac0;
constexpr uintptr_t kMeshStoreInit = kImage + 0xff4cb0;
constexpr uintptr_t kInit = kImage + 0x1b3110;

constexpr uintptr_t kSysBase = 0x600000000ull;
constexpr size_t kSysBytes = 0x2400;
constexpr uintptr_t kSys2 = kSysBase + kSysBytes;
constexpr uintptr_t kHeapBase = 0x700000000ull;

struct DetourChain {
    std::vector<void*> detours;
    void* orig = nullptr;
};

struct World {
    std::vector<uint8_t> code = std::vector<uint8_t>(0x1200, 0xcc);
    std::vector<uint8_t> sys = std::vector<uint8_t>(2 * kSysBytes, 0);
    std::vector<uint8_t> heap = std::vector<uint8_t>(0x200000, 0);
    size_t heap_cursor = 0x1000;

    std::map<std::string, uintptr_t> symbols{
        {"caps/VfxInitResources", kInit},
        {"vfx/GpuBufferCreate", kGpuCreate},
        {"vfx/OffsetAllocatorInit", kOaInit},
        {"vfx/MeshStoreInit", kMeshStoreInit},
        {"vfx/MeshGpuBytesSite", kMeshGpuSite},
        {"vfx/MeshBufferReturn", kMeshBufRet},
        {"vfx/MeshStoreBytesSite", kMeshStoreSite},
        {"vfx/MeshStoreReturn", kMeshStoreRet},
        {"vfx/DataStoreBufferReturn", kDataStoreBufRet},
        {"vfx/DataStoreAllocatorReturn", kDataStoreAllocRet},
        {"vfx/CurveMapCreate", kImage + 0x198a60},
        {"vfx/SoundMapCreate", kImage + 0x1988b0},
        {"vfx/CurveMapRequestSite", kCurveMapSite},
        {"vfx/CurveRecordsSite", kCurveRecSite},
        {"vfx/CurvePendingFastSite", kCurvePendFast},
        {"vfx/CurvePendingAllocSite", kCurvePendAlloc},
        {"vfx/CurveGpuBytesSite", kCurveGpuSite},
        {"vfx/CurveBufferReturn", kCurveBufRet},
        {"vfx/CurveAllocSite", kCurveAllocSite},
        {"vfx/CurveAllocatorReturn", kCurveAllocRet},
        {"vfx/SoundMapRequestSite", kSoundMapSite},
        {"vfx/SoundRecordsSite", kSoundRecSite},
    };
    std::map<std::string, int64_t> constants{
        {"caps/vfx.init_state", 0x2138},
        {"vfx/mesh.gpu_bytes", kvx::mesh_room::kStockMeshBytes},
        {"vfx/mesh.store_bytes", kvx::mesh_room::kStockMeshBytes},
        {"vfx/mesh.blocks", kvx::mesh_room::kStockMeshBlocks},
        {"vfx/sys.mesh_buf", 0x618},
        {"vfx/sys.mesh_store", 0x630},
        {"vfx/mesh_store.base_offset", 0x4a0},
        {"vfx/mesh_store.alloc_offset", 0x08},
        {"vfx/sys.data_store", 0x1200},
        {"vfx/sound.map_request", kStockSounds},
        {"vfx/sound.record_bytes", kStockSoundRecordBytes},
        {"vfx/sound.record_count", kStockSounds},
        {"vfx/sys.sound_map", 0x10d0},
        {"vfx/sys.sound_records", 0x1130},
        {"vfx/sys.sound_count", 0x1138},
        {"vfx/curve.map_request", kStockCurves},
        {"vfx/curve.record_bytes", kStockCurveRecordBytes},
        {"vfx/curve.record_count", kStockCurves},
        {"vfx/curve.pending_bytes", kStockCurvePendingBytes},
        {"vfx/curve.pending_bits", kStockCurves},
        {"vfx/curve.pending_mask", kStockCurvePendingMask},
        {"vfx/curve.gpu_bytes", kStockCurveBytes},
        {"vfx/curve.alloc_bytes", kStockCurveBytes},
        {"vfx/curve.alloc_blocks", kStockCurves},
        {"vfx/sys.curve_map", 0xb90},
        {"vfx/sys.curve_records", 0xbf0},
        {"vfx/sys.curve_count", 0xbf8},
        {"vfx/sys.curve_pending", 0xc00},
        {"vfx/sys.curve_pending_bits", 0xc08},
        {"vfx/sys.curve_buf", 0xc20},
        {"vfx/sys.curve_alloc", 0xc38},
    };
    std::set<std::string> features{
        "vfx.sound_room",
        "qualified/vfx.sound_room",
        "vfx.curve_room",
        "qualified/vfx.curve_room",
        "vfx.mesh_room",
        "qualified/vfx.mesh_room",
        "vfx.data_store",
    };

    std::map<KilnHandle, std::pair<uintptr_t, std::vector<uint8_t>>> backups;
    KilnHandle next_h = 1;
    int reentrant_queries = 0, revocations = 0;
    int patches = 0, patch_fail_at = -1;
    int gpu_hooks = 0, oa_hooks = 0, init_hooks = 0;

    bool expose_limits = true;
    bool simulate_active_writer = false;
    bool fail_active_commit = false;
    std::set<std::string> refuse_prepare_keys;
    bool excessive_grant = false;
    uint64_t next_shim_ticket = 100;
    std::set<uint64_t> active_shim_tickets;
    std::set<uint64_t> committed_shim_tickets;
    std::set<uint64_t> cancelled_shim_tickets;
    std::unique_ptr<kiln::limits::LimitsEngine> engine;

    // Multi-hook dispatch supporting coexistence (data_store + mesh_room + effect_room on the same targets!)
    std::vector<void*> buf_detours;
    std::vector<void*> oa_detours;
    std::vector<void*> mesh_store_detours;
    std::vector<std::pair<KilnMidFn, void*>> init_mids;
    std::vector<std::pair<void (*)(void*), void*>> ready_cbs;
    bool resources_started = false;

    // Simulated game behavior
    uintptr_t current_caller = 0;
    bool curve_gpu_fail_enlarged = false, curve_gpu_fail_stock = false;
    bool curve_oa_fail_backing = false;
    std::vector<std::pair<uintptr_t, uint64_t>> gpu_calls;
    std::vector<std::tuple<uintptr_t, uint32_t, uint32_t>> oa_calls;

    struct SoundRetract {
        uint32_t live = 0, target = 0;
        std::string why;
    };
    struct CurveRetract {
        uint32_t live_c = 0, target_c = 0;
        uint64_t live_b = 0, target_b = 0;
        std::string why;
    };
    std::vector<SoundRetract> sound_retracts;
    std::vector<CurveRetract> curve_retracts;

    struct CurveAssetsLimit {
        uint32_t live_c = 0;
        uint64_t live_b = 0;
        uint32_t gen = 0;
        uint32_t active = 0;
    };
    struct SoundAssetsLimit {
        uint32_t live_s = 0;
        uint32_t gen = 0;
        uint32_t active = 0;
    };
    std::vector<CurveAssetsLimit> curve_assets_limits;
    std::vector<SoundAssetsLimit> sound_assets_limits;

    uint8_t* mem(uintptr_t a, size_t n) {
        if (a >= kSysBase && a - kSysBase <= sys.size() && n <= sys.size() - (a - kSysBase))
            return sys.data() + (a - kSysBase);
        if (a >= kCs && a - kCs <= code.size() && n <= code.size() - (a - kCs))
            return code.data() + (a - kCs);
        if (a >= kHeapBase && a - kHeapBase <= heap.size() && n <= heap.size() - (a - kHeapBase))
            return heap.data() + (a - kHeapBase);
        return nullptr;
    }
    uintptr_t heap_alloc(size_t n, uint8_t fill = 0xA5) {
        const size_t aligned = (n + 15u) & ~size_t{15u};
        const uintptr_t addr = kHeapBase + heap_cursor;
        heap_cursor += aligned;
        std::memset(mem(addr, aligned), fill, aligned);
        return addr;
    }
    void put(uintptr_t at, const char* hex) {
        uint8_t* p = mem(at, 1);
        for (const char* s = hex; *s;) {
            if (*s == ' ') {
                ++s;
                continue;
            }
            unsigned v = 0;
            std::sscanf(s, "%2x", &v);
            *p++ = static_cast<uint8_t>(v);
            s += 2;
        }
    }
    uint32_t code_u32(uintptr_t at) {
        uint32_t v = 0;
        std::memcpy(&v, mem(at, 4), 4);
        return v;
    }
    uint8_t code_u8(uintptr_t at) { return *mem(at, 1); }
    void poke_code(uintptr_t at, uint32_t v) { std::memcpy(mem(at, 4), &v, 4); }
} w;

std::string s_of(KilnStr s) { return s.ptr && s.len ? std::string(s.ptr, s.len) : std::string(); }

// Chained trampoline dispatchers (supports up to 4 chained hooks on the same target for coexistence tests!).
void* orig_gpu_buffer_create(void*, void* desc) {
    uint64_t sz = 0;
    std::memcpy(&sz, desc, sizeof sz);
    w.gpu_calls.emplace_back(w.current_caller, sz);
    if (w.current_caller == kCurveBufRet) {
        if (w.curve_gpu_fail_enlarged && sz > kStockCurveBytes) return nullptr;
        if (w.curve_gpu_fail_stock && sz == kStockCurveBytes) return nullptr;
    }
    return reinterpret_cast<void*>(0xbeef0000ull + sz);
}

void orig_oa_init(void* self, void*, uint32_t size, uint32_t blocks) {
    w.oa_calls.emplace_back(w.current_caller, size, blocks);
    auto* p = static_cast<uint8_t*>(self);
    std::memcpy(p + kOaSizeOff, &size, 4);
    const uint32_t max_nodes = blocks + 2u;
    std::memcpy(p + kOaMaxNodesOff, &max_nodes, 4);
    if (w.current_caller == kCurveAllocRet && w.curve_oa_fail_backing) {
        // Simulate independent OffsetAllocator backing failure (nodes ptr stays null!).
        uintptr_t zero = 0;
        uint64_t zcnt = 0;
        std::memcpy(p + kOaNodesPtrOff, &zero, 8);
        std::memcpy(p + kOaNodesCountOff, &zcnt, 8);
        std::memcpy(p + kOaUsedBitsPtrOff, &zero, 8);
        std::memcpy(p + kOaUsedBitsCountOff, &zcnt, 8);
        std::memcpy(p + kOaFreeNodesPtrOff, &zero, 8);
        std::memcpy(p + kOaFreeNodesCountOff, &zcnt, 8);
        return;
    }
    const uintptr_t nodes = w.heap_alloc(max_nodes * 24u, 0);
    const uintptr_t used = w.heap_alloc(pending_bitset_bytes(max_nodes), 0);
    const uintptr_t freelist = w.heap_alloc(max_nodes * 4u, 0);
    const uint64_t cnt = max_nodes;
    std::memcpy(p + kOaNodesPtrOff, &nodes, 8);
    std::memcpy(p + kOaNodesCountOff, &cnt, 8);
    std::memcpy(p + kOaUsedBitsPtrOff, &used, 8);
    std::memcpy(p + kOaUsedBitsCountOff, &cnt, 8);
    std::memcpy(p + kOaFreeNodesPtrOff, &freelist, 8);
    std::memcpy(p + kOaFreeNodesCountOff, &cnt, 8);
}

void orig_mesh_store_init(void* self, void*, void* desc) {
    uint32_t base_off = 0, sz = 0, blocks = 0;
    std::memcpy(&base_off, static_cast<const char*>(desc) + 0, 4);
    std::memcpy(&sz, static_cast<const char*>(desc) + 4, 4);
    std::memcpy(&blocks, static_cast<const char*>(desc) + 8, 4);
    auto* p = static_cast<uint8_t*>(self);
    std::memcpy(p + 0x4a0, &base_off, 4);
    std::memcpy(p + 0x08 + 0x08, &sz, 4);
    uint32_t b2 = blocks + 2;
    std::memcpy(p + 0x08 + 0x0c, &b2, 4);
}

// Chained trampoline thunks for GpuBufferCreate and OffsetAllocatorInit (each detour receives the previous detour as orig).
KilnHooksApi g_hooks{};
KilnHooksInternalApi g_ihooks{};
KilnAssetsApi g_assets{};
KilnAssetsInternalApi g_iassets{};
KilnLimitsInternalApi g_limits{};
KilnApi g_api{};

void wire_tables() {
    g_hooks.header = {sizeof g_hooks, 2};
    g_hooks.read = [](uintptr_t a, void* out, size_t n) -> KilnResult {
        (void)kvx::effect_room::active_state();
        ++w.reentrant_queries;
        if (uint8_t* p = w.mem(a, n)) {
            std::memcpy(out, p, n);
            return KILN_OK;
        }
        if (a != 0) {
            std::memcpy(out, reinterpret_cast<const void*>(a), n);
            return KILN_OK;
        }
        return KILN_ERR_NOT_FOUND;
    };
    g_hooks.write = [](uintptr_t a, const void* in, size_t n) -> KilnResult {
        if (uint8_t* p = w.mem(a, n)) {
            std::memcpy(p, in, n);
            return KILN_OK;
        }
        if (a != 0) {
            std::memcpy(reinterpret_cast<void*>(a), in, n);
            return KILN_OK;
        }
        return KILN_ERR_NOT_FOUND;
    };
    g_hooks.patch = [](KilnOwner, uintptr_t a, const void* in, size_t n, KilnHandle* out) -> KilnResult {
        (void)kvx::effect_room::active_state();
        ++w.reentrant_queries;
        if (w.patches++ == w.patch_fail_at) return KILN_ERR_INTERNAL;
        uint8_t* p = w.mem(a, n);
        if (!p) return KILN_ERR_NOT_FOUND;
        w.backups[w.next_h] = {a, std::vector<uint8_t>(p, p + n)};
        std::memcpy(p, in, n);
        *out = w.next_h++;
        return KILN_OK;
    };
    g_hooks.unpatch = [](KilnHandle h) -> KilnResult {
        (void)kvx::effect_room::active_state();
        ++w.reentrant_queries;
        auto it = w.backups.find(h);
        if (it == w.backups.end()) return KILN_ERR_NOT_FOUND;
        std::memcpy(w.mem(it->second.first, it->second.second.size()), it->second.second.data(), it->second.second.size());
        w.backups.erase(it);
        return KILN_OK;
    };
    g_hooks.raw_detour = [](KilnOwner, uintptr_t target, const KilnHookOrder*, void* detour, void** orig,
                            KilnHandle* out) -> KilnResult {
        if (target == kGpuCreate) {
            ++w.gpu_hooks;
            *orig = w.buf_detours.empty() ? reinterpret_cast<void*>(&orig_gpu_buffer_create) : w.buf_detours.back();
            w.buf_detours.push_back(detour);
        } else if (target == kOaInit) {
            ++w.oa_hooks;
            *orig = w.oa_detours.empty() ? reinterpret_cast<void*>(&orig_oa_init) : w.oa_detours.back();
            w.oa_detours.push_back(detour);
        } else if (target == kMeshStoreInit) {
            *orig = w.mesh_store_detours.empty() ? reinterpret_cast<void*>(&orig_mesh_store_init)
                                                 : w.mesh_store_detours.back();
            w.mesh_store_detours.push_back(detour);
        } else {
            return KILN_ERR_NOT_FOUND;
        }
        *out = w.next_h++;
        return KILN_OK;
    };
    g_hooks.mid2 = [](KilnOwner, uintptr_t target, const KilnHookOrder*, KilnMidFn fn, void* user,
                      KilnHandle* out) -> KilnResult {
        if (target != kInit) return KILN_ERR_NOT_FOUND;
        ++w.init_hooks;
        w.init_mids.emplace_back(fn, user);
        *out = w.next_h++;
        return KILN_OK;
    };
    g_hooks.revoke = [](KilnHandle) -> KilnResult { ++w.revocations; return KILN_OK; };
    g_hooks.caller = [](KilnHandle) -> uintptr_t { return w.current_caller; };

    g_ihooks.header = {sizeof g_ihooks, 2};
    g_ihooks.patch_code = g_hooks.patch;
    g_ihooks.unpatch_code = g_hooks.unpatch;

    g_assets.header = {sizeof g_assets, 1};
    g_assets.when_resources_ready = [](void (*fn)(void*), void* user) -> KilnResult {
        w.ready_cbs.emplace_back(fn, user);
        if (w.resources_started) fn(user);
        return KILN_OK;
    };

    g_iassets.header = {sizeof g_iassets, KILN_ASSETS_INTERNAL_VERSION};
    g_iassets.vfx_after_ready = g_assets.when_resources_ready;
    g_iassets.vfx_set_curve_limit = [](KilnOwner, uint32_t live_c, uint64_t live_b, uint32_t, uint64_t, uint32_t gen,
                                       uint32_t active) {
        w.curve_assets_limits.push_back({live_c, live_b, gen, active});
    };
    g_iassets.vfx_set_sound_limit = [](KilnOwner, uint32_t live_s, uint32_t, uint32_t gen, uint32_t active) {
        w.sound_assets_limits.push_back({live_s, gen, active});
    };

    g_limits.header = {sizeof g_limits, KILN_LIMITS_INTERNAL_VERSION};
    g_limits.lookup = [](KilnStr k, KilnLimitDescriptor* out) -> KilnResult {
        KilnResult rc = w.engine->lookup(k, out);
        if (rc == KILN_OK && w.simulate_active_writer) {
            const std::string ks = s_of(k);
            if (ks == "vfx.sounds" || ks == "vfx.curves" || ks == "vfx.curve.bytes") {
                out->flags |= KILN_LIMIT_DESC_ACTIVE_WRITER;
            }
        }
        return rc;
    };
    g_limits.prepare = [](const KilnLimitPrepareRequest* r, KilnLimitPrepareReply* o) -> KilnResult {
        const std::string ks = s_of(r->key);
        if (w.simulate_active_writer && (ks == "vfx.sounds" || ks == "vfx.curves" || ks == "vfx.curve.bytes")) {
            if (w.refuse_prepare_keys.count(ks)) {
                o->admitted = 0;
                o->ticket = 0;
                o->proposed_capacity = r->stock_capacity;
                std::snprintf(o->reason, sizeof o->reason, "policy refused %s", ks.c_str());
                return KILN_OK;
            }
            kiln::limits_util::SizePolicy pol{};
            pol.stock = r->stock_capacity;
            pol.floor = r->floor_capacity;
            pol.max_representable = r->max_capacity;
            pol.quantum = ks == "vfx.curve.bytes" ? kCurveBytesQuantum : 1u;
            pol.added_bytes = r->requested_add;
            pol.changed = true;
            pol.byte_heap_margin = (r->flags & KILN_LIMIT_PREPARE_BYTE_HEAP) != 0;
            const auto sr = kiln::limits_util::compute_size(r->game_used + r->requested_add, r->reserved, pol);
            o->admitted = sr.status == kiln::limits_util::SizeStatus::Ok ? 1u : 0u;
            o->proposed_capacity = w.excessive_grant ? r->max_capacity + 1 : sr.capacity;
            if (o->admitted) {
                o->ticket = w.next_shim_ticket++;
                w.active_shim_tickets.insert(o->ticket);
            }
            return KILN_OK;
        }
        return w.engine->prepare(r, o);
    };
    g_limits.commit = [](const KilnLimitCommit* r, uint64_t* rev) -> KilnResult {
        if (w.active_shim_tickets.count(r->ticket)) {
            if (w.fail_active_commit) return KILN_ERR_REVOKED;
            w.active_shim_tickets.erase(r->ticket);
            w.committed_shim_tickets.insert(r->ticket);
            return KILN_OK;
        }
        return w.engine->commit(r, rev);
    };
    g_limits.cancel = [](KilnOwner o, uint64_t t, uint32_t c, KilnStr r) -> KilnResult {
        if (w.active_shim_tickets.erase(t)) {
            w.cancelled_shim_tickets.insert(t);
            return KILN_OK;
        }
        return w.engine->cancel(o, t, c, r);
    };
    g_limits.observe = [](const KilnLimitObserve* r, uint64_t* rev) { return w.engine->observe(r, rev); };
    g_limits.end = [](KilnOwner o, KilnStr k, const KilnLimitScope* s) { return w.engine->end(o, k, s); };

    g_api.size = sizeof g_api;
    g_api.feature = [](KilnStr name) { return w.features.count(s_of(name)) != 0; };
    g_api.symbol = [](KilnStr name, uintptr_t* out) -> KilnResult {
        auto it = w.symbols.find(s_of(name));
        if (it == w.symbols.end()) return KILN_ERR_NOT_FOUND;
        *out = it->second;
        return KILN_OK;
    };
    g_api.constant = [](KilnStr name, int64_t* out) -> KilnResult {
        auto it = w.constants.find(s_of(name));
        if (it == w.constants.end()) return KILN_ERR_NOT_FOUND;
        *out = it->second;
        return KILN_OK;
    };
    g_api.service = [](KilnStr name, uint32_t) -> const void* {
        (void)kvx::effect_room::active_state();
        ++w.reentrant_queries;
        const std::string n = s_of(name);
        if (n == KILN_HOOKS_SERVICE) return &g_hooks;
        if (n == KILN_HOOKS_INTERNAL_SERVICE) return &g_ihooks;
        if (n == KILN_ASSETS_SERVICE) return &g_assets;
        if (n == KILN_ASSETS_INTERNAL_SERVICE) return &g_iassets;
        if (n == KILN_LIMITS_INTERNAL_SERVICE) return w.expose_limits ? &g_limits : nullptr;
        return nullptr;
    };
}

void on_retract_sounds(uint32_t live, uint32_t target, const char* why, void*) {
    w.sound_retracts.push_back({live, target, why ? why : ""});
}
void on_retract_curves(uint32_t live_c, uint64_t live_b, uint32_t target_c, uint64_t target_b, const char* why, void*) {
    w.curve_retracts.push_back({live_c, target_c, live_b, target_b, why ? why : ""});
}

void fresh() {
    reset_for_test();
    kvx::mesh_room::reset_for_test();
    w = World{};
    w.engine = std::make_unique<kiln::limits::LimitsEngine>([](KilnOwner o) { return o != 0; }, nullptr);
    kiln::limits::EngineMeta meta{};
    meta.side = KILN_SIDE_CLIENT;
    meta.boot_id = "test-boot";
    meta.kiln_version = "test-build";
    meta.exe_sha256 = "189a2b13";
    w.engine->set_meta(meta);

    // Populate exact client 27410447 VfxCreateSystem bytes for mesh, curve, and sound sites.
    w.put(kMeshGpuSite, "48 c7 44 24 78 00 00 10 01 89 4d 80 0f 11 83 00 06 00 00");
    w.put(kMeshStoreSite, "c7 44 24 7c 00 00 10 01 0f 11 83 20 06 00 00 c7 45 80 00 04 00 00");
    w.put(kCurveMapSite - 10, "48 8d 8b 90 0b 00 00 45 33 c9 41 b8 10 00 00 00 48 8b d6 e8 f2 d8 ff ff");
    w.put(kCurveRecSite,
          "ba 80 02 00 00 4c 89 ab f8 0b 00 00 41 b8 08 00 00 00 48 89 b3 e8 0b 00 00 48 8b ce 44 88 ad 90 08 00 00 "
          "e8 c4 22 6f 00 48 89 83 f0 0b 00 00 33 c9 48 c7 83 f8 0b 00 00 10 00 00 00 "
          "4c 89 68 08 48 89 48 10 4c 89 68 18 89 48 20");
    w.put(kCurveRecSite + 0x1ad, "4c 89 a8 60 02 00 00 48 89 88 68 02 00 00 4c 89 a8 70 02 00 00 89 88 78 02 00 00");
    w.put(kCurvePendFast, "48 83 f8 40 75 1b");
    w.put(kCurvePendAlloc,
          "ba 08 00 00 00 44 88 6c 24 20 41 b8 10 00 00 00 ff 50 08 48 8b f8 48 85 c0 0f 84 9a 0c 00 00 "
          "48 8b 93 00 0c 00 00 48 85 d2 74 14 48 8b 8b 10 0c 00 00 4c 8b 01 4d 8b 48 10 45 33 c0 41 ff d1 "
          "48 89 bb 00 0c 00 00 48 c7 83 08 0c 00 00 10 00 00 00 48 81 27 ff ff 00 00");
    w.put(kCurveGpuSite + 0x3e, "e8 c5 c2 e5 00");
    w.put(kCurveGpuSite, "48 c7 44 24 78 00 20 00 00");
    w.put(kCurveAllocSite - 7,
          "48 8d 8b 38 0c 00 00 41 b9 10 00 00 00 41 b8 00 20 00 00 48 8b d6 0f 10 00 0f 11 83 28 0c 00 00 e8 ce 95 72 00");
    w.put(kSoundMapSite - 10, "48 8d 8b d0 10 00 00 45 33 c9 41 b8 10 00 00 00 48 8b d6 e8 a6 d3 ff ff");
    w.put(kSoundRecSite,
          "ba 00 01 00 00 4c 89 ab 38 11 00 00 41 b8 04 00 00 00 48 89 b3 28 11 00 00 48 8b ce 44 88 ad 90 08 00 00 "
          "e8 28 1f 6f 00 48 89 83 30 11 00 00 48 c7 83 38 11 00 00 10 00 00 00");
}

void start_runtime(uint32_t max_sounds = 0, uint32_t max_curves = 0) {
    RuntimeStart rs{};
    rs.api = &g_api;
    rs.owner = 9;
    rs.max_sounds_override = max_sounds;
    rs.max_curves_override = max_curves;
    rs.on_retract_sounds = &on_retract_sounds;
    rs.on_retract_curves = &on_retract_curves;
    start(rs);
}

void* call_gpu_create(uintptr_t caller, uint64_t* desc) {
    w.current_caller = caller;
    if (w.buf_detours.empty()) return orig_gpu_buffer_create(nullptr, desc);
    return reinterpret_cast<void* (*)(void*, void*)>(w.buf_detours.back())(nullptr, desc);
}
void call_oa_init(uintptr_t caller, void* self, uint32_t size, uint32_t blocks) {
    w.current_caller = caller;
    if (w.oa_detours.empty()) {
        orig_oa_init(self, nullptr, size, blocks);
        return;
    }
    reinterpret_cast<void (*)(void*, void*, uint32_t, uint32_t)>(w.oa_detours.back())(self, nullptr, size, blocks);
}

// Simulates VfxCreateSystem curve + sound construction (including unrolled 16-record init ONLY!) + VfxInitResources(state=0).
void run_renderer(uintptr_t sys_addr, bool force_stock_unpatched = false, uintptr_t* out_curve_recs = nullptr,
                  uintptr_t* out_curve_pend = nullptr) {
    const uint32_t c_map = force_stock_unpatched ? kStockCurves : w.code_u32(kCurveMapSite + kMovR8dImmOff);
    const uint32_t c_rec_bytes = force_stock_unpatched ? kStockCurveRecordBytes : w.code_u32(kCurveRecSite + kMovEdxImmOff);
    const uint32_t c_rec_cnt = force_stock_unpatched ? kStockCurves : w.code_u32(kCurveRecSite + kCurveRecCountImmOff);
    const uint32_t c_pend_bytes = force_stock_unpatched ? kStockCurvePendingBytes : w.code_u32(kCurvePendAlloc + kMovEdxImmOff);
    const uint32_t c_pend_bits = force_stock_unpatched ? kStockCurves : w.code_u32(kCurvePendAlloc + kCurvePendBitsImmOff);
    const uint32_t c_gpu_bytes = force_stock_unpatched ? kStockCurveBytes : w.code_u32(kCurveGpuSite + kCurveGpuBytesImmOff);
    const uint32_t c_oa_blocks = force_stock_unpatched ? kStockCurves : w.code_u32(kCurveAllocSite + kMovR9dImmOff);
    const uint32_t c_oa_bytes = force_stock_unpatched ? kStockCurveBytes : w.code_u32(kCurveAllocSite + kCurveAllocBytesImmOff);

    const uint32_t s_map = force_stock_unpatched ? kStockSounds : w.code_u32(kSoundMapSite + kMovR8dImmOff);
    const uint32_t s_rec_bytes = force_stock_unpatched ? kStockSoundRecordBytes : w.code_u32(kSoundRecSite + kMovEdxImmOff);
    const uint32_t s_rec_cnt = force_stock_unpatched ? kStockSounds : w.code_u32(kSoundRecSite + kSoundRecCountImmOff);

    auto init_map = [&](uintptr_t map_addr, uint32_t limit) {
        uint64_t pow2 = 16;
        while (pow2 < limit) pow2 <<= 1;
        const uint64_t buckets = pow2 * 2;
        const uintptr_t bits = w.heap_alloc(buckets / 8 + 8, 0);
        const uintptr_t keys = w.heap_alloc(buckets * 16, 0);
        const uintptr_t vals = w.heap_alloc(buckets * 4, 0);
        std::memcpy(w.mem(map_addr + kMapBitsOff, 8), &bits, 8);
        std::memcpy(w.mem(map_addr + kMapBucketsOff, 8), &buckets, 8);
        std::memcpy(w.mem(map_addr + kMapKeysOff, 8), &keys, 8);
        std::memcpy(w.mem(map_addr + kMapValsOff, 8), &vals, 8);
        std::memcpy(w.mem(map_addr + kMapLimitOff, 4), &limit, 4);
        uint32_t cnt = 0;
        std::memcpy(w.mem(map_addr + kMapCountOff, 4), &cnt, 4);
    };

    // Curve map, records (fill with 0xCC to simulate uninitialized allocator heap, unrolled loop zeroes ONLY 0..15!), pending bitset.
    init_map(sys_addr + 0xb90, c_map);
    const uintptr_t c_recs = w.heap_alloc(c_rec_bytes, 0xCC);
    std::memset(w.mem(c_recs, std::min<uint32_t>(c_rec_bytes, 16 * kCurveRecordStride)), 0,
                std::min<uint32_t>(c_rec_bytes, 16 * kCurveRecordStride));
    const uint64_t c_cnt64 = c_rec_cnt;
    std::memcpy(w.mem(sys_addr + 0xbf0, 8), &c_recs, 8);
    std::memcpy(w.mem(sys_addr + 0xbf8, 8), &c_cnt64, 8);
    if (out_curve_recs) *out_curve_recs = c_recs;

    const uintptr_t c_pend = w.heap_alloc(c_pend_bytes, 0xFF);
    std::memset(w.mem(c_pend, c_pend_bytes), 0, c_pend_bytes);
    const uint64_t c_pbits64 = c_pend_bits;
    std::memcpy(w.mem(sys_addr + 0xc00, 8), &c_pend, 8);
    std::memcpy(w.mem(sys_addr + 0xc08, 8), &c_pbits64, 8);
    if (out_curve_pend) *out_curve_pend = c_pend;

    // Curve GPU buffer + OffsetAllocator
    uint64_t gpu_desc[4] = {c_gpu_bytes, 0, 0, 0};
    void* buf = call_gpu_create(kCurveBufRet, gpu_desc);
    std::memcpy(w.mem(sys_addr + 0xc20, 8), &buf, 8);
    call_oa_init(kCurveAllocRet, w.mem(sys_addr + 0xc38, 0x500), c_oa_bytes, c_oa_blocks);

    // Sound map + records
    init_map(sys_addr + 0x10d0, s_map);
    const uintptr_t s_recs = w.heap_alloc(s_rec_bytes, 0);
    const uint64_t s_cnt64 = s_rec_cnt;
    std::memcpy(w.mem(sys_addr + 0x1130, 8), &s_recs, 8);
    std::memcpy(w.mem(sys_addr + 0x1138, 8), &s_cnt64, 8);

    // VfxInitResources state 0
    uint8_t zero = 0;
    std::memcpy(w.mem(sys_addr + 0x2138, 1), &zero, 1);
    for (auto& [fn, user] : w.init_mids) {
        KilnRegisters regs{};
        regs.rcx = sys_addr;
        fn(&regs, user);
    }
}

void test_clean_and_exact_fit_zero_touch() {
    fresh();
    start_runtime();
    check(w.patches == 0 && w.gpu_hooks == 0 && w.oa_hooks == 0 && w.init_hooks == 0,
          "start() installs zero patches and zero hooks");

    RoomRequest clean{};
    clean.game_sounds = 6;
    clean.game_curves = 8;
    clean.game_curve_bytes = 2048;
    auto a0 = request_room(clean);
    check(a0.sounds_ok && !a0.sounds_expanded && a0.curves_ok && !a0.curves_expanded && !a0.curve_bytes_expanded &&
              w.patches == 0 && w.gpu_hooks == 0 && w.oa_hooks == 0 && w.init_hooks == 0 &&
              w.sound_assets_limits.empty() && w.curve_assets_limits.empty(),
          "clean game: zero patches, zero hooks, zero kiln.assets pushes, stock capacities");

    RoomRequest fit = clean;
    fit.mod_added_sounds = 10;     // 6 + 10 = 16
    fit.mod_added_curves = 8;      // 8 + 8 = 16
    fit.mod_added_curve_bytes = 6144;  // 2048 + 6144 = 8192
    auto a1 = request_room(fit);
    check(a1.sounds_ok && !a1.sounds_expanded && a1.curves_ok && !a1.curves_expanded && !a1.curve_bytes_expanded &&
              w.patches == 0 && w.gpu_hooks == 0 && w.oa_hooks == 0 && w.init_hooks == 0 &&
              w.sound_assets_limits.empty() && w.curve_assets_limits.empty(),
          "exact fit (16 sounds, 16 curves, 8192 B): zero patches, zero hooks, zero kiln.assets pushes");
}

void test_sound_only_and_curve_only_and_unrolled_init() {
    // 1. Sound-only growth: installs ONLY 3 sound patches + VfxInitResources hook (ZERO GpuBufferCreate / OA hooks!).
    fresh();
    start_runtime();
    RoomRequest req{};
    req.game_sounds = 6;
    req.mod_added_sounds = 15;  // 21 -> +3 = 24
    req.game_curves = 8;
    req.sound_contributors = {{"sndmod", 15}};
    auto ans = request_room(req);
    check(ans.sounds_ok && ans.sounds_expanded && ans.sounds_capacity == 24 && !ans.curves_expanded &&
              w.patches == 3 && w.gpu_hooks == 0 && w.oa_hooks == 0 && w.init_hooks == 1,
          "sound-only growth patches 3 sound sites and installs ONLY VfxInitResources hook");
    KilnCapacityInfo staged{};
    staged.size = sizeof staged;
    check(w.engine->get_room(KilnStr{"vfx.sounds", 10}, KILN_CAPACITY_NO_WORLD_KIND, &staged) != KILN_OK ||
              staged.readiness != KILN_CAPACITY_VALID || staged.capacity <= kStockSounds,
          "staged room is not reported as usable before the renderer has made the table");
    run_renderer(kSysBase);
    check(w.sound_retracts.empty() && active_state().committed_sounds == 24,
          "sound-only renderer verifies at 24 sounds with zero retractions");
    check(w.reentrant_queries > 0, "services and memory callbacks can query effect state during construction");
    // Unmodified core LimitsEngine received live observe() -> get_room reports 24!
    KilnCapacityInfo cap{};
    cap.size = sizeof cap;
    check(w.engine->get_room(KilnStr{"vfx.sounds", 10}, KILN_CAPACITY_NO_WORLD_KIND, &cap) == KILN_OK &&
              cap.capacity == 24 && cap.readiness == KILN_CAPACITY_VALID,
          "core limits engine reports live vfx.sounds == 24");
    run_renderer(kSysBase, /*force_stock_unpatched=*/true);
    check(w.sound_retracts.size() == 1 && active_state().committed_sounds == kStockSounds &&
              active_state().renderer_generation == 1,
          "a smaller sound-only renderer is rechecked even at the same address");
    run_renderer(kSysBase);
    check(w.sound_retracts.size() == 1 && active_state().committed_sounds == 24 &&
              active_state().renderer_generation == 2,
          "a later sound-only renderer can restore the original demand");

    // 1b. Sound-only growth WITH a stock-fitting mod curve (1 curve, 64 B) must NOT falsely retract the curve!
    fresh();
    start_runtime();
    RoomRequest sc_mix{};
    sc_mix.game_sounds = 6;
    sc_mix.mod_added_sounds = 11;
    sc_mix.game_curves = 8;
    sc_mix.mod_added_curves = 1;
    sc_mix.game_curve_bytes = 2048;
    sc_mix.mod_added_curve_bytes = 64;
    auto amix = request_room(sc_mix);
    check(amix.sounds_ok && amix.sounds_expanded && amix.curves_ok && !amix.curves_expanded &&
              !amix.curve_bytes_expanded && w.gpu_hooks == 0 && w.oa_hooks == 0 && w.init_hooks == 1,
          "sound growth + stock-fitting curve installs only init hook and patches only sounds");
    run_renderer(kSysBase);
    check(w.sound_retracts.empty() && w.curve_retracts.empty() && active_state().committed_sounds == 20,
          "sound growth + stock-fitting curve never falsely retracts stock-fitting curve");

    // 2. Curve-only growth at 65 curves (>64 -> 2 pending words): records 16..N-1 MUST be zeroed by OA hook!
    fresh();
    start_runtime();
    RoomRequest creq{};
    creq.game_sounds = 6;
    creq.game_curves = 8;
    creq.mod_added_curves = 57;  // 65 -> +9 = 74 curves (2 pending words = 16 B)
    creq.game_curve_bytes = 1024;
    creq.mod_added_curve_bytes = 1024;
    creq.curve_contributors = {{"curvemod", 57}};
    auto cans = request_room(creq);
    check(cans.curves_ok && cans.curves_expanded && cans.curves_capacity == 74 && !cans.curve_bytes_expanded &&
              cans.curve_bytes_capacity == 8192 && w.patches == 8 && w.gpu_hooks == 1 && w.oa_hooks == 1 &&
              w.init_hooks == 1,
          "curves=65 (bytes=stock) patches 8 curve count sites and installs curve guards");
    uintptr_t rec_ptr = 0, pend_ptr = 0;
    run_renderer(kSysBase, false, &rec_ptr, &pend_ptr);
    check(w.curve_retracts.empty() && active_state().committed_curves == 74 &&
              active_state().committed_curve_bytes == 8192,
          "curves=74 verifies cleanly with zero retractions");
    // Verify EVERY byte of curve records 16..73 was zeroed (no leftover 0xCC heap garbage!).
    bool all_zero = true;
    uint8_t* rp = w.mem(rec_ptr, 74 * kCurveRecordStride);
    for (size_t i = 0; i < 74 * kCurveRecordStride; ++i)
        if (rp[i] != 0) all_zero = false;
    check(all_zero, "on_curve_alloc_init zeroed all extra curve records 16..73 past unrolled 16-record init");
    // Verify partial last word (bits 10..63 of word 1) is 0!
    uint64_t pw0 = 1, pw1 = 1;
    std::memcpy(&pw0, w.mem(pend_ptr, 8), 8);
    std::memcpy(&pw1, w.mem(pend_ptr + 8, 8), 8);
    check(pw0 == 0 && pw1 == 0, "pending bitset words 0 & 1 (including partial last word tail) are zero");
}

void test_independent_gpu_and_oa_failures_and_second_renderer() {
    // 1. Independent GPU buffer failure: retries stock 0x2000, clamps OA, retracts oversized curves!
    fresh();
    start_runtime();
    RoomRequest req{};
    req.game_sounds = 6;
    req.game_curves = 8;
    req.mod_added_curves = 2;
    req.game_curve_bytes = 2048;
    req.mod_added_curve_bytes = 12288;  // 14336 + 1536 = 15872
    auto ans = request_room(req);
    check(ans.curves_ok && ans.curve_bytes_expanded && ans.curve_bytes_capacity == 15872 && w.patches == 2,
          "bytes-only growth stages 15,872 B with ONLY 2 patches");

    w.curve_gpu_fail_enlarged = true;
    run_renderer(kSysBase);
    check(w.gpu_calls.size() == 2 && w.gpu_calls[0].second == 15872 && w.gpu_calls[1].second == 8192,
          "GPU failure retries stock 8,192 B once");
    check(w.oa_calls.size() == 1 && std::get<1>(w.oa_calls[0]) == 8192,
          "OffsetAllocatorInit clamped to stock 8,192 B after GPU failure");
    check(w.curve_retracts.size() == 1 && w.curve_retracts[0].live_b == 8192 &&
              active_state().committed_curve_bytes == 8192,
          "GPU backing failure triggers curve retraction at state 0");

    // 2. Independent OffsetAllocator failure: GPU buffer SUCCEEDED at 15,872 B, OffsetAllocator backing failed!
    fresh();
    start_runtime();
    auto ans2 = request_room(req);
    check(ans2.curves_ok && ans2.curve_bytes_expanded, "staged 15,872 B for OA failure test");
    w.curve_oa_fail_backing = true;
    run_renderer(kSysBase);
    check(w.gpu_calls.size() == 1 && w.gpu_calls[0].second == 15872, "GPU succeeded on first try (15,872 B)");
    check(w.curve_retracts.size() == 1 && w.curve_retracts[0].live_b == 0 &&
              active_state().committed_curve_bytes == 0,
          "independent OffsetAllocator failure triggers curve retraction even though GPU buffer succeeded!");

    // 3. Second renderer staying unchanged + same-address reuse!
    fresh();
    start_runtime();
    req.mod_added_sounds = 20;  // 26 sounds
    auto ans3 = request_room(req);
    check(ans3.sounds_expanded && ans3.curve_bytes_expanded, "both sound & curve bytes staged");
    run_renderer(kSysBase);
    check(w.sound_retracts.empty() && w.curve_retracts.empty() && active_state().renderer_generation == 0,
          "renderer 1 succeeds cleanly");
    // Renderer 2 stays at unpatched stock -> retracts BOTH sounds and curves!
    run_renderer(kSys2, /*force_stock_unpatched=*/true);
    check(w.sound_retracts.size() == 1 && w.sound_retracts[0].live == kStockSounds &&
              w.curve_retracts.size() == 1 && w.curve_retracts[0].live_b == kStockCurveBytes &&
              active_state().renderer_generation == 1,
          "unchanged second renderer retracts both oversized sounds and oversized curves");
    // Same-address reuse with failing GPU -> re-verifies and retracts!
    w.curve_gpu_fail_enlarged = true;
    run_renderer(kSys2);
    check(w.curve_retracts.size() == 2 && active_state().renderer_generation == 2,
          "same-address renderer reuse re-verifies its own backing");
}

void test_bound_winners() {
    fresh();
    start_runtime();
    g_iassets.vfx_sound_layers = [](void (*fn)(const KilnAssetsSoundLayer*, void*), void* user) {
        KilnAssetsSoundLayer l{};
        l.game_sound_count = 6;
        l.game_known = 1;
        for (int i = 1; i <= 12; ++i) {
            l.sound_guid[0] = i;
            l.in_game_baseline = i <= 2;
            fn(&l, user);
            fn(&l, user);
        }
    };
    g_iassets.vfx_curve_layers = [](void (*fn)(const KilnAssetsCurveLayer*, void*), void* user) {
        KilnAssetsCurveLayer l{};
        l.game_count = 16;
        l.game_known = 1;
        l.game_bytes = 8192;
        l.is_override = 1;
        l.replaced_bytes = l.curve_bytes = 4096;
        fn(&l, user);
    };
    for (auto& [cb, u] : w.ready_cbs) cb(u);
    check(!w.patches && !w.init_hooks && w.sound_assets_limits.empty() && w.curve_assets_limits.empty() &&
              active_state().committed_mod_sounds == 10 && active_state().game_curve_bytes == 4096,
          "bound winners share sound keys and credit curve replacements before sizing");
    fresh();
    start_runtime();
    g_iassets.vfx_sound_layers = [](void (*fn)(const KilnAssetsSoundLayer*, void*), void* user) {
        KilnAssetsSoundLayer l{};
        l.game_known = 1;
        for (int i = 1; i <= 17; ++i) {
            l.sound_guid[0] = i;
            fn(&l, user);
        }
    };
    g_iassets.vfx_curve_layers = nullptr;
    for (auto& [cb, u] : w.ready_cbs) cb(u);
    check(w.patches == 3 && w.init_hooks == 1 && w.code_u32(kSoundMapSite + 2) == 20,
          "a pack first seen at bind grows from a measured zero without a boot request");
    check(!active_state().curves_archive_known && !active_state().curve_bytes_archive_known,
          "a sound-only census does not report zero game curves as measured");
    fresh();
    start_runtime();
    g_iassets.vfx_sound_layers = [](void (*fn)(const KilnAssetsSoundLayer*, void*), void* user) {
        KilnAssetsSoundLayer l{};
        l.sound_guid[0] = 1;
        fn(&l, user);
    };
    for (auto& [cb, u] : w.ready_cbs) cb(u);
    check(!w.patches && !w.init_hooks && w.sound_assets_limits.empty(),
          "an unmeasured original does not activate trimming for a fitting pack");
    g_iassets.vfx_sound_layers = nullptr;
}

void test_when_resources_ready_refinement_and_active_writer_transactions() {
    // 1. Curve bytes unknown/0 at boot (mod adds 5,000 B -> <= 8,192 B, zero patches at boot!),
    //    then when_resources_ready measures 4,000 B of vanilla curves -> 9,000 > 8,192 -> upgrades BEFORE VfxCreateSystem!
    fresh();
    start_runtime();
    RoomRequest req{};
    req.game_sounds = 6;
    req.game_curves = 8;
    req.mod_added_curves = 2;
    req.game_curve_bytes = 0;
    req.mod_added_curve_bytes = 5000;
    auto a0 = request_room(req);
    check(a0.curves_ok && !a0.curve_bytes_expanded && w.patches == 0 && w.gpu_hooks == 0,
          "at boot 0 + 5000 <= 8192 writes ZERO patches and ZERO hooks");

    // Simulate ResourceService::Init binding handles & firing when_resources_ready BEFORE VfxCreateSystem!
    g_iassets.vfx_curve_layers = [](void (*fn)(const KilnAssetsCurveLayer*, void*), void* user) {
        KilnAssetsCurveLayer l1{}, l2{};
        l1.game_known = 1;
        l1.game_count = 8;
        l1.game_bytes = 4000;
        l1.game_max_slack = 0;
        l1.curve_bytes = 2500;
        l2 = l1;
        l2.guid[0] = 1;
        fn(&l1, user);
        fn(&l2, user);
    };
    for (auto& [cb, u] : w.ready_cbs) cb(u);
    g_iassets.vfx_curve_layers = nullptr;

    // on_resources_ready upgraded curve bytes BEFORE VfxCreateSystem!
    check(w.patches == 2 && w.gpu_hooks == 1 && w.oa_hooks == 1 && w.code_u32(kCurveGpuSite + 5) >= 9216u,
          "when_resources_ready measured 4000 B vanilla curves and patched curve bytes BEFORE VfxCreateSystem");
    run_renderer(kSysBase);
    check(w.curve_retracts.empty() && active_state().committed_curve_bytes >= 9216u,
          "refined curve buffer verified cleanly at state 0");

    // Late request after when_resources_ready writes nothing!
    RoomRequest late = req;
    late.mod_added_sounds = 30;
    auto al = request_room(late);
    check(!al.sounds_ok && w.patches == 2, "late request after when_resources_ready writes nothing");

    // 2. Full DescActiveWriter prepare/commit/cancel transaction mode + expired-ticket retraction!
    fresh();
    w.simulate_active_writer = true;
    start_runtime();
    RoomRequest treq{};
    treq.game_sounds = 6;
    treq.mod_added_sounds = 20;
    treq.game_curves = 8;
    treq.mod_added_curves = 20;
    treq.game_curve_bytes = 2048;
    treq.mod_added_curve_bytes = 12000;
    auto ta = request_room(treq);
    check(ta.sounds_ok && ta.sounds_expanded && ta.curves_ok && ta.curves_expanded && ta.curve_bytes_expanded &&
              w.active_shim_tickets.size() == 3,
          "DescActiveWriter mode prepares 3 separate tickets (sounds, curves, curve.bytes)");
    run_renderer(kSysBase);
    check(w.active_shim_tickets.empty() && w.committed_shim_tickets.size() == 3 &&
              w.sound_retracts.empty() && w.curve_retracts.empty(),
          "DescActiveWriter mode commits all 3 tickets on live verification");

    // Expired commit -> retracts and cancels!
    fresh();
    w.simulate_active_writer = true;
    w.fail_active_commit = true;
    start_runtime();
    check(request_room(treq).sounds_expanded, "staged for expired commit test");
    run_renderer(kSysBase);
    check(w.sound_retracts.size() == 1 && w.curve_retracts.size() == 1 && w.cancelled_shim_tickets.size() == 3,
          "expired commit cancels all 3 tickets and retracts oversized sounds & curves");
}

void test_coexistence_with_mesh_room_and_data_store() {
    // Coexistence: mesh_room + data_store + effect_room ALL active on the SAME GpuBufferCreate /
    // OffsetAllocatorInit / VfxInitResources targets simultaneously!
    fresh();
    start_runtime();
    kvx::mesh_room::RuntimeStart ms{};
    ms.api = &g_api;
    ms.owner = 8;
    kvx::mesh_room::start(ms);

    // Stage mesh_room (+64 KiB -> 17,891,328 B) AND effect_room (24 sounds, 24 curves, 16,384 B)!
    kvx::mesh_room::RoomRequest mreq{17789548, 65536, 655, 1, true, {{"meshmod", 65536}}};
    auto mans = kvx::mesh_room::request_room(mreq);
    check(mans.ok && mans.expanded && mans.capacity == 17891328u, "coexistence: mesh_room staged 17,891,328 B");

    RoomRequest ereq{};
    ereq.game_sounds = 6;
    ereq.mod_added_sounds = 15;
    ereq.game_curves = 8;
    ereq.mod_added_curves = 12;
    ereq.game_curve_bytes = 2048;
    ereq.mod_added_curve_bytes = 10240;
    auto eans = request_room(ereq);
    check(eans.sounds_ok && eans.sounds_expanded && eans.curves_ok && eans.curves_expanded && eans.curve_bytes_expanded,
          "coexistence: effect_room staged sounds + curves + curve bytes alongside mesh_room");

    // Simulate VfxCreateSystem calling GpuBufferCreate THREE times with 3 distinct return addresses:
    //   1) DataStoreBufferReturn (0x80000) -> untouched by mesh_room and effect_room!
    //   2) MeshBufferReturn (17,891,328) -> seen ONLY by mesh_room!
    //   3) CurveBufferReturn (curve bytes) -> seen ONLY by effect_room!
    uint64_t ds_desc[4] = {0x80000, 0, 0, 0};
    void* ds_buf = call_gpu_create(kDataStoreBufRet, ds_desc);
    check(ds_buf != nullptr && w.gpu_calls.back().second == 0x80000,
          "coexistence: DataStoreBufferReturn passed through untouched");

    uint64_t mesh_desc[4] = {w.code_u32(kMeshGpuSite + 5), 0, 0, 0};
    void* mesh_buf = call_gpu_create(kMeshBufRet, mesh_desc);
    std::memcpy(w.mem(kSysBase + 0x618, 8), &mesh_buf, 8);
    uint32_t mstore_desc[4] = {0, w.code_u32(kMeshStoreSite + 4), kvx::mesh_room::kStockMeshBlocks, 0};
    w.current_caller = kMeshStoreRet;
    reinterpret_cast<void (*)(void*, void*, void*)>(w.mesh_store_detours.back())(
        w.mem(kSysBase + 0x630, 0x500), nullptr, mstore_desc);

    // Simulate DataStoreAllocatorReturn on OffsetAllocatorInit -> untouched by effect_room!
    call_oa_init(kDataStoreAllocRet, w.mem(kSysBase + 0x1200, 0x500), 0x80000, 0x800);
    check(std::get<0>(w.oa_calls.back()) == kDataStoreAllocRet && std::get<1>(w.oa_calls.back()) == 0x80000 &&
              std::get<2>(w.oa_calls.back()) == 0x800,
          "coexistence: DataStoreAllocatorReturn passed through untouched by effect_room");

    // Now run curve + sound construction and VfxInitResources state 0 (fires BOTH mesh_room AND effect_room mid-hooks)!
    run_renderer(kSysBase);
    check(kvx::mesh_room::active_state().committed_capacity == 17891328u &&
              kvx::mesh_room::active_state().renderer_verified,
          "coexistence: mesh_room verified 17,891,328 B cleanly");
    check(active_state().committed_sounds == eans.sounds_capacity &&
              active_state().committed_curves == eans.curves_capacity &&
              active_state().committed_curve_bytes == eans.curve_bytes_capacity &&
              w.sound_retracts.empty() && w.curve_retracts.empty(),
          "coexistence: effect_room verified sounds, curves, and curve bytes cleanly alongside mesh_room & data_store");
}

void test_missing_limits_foreign_forget_and_write_fail() {
    // Missing limits service -> zero patches, zero hooks!
    fresh();
    w.expose_limits = false;
    start_runtime();
    RoomRequest req{};
    req.game_sounds = 6;
    req.mod_added_sounds = 20;
    req.game_curves = 8;
    req.mod_added_curves = 20;
    req.game_curve_bytes = 2048;
    req.mod_added_curve_bytes = 12000;
    auto am = request_room(req);
    check(!am.sounds_ok && !am.curves_ok && w.patches == 0 && w.gpu_hooks == 0 && w.oa_hooks == 0 && w.init_hooks == 0,
          "missing limits service keeps stock with zero patches and zero hooks");

    // kiln.internal.limits prepare() refuses vfx.sounds AND vfx.curves -> zero patches, zero hooks!
    fresh();
    w.simulate_active_writer = true;
    w.refuse_prepare_keys = {"vfx.sounds", "vfx.curves"};
    start_runtime();
    auto ar1 = request_room(req);
    check(!ar1.sounds_ok && !ar1.curves_ok && ar1.sounds_capacity == kStockSounds &&
              ar1.curves_capacity == kStockCurves && ar1.curve_bytes_capacity == kStockCurveBytes &&
              w.patches == 0 && w.gpu_hooks == 0 && w.oa_hooks == 0 && w.init_hooks == 0 &&
              w.active_shim_tickets.empty(),
          "kiln.internal.limits prepare() refusal on sounds & curves leaves stock with zero patches, hooks, or tickets");

    fresh();
    w.simulate_active_writer = w.excessive_grant = true;
    start_runtime(32, 32);
    auto excess = request_room(req);
    check(!excess.sounds_ok && !excess.curves_ok && w.patches == 0 && !w.init_hooks &&
              w.active_shim_tickets.empty() && w.cancelled_shim_tickets.size() == 2,
          "grants above the effective maximum are cancelled before installing guards");

    // Partial refusal: vfx.curves prepare() admitted, vfx.curve.bytes prepare() refused -> cancels curves ticket,
    // writes zero curve patches and installs zero curve hooks (while independent vfx.sounds still succeeds)!
    fresh();
    w.simulate_active_writer = true;
    w.refuse_prepare_keys = {"vfx.curve.bytes"};
    start_runtime();
    auto ar2 = request_room(req);
    check(ar2.sounds_ok && ar2.sounds_expanded && !ar2.curves_ok && ar2.curves_capacity == kStockCurves &&
              ar2.curve_bytes_capacity == kStockCurveBytes && w.patches == 3 && w.gpu_hooks == 0 && w.oa_hooks == 0 &&
              w.init_hooks == 1 && w.active_shim_tickets.size() == 1 && w.cancelled_shim_tickets.size() == 1,
          "partial prepare() refusal on vfx.curve.bytes cancels sibling vfx.curves ticket and writes zero curve patches");

    // Foreign bytes -> untouched!
    fresh();
    w.poke_code(kSoundMapSite + 2, 77);
    w.poke_code(kCurveGpuSite + 5, 0x9999);
    start_runtime();
    auto af = request_room(req);
    check(!af.sounds_ok && !af.curves_ok && w.code_u32(kSoundMapSite + 2) == 77 && w.code_u32(kCurveGpuSite + 5) == 0x9999,
          "foreign bytes keep stock and preserve foreign operands");

    // forget() restores all patched bytes to stock!
    fresh();
    w.simulate_active_writer = true;
    start_runtime();
    req.mod_added_curve_bytes = 12000;
    auto as = request_room(req);
    check(as.sounds_expanded && as.curves_expanded && as.curve_bytes_expanded, "staged before forget");
    forget();
    check(w.code_u32(kSoundMapSite + 2) == kStockSounds &&
              w.code_u32(kCurveMapSite + 2) == kStockCurves &&
              w.code_u32(kCurveGpuSite + 5) == kStockCurveBytes &&
              w.code_u8(kCurvePendFast + 3) == kStockCurvePendingFastCmp &&
              w.cancelled_shim_tickets.size() == 3,
          "forget() restores all sound & curve bytes to stock and cancels all tickets");
    check(w.revocations == 3, "forget() releases the three construction guards");

    // Partial write failure rolls back cleanly!
    fresh();
    w.patch_fail_at = 2;
    start_runtime();
    auto aw = request_room(req);
    check(!aw.sounds_ok && w.code_u32(kSoundRecSite + 1) == kStockSoundRecordBytes &&
              w.code_u32(kSoundRecSite + kSoundRecCountImmOff) == kStockSounds,
          "sound write failure at site 2 rolls back sites 0 & 1 cleanly");
    check(aw.curves_expanded && w.revocations == 0, "successful curves still need the shared init link");

    fresh();
    w.patch_fail_at = 4;
    start_runtime();
    auto partial = request_room(req);
    check(partial.sounds_expanded && !partial.curves_ok && w.revocations == 2,
          "rolled-back curves release both allocator links and preserve sound verification");

    fresh();
    w.patch_fail_at = 1;
    start_runtime();
    RoomRequest only{};
    only.mod_added_curves = 17;
    auto rollback = request_room(only);
    check(!rollback.curves_ok && w.backups.empty() && w.revocations == 3,
          "fully rolled-back curve growth leaves no construction guards installed");
}

}  // namespace

int main() {
    wire_tables();
    test_clean_and_exact_fit_zero_touch();
    test_sound_only_and_curve_only_and_unrolled_init();
    test_independent_gpu_and_oa_failures_and_second_renderer();
    test_bound_winners();
    test_when_resources_ready_refinement_and_active_writer_transactions();
    test_coexistence_with_mesh_room_and_data_store();
    test_missing_limits_foreign_forget_and_write_fail();
    std::printf("test_effect_room_runtime: %d passed, %d failed\n", passes, failures);
    return failures ? 1 : 0;
}
