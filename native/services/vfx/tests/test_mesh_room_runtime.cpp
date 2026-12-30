// SPDX-License-Identifier: MIT
// Runtime integration test for mesh_room_runtime.{h,cpp} wired against the real core LimitsEngine
// (native/core/src/services/limits_engine.h) and real client 27410447 VfxCreateSystem bytes:
// clean/19,860 zero-touch, 19,861/+64 KiB growth + live verify + commit, GPU backing failure -> stock retry +
// MeshStoreInit clamp + retraction, second renderer staying unchanged -> retraction, missing/refusing
// kiln.internal.limits fallback, foreign size, unknown archive, partial ledger rollback (forget), second-edit fail.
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

using namespace kvx::mesh_room;

int passes = 0, failures = 0;
void check(bool ok, const std::string& what) {
    if (ok) {
        ++passes;
        return;
    }
    ++failures;
    std::fprintf(stderr, "FAIL: %s\n", what.c_str());
}

constexpr uint64_t kGameMeshBytes = 17789548;
constexpr uint32_t kGameMeshes = 655;

constexpr uintptr_t kImage = 0x140000000;
constexpr uintptr_t kFrom = kImage + 0x19b0b0;
constexpr uintptr_t kGpuSite = kImage + 0x19b0b6;
constexpr uintptr_t kBufRet = kImage + 0x19b0fb;
constexpr uintptr_t kStoreSite = kImage + 0x19b133;
constexpr uintptr_t kStoreRet = kImage + 0x19b156;
constexpr uintptr_t kGpuCreate = kImage + 0xff7770;
constexpr uintptr_t kStoreInit = kImage + 0xff4cb0;
constexpr uintptr_t kInit = kImage + 0x1b3110;
constexpr uintptr_t kSysBase = 0x600000000;
constexpr size_t kSysBytes = 0x2400;
constexpr uintptr_t kSys2 = kSysBase + kSysBytes;

struct World {
    std::vector<uint8_t> code = std::vector<uint8_t>(0x100, 0xcc);
    std::vector<uint8_t> sys = std::vector<uint8_t>(2 * kSysBytes, 0);
    std::map<std::string, uintptr_t> symbols{
        {"caps/VfxInitResources", kInit},
        {"vfx/GpuBufferCreate", kGpuCreate},
        {"vfx/MeshBufferReturn", kBufRet},
        {"vfx/MeshStoreInit", kStoreInit},
        {"vfx/MeshStoreReturn", kStoreRet},
        {"vfx/MeshGpuBytesSite", kGpuSite},
        {"vfx/MeshStoreBytesSite", kStoreSite},
    };
    std::map<std::string, int64_t> constants{
        {"caps/vfx.init_state", 0x2138},
        {"vfx/mesh.gpu_bytes", kStockMeshBytes},
        {"vfx/mesh.store_bytes", kStockMeshBytes},
        {"vfx/mesh.blocks", kStockMeshBlocks},
        {"vfx/sys.mesh_buf", 0x618},
        {"vfx/sys.mesh_store", 0x630},
        {"vfx/mesh_store.base_offset", 0x4a0},
        {"vfx/mesh_store.alloc_offset", 0x08},
    };
    std::set<std::string> features{"vfx.mesh_room", "qualified/vfx.mesh_room"};

    std::map<KilnHandle, std::pair<uintptr_t, std::vector<uint8_t>>> backups;
    KilnHandle next_h = 1;
    int patches = 0, patch_fail_at = -1;
    int hooks_installed = 0;

    bool expose_limits = true;
    std::unique_ptr<kiln::limits::LimitsEngine> engine;

    // Hook dispatch simulation
    void* buf_detour = nullptr;
    void* store_detour = nullptr;
    KilnMidFn init_mid = nullptr;
    void* init_user = nullptr;
    void (*ready_cb)(void*) = nullptr;
    void* ready_user = nullptr;
    bool resources_started = false;

    // Simulated GPU buffer & MeshStore behavior
    uintptr_t current_caller = 0;
    bool gpu_fail_enlarged = false, gpu_fail_stock = false;
    std::vector<uint64_t> gpu_requested_sizes;
    std::vector<uint32_t> store_init_sizes;

    // Observed callbacks
    struct RetractCall {
        uint64_t live = 0, target = 0;
        std::string why;
    };
    std::vector<RetractCall> retracts;
    struct AssetsLimitCall {
        uint64_t live = 0, game = 0, reserve = 0;
        uint32_t gen = 0;
        uint32_t active = 0;
    };
    std::vector<AssetsLimitCall> assets_limits;

