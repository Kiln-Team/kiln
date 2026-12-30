// SPDX-License-Identifier: MIT
// gate: binder vfx (paired GPU buffer and MeshStore byte sizing for VFX mesh memory; mesh_room.h + kiln.internal.limits)
// gate: raw-function hooks on vfx/GpuBufferCreate (MeshBufferReturn only), vfx/MeshStoreInit (MeshStoreReturn only),
// and mid hook on caps/VfxInitResources (state 0 only), installed only when mesh memory is raised past stock
#include "mesh_room_runtime.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "../assets/kiln_assets_internal.h"
#include "../../core/src/hooks_protect_internal.h"
#include "../../core/src/limits_internal.h"
#include "core.h"
#include "kiln_hook.hpp"
#include "services/kiln_assets.h"
#include "services/kiln_caps.h"

namespace kvx::mesh_room {
namespace {

constexpr char kFeature[] = "vfx.mesh_room";
constexpr char kQualified[] = "qualified/vfx.mesh_room";
constexpr char kTexMemFeature[] = "vfx.texture_memory";
constexpr char kBytesKey[] = "vfx.mesh.bytes";
constexpr char kRecordsKey[] = "vfx.mesh.records";

KilnStr ks(const char* s) { return KilnStr{s, std::strlen(s)}; }
KilnStr ks(const std::string& s) { return KilnStr{s.data(), s.size()}; }

template <class T>
const T* get_service(const KilnApi* api, const char* name, uint32_t version, size_t min_size) {
    if (!api || !api->service) return nullptr;
    const auto* t = static_cast<const T*>(api->service(ks(name), version));
    return t && t->header.size >= min_size ? t : nullptr;
}

class HookCode final : public Code {
public:
    explicit HookCode(const RuntimeStart& s)
        : api_(s.api), owner_(s.owner), hooks_(kiln::hooks_v2(s.api)),
          own_(get_service<KilnHooksInternalApi>(s.api, KILN_HOOKS_INTERNAL_SERVICE, 2,
                                                 offsetof(KilnHooksInternalApi, unpatch_code) + sizeof(void*))) {
        if (own_ && (!own_->patch_code || !own_->unpatch_code)) own_ = nullptr;
    }
    bool symbol(const char* name, uintptr_t* out) override { return api_ && api_->symbol && api_->symbol(ks(name), out) == KILN_OK && *out; }
    bool constant(const char* name, int64_t* out) override { return api_ && api_->constant && api_->constant(ks(name), out) == KILN_OK; }
    bool read_bytes(uintptr_t at, void* out, size_t n) override { return hooks_ && hooks_->read(at, out, n) == KILN_OK; }
    bool apply_patch(uintptr_t at, const void* bytes, size_t n, KilnHandle* out) override {
        if (own_) return own_->patch_code(owner_, at, bytes, n, out) == KILN_OK;
        return hooks_ && hooks_->patch(owner_, at, bytes, n, out) == KILN_OK;
    }
    bool revert_patch(KilnHandle h) override {
        if (own_) return own_->unpatch_code(h) == KILN_OK;
        return hooks_ && hooks_->unpatch(h) == KILN_OK;
    }
    bool fallback_restore(uintptr_t at, const void* bytes, size_t n) override { return hooks_ && hooks_->write(at, bytes, n) == KILN_OK; }

private:
    const KilnApi* api_;
    KilnOwner owner_;
    const KilnHooksApi* hooks_;
    const KilnHooksInternalApi* own_;
};

std::mutex g_mu;
RuntimeStart g_start{};
bool g_started = false;
bool g_told_ready = false;
bool g_qualified = false;
bool g_foreign = false;
bool g_hooks_installed = false;
bool g_written = false;
std::string g_off_why;

uintptr_t g_init_rva = 0;
uintptr_t g_buf_create_rva = 0, g_buf_ret_rva = 0;
uintptr_t g_store_init_rva = 0, g_store_ret_rva = 0;
LiveOffsets g_live_offsets{};
int64_t g_dev_props_off = 0, g_dev_mem_off = 0;

PairHandles g_handles{};
kiln::RawHook g_buf_hook;
kiln::RawHook g_store_hook;
kiln::MidHook2 g_init_hook;

std::atomic<bool> g_resources{false};
std::atomic<uintptr_t> g_seen_sys{0};
std::atomic<const KilnHooksApi*> g_hooks_atomic{nullptr};
std::atomic<uintptr_t> g_state_offset_atomic{0};

uint32_t g_target_bytes = kStockMeshBytes;
uint32_t g_committed_capacity = kStockMeshBytes;
uint64_t g_game_bytes = 0;
uint64_t g_committed_mod_bytes = 0;
uint32_t g_game_meshes = 0;
uint32_t g_mod_new_meshes = 0;
bool g_archive_known = false;
uint64_t g_ticket = 0;
uint32_t g_generation = 0;
uint32_t g_renderer_count = 0;
bool g_renderer_verified = false;
uint64_t g_device_vram = 0;

// Per-construction handoff between GpuBufferCreate(MeshBufferReturn) and MeshStoreInit(MeshStoreReturn) on the same thread.
uint32_t g_gpu_made_bytes = 0;
uintptr_t g_gpu_buffer = 0;
bool g_gpu_backing_failed = false;
uint64_t g_gpu_failed_target = 0;
std::thread::id g_gpu_made_thread{};
std::vector<Contributor> g_staged_contribs;

KilnLimitScope scope_for(uint32_t generation) {
    return KilnLimitScope{KILN_LIMIT_SCOPE_INSTANCE, KILN_CAPACITY_NO_WORLD_KIND, generation, 0u};
}

const KilnLimitsInternalApi* limits_api(const KilnApi* api) {
    return get_service<KilnLimitsInternalApi>(api, KILN_LIMITS_INTERNAL_SERVICE, KILN_LIMITS_INTERNAL_VERSION,
                                              sizeof(KilnLimitsInternalApi));
}

void push_assets_mesh_limit(const KilnApi* api, KilnOwner owner, uint64_t live_capacity, uint64_t game_bytes,
                            uint64_t reserve_bytes, uint32_t generation, bool active) {
    const auto* ia = get_service<KilnAssetsInternalApi>(
        api, KILN_ASSETS_INTERNAL_SERVICE, KILN_ASSETS_INTERNAL_VERSION,
        offsetof(KilnAssetsInternalApi, vfx_set_mesh_limit) + sizeof(void*));
    if (ia && ia->vfx_set_mesh_limit) {
        ia->vfx_set_mesh_limit(owner, live_capacity, game_bytes, reserve_bytes, generation, active ? 1u : 0u);
    }
}

void observe_records(const KilnLimitsInternalApi* lim, KilnOwner owner, uint32_t gen, uint32_t game_meshes,
                     uint32_t kiln_meshes, bool archive_known) {
    if (!lim || !lim->observe) return;
    KilnLimitObserve obs{};
    obs.size = sizeof obs;
    obs.owner = owner;
    obs.key = ks(kRecordsKey);
    obs.scope = scope_for(gen);
    obs.readiness = archive_known ? KILN_CAPACITY_VALID : KILN_CAPACITY_UNKNOWN_EXTERNAL;
    if (!archive_known) obs.flags = KILN_LIMIT_OBSERVE_EXTERNAL_UNKNOWN;
    obs.stock_capacity = kStockUsableMeshRecords;
    obs.effective_capacity = kStockUsableMeshRecords;
    obs.game_used = game_meshes;
    obs.kiln_used = kiln_meshes;
    obs.phase = ks("boot");
    lim->observe(&obs, nullptr);
}

void observe_bytes(const KilnLimitsInternalApi* lim, KilnOwner owner, uint32_t gen, uint64_t effective_cap,
                   uint64_t game_bytes, uint64_t kiln_bytes, uint32_t readiness, uint32_t flags, uint32_t refusal_code,
                   const char* phase, const std::string& reason, const std::vector<Contributor>& contribs) {
    if (!lim || !lim->observe) return;
    std::vector<KilnLimitContribution> list;
    list.reserve(contribs.size());
    for (const Contributor& c : contribs) {
        KilnLimitContribution kc{};
        kc.contributor = ks(c.mod);
        kc.quantity = c.bytes;
        kc.flags = KILN_LIMIT_CONTRIB_MOD;
        list.push_back(kc);
    }
    KilnLimitObserve obs{};
    obs.size = sizeof obs;
    obs.flags = flags;
    obs.owner = owner;
    obs.key = ks(kBytesKey);
    obs.scope = scope_for(gen);
    obs.readiness = readiness;
    obs.refusal_code = refusal_code;
    obs.stock_capacity = kStockMeshBytes;
    obs.effective_capacity = effective_cap;
    obs.game_used = game_bytes;
    obs.kiln_used = kiln_bytes;
    obs.reserved = kMeshReserveBytes;
    obs.contributions = list.empty() ? nullptr : list.data();
    obs.contribution_count = list.size();
    obs.phase = ks(phase);
    obs.reason = ks(reason);
    lim->observe(&obs, nullptr);
}

void* on_gpu_buffer_create(void* device, void* desc) {
    if (g_buf_hook.caller() != g_buf_ret_rva) return g_buf_hook.call<void*>(device, desc);
    const KilnHooksApi* hooks = g_hooks_atomic.load(std::memory_order_acquire);
    uint64_t req_size = 0;
    const bool read_ok = hooks && desc && hooks->read(reinterpret_cast<uintptr_t>(desc), &req_size, sizeof req_size) == KILN_OK;

    uint64_t vram = 0;
    if (hooks && device && g_dev_props_off > 0 && g_dev_mem_off > 0) {
        uint64_t mem = 0;
        if (hooks->read(reinterpret_cast<uintptr_t>(device) + static_cast<uintptr_t>(g_dev_props_off + g_dev_mem_off),
                        &mem, sizeof mem) == KILN_OK &&
            mem >= (uint64_t{256} << 20) && mem <= (uint64_t{1} << 40)) {
            vram = mem;
        }
    }

    bool fits_stock = false;
    bool exceeded_policy = false;
    uint64_t policy_max = device_max_bytes(vram);
    {
        std::lock_guard lock(g_mu);
        // Construction, not the address, identifies the next renderer. An allocation may
        // reuse the old system's address without another nonzero init tick in between.
        g_seen_sys.store(0, std::memory_order_release);
        g_renderer_verified = false;
        g_committed_capacity = kStockMeshBytes;
        g_device_vram = vram;
        constexpr uint64_t usable = kStockMeshBytes - kMeshReserveBytes;
        fits_stock = g_game_bytes <= usable && g_committed_mod_bytes <= usable - g_game_bytes;
        if (g_start.max_override_bytes > 0) {
            policy_max = std::min<uint64_t>(
                policy_max, kiln::limits_util::checked_align_down(g_start.max_override_bytes, kMeshQuantumBytes));
        }
        g_gpu_made_bytes = 0;
        g_gpu_buffer = 0;
        g_gpu_backing_failed = false;
        g_gpu_failed_target = 0;
    }

    const auto set_desc_size = [&](uint64_t bytes) { std::memcpy(desc, &bytes, sizeof bytes); };

    if (read_ok && req_size > kStockMeshBytes && (fits_stock || req_size > policy_max)) {
        // Bound replacements may make the provisional expansion unnecessary.
        exceeded_policy = !fits_stock;
        set_desc_size(kStockMeshBytes);
    }

    void* buf = g_buf_hook.call<void*>(device, desc);
    uint32_t made = 0;
    bool failed = exceeded_policy;

    if (read_ok && req_size > kStockMeshBytes) {
        if (fits_stock || exceeded_policy) {
            set_desc_size(req_size);
            made = buf ? kStockMeshBytes : 0;
        } else if (buf) {
            made = static_cast<uint32_t>(std::min<uint64_t>(req_size, kMaxMeshBytes));
            failed = false;
        } else {
            // Graphics device refused the enlarged mesh buffer. Retry the stock call once. Its own failure remains a device error.
            set_desc_size(kStockMeshBytes);
            buf = g_buf_hook.call<void*>(device, desc);
            set_desc_size(req_size);
            made = buf ? kStockMeshBytes : 0;
            failed = true;
        }
    } else if (read_ok && buf) {
        made = static_cast<uint32_t>(std::min<uint64_t>(req_size, kMaxMeshBytes));
    } else if (!buf) {
        made = 0;
    }

    {
        std::lock_guard lock(g_mu);
        g_gpu_made_bytes = made;
        g_gpu_buffer = reinterpret_cast<uintptr_t>(buf);
        g_gpu_backing_failed = failed;
        g_gpu_failed_target = failed ? req_size : 0;
        g_gpu_made_thread = std::this_thread::get_id();
    }
    return buf;
}

void on_mesh_store_init(void* self, void* host, void* desc) {
    if (g_store_hook.caller() != g_store_ret_rva) {
        g_store_hook.call<void>(self, host, desc);
        return;
    }
    const KilnHooksApi* hooks = g_hooks_atomic.load(std::memory_order_acquire);
    uint32_t desc_size = 0, desc_blocks = 0;
    const bool read_ok = hooks && desc &&
                         hooks->read(reinterpret_cast<uintptr_t>(desc) + 4, &desc_size, sizeof desc_size) == KILN_OK &&
                         hooks->read(reinterpret_cast<uintptr_t>(desc) + 8, &desc_blocks, sizeof desc_blocks) == KILN_OK;

    bool clamp_to_stock = false;
    if (read_ok && desc_size > kStockMeshBytes) {
        std::lock_guard lock(g_mu);
        const bool same_thread = g_gpu_made_thread == std::this_thread::get_id();
        const bool backed = same_thread && !g_gpu_backing_failed && g_gpu_made_bytes == desc_size &&
                            desc_blocks == kStockMeshBlocks;
        if (!backed) clamp_to_stock = true;
    }

    if (clamp_to_stock) {
        const uint32_t stock = kStockMeshBytes;
        std::memcpy(static_cast<char*>(desc) + 4, &stock, sizeof stock);
        g_store_hook.call<void>(self, host, desc);
        std::memcpy(static_cast<char*>(desc) + 4, &desc_size, sizeof desc_size);
        return;
    }
    g_store_hook.call<void>(self, host, desc);
}

void verify_renderer(uintptr_t sys) {
    RuntimeStart start_copy{};
    uint32_t live_cap = kStockMeshBytes;
    uint32_t target = kStockMeshBytes;
    uint64_t game_bytes = 0, mod_bytes = 0, needed = 0;
    uint32_t game_meshes = 0, mod_meshes = 0;
    bool archive_known = false;
    bool need_retract = false;
    bool second_renderer = false;
    uint32_t gen = 0;
    uint64_t prev_ticket = 0;
    uint32_t prev_gen = 0;
    std::string retract_why;
    std::vector<Contributor> contribs;
    const KilnLimitsInternalApi* lim = nullptr;

    {
        std::lock_guard lock(g_mu);
        if (!g_started) return;
        start_copy = g_start;
        lim = limits_api(g_start.api);
        HookCode code(g_start);

        ++g_renderer_count;
        second_renderer = g_renderer_count > 1;
        prev_gen = g_generation;
        if (second_renderer) ++g_generation;
        gen = g_generation;

        const LiveStore live = read_live_store(code, sys, g_live_offsets);
        const uint32_t gpu_bytes = live.gpu_buf == g_gpu_buffer ? g_gpu_made_bytes : 0;
        live_cap = verified_live_capacity(live, gpu_bytes);
        target = g_target_bytes;
        game_bytes = g_game_bytes;
        mod_bytes = g_committed_mod_bytes;
        game_meshes = g_game_meshes;
        mod_meshes = g_mod_new_meshes;
        archive_known = g_archive_known;
        contribs = g_staged_contribs;
        prev_ticket = std::exchange(g_ticket, 0);

        uint64_t total_occ = 0;
        const bool calc_ok = kiln::limits_util::checked_add(game_bytes, mod_bytes, &total_occ) &&
                             kiln::limits_util::checked_add(total_occ, kMeshReserveBytes, &needed);

        if (!calc_ok || live_cap < needed) {
            need_retract = mod_bytes > 0 && (!calc_ok || live_cap < needed);
            if (!live_cap) {
                retract_why = "the renderer has no verified mesh buffer and allocator";
            } else if (g_gpu_backing_failed) {
                retract_why = "graphics device refused " + std::to_string(g_gpu_failed_target ? g_gpu_failed_target : target) +
                              " B mesh buffer; fell back to stock " + std::to_string(live_cap) + " B";
            } else if (second_renderer) {
                retract_why = "recreated renderer mesh store stayed at " + std::to_string(live_cap) +
                              " B (below staged " + std::to_string(target) + " B)";
            } else {
                retract_why = "live mesh store verified at " + std::to_string(live_cap) + " B (below staged " +
                              std::to_string(target) + " B)";
            }
        }
        g_committed_capacity = live_cap;
        g_renderer_verified = live_cap != 0;
        // Reset per-construction handoff so a later renderer must prove its own GPU allocation again.
        g_gpu_made_bytes = 0;
        g_gpu_buffer = 0;
        g_gpu_backing_failed = false;
        g_gpu_failed_target = 0;
    }

    // Report outside g_mu (never hold mutex across cross-DLL service calls or callbacks).
    if (lim) {
        if (second_renderer && lim->end) {
            const KilnLimitScope old_scope = scope_for(prev_gen);
            lim->end(start_copy.owner, ks(kBytesKey), &old_scope);
            lim->end(start_copy.owner, ks(kRecordsKey), &old_scope);
        }
        if (!need_retract && prev_ticket && live_cap == kStockMeshBytes && lim->cancel) {
            lim->cancel(start_copy.owner, prev_ticket, KILN_LIMIT_REFUSAL_NONE, ks("bound meshes fit at stock"));
            prev_ticket = 0;
        }
        if (need_retract) {
            if (prev_ticket && lim->cancel) {
                lim->cancel(start_copy.owner, prev_ticket, KILN_LIMIT_REFUSAL_BACKING_FAILED, ks(retract_why));
            }
            // The final filtered listing may retain smaller mods. Never claim it is empty.
            observe_records(lim, start_copy.owner, gen, game_meshes, 0, false);
            observe_bytes(lim, start_copy.owner, gen, live_cap, game_bytes, 0, KILN_CAPACITY_UNKNOWN_EXTERNAL,
                          KILN_LIMIT_OBSERVE_REFUSAL | KILN_LIMIT_OBSERVE_EXTERNAL_UNKNOWN, KILN_LIMIT_REFUSAL_BACKING_FAILED,
                          second_renderer ? "renderer_recreate" : "renderer_init", retract_why, contribs);
        } else if (prev_ticket && lim->commit) {
            KilnLimitCommit cm{};
            cm.size = sizeof cm;
            cm.flags = live_cap > kStockMeshBytes ? KILN_LIMIT_COMMIT_EXPANDED : KILN_LIMIT_COMMIT_NONE;
            cm.owner = start_copy.owner;
            cm.ticket = prev_ticket;
            cm.actual_capacity = live_cap;
            cm.actual_game_used = game_bytes;
            cm.actual_kiln_used = mod_bytes;
            cm.actual_reserved = KILN_LIMIT_KEEP_PREPARED;
            cm.phase = ks("renderer_init");
            if (lim->commit(&cm, nullptr) != KILN_OK) {
                retract_why = "mesh memory reservation expired before renderer verification";
                if (lim->cancel)
                    lim->cancel(start_copy.owner, prev_ticket, KILN_LIMIT_REFUSAL_BACKING_FAILED, ks(retract_why));
                need_retract = true;
                live_cap = std::min(live_cap, kStockMeshBytes);
                std::lock_guard lock(g_mu);
                g_committed_capacity = live_cap;
            } else KV_I("vfx: mesh memory verified at %u B (%u B stock): %llu B game + %llu B mods + %llu B reserve",
                 live_cap, kStockMeshBytes, static_cast<unsigned long long>(game_bytes),
                 static_cast<unsigned long long>(mod_bytes), static_cast<unsigned long long>(kMeshReserveBytes));
        } else {
            observe_records(lim, start_copy.owner, gen, game_meshes, mod_meshes, archive_known);
            observe_bytes(lim, start_copy.owner, gen, live_cap, game_bytes, mod_bytes, KILN_CAPACITY_VALID,
                          live_cap > kStockMeshBytes ? KILN_LIMIT_OBSERVE_EXPANDED : KILN_LIMIT_OBSERVE_NONE,
                          KILN_LIMIT_REFUSAL_NONE, second_renderer ? "renderer_recreate" : "renderer_init",
                          std::string(), contribs);
        }
    }

    push_assets_mesh_limit(start_copy.api, start_copy.owner, live_cap, game_bytes, kMeshReserveBytes, gen,
                           need_retract || mod_bytes || live_cap > kStockMeshBytes);

    if (need_retract) {
        KV_W("vfx: %s; retracting oversized mod meshes before enumeration", retract_why.c_str());
        if (start_copy.on_retract) {
            start_copy.on_retract(live_cap, target, retract_why.c_str(), start_copy.retract_user);
        }
    }
}

void on_vfx_init(KilnRegisters& r) {
    g_resources.store(true, std::memory_order_relaxed);
    const KilnHooksApi* hooks = g_hooks_atomic.load(std::memory_order_acquire);
    const uintptr_t state_off = g_state_offset_atomic.load(std::memory_order_relaxed);
    const uintptr_t sys = r.rcx;
    if (!hooks || !state_off || !sys) return;
    uint8_t state = 0;
    if (hooks->read(sys + state_off, &state, sizeof state) != KILN_OK) state = 0;
    if (state != 0) {
        uintptr_t was = sys;
        if (g_seen_sys.load(std::memory_order_relaxed) == sys) g_seen_sys.compare_exchange_strong(was, 0);
        return;
    }
    if (g_seen_sys.exchange(sys) == sys) return;
    verify_renderer(sys);
}

bool install_guards_locked(std::string* why) {
    if (g_hooks_installed) return true;
    if (!g_init_rva || !g_buf_create_rva || !g_buf_ret_rva || !g_store_init_rva || !g_store_ret_rva) {
        if (why) *why = "vfx.mesh_room hook targets unavailable";
        return false;
    }
    if (!g_store_hook.install(g_start.api, g_start.owner, g_store_init_rva, reinterpret_cast<void*>(&on_mesh_store_init),
                              "vfx/MeshStoreInit")) {
        if (why) *why = std::string("could not hook vfx/MeshStoreInit: ") + g_store_hook.error();
        return false;
    }
    if (!g_buf_hook.install(g_start.api, g_start.owner, g_buf_create_rva, reinterpret_cast<void*>(&on_gpu_buffer_create),
                            "vfx/GpuBufferCreate")) {
        g_store_hook.revoke();
        if (why) *why = std::string("could not hook vfx/GpuBufferCreate: ") + g_buf_hook.error();
        return false;
    }
    if (!g_init_hook.install<KilnRegisters>(g_start.api, g_start.owner, g_init_rva, &on_vfx_init, "caps/VfxInitResources")) {
        g_buf_hook.revoke();
        g_store_hook.revoke();
        if (why) *why = std::string("could not hook caps/VfxInitResources: ") + g_init_hook.error();
        return false;
    }
    g_hooks_installed = true;
    return true;
}

void KILN_CALL on_resources_ready(void*) {
    g_resources.store(true, std::memory_order_release);
    RuntimeStart start{};
    {
        std::lock_guard lock(g_mu);
        if (!g_started || !g_committed_mod_bytes) return;
        start = g_start;
    }
    const auto* ia = get_service<KilnAssetsInternalApi>(
        start.api, KILN_ASSETS_INTERNAL_SERVICE, KILN_ASSETS_INTERNAL_VERSION,
        offsetof(KilnAssetsInternalApi, vfx_mesh_layers) + sizeof(void*));
    if (!ia || !ia->vfx_mesh_layers) return;

    // The archive gives only a total. Once the game has bound handles, charge
    // each winning replacement instead of both it and its original allocation.
    struct Usage {
        uint64_t game = 0, mods = 0, replaced = 0;
        uint32_t records = 0, added = 0;
        bool valid = true;
    } usage;
    ia->vfx_mesh_layers([](const KilnAssetsMeshLayer* layer, void* user) {
        auto& u = *static_cast<Usage*>(user);
        if (!layer || !layer->game_count || !layer->game_bytes ||
            (layer->is_override && !layer->replaced_bytes) ||
            !kiln::limits_util::checked_add(u.mods, layer->mesh_bytes, &u.mods) ||
            !kiln::limits_util::checked_add(u.replaced, layer->replaced_bytes, &u.replaced)) {
            u.valid = false;
            return;
        }
        u.game = layer->game_bytes;
        u.records = layer->game_count;
        if (!layer->replaced_bytes) ++u.added;
    }, &usage);
    if (!usage.valid || !usage.records || usage.replaced > usage.game) return;
    usage.game -= usage.replaced;
    uint32_t gen = 0;
    {
        std::lock_guard lock(g_mu);
        if (!g_started || g_renderer_count) return;
        g_game_bytes = usage.game;
        g_game_meshes = usage.records;
        g_committed_mod_bytes = usage.mods;
        g_mod_new_meshes = usage.added;
        gen = g_generation;
        if (g_written) return;  // observe after the constructor confirms both allocations
    }
    const auto* lim = limits_api(start.api);
    if (usage.records <= kStockUsableMeshRecords && usage.added <= kStockUsableMeshRecords - usage.records &&
        usage.game <= kStockMeshBytes - kMeshReserveBytes &&
        usage.mods <= kStockMeshBytes - kMeshReserveBytes - usage.game) {
        observe_records(lim, start.owner, gen, usage.records, usage.added, true);
        observe_bytes(lim, start.owner, gen, kStockMeshBytes, usage.game, usage.mods, KILN_CAPACITY_VALID,
                      KILN_LIMIT_OBSERVE_NONE, KILN_LIMIT_REFUSAL_NONE, "resources_ready", {}, {});
    }
}

}  // namespace

void start(const RuntimeStart& s) {
    {
        std::lock_guard lock(g_mu);
        if (g_started || !s.api) return;
        g_start = s;
        g_started = true;
        g_hooks_atomic.store(kiln::hooks_v2(s.api), std::memory_order_release);

        HookCode code(s);
        const bool feat_ok = s.api->feature && s.api->feature(ks(kFeature));
        const bool qual_ok = s.api->feature && s.api->feature(ks(kQualified));
        const bool syms_ok = code.symbol("caps/VfxInitResources", &g_init_rva) &&
                             code.symbol("vfx/GpuBufferCreate", &g_buf_create_rva) &&
                             code.symbol("vfx/MeshBufferReturn", &g_buf_ret_rva) &&
                             code.symbol("vfx/MeshStoreInit", &g_store_init_rva) &&
                             code.symbol("vfx/MeshStoreReturn", &g_store_ret_rva) &&
                             read_live_offsets(code, &g_live_offsets);
        if (!feat_ok || !syms_ok) {
            g_qualified = false;
            g_off_why = "vfx.mesh_room signatures did not resolve on this build";
        } else if (!qual_ok) {
            g_qualified = false;
            g_off_why = "vfx.mesh_room is not qualified on this game build yet";
        } else {
            g_qualified = true;
            g_state_offset_atomic.store(static_cast<uintptr_t>(g_live_offsets.init_state), std::memory_order_relaxed);
            g_foreign = pair_foreign(code);
            if (g_foreign) {
                g_off_why = "VFX mesh byte operands were already modified by another loader";
            }
        }

        // Optional VRAM policy offsets (same sigdb feature as texture_pool_hook.cpp).
        if (s.api->feature && s.api->feature(ks(kTexMemFeature))) {
            int64_t dp = 0, dm = 0;
            if (code.constant("vfx/device.properties", &dp) && code.constant("vfx/device_properties.memory", &dm) &&
                dp > 0 && dm > 0) {
                g_dev_props_off = dp;
                g_dev_mem_off = dm;
            }
        }
    }
    watch_resources();
}

bool watch_resources() {
    const KilnApi* api = nullptr;
    {
        std::lock_guard lock(g_mu);
        if (!g_started || g_told_ready) return g_told_ready;
        api = g_start.api;
    }
    const auto* assets = get_service<KilnAssetsApi>(
        api, KILN_ASSETS_SERVICE, 1, offsetof(KilnAssetsApi, when_resources_ready) + sizeof(void*));
    if (!assets || !assets->when_resources_ready || assets->when_resources_ready(&on_resources_ready, nullptr) != KILN_OK) {
        return false;
    }
    std::lock_guard lock(g_mu);
    return g_told_ready = true;
}

RoomAnswer request_room(const RoomRequest& req) {
    watch_resources();
    RoomAnswer ans{};
    ans.capacity = kStockMeshBytes;

    const KilnApi* api = nullptr;
    KilnOwner owner = 0;
    uint32_t gen = 0;
    uint64_t max_override = 0;
    uint64_t dev_vram = 0;
    bool qualified = false;
    bool foreign = false;
    std::string off_why;
    const bool records_over =
        req.mod_new_meshes != 0 &&
        (req.game_meshes >= kStockUsableMeshRecords || req.mod_new_meshes > kStockUsableMeshRecords - req.game_meshes);
    bool was_written = false;
    {
        std::lock_guard lock(g_mu);
        if (!g_started) {
            ans.why = "mesh_room has not started";
            return ans;
        }
        api = g_start.api;
        owner = g_start.owner;
        gen = g_generation;
        max_override = g_start.max_override_bytes;
        dev_vram = g_device_vram;
        was_written = g_written;
        if (g_written && g_resources.load(std::memory_order_acquire)) {
            ans.capacity = g_committed_capacity;
            ans.why = "mesh construction has ended for this start";
            return ans;
        }
        // Re-check live code bytes before planning in case another loader patched between start() and on_ready().
        if (g_qualified && !g_written) {
            HookCode code(g_start);
            if (pair_foreign(code)) {
                g_foreign = true;
                g_off_why = "VFX mesh byte operands were already modified by another loader";
            }
        }
        qualified = g_qualified;
        foreign = g_foreign;
        off_why = g_off_why;
        if (!records_over) {
            g_game_bytes = req.game_bytes;
            g_game_meshes = req.game_meshes;
            g_archive_known = req.archive_known;

            // If already written in this boot and new demand fits the already-staged capacity, reuse it without repatching.
            if (g_written) {
                uint64_t occ = 0, dem = 0;
                if (req.archive_known && kiln::limits_util::checked_add(req.game_bytes, req.mod_added_bytes, &occ) &&
                    kiln::limits_util::checked_add(occ, kMeshReserveBytes, &dem) && dem <= g_target_bytes) {
                    g_committed_mod_bytes = req.mod_added_bytes;
                    g_mod_new_meshes = req.mod_new_meshes;
                    g_staged_contribs = req.contributors;
                    ans.ok = true;
                    ans.expanded = g_target_bytes > kStockMeshBytes;
                    ans.capacity = g_target_bytes;
                    return ans;
                }
            }
        }
    }

    const KilnLimitsInternalApi* lim = limits_api(api);

    // Until state zero verifies the buffer, the listing must remain safe at stock.
    // This also covers mixed raw and cooked packs, refused growth and excess records.
    if (!was_written && (req.mod_added_bytes || req.mod_new_meshes))
        push_assets_mesh_limit(api, owner, kStockMeshBytes, req.game_bytes, kMeshReserveBytes, gen, true);
    if (records_over) {
        const uint32_t room_records =
            req.game_meshes < kStockUsableMeshRecords ? kStockUsableMeshRecords - req.game_meshes : 0;
        ans.why = "the effect mesh record table is full (meshes: needs " + std::to_string(req.mod_new_meshes) + ", " +
                  std::to_string(room_records) + " left of " + std::to_string(kStockUsableMeshRecords) + " usable)";
        if (!was_written)
            observe_records(lim, owner, gen, req.game_meshes, 0,
                            req.archive_known && req.game_meshes <= kStockUsableMeshRecords);
        return ans;
    }

    PlanInput pi{};
    pi.stock_bytes = kStockMeshBytes;
    pi.game_bytes = req.game_bytes;
    pi.mod_added_bytes = req.mod_added_bytes;
    pi.reserve_bytes = kMeshReserveBytes;
    pi.device_vram_bytes = dev_vram;
    pi.max_override_bytes = max_override;
    pi.archive_known = req.archive_known;
    pi.qualified = qualified;
    pi.foreign = foreign;
    const PlanResult plan = compute_plan(pi);
    // Clean or fitting stock: zero patches, zero hooks!
    if (plan.status == PlanStatus::Stock) {
        {
            std::lock_guard lock(g_mu);
            g_committed_mod_bytes = req.mod_added_bytes;
            g_mod_new_meshes = req.mod_new_meshes;
        }
        if (lim) {
            observe_records(lim, owner, gen, req.game_meshes, req.mod_new_meshes, req.archive_known);
            observe_bytes(lim, owner, gen, kStockMeshBytes, req.game_bytes, req.mod_added_bytes,
                          req.archive_known ? KILN_CAPACITY_VALID : KILN_CAPACITY_UNKNOWN_EXTERNAL,
                          req.archive_known ? KILN_LIMIT_OBSERVE_NONE : KILN_LIMIT_OBSERVE_EXTERNAL_UNKNOWN,
                          KILN_LIMIT_REFUSAL_NONE, "boot", std::string(), req.contributors);
        }
        ans.ok = true;
        ans.expanded = false;
        ans.capacity = kStockMeshBytes;
        return ans;
    }

    // Cannot expand (unknown archive, foreign bytes, unqualified build, exceeds max, overflow): report and keep stock.
    if (plan.status != PlanStatus::Expand) {
        uint32_t refusal = KILN_LIMIT_REFUSAL_UNQUALIFIED;
        uint32_t obs_flags = KILN_LIMIT_OBSERVE_REFUSAL;
        uint32_t readiness = KILN_CAPACITY_VALID;
        switch (plan.status) {
            case PlanStatus::UnknownArchive:
                refusal = KILN_LIMIT_REFUSAL_EXTERNAL_UNKNOWN;
                obs_flags |= KILN_LIMIT_OBSERVE_EXTERNAL_UNKNOWN;
                readiness = KILN_CAPACITY_UNKNOWN_EXTERNAL;
                ans.why = "game archive mesh baseline is unknown; refusing mesh memory extension";
                break;
            case PlanStatus::Foreign:
                refusal = KILN_LIMIT_REFUSAL_UNQUALIFIED;
                ans.why = off_why.empty() ? "foreign mesh byte operands detected" : off_why;
                break;
            case PlanStatus::Unqualified:
                refusal = KILN_LIMIT_REFUSAL_UNQUALIFIED;
                ans.why = off_why.empty() ? "build is not qualified for vfx.mesh_room" : off_why;
                break;
            case PlanStatus::Overflow:
                refusal = KILN_LIMIT_REFUSAL_OVERFLOW;
                ans.why = "VFX mesh byte demand overflowed 64-bit arithmetic";
                break;
            case PlanStatus::ExceedsMax:
            default:
                refusal = KILN_LIMIT_REFUSAL_EXCEEDS_MAX;
                ans.why = "VFX mesh byte demand " + std::to_string(plan.demand) + " exceeds maximum " +
                          std::to_string(plan.eff_max);
                break;
        }
        if (lim) {
            observe_records(lim, owner, gen, req.game_meshes, req.mod_new_meshes, req.archive_known);
            observe_bytes(lim, owner, gen, kStockMeshBytes, req.game_bytes, req.mod_added_bytes, readiness, obs_flags,
                          refusal, "boot", ans.why, req.contributors);
        }
        return ans;
    }

    // Late request after resources started: cannot repatch constructor; keep stock (next start can grow).
    if (g_resources.load(std::memory_order_acquire)) {
        ans.why = "game resources already started; mesh memory stays at stock until next start";
        return ans;
    }

    // Coordinate with kiln.internal.limits v1: if missing or refusing, stock stays and old refusal applies (IMPL-1.md).
    if (!lim || !lim->prepare || !lim->commit || !lim->cancel || !lim->observe) {
        ans.why = "kiln.internal.limits service unavailable; mesh memory stays at stock";
        KV_W("vfx: %s", ans.why.c_str());
        return ans;
    }

    // If an earlier boot stage already patched a smaller target and a later mod needs more before construction,
    // undo the previous staged patch and ticket first so we apply ONE clean pair over stock bytes.
    uint64_t restage_ticket = 0;
    {
        std::lock_guard lock(g_mu);
        if (g_written) {
            HookCode code(g_start);
            if (!restore_pair(code, g_target_bytes, g_handles)) {
                ans.why = "could not re-stage mesh byte pair cleanly";
                return ans;
            }
            g_written = false;
            g_target_bytes = kStockMeshBytes;
            restage_ticket = std::exchange(g_ticket, 0);
        }
    }
    if (restage_ticket) {
        lim->cancel(owner, restage_ticket, KILN_LIMIT_REFUSAL_NONE, ks("re-staging larger mesh byte target"));
    }
    observe_records(lim, owner, gen, req.game_meshes, 0, req.archive_known);

    std::vector<KilnLimitContribution> contribs;
    contribs.reserve(req.contributors.size());
    for (const Contributor& c : req.contributors) {
        KilnLimitContribution kc{};
        kc.contributor = ks(c.mod);
        kc.quantity = c.bytes;
        kc.flags = KILN_LIMIT_CONTRIB_CANDIDATE;
        contribs.push_back(kc);
    }
    KilnLimitDependency dep{};
    dep.key = ks(kRecordsKey);
    dep.scope = scope_for(gen);
    dep.needed_additional = req.mod_new_meshes;

    KilnLimitPrepareRequest preq{};
    preq.size = sizeof preq;
    preq.flags = KILN_LIMIT_PREPARE_BYTE_HEAP;
    preq.owner = owner;
    preq.key = ks(kBytesKey);
    preq.scope = scope_for(gen);
    preq.stock_capacity = kStockMeshBytes;
    preq.current_capacity = kStockMeshBytes;
    preq.floor_capacity = kStockMeshBytes;
    preq.max_capacity = plan.eff_max;
    preq.game_used = req.game_bytes;
    preq.kiln_used = 0;
    preq.reserved = kMeshReserveBytes;
    preq.requested_add = req.mod_added_bytes;
    preq.contributions = contribs.empty() ? nullptr : contribs.data();
    preq.contribution_count = contribs.size();
    preq.dependencies = &dep;
    preq.dependency_count = 1;
    preq.phase = ks("boot");

    KilnLimitPrepareReply prep{};
    prep.size = sizeof prep;
    const KilnResult prc = lim->prepare(&preq, &prep);
    if (prc != KILN_OK || !prep.admitted || !prep.ticket || prep.proposed_capacity < plan.demand ||
        prep.proposed_capacity > kMaxMeshBytes || (prep.proposed_capacity % kMeshQuantumBytes) != 0) {
        if (prep.ticket) lim->cancel(owner, prep.ticket, KILN_LIMIT_REFUSAL_BACKING_FAILED, ks("invalid mesh grant"));
        ans.why = prep.reason[0] ? std::string(prep.reason) : "kiln.internal.limits refused vfx.mesh.bytes extension";
        KV_W("vfx: mesh memory extension refused: %s", ans.why.c_str());
        return ans;
    }

    const uint32_t target = static_cast<uint32_t>(prep.proposed_capacity);

    std::string guard_why;
    PatchOutcome po{};
    {
        std::lock_guard lock(g_mu);
        if (g_resources.load(std::memory_order_acquire)) {
            po = {PatchStatus::Late, "resources already started"};
        } else if (!install_guards_locked(&guard_why)) {
            po = {PatchStatus::WriteFailed, guard_why.c_str()};
        } else {
            HookCode code(g_start);
            po = apply_pair(code, target, g_resources.load(std::memory_order_acquire), g_handles);
            if (po.status == PatchStatus::Installed) {
                g_written = true;
                g_target_bytes = target;
                g_committed_mod_bytes = req.mod_added_bytes;
                g_mod_new_meshes = req.mod_new_meshes;
                g_ticket = prep.ticket;
                g_staged_contribs = req.contributors;
            }
        }
    }

    if (po.status != PatchStatus::Installed) {
        const std::string reason = !guard_why.empty()
                                       ? guard_why
                                       : std::string("paired mesh byte patch failed at ") + (po.what ? po.what : "site");
        lim->cancel(owner, prep.ticket, KILN_LIMIT_REFUSAL_BACKING_FAILED, ks(reason));
        KV_W("vfx: %s; mesh memory stays at stock %u B", reason.c_str(), kStockMeshBytes);
        ans.why = reason;
        return ans;
    }

    KV_I("vfx: staged mesh memory %u B (%u B stock) for %llu B game + %llu B mods + %llu B reserve",
         target, kStockMeshBytes, static_cast<unsigned long long>(req.game_bytes),
         static_cast<unsigned long long>(req.mod_added_bytes), static_cast<unsigned long long>(kMeshReserveBytes));
    ans.ok = true;
    ans.expanded = true;
    ans.capacity = target;
    return ans;
}

void note_committed_mods(uint64_t game_bytes, uint64_t mod_added_bytes, bool archive_known) {
    std::lock_guard lock(g_mu);
    g_game_bytes = game_bytes;
    g_committed_mod_bytes = mod_added_bytes;
    g_archive_known = archive_known;
}

ActiveState active_state() {
    std::lock_guard lock(g_mu);
    ActiveState st{};
    st.committed_capacity = g_committed_capacity;
    st.game_bytes = g_game_bytes;
    st.committed_mod_bytes = g_committed_mod_bytes;
    uint64_t max_b = device_max_bytes(g_device_vram);
    if (g_start.max_override_bytes > 0) {
        max_b = std::min<uint64_t>(max_b, kiln::limits_util::checked_align_down(g_start.max_override_bytes, kMeshQuantumBytes));
    }
    st.max_next_start_bytes = max_b;
    st.archive_known = g_archive_known;
    st.next_start_growable = g_started && g_qualified && !g_foreign && g_archive_known;
    st.renderer_verified = g_renderer_verified;
    st.renderer_generation = g_generation;
    return st;
}

void forget() {
    const KilnApi* api = nullptr;
    KilnOwner owner = 0;
    uint64_t ticket = 0;
    uint32_t gen = 0;
    {
        std::lock_guard lock(g_mu);
        if (!g_started) return;
        api = g_start.api;
        owner = g_start.owner;
        ticket = std::exchange(g_ticket, 0);
        gen = g_generation;
        if (g_written && !g_resources.load(std::memory_order_acquire)) {
            HookCode code(g_start);
            if (restore_pair(code, g_target_bytes, g_handles)) {
                g_written = false;
                g_target_bytes = kStockMeshBytes;
                g_committed_capacity = kStockMeshBytes;
            }
        }
        g_committed_mod_bytes = 0;
        g_mod_new_meshes = 0;
        g_staged_contribs.clear();
    }
    if (const auto* lim = limits_api(api); lim && ticket && lim->cancel) {
        lim->cancel(owner, ticket, KILN_LIMIT_REFUSAL_NONE, ks("boot build discarded"));
    }
    push_assets_mesh_limit(api, owner, kStockMeshBytes, 0, kMeshReserveBytes, gen, false);
}

#ifdef KILN_VFX_MESH_ROOM_TEST
void reset_for_test() {
    std::lock_guard lock(g_mu);
    g_start = {};
    g_started = g_told_ready = g_qualified = g_foreign = g_hooks_installed = g_written = false;
    g_off_why.clear();
    g_init_rva = g_buf_create_rva = g_buf_ret_rva = g_store_init_rva = g_store_ret_rva = 0;
    g_live_offsets = {};
    g_dev_props_off = g_dev_mem_off = 0;
    g_handles = {};
    g_buf_hook = {};
    g_store_hook = {};
    g_init_hook = {};
    g_resources.store(false);
    g_seen_sys.store(0);
    g_hooks_atomic.store(nullptr);
    g_state_offset_atomic.store(0);
    g_target_bytes = kStockMeshBytes;
    g_committed_capacity = kStockMeshBytes;
    g_game_bytes = g_committed_mod_bytes = 0;
    g_game_meshes = g_mod_new_meshes = 0;
    g_archive_known = false;
    g_ticket = 0;
    g_generation = g_renderer_count = 0;
    g_renderer_verified = false;
    g_device_vram = 0;
    g_gpu_made_bytes = 0;
    g_gpu_buffer = 0;
    g_gpu_backing_failed = false;
    g_gpu_failed_target = 0;
    g_gpu_made_thread = {};
    g_staged_contribs.clear();
}
#endif

}  // namespace kvx::mesh_room