    uint8_t* mem(uintptr_t a, size_t n) {
        if (a >= kSysBase && a - kSysBase <= sys.size() && n <= sys.size() - (a - kSysBase)) {
            return sys.data() + (a - kSysBase);
        }
        if (a >= kFrom && a - kFrom <= code.size() && n <= code.size() - (a - kFrom)) {
            return code.data() + (a - kFrom);
        }
        return nullptr;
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
    void poke_code(uintptr_t at, uint32_t v) { std::memcpy(mem(at, 4), &v, 4); }
} w;

std::string s_of(KilnStr s) { return s.ptr && s.len ? std::string(s.ptr, s.len) : std::string(); }

// Simulated original game functions called via trampoline from RawHook::call
void* orig_gpu_buffer_create(void*, void* desc) {
    uint64_t sz = 0;
    std::memcpy(&sz, desc, sizeof sz);
    w.gpu_requested_sizes.push_back(sz);
    if (w.gpu_fail_enlarged && sz > kStockMeshBytes) return nullptr;
    if (w.gpu_fail_stock && sz == kStockMeshBytes) return nullptr;
    return reinterpret_cast<void*>(0xbeef0000ull + sz);
}

void orig_mesh_store_init(void* self, void*, void* desc) {
    uint32_t base_off = 0, sz = 0, blocks = 0;
    std::memcpy(&base_off, static_cast<const char*>(desc) + 0, 4);
    std::memcpy(&sz, static_cast<const char*>(desc) + 4, 4);
    std::memcpy(&blocks, static_cast<const char*>(desc) + 8, 4);
    w.store_init_sizes.push_back(sz);
    // Write MeshStore fields exactly as 0xff4cb0 + OffsetAllocatorInit does.
    auto* p = static_cast<uint8_t*>(self);
    std::memcpy(p + 0x4a0, &base_off, 4);
    std::memcpy(p + 0x08 + 0x08, &sz, 4);
    uint32_t b2 = blocks + 2;
    std::memcpy(p + 0x08 + 0x0c, &b2, 4);
}

KilnHooksApi g_hooks{};
KilnHooksInternalApi g_ihooks{};
KilnAssetsApi g_assets{};
KilnAssetsInternalApi g_iassets{};
KilnLimitsInternalApi g_limits{};
KilnApi g_api{};

void wire_tables() {
    g_hooks.header = {sizeof g_hooks, 2};
    g_hooks.read = [](uintptr_t a, void* out, size_t n) -> KilnResult {
        if (uint8_t* p = w.mem(a, n)) {
            std::memcpy(out, p, n);
            return KILN_OK;
        }
        // Stack/heap descriptors live in real process memory.
        if (a != 0) {
            std::memcpy(out, reinterpret_cast<const void*>(a), n);
            return KILN_OK;
        }
        return KILN_ERR_NOT_FOUND;
    };
    g_hooks.write = [](uintptr_t a, const void* in, size_t n) -> KilnResult {
        uint8_t* p = w.mem(a, n);
        if (!p) return KILN_ERR_NOT_FOUND;
        std::memcpy(p, in, n);
        return KILN_OK;
    };
    g_hooks.patch = [](KilnOwner, uintptr_t a, const void* in, size_t n, KilnHandle* out) -> KilnResult {
        if (w.patches++ == w.patch_fail_at) return KILN_ERR_INTERNAL;
        uint8_t* p = w.mem(a, n);
        if (!p) return KILN_ERR_NOT_FOUND;
        w.backups[w.next_h] = {a, std::vector<uint8_t>(p, p + n)};
        std::memcpy(p, in, n);
        *out = w.next_h++;
        return KILN_OK;
    };
    g_hooks.unpatch = [](KilnHandle h) -> KilnResult {
        auto it = w.backups.find(h);
        if (it == w.backups.end()) return KILN_ERR_NOT_FOUND;
        std::memcpy(w.mem(it->second.first, it->second.second.size()), it->second.second.data(), it->second.second.size());
        w.backups.erase(it);
        return KILN_OK;
    };
    g_hooks.raw_detour = [](KilnOwner, uintptr_t target, const KilnHookOrder*, void* detour, void** orig,
                            KilnHandle* out) -> KilnResult {
        ++w.hooks_installed;
        if (target == kGpuCreate) {
            w.buf_detour = detour;
            *orig = reinterpret_cast<void*>(&orig_gpu_buffer_create);
        } else if (target == kStoreInit) {
            w.store_detour = detour;
            *orig = reinterpret_cast<void*>(&orig_mesh_store_init);
        } else {
            return KILN_ERR_NOT_FOUND;
        }
        *out = w.next_h++;
        return KILN_OK;
    };
    g_hooks.mid2 = [](KilnOwner, uintptr_t target, const KilnHookOrder*, KilnMidFn fn, void* user,
                      KilnHandle* out) -> KilnResult {
        if (target != kInit) return KILN_ERR_NOT_FOUND;
        ++w.hooks_installed;
        w.init_mid = fn;
        w.init_user = user;
        *out = w.next_h++;
        return KILN_OK;
    };
    g_hooks.revoke = [](KilnHandle) -> KilnResult { return KILN_OK; };
    g_hooks.caller = [](KilnHandle) -> uintptr_t { return w.current_caller; };

    g_ihooks.header = {sizeof g_ihooks, 2};
    g_ihooks.patch_code = g_hooks.patch;
    g_ihooks.unpatch_code = g_hooks.unpatch;

    g_assets.header = {sizeof g_assets, 1};
    g_assets.when_resources_ready = [](void (*fn)(void*), void* user) -> KilnResult {
        w.ready_cb = fn;
        w.ready_user = user;
        if (w.resources_started) fn(user);
        return KILN_OK;
    };

    g_iassets.header = {sizeof g_iassets, KILN_ASSETS_INTERNAL_VERSION};
    g_iassets.vfx_set_mesh_limit = [](KilnOwner, uint64_t live, uint64_t game, uint64_t res, uint32_t gen,
                                      uint32_t active) {
        w.assets_limits.push_back({live, game, res, gen, active});
    };

    g_limits.header = {sizeof g_limits, KILN_LIMITS_INTERNAL_VERSION};
    g_limits.lookup = [](KilnStr k, KilnLimitDescriptor* out) { return w.engine->lookup(k, out); };
    g_limits.prepare = [](const KilnLimitPrepareRequest* r, KilnLimitPrepareReply* o) { return w.engine->prepare(r, o); };
    g_limits.commit = [](const KilnLimitCommit* r, uint64_t* rev) { return w.engine->commit(r, rev); };
    g_limits.cancel = [](KilnOwner o, uint64_t t, uint32_t c, KilnStr r) { return w.engine->cancel(o, t, c, r); };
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
        const std::string n = s_of(name);
        if (n == KILN_HOOKS_SERVICE) return &g_hooks;
        if (n == KILN_HOOKS_INTERNAL_SERVICE) return &g_ihooks;
        if (n == KILN_ASSETS_SERVICE) return &g_assets;
        if (n == KILN_ASSETS_INTERNAL_SERVICE) return &g_iassets;
        if (n == KILN_LIMITS_INTERNAL_SERVICE) return w.expose_limits ? &g_limits : nullptr;
        return nullptr;
    };
}

void on_retract(uint64_t live, uint64_t target, const char* why, void*) {
    w.retracts.push_back({live, target, why ? why : ""});
}

void fresh() {
    reset_for_test();
    w = World{};
    w.engine = std::make_unique<kiln::limits::LimitsEngine>(
        [](KilnOwner o) { return o != 0; }, nullptr);
    kiln::limits::EngineMeta meta{};
    meta.side = KILN_SIDE_CLIENT;
    meta.boot_id = "test-boot";
    meta.kiln_version = "test-build";
    meta.exe_sha256 = "189a2b13";
    w.engine->set_meta(meta);
    w.put(kGpuSite, "48 c7 44 24 78 00 00 10 01 89 4d 80 0f 11 83 00 06 00 00");
    w.put(kStoreSite, "c7 44 24 7c 00 00 10 01 0f 11 83 20 06 00 00 c7 45 80 00 04 00 00");
}

void start_runtime(uint64_t max_override = 0) {
    RuntimeStart rs{};
    rs.api = &g_api;
    rs.owner = 7;
    rs.on_retract = &on_retract;
    rs.max_override_bytes = max_override;
    start(rs);
}

// Simulates VfxCreateSystem + VfxInitResources(state=0) executing the live code bytes at kGpuSite & kStoreSite.
void run_renderer(uintptr_t sys_addr, bool force_stock_unpatched = false) {
    const uint32_t gpu_imm = force_stock_unpatched ? kStockMeshBytes : w.code_u32(kGpuSite + kGpuBytesImmOffset);
    const uint32_t store_imm = force_stock_unpatched ? kStockMeshBytes : w.code_u32(kStoreSite + kStoreBytesImmOffset);

    uint64_t gpu_desc[4] = {gpu_imm, 0, 0, 0};
    void* buf = nullptr;
    if (w.buf_detour) {
        w.current_caller = kBufRet;
        buf = reinterpret_cast<void* (*)(void*, void*)>(w.buf_detour)(nullptr, gpu_desc);
    } else {
        buf = orig_gpu_buffer_create(nullptr, gpu_desc);
    }
    std::memcpy(w.mem(sys_addr + 0x618, 8), &buf, 8);

    uint32_t store_desc[4] = {0, store_imm, kStockMeshBlocks, 0};
    void* store_ptr = w.mem(sys_addr + 0x630, 0x500);
    if (w.store_detour) {
        w.current_caller = kStoreRet;
        reinterpret_cast<void (*)(void*, void*, void*)>(w.store_detour)(store_ptr, nullptr, store_desc);
    } else {
        orig_mesh_store_init(store_ptr, nullptr, store_desc);
    }

    // State 0 at VfxInitResources
    uint8_t zero = 0;
    std::memcpy(w.mem(sys_addr + 0x2138, 1), &zero, 1);
    if (w.init_mid) {
        KilnRegisters regs{};
        regs.rcx = sys_addr;
        w.init_mid(&regs, w.init_user);
    }
}

void test_clean_and_exact_fit_zero_touch() {
    fresh();
    start_runtime();
    check(w.patches == 0 && w.hooks_installed == 0, "start() installs zero patches and zero hooks");

    RoomRequest req{kGameMeshBytes, 0, kGameMeshes, 0, true, {}};
    auto a0 = request_room(req);
    check(a0.ok && !a0.expanded && a0.capacity == kStockMeshBytes && w.patches == 0 && w.hooks_installed == 0,
          "clean game: zero patches, zero hooks, stock capacity");

    req.mod_added_bytes = 19860;
    req.mod_new_meshes = 1;
    req.contributors = {{"fitmod", 19860}};
    auto a1 = request_room(req);
    check(a1.ok && !a1.expanded && a1.capacity == kStockMeshBytes && w.patches == 0 && w.hooks_installed == 0,
          "19,860 B exact fit: zero patches, zero hooks, stock capacity");
}

void test_grow_and_verify_and_second_renderer() {
    fresh();
    start_runtime();

    RoomRequest req{kGameMeshBytes, 65536, kGameMeshes, 1, true, {{"bigpack", 65536}}};
    auto ans = request_room(req);
    check(ans.ok && ans.expanded && ans.capacity == 17891328u, "+64 KiB pack stages 17,891,328 B");
    check(w.patches == 2 && w.hooks_installed == 3, "paired patch + 3 backing guard hooks installed");
    check(w.code_u32(kGpuSite + 5) == 17891328u && w.code_u32(kStoreSite + 4) == 17891328u,
          "both code immediates read 17,891,328 B");

    check(active_state().committed_capacity == kStockMeshBytes && !active_state().renderer_verified,
          "staged growth cannot be used for late definitions before GPU confirmation");
    // Renderer 1 succeeds!
    run_renderer(kSysBase);
    check(w.retracts.empty(), "renderer 1 with valid GPU backing triggers zero retractions");
    check(w.gpu_requested_sizes.size() == 1 && w.gpu_requested_sizes[0] == 17891328u,
          "GpuBufferCreate received 17,891,328 B");
    check(w.store_init_sizes.size() == 1 && w.store_init_sizes[0] == 17891328u,
          "MeshStoreInit received 17,891,328 B");
    check(active_state().committed_capacity == 17891328u && active_state().renderer_verified,
          "active_state reflects committed 17,891,328 B");

    // Core kiln.limits query sees committed 17,891,328 B!
    KilnCapacityInfo cap{};
    cap.size = sizeof cap;
    check(w.engine->get_room(KilnStr{"vfx.mesh.bytes", 14}, KILN_CAPACITY_NO_WORLD_KIND, &cap) == KILN_OK &&
              cap.readiness == KILN_CAPACITY_VALID && cap.capacity == 17891328u,
          "core limits engine committed vfx.mesh.bytes == 17,891,328 B");

    // Renderer 2 starts with unchanged stock 17 MiB (simulates foreign reset or unpatched second renderer):
    run_renderer(kSys2, /*force_stock_unpatched=*/true);
    check(w.retracts.size() == 1 && w.retracts[0].live == kStockMeshBytes,
          "unchanged second renderer triggers retraction before mesh enumeration (never feeds enlarged set)");
    check(active_state().committed_capacity == kStockMeshBytes && active_state().renderer_generation == 1,
          "second renderer updates committed capacity to stock and advances generation");
}

void test_gpu_backing_failure_retries_stock_and_retracts() {
    fresh();
    start_runtime();

    RoomRequest req{kGameMeshBytes, 65536, kGameMeshes, 1, true, {{"bigpack", 65536}}};
    auto ans = request_room(req);
    check(ans.ok && ans.expanded && ans.capacity == 17891328u, "staged 17,891,328 B");

    // Simulate GPU device refusing enlarged buffer!
    w.gpu_fail_enlarged = true;
    run_renderer(kSysBase);

    // GpuBufferCreate was called twice: first with 17,891,328 (failed NULL), then retried with stock 0x1100000!
    check(w.gpu_requested_sizes.size() == 2 && w.gpu_requested_sizes[0] == 17891328u &&
              w.gpu_requested_sizes[1] == kStockMeshBytes,
          "GPU failure retries GpuBufferCreate with stock 17 MiB (never NULL crash)");
    uintptr_t buf_ptr = 0;
    std::memcpy(&buf_ptr, w.mem(kSysBase + 0x618, 8), 8);
    check(buf_ptr != 0, "VfxCreateSystem received a valid non-NULL stock GPU buffer");
    // MeshStoreInit MUST be clamped to stock 0x1100000 (allocator never > GPU buffer)!
    check(w.store_init_sizes.size() == 1 && w.store_init_sizes[0] == kStockMeshBytes,
          "MeshStoreInit clamped to stock 17 MiB when GPU backing fell back");
    // VfxInitResources state 0 fires retraction + notifies assets BEFORE enumeration!
    check(w.retracts.size() == 1 && w.retracts[0].live == kStockMeshBytes,
          "backing failure after reservation triggers retraction");
    check(!w.assets_limits.empty() && w.assets_limits.back().live == kStockMeshBytes && w.assets_limits.back().active == 1,
          "kiln.assets informed of stock fallback limit");
}

void test_renderer_reuse() {
    fresh();
    start_runtime();
    RoomRequest req{kGameMeshBytes, 65536, kGameMeshes, 1, true, {{"large", 65536}}};
    check(request_room(req).ok, "renderer reuse staged");
    run_renderer(kSysBase);
    KilnRegisters r{};
    r.rcx = kSysBase;
    w.init_mid(&r, w.init_user);
    check(active_state().renderer_generation == 0, "repeated state zero does not retire the same renderer");
    w.gpu_fail_enlarged = true;
    run_renderer(kSysBase);
    check(active_state().renderer_generation == 1 && w.retracts.size() == 1 &&
          active_state().committed_capacity == kStockMeshBytes, "same-address construction verifies its own backing");
    auto late = request_room(req);
    check(!late.ok && late.capacity == kStockMeshBytes, "late request cannot reuse a failed staged grant");
    w.gpu_fail_stock = true;
    run_renderer(kSysBase);
    check(!active_state().renderer_verified && active_state().committed_capacity == 0 &&
          w.assets_limits.back().active && !w.assets_limits.back().live, "two GPU refusals never publish usable space");
    LiveStore partial{true, 0x1234, 0, 17891328u, kStockMeshBlocks + 2};
    check(verified_live_capacity(partial, 0) == 0, "a large allocator alone proves no GPU capacity");
}

void test_bound_replacement_and_expired_ticket() {
    fresh();
    start_runtime();
    RoomRequest req{kGameMeshBytes, 65536, kGameMeshes, 0, true, {{"override", 65536}}};
    check(request_room(req).expanded, "unknown original provisionally stages extra room");
    g_iassets.vfx_mesh_layers = [](void (*fn)(const KilnAssetsMeshLayer*, void*), void* user) {
        KilnAssetsMeshLayer layer{};
        layer.game_bytes = kGameMeshBytes;
        layer.game_count = kGameMeshes;
        layer.is_override = 1;
        layer.mesh_bytes = layer.replaced_bytes = 65536;
        fn(&layer, user);
    };
    if (w.ready_cb) w.ready_cb(w.ready_user);
    g_iassets.vfx_mesh_layers = nullptr;
    run_renderer(kSysBase);
    check(w.gpu_requested_sizes == std::vector<uint64_t>{kStockMeshBytes} &&
          w.store_init_sizes == std::vector<uint32_t>{kStockMeshBytes} && w.retracts.empty(),
          "an equal sized replacement buys only the original GPU buffer and allocator");
    KilnCapacityInfo cap{};
    cap.size = sizeof cap;
    check(w.engine->get_room(KilnStr{"vfx.mesh.bytes", 14}, KILN_CAPACITY_NO_WORLD_KIND, &cap) == KILN_OK &&
          cap.capacity == kStockMeshBytes && cap.readiness == KILN_CAPACITY_VALID,
          "cancelled growth publishes the measured stock allocation");

    fresh();
    start_runtime();
    check(request_room(req).expanded, "stage a second reservation");
    auto commit = g_limits.commit;
    g_limits.commit = [](const KilnLimitCommit*, uint64_t*) -> KilnResult { return KILN_ERR_REVOKED; };
    run_renderer(kSysBase);
    g_limits.commit = commit;
    check(w.retracts.size() == 1 && active_state().committed_capacity == kStockMeshBytes,
          "a failed ledger commit does not authorize expanded listings");
}

void test_missing_or_refusing_limits_service_and_edge_cases() {
    // 1. Missing kiln.internal.limits -> stock stays, zero patches, zero hooks!
    fresh();
    w.expose_limits = false;
    start_runtime();
    RoomRequest req{kGameMeshBytes, 65536, kGameMeshes, 1, true, {{"bigpack", 65536}}};
    auto a_miss = request_room(req);
    check(!a_miss.ok && a_miss.capacity == kStockMeshBytes && w.patches == 0 && w.hooks_installed == 0,
          "missing kiln.internal.limits keeps stock with zero patches and zero hooks");

    // 2. Record boundary 1,022 / 1,023 / 1,024 (slot 0 reserved; real LimitsEngine counts against 1,023 usable).
    fresh();
    start_runtime();
    // 1,021 + 1 = 1,022 fits and stages expansion cleanly.
    RoomRequest rec_1022{kGameMeshBytes, 65536, 1021, 1, true, {{"pack1022", 65536}}};
    auto a_1022 = request_room(rec_1022);
    check(a_1022.ok && a_1022.expanded && a_1022.capacity == 17891328u,
          "1,021 + 1 = 1,022 meshes fits and expands mesh bytes");
    // 1,022 + 1 = 1,023 fits (reuses staged capacity).
    RoomRequest rec_1023{kGameMeshBytes, 65536, 1022, 1, true, {{"pack1023", 65536}}};
    auto a_1023 = request_room(rec_1023);
    check(a_1023.ok && a_1023.expanded && a_1023.capacity == 17891328u,
          "1,022 + 1 = 1,023 meshes fits usable record limit");
    // 1,023 + 1 = 1,024 refused even when g_written is already staged (does not reuse or clobber staged state).
    RoomRequest rec_1024_reuse{kGameMeshBytes, 65536, 1023, 1, true, {{"pack1024", 65536}}};
    auto a_1024_reuse = request_room(rec_1024_reuse);
    check(!a_1024_reuse.ok && a_1024_reuse.why.find("1023 usable") != std::string::npos &&
              a_1024_reuse.why.find("missing 0") == std::string::npos,
          "1,023 + 1 = 1,024 refused even on staged reuse, naming records rather than zero bytes");

    fresh();
    start_runtime();
    RoomRequest rec_full{kGameMeshBytes, 65536, 1023, 1, true, {{"bigpack", 65536}}};
    auto a_rec = request_room(rec_full);
    check(!a_rec.ok && a_rec.capacity == kStockMeshBytes && w.patches == 0 && w.hooks_installed == 0 &&
              a_rec.why.find("meshes: needs 1, 0 left of 1023 usable") != std::string::npos,
          "1,023 + 1 = 1,024 refuses extension cleanly with zero patches and names records");
    {
        KilnCapacityInfo rcap{};
        rcap.size = sizeof rcap;
        check(w.engine->get_room(KilnStr{"vfx.mesh.records", 16}, KILN_CAPACITY_NO_WORLD_KIND, &rcap) == KILN_OK &&
                  rcap.readiness == uint32_t{KILN_CAPACITY_VALID} && rcap.capacity == 1023u &&
                  rcap.game_used == 1023u && rcap.kiln_used == 0u && rcap.reserved == 0u,
              "real LimitsEngine reports vfx.mesh.records capacity 1,023 usable and 0 room at 1,023");
    }
    // Clean stock path at 1,022 + 1 = 1,023 fits; 1,023 + 1 = 1,024 refused.
    fresh();
    start_runtime();
    RoomRequest rec_stock_ok{kGameMeshBytes, 140, 1022, 1, true, {{"ok1023", 140}}};
    auto a_sok = request_room(rec_stock_ok);
    check(a_sok.ok && !a_sok.expanded && a_sok.capacity == kStockMeshBytes && w.patches == 0,
          "stock path fits 1,022 + 1 = 1,023 meshes with zero patches");
    RoomRequest rec_stock_over{kGameMeshBytes, 140, 1023, 1, true, {{"over1024", 140}}};
    auto a_sover = request_room(rec_stock_over);
    check(!a_sover.ok && a_sover.why.find("1023 usable") != std::string::npos && w.patches == 0,
          "stock path refuses 1,023 + 1 = 1,024 meshes with records reason");

    // 3. Foreign live bytes -> zero patches, zero hooks!
    fresh();
    w.poke_code(kGpuSite + 5, 0x2000000u);
    start_runtime();
    auto a_for = request_room(req);
    check(!a_for.ok && a_for.capacity == kStockMeshBytes && w.patches == 0 && w.hooks_installed == 0 &&
              w.code_u32(kGpuSite + 5) == 0x2000000u,
          "foreign size keeps foreign bytes untouched and installs zero patches");

    // 4. Unknown archive -> zero patches, zero hooks!
    fresh();
    start_runtime();
    RoomRequest unk{kGameMeshBytes, 65536, kGameMeshes, 1, false, {{"bigpack", 65536}}};
    auto a_unk = request_room(unk);
    check(!a_unk.ok && a_unk.capacity == kStockMeshBytes && w.patches == 0 && w.hooks_installed == 0,
          "unknown archive refuses extension with zero patches");

    // 5. Partial ledger rollback (forget) cancels ticket and restores both code bytes!
    fresh();
    start_runtime();
    auto a_stage = request_room(req);
    check(a_stage.ok && a_stage.expanded && w.code_u32(kGpuSite + 5) == 17891328u, "staged before forget");
    forget();
    check(w.code_u32(kGpuSite + 5) == kStockMeshBytes && w.code_u32(kStoreSite + 4) == kStockMeshBytes,
          "forget() restores both code bytes to stock 0x1100000");
    // Ticket was cancelled cleanly -> a fresh request_room succeeds (not BUSY)!
    auto a_retry = request_room(req);
    check(a_retry.ok && a_retry.expanded && a_retry.capacity == 17891328u,
          "after forget(), fresh prepare succeeds (no leaked busy ticket)");

    // 6. Failure on second code edit during request_room cancels ticket and restores Site 0!
    fresh();
    w.patch_fail_at = 1;
    start_runtime();
    auto a_fail2 = request_room(req);
    check(!a_fail2.ok && a_fail2.capacity == kStockMeshBytes &&
              w.code_u32(kGpuSite + 5) == kStockMeshBytes && w.code_u32(kStoreSite + 4) == kStockMeshBytes,
          "second-edit failure rolls back Site 0 and cancels ticket");

    // 7. Late request after when_resources_ready -> zero patches, returns stock!
    fresh();
    start_runtime();
    if (w.ready_cb) w.ready_cb(w.ready_user);
    auto a_late = request_room(req);
    check(!a_late.ok && a_late.capacity == kStockMeshBytes && w.patches == 0,
          "request after when_resources_ready writes nothing and returns stock");
}

}  // namespace

int main() {
    wire_tables();
    test_clean_and_exact_fit_zero_touch();
    test_grow_and_verify_and_second_renderer();
    test_gpu_backing_failure_retries_stock_and_retracts();
    test_renderer_reuse();
    test_bound_replacement_and_expired_ticket();
    test_missing_or_refusing_limits_service_and_edge_cases();
    std::printf("test_mesh_room_runtime: %d passed, %d failed\n", passes, failures);
    return failures ? 1 : 0;
}
