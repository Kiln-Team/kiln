// SPDX-License-Identifier: MIT
// gate: binder vfx (runtime sizing and backing verification for VFX sounds, curves, and curve GPU bytes; effect_room.h + kiln.internal.limits)
// gate: raw-function hooks on vfx/GpuBufferCreate (CurveBufferReturn only), vfx/OffsetAllocatorInit (CurveAllocatorReturn only),
// and mid hook on caps/VfxInitResources (state 0 only), installed only when sound or curve limits are raised past stock
#include "effect_room_runtime.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <mutex>
#include <set>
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

namespace kvx::effect_room {
namespace {

constexpr char kSoundFeature[] = "vfx.sound_room";
constexpr char kSoundQualified[] = "qualified/vfx.sound_room";
constexpr char kCurveFeature[] = "vfx.curve_room";
constexpr char kCurveQualified[] = "qualified/vfx.curve_room";
constexpr char kTexMemFeature[] = "vfx.texture_memory";

constexpr char kSoundsKey[] = "vfx.sounds";
constexpr char kCurvesKey[] = "vfx.curves";
constexpr char kCurveBytesKey[] = "vfx.curve.bytes";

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
    bool symbol(const char* name, uintptr_t* out) override {
        return api_ && api_->symbol && api_->symbol(ks(name), out) == KILN_OK && *out;
    }
    bool constant(const char* name, int64_t* out) override {
        return api_ && api_->constant && api_->constant(ks(name), out) == KILN_OK;
    }
    bool read_bytes(uintptr_t at, void* out, size_t n) override {
        return hooks_ && hooks_->read(at, out, n) == KILN_OK;
    }
    bool write_memory(uintptr_t at, const void* bytes, size_t n) override {
        return hooks_ && hooks_->write(at, bytes, n) == KILN_OK;
    }
    bool apply_patch(uintptr_t at, const void* bytes, size_t n, KilnHandle* out) override {
        if (own_) return own_->patch_code(owner_, at, bytes, n, out) == KILN_OK;
        return hooks_ && hooks_->patch(owner_, at, bytes, n, out) == KILN_OK;
    }
    bool revert_patch(KilnHandle h) override {
        if (own_) return own_->unpatch_code(h) == KILN_OK;
        return hooks_ && hooks_->unpatch(h) == KILN_OK;
    }
    bool fallback_restore(uintptr_t at, const void* bytes, size_t n) override {
        return hooks_ && hooks_->write(at, bytes, n) == KILN_OK;
    }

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

bool g_sound_qualified = false;
bool g_sound_foreign = false;
std::string g_sound_off_why;
bool g_sound_written = false;

bool g_curve_qualified = false;
bool g_curve_foreign = false;
std::string g_curve_off_why;
bool g_curve_written = false;

bool g_curve_hooks_installed = false;
bool g_init_hook_installed = false;

uintptr_t g_init_rva = 0;
uintptr_t g_buf_create_rva = 0, g_curve_buf_ret_rva = 0;
uintptr_t g_alloc_init_rva = 0, g_curve_alloc_ret_rva = 0;
SoundLiveOffsets g_sound_live_offsets{};
CurveLiveOffsets g_curve_live_offsets{};
int64_t g_dev_props_off = 0, g_dev_mem_off = 0;

SoundHandles g_sound_handles{};
CurveHandles g_curve_handles{};
kiln::RawHook g_buf_hook;
kiln::RawHook g_alloc_hook;
kiln::MidHook2 g_init_hook;

std::atomic<bool> g_resources{false};
std::atomic<uintptr_t> g_seen_sys{0};
std::atomic<const KilnHooksApi*> g_hooks_atomic{nullptr};
std::atomic<uintptr_t> g_state_offset_atomic{0};
std::atomic<uintptr_t> g_curve_alloc_off_atomic{0};
std::atomic<uintptr_t> g_curve_buf_ret_atomic{0};
std::atomic<uintptr_t> g_curve_alloc_ret_atomic{0};

// Sound staged & committed state
uint32_t g_target_sounds = kStockSounds;
uint32_t g_committed_sounds = kStockSounds;
uint32_t g_game_sounds = 0;
uint32_t g_committed_mod_sounds = 0;
bool g_sounds_archive_known = false;
uint64_t g_sound_ticket = 0;
std::vector<Contributor> g_staged_sound_contribs;

// Curve & curve-bytes staged & committed state
uint32_t g_target_curves = kStockCurves;
uint32_t g_committed_curves = kStockCurves;
uint32_t g_game_curves = 0;
uint32_t g_committed_mod_curves = 0;
bool g_curves_archive_known = false;
uint64_t g_curves_ticket = 0;
std::vector<Contributor> g_staged_curve_contribs;

uint32_t g_target_curve_bytes = kStockCurveBytes;
uint32_t g_committed_curve_bytes = kStockCurveBytes;
uint64_t g_game_curve_bytes = 0;
uint64_t g_committed_mod_curve_bytes = 0;
uint32_t g_committed_max_curve_slack = 0;
bool g_curve_bytes_archive_known = false;
uint64_t g_curve_bytes_ticket = 0;
std::vector<Contributor> g_staged_curve_byte_contribs;

// Renderer generation & device VRAM
uint32_t g_generation = 0;
uint32_t g_renderer_count = 0;
bool g_renderer_verified = false;
uint64_t g_device_vram = 0;

// Per-construction handoff between GpuBufferCreate(CurveBufferReturn) and OffsetAllocatorInit(CurveAllocatorReturn).
uint32_t g_gpu_made_bytes = 0;
uintptr_t g_gpu_buffer = 0;
bool g_gpu_backing_failed = false;
uint64_t g_gpu_failed_target = 0;
bool g_alloc_backing_failed = false;
uint32_t g_curve_records_inited = kStockCurves;
std::thread::id g_gpu_made_thread{};

KilnLimitScope scope_for(uint32_t generation) {
    return KilnLimitScope{KILN_LIMIT_SCOPE_INSTANCE, KILN_CAPACITY_NO_WORLD_KIND, generation, 0u};
}

const KilnLimitsInternalApi* limits_api(const KilnApi* api) {
    return get_service<KilnLimitsInternalApi>(api, KILN_LIMITS_INTERNAL_SERVICE, KILN_LIMITS_INTERNAL_VERSION,
                                              sizeof(KilnLimitsInternalApi));
}

bool key_is_active_writer(const KilnLimitsInternalApi* lim, const char* key, bool* key_exists) {
    if (key_exists) *key_exists = false;
    if (!lim || !lim->lookup) return false;
    KilnLimitDescriptor desc{};
    desc.size = sizeof desc;
    if (lim->lookup(ks(key), &desc) != KILN_OK) return false;
    if (key_exists) *key_exists = true;
    return (desc.flags & KILN_LIMIT_DESC_ACTIVE_WRITER) != 0;
}

void push_assets_curve_limit(const KilnApi* api, KilnOwner owner, uint32_t live_curves, uint64_t live_bytes,
                             uint32_t game_curves, uint64_t game_bytes, uint32_t generation, bool active) {
    const auto* ia = get_service<KilnAssetsInternalApi>(
        api, KILN_ASSETS_INTERNAL_SERVICE, KILN_ASSETS_INTERNAL_VERSION,
        offsetof(KilnAssetsInternalApi, vfx_set_curve_limit) + sizeof(void*));
    if (ia && ia->vfx_set_curve_limit) {
        ia->vfx_set_curve_limit(owner, live_curves, live_bytes, game_curves, game_bytes, generation, active ? 1u : 0u);
    }
}

void push_assets_sound_limit(const KilnApi* api, KilnOwner owner, uint32_t live_sounds, uint32_t game_sounds,
                             uint32_t generation, bool active) {
    const auto* ia = get_service<KilnAssetsInternalApi>(
        api, KILN_ASSETS_INTERNAL_SERVICE, KILN_ASSETS_INTERNAL_VERSION,
        offsetof(KilnAssetsInternalApi, vfx_set_sound_limit) + sizeof(void*));
    if (ia && ia->vfx_set_sound_limit) {
        ia->vfx_set_sound_limit(owner, live_sounds, game_sounds, generation, active ? 1u : 0u);
    }
}

void observe_limit(const KilnLimitsInternalApi* lim, KilnOwner owner, const char* key, uint32_t gen,
                   uint64_t stock_cap, uint64_t effective_cap, uint64_t game_used, uint64_t kiln_used,
                   uint64_t reserved, uint32_t readiness, uint32_t flags, uint32_t refusal_code, const char* phase,
                   const std::string& reason, const std::vector<Contributor>& contribs) {
    if (!lim || !lim->observe) return;
    std::vector<KilnLimitContribution> list;
    list.reserve(contribs.size());
    for (const Contributor& c : contribs) {
        KilnLimitContribution kc{};
        kc.contributor = ks(c.mod);
        kc.quantity = c.quantity;
        kc.flags = KILN_LIMIT_CONTRIB_MOD;
        list.push_back(kc);
    }
    KilnLimitObserve obs{};
    obs.size = sizeof obs;
    obs.flags = flags;
    obs.owner = owner;
    obs.key = ks(key);
    obs.scope = scope_for(gen);
    obs.readiness = readiness;
    obs.refusal_code = refusal_code;
    obs.stock_capacity = stock_cap;
    obs.effective_capacity = effective_cap;
    obs.game_used = game_used;
    obs.kiln_used = kiln_used;
    obs.reserved = reserved;
    obs.contributions = list.empty() ? nullptr : list.data();
    obs.contribution_count = list.size();
    obs.phase = ks(phase);
    obs.reason = ks(reason);
    lim->observe(&obs, nullptr);
}

void* on_curve_gpu_buffer_create(void* device, void* desc) {
    if (g_buf_hook.caller() != g_curve_buf_ret_atomic.load(std::memory_order_acquire)) {
        return g_buf_hook.call<void*>(device, desc);
    }
    const KilnHooksApi* hooks = g_hooks_atomic.load(std::memory_order_acquire);
    uint64_t req_size = 0;
    const bool read_ok =
        hooks && desc && hooks->read(reinterpret_cast<uintptr_t>(desc), &req_size, sizeof req_size) == KILN_OK;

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
    uint64_t policy_max = device_max_curve_bytes(vram);
    {
        std::lock_guard lock(g_mu);
        // Construction, not the address, identifies the next renderer (handles same-address reuse).
        g_seen_sys.store(0, std::memory_order_release);
        g_renderer_verified = false;
        g_committed_curves = kStockCurves;
        g_committed_curve_bytes = kStockCurveBytes;
        g_device_vram = vram;
        uint64_t total_b = 0, need_b = 0;
        fits_stock = g_curve_bytes_archive_known &&
                     kiln::limits_util::checked_add(g_game_curve_bytes, g_committed_mod_curve_bytes, &total_b) &&
                     oa_min_buffer_bytes(total_b, g_committed_max_curve_slack, &need_b) && need_b <= kStockCurveBytes;
        if (g_start.max_curve_bytes_override > 0) {
            policy_max = std::min<uint64_t>(
                policy_max,
                kiln::limits_util::checked_align_down(g_start.max_curve_bytes_override, kCurveBytesQuantum));
        }
        g_gpu_made_bytes = 0;
        g_gpu_buffer = 0;
        g_gpu_backing_failed = false;
        g_gpu_failed_target = 0;
        g_alloc_backing_failed = false;
        g_curve_records_inited = kStockCurves;
    }

    const auto set_desc_size = [&](uint64_t bytes) { std::memcpy(desc, &bytes, sizeof bytes); };

    if (read_ok && req_size > kStockCurveBytes && (fits_stock || req_size > policy_max)) {
        exceeded_policy = !fits_stock;
        set_desc_size(kStockCurveBytes);
    }

    void* buf = g_buf_hook.call<void*>(device, desc);
    uint32_t made = 0;
    bool failed = exceeded_policy;

    if (read_ok && req_size > kStockCurveBytes) {
        if (fits_stock || exceeded_policy) {
            set_desc_size(req_size);
            made = buf ? kStockCurveBytes : 0;
        } else if (buf) {
            made = static_cast<uint32_t>(std::min<uint64_t>(req_size, kMaxCurveBytes));
            failed = false;
        } else {
            // Graphics device refused the enlarged curve buffer: retry stock 8,192 B once.
            set_desc_size(kStockCurveBytes);
            buf = g_buf_hook.call<void*>(device, desc);
            set_desc_size(req_size);
            made = buf ? kStockCurveBytes : 0;
            failed = true;
        }
    } else if (read_ok && buf) {
        made = static_cast<uint32_t>(std::min<uint64_t>(req_size, kMaxCurveBytes));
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

void on_curve_alloc_init(void* self, void* host, uint32_t size, uint32_t blocks) {
    if (g_alloc_hook.caller() != g_curve_alloc_ret_atomic.load(std::memory_order_acquire)) {
        g_alloc_hook.call<void>(self, host, size, blocks);
        return;
    }

    RuntimeStart start_copy{};
    CurveLiveOffsets off{};
    bool clamp_size_to_stock = false;
    bool clamp_blocks_to_stock = false;
    uint32_t inited_records = kStockCurves;
    bool init_failed = false;

    {
        std::lock_guard lock(g_mu);
        start_copy = g_start;
        off = g_curve_live_offsets;
        if (size > kStockCurveBytes) {
            const bool same_thread = g_gpu_made_thread == std::this_thread::get_id();
            const bool backed = same_thread && !g_gpu_backing_failed && g_gpu_buffer != 0 && g_gpu_made_bytes == size;
            if (!backed) clamp_size_to_stock = true;
        }
    }

    // VfxCreateSystem's unrolled initializer only initializes curve records 0..15.
    // Initialize records 16..N-1 and zero all pending bitset words (including partial last word) right here.
    const uintptr_t alloc_off = g_curve_alloc_off_atomic.load(std::memory_order_acquire);
    const uintptr_t self_addr = reinterpret_cast<uintptr_t>(self);
    HookCode code(start_copy);
    if (blocks > kStockCurves) {
        if (!self_addr || !alloc_off || self_addr <= alloc_off) {
            init_failed = true;
            clamp_blocks_to_stock = true;
        } else {
            const uintptr_t sys = self_addr - alloc_off;
            uintptr_t rec_ptr = 0, pend_ptr = 0;
            uint64_t rec_cap = 0, pend_bits = 0;
            const bool read_ok =
                code.read_bytes(sys + static_cast<uintptr_t>(off.curve_records), &rec_ptr, sizeof rec_ptr) &&
                code.read_bytes(sys + static_cast<uintptr_t>(off.curve_count), &rec_cap, sizeof rec_cap) &&
                code.read_bytes(sys + static_cast<uintptr_t>(off.curve_pending), &pend_ptr, sizeof pend_ptr) &&
                code.read_bytes(sys + static_cast<uintptr_t>(off.curve_pending_bits), &pend_bits, sizeof pend_bits);
            if (!read_ok || !rec_ptr || rec_cap < blocks || !pend_ptr || pend_bits < blocks ||
                rec_cap > kMaxCurves || pend_bits > kMaxCurves ||
                !init_extra_curve_records(code, rec_ptr, static_cast<uint32_t>(rec_cap)) ||
                !zero_pending_bitset(code, pend_ptr, static_cast<uint32_t>(pend_bits))) {
                init_failed = true;
                clamp_blocks_to_stock = true;
            } else {
                inited_records = static_cast<uint32_t>(rec_cap);
            }
        }
    }

    const uint32_t eff_size = clamp_size_to_stock ? kStockCurveBytes : size;
    const uint32_t eff_blocks = clamp_blocks_to_stock ? kStockCurves : blocks;
    g_alloc_hook.call<void>(self, host, eff_size, eff_blocks);

    // Independently verify OffsetAllocator's live backing arrays after init returns.
    bool alloc_failed = init_failed;
    if (!alloc_failed && self_addr) {
        uint32_t live_size = 0, live_max_nodes = 0;
        uintptr_t nodes_ptr = 0, used_ptr = 0, free_ptr = 0;
        uint64_t nodes_cnt = 0, used_cnt = 0, free_cnt = 0;
        const bool ok =
            code.read_bytes(self_addr + kOaSizeOff, &live_size, sizeof live_size) &&
            code.read_bytes(self_addr + kOaMaxNodesOff, &live_max_nodes, sizeof live_max_nodes) &&
            code.read_bytes(self_addr + kOaNodesPtrOff, &nodes_ptr, sizeof nodes_ptr) &&
            code.read_bytes(self_addr + kOaNodesCountOff, &nodes_cnt, sizeof nodes_cnt) &&
            code.read_bytes(self_addr + kOaUsedBitsPtrOff, &used_ptr, sizeof used_ptr) &&
            code.read_bytes(self_addr + kOaUsedBitsCountOff, &used_cnt, sizeof used_cnt) &&
            code.read_bytes(self_addr + kOaFreeNodesPtrOff, &free_ptr, sizeof free_ptr) &&
            code.read_bytes(self_addr + kOaFreeNodesCountOff, &free_cnt, sizeof free_cnt);
        const uint32_t want_nodes = eff_blocks + 2u;
        if (!ok || live_size < eff_size || live_max_nodes < want_nodes || !nodes_ptr || !used_ptr || !free_ptr ||
            nodes_cnt < want_nodes || used_cnt < want_nodes || free_cnt < want_nodes) {
            alloc_failed = true;
        }
    }

    {
        std::lock_guard lock(g_mu);
        g_curve_records_inited = alloc_failed ? kStockCurves : inited_records;
        g_alloc_backing_failed = alloc_failed;
    }
}

void verify_renderer(uintptr_t sys) {
    RuntimeStart start_copy{};
    bool check_sounds = false, check_curves = false;
    uint32_t live_sounds = kStockSounds, target_sounds = kStockSounds;
    uint32_t game_sounds = 0, mod_sounds = 0;
    bool sounds_known = false, need_sound_retract = false;
    std::string sound_retract_why;
    std::vector<Contributor> sound_contribs;
    uint64_t prev_sound_ticket = 0;

    uint32_t live_curves = kStockCurves, target_curves = kStockCurves;
    uint32_t live_curve_bytes = kStockCurveBytes, target_curve_bytes = kStockCurveBytes;
    uint32_t game_curves = 0, mod_curves = 0, max_slack = 0;
    uint64_t game_curve_bytes = 0, mod_curve_bytes = 0;
    bool curves_known = false, curve_bytes_known = false, need_curve_retract = false;
    std::string curve_retract_why;
    std::vector<Contributor> curve_contribs, curve_byte_contribs;
    uint64_t prev_curves_ticket = 0, prev_bytes_ticket = 0;

    bool second_renderer = false;
    uint32_t gen = 0, prev_gen = 0;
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

        check_sounds = g_sound_written;
        check_curves = g_curve_written;

        target_sounds = g_target_sounds;
        game_sounds = g_game_sounds;
        mod_sounds = g_committed_mod_sounds;
        sounds_known = g_sounds_archive_known;
        sound_contribs = g_staged_sound_contribs;
        prev_sound_ticket = std::exchange(g_sound_ticket, 0);

        target_curves = g_target_curves;
        target_curve_bytes = g_target_curve_bytes;
        game_curves = g_game_curves;
        mod_curves = g_committed_mod_curves;
        game_curve_bytes = g_game_curve_bytes;
        mod_curve_bytes = g_committed_mod_curve_bytes;
        max_slack = g_committed_max_curve_slack;
        curves_known = g_curves_archive_known;
        curve_bytes_known = g_curve_bytes_archive_known;
        curve_contribs = g_staged_curve_contribs;
        curve_byte_contribs = g_staged_curve_byte_contribs;
        prev_curves_ticket = std::exchange(g_curves_ticket, 0);
        prev_bytes_ticket = std::exchange(g_curve_bytes_ticket, 0);

        if (check_sounds) {
            const LiveSoundSystem ls = read_live_sounds(code, sys, g_sound_live_offsets);
            live_sounds = verified_live_sounds(ls);
            uint64_t need_s = 0;
            const bool calc_ok = kiln::limits_util::checked_add(uint64_t{game_sounds}, uint64_t{mod_sounds}, &need_s);
            if (!calc_ok || live_sounds < need_s) {
                need_sound_retract = mod_sounds > 0 && (!calc_ok || live_sounds < need_s);
                if (!live_sounds) {
                    sound_retract_why = "the renderer has no verified VFX sound table";
                } else if (second_renderer) {
                    sound_retract_why = "recreated renderer VFX sound table stayed at " + std::to_string(live_sounds) +
                                        " (below staged " + std::to_string(target_sounds) + ")";
                } else {
                    sound_retract_why = "live VFX sound table verified at " + std::to_string(live_sounds) +
                                        " (below staged " + std::to_string(target_sounds) + ")";
                }
            }
            g_committed_sounds = live_sounds;
        }

        if (check_curves) {
            const LiveCurveSystem lc = read_live_curves(code, sys, g_curve_live_offsets);
            const uint32_t gpu_bytes = (lc.gpu_buf && lc.gpu_buf == g_gpu_buffer) ? g_gpu_made_bytes : 0u;
            live_curves = g_alloc_backing_failed ? 0u : verified_live_curves(lc, g_curve_records_inited);
            live_curve_bytes = g_alloc_backing_failed ? 0u : verified_live_curve_bytes(lc, gpu_bytes);

            uint64_t need_c = 0, total_b = 0, need_b = 0;
            const bool c_ok = kiln::limits_util::checked_add(uint64_t{game_curves}, uint64_t{mod_curves}, &need_c);
            const bool b_ok =
                kiln::limits_util::checked_add(game_curve_bytes, mod_curve_bytes, &total_b) &&
                oa_min_buffer_bytes(total_b, max_slack, &need_b);
            if (!c_ok || !b_ok || live_curves < need_c || live_curve_bytes < need_b) {
                need_curve_retract =
                    (mod_curves > 0 || mod_curve_bytes > 0) && (!c_ok || !b_ok || live_curves < need_c || live_curve_bytes < need_b);
                if (g_alloc_backing_failed) {
                    curve_retract_why = "VFX curve OffsetAllocator or extra record initialization failed";
                } else if (!live_curve_bytes || !live_curves) {
                    curve_retract_why = "the renderer has no verified VFX curve buffer and allocator";
                } else if (g_gpu_backing_failed) {
                    curve_retract_why = "graphics device refused " +
                                        std::to_string(g_gpu_failed_target ? g_gpu_failed_target : target_curve_bytes) +
                                        " B curve buffer; fell back to stock " + std::to_string(live_curve_bytes) + " B";
                } else if (second_renderer) {
                    curve_retract_why = "recreated renderer VFX curve backing stayed at " + std::to_string(live_curves) +
                                        " curves, " + std::to_string(live_curve_bytes) + " B (below staged " +
                                        std::to_string(target_curves) + " curves, " +
                                        std::to_string(target_curve_bytes) + " B)";
                } else {
                    curve_retract_why = "live VFX curve backing verified at " + std::to_string(live_curves) +
                                        " curves, " + std::to_string(live_curve_bytes) + " B (below staged " +
                                        std::to_string(target_curves) + " curves, " +
                                        std::to_string(target_curve_bytes) + " B)";
                }
            }
            g_committed_curves = live_curves;
            g_committed_curve_bytes = live_curve_bytes;
        }

        g_renderer_verified = (!check_sounds || live_sounds != 0) &&
                              (!check_curves || (live_curves != 0 && live_curve_bytes != 0));
        // Reset per-construction handoff so any later renderer must prove its own allocations again.
        g_gpu_made_bytes = 0;
        g_gpu_buffer = 0;
        g_gpu_backing_failed = false;
        g_gpu_failed_target = 0;
        g_alloc_backing_failed = false;
        g_curve_records_inited = kStockCurves;
    }

    const char* phase = second_renderer ? "renderer_recreate" : "renderer_init";

    // Report outside g_mu (never hold mutex across cross-DLL service calls or callbacks).
    if (lim) {
        if (second_renderer && lim->end) {
            const KilnLimitScope old_scope = scope_for(prev_gen);
            if (check_sounds) lim->end(start_copy.owner, ks(kSoundsKey), &old_scope);
            if (check_curves) {
                lim->end(start_copy.owner, ks(kCurvesKey), &old_scope);
                lim->end(start_copy.owner, ks(kCurveBytesKey), &old_scope);
            }
        }
        if (check_sounds) {
            if (need_sound_retract) {
                if (prev_sound_ticket && lim->cancel) {
                    lim->cancel(start_copy.owner, prev_sound_ticket, KILN_LIMIT_REFUSAL_BACKING_FAILED,
                                ks(sound_retract_why));
                }
                observe_limit(lim, start_copy.owner, kSoundsKey, gen, kStockSounds, live_sounds, game_sounds, 0, 0,
                              KILN_CAPACITY_UNKNOWN_EXTERNAL,
                              KILN_LIMIT_OBSERVE_REFUSAL | KILN_LIMIT_OBSERVE_EXTERNAL_UNKNOWN,
                              KILN_LIMIT_REFUSAL_BACKING_FAILED, phase, sound_retract_why, sound_contribs);
            } else if (prev_sound_ticket && lim->commit) {
                KilnLimitCommit cm{};
                cm.size = sizeof cm;
                cm.flags = live_sounds > kStockSounds ? KILN_LIMIT_COMMIT_EXPANDED : KILN_LIMIT_COMMIT_NONE;
                cm.owner = start_copy.owner;
                cm.ticket = prev_sound_ticket;
                cm.actual_capacity = live_sounds;
                cm.actual_game_used = game_sounds;
                cm.actual_kiln_used = mod_sounds;
                cm.actual_reserved = KILN_LIMIT_KEEP_PREPARED;
                cm.phase = ks(phase);
                if (lim->commit(&cm, nullptr) != KILN_OK) {
                    sound_retract_why = "VFX sound reservation expired before renderer verification";
                    if (lim->cancel)
                        lim->cancel(start_copy.owner, prev_sound_ticket, KILN_LIMIT_REFUSAL_BACKING_FAILED,
                                    ks(sound_retract_why));
                    need_sound_retract = true;
                    live_sounds = std::min(live_sounds, kStockSounds);
                    std::lock_guard lock(g_mu);
                    g_committed_sounds = live_sounds;
                } else {
                    KV_I("vfx: sound table verified at %u (%u stock): %u game + %u mods", live_sounds, kStockSounds,
                         game_sounds, mod_sounds);
                }
            } else {
                observe_limit(lim, start_copy.owner, kSoundsKey, gen, kStockSounds, live_sounds, game_sounds,
                              mod_sounds, 0, sounds_known ? KILN_CAPACITY_VALID : KILN_CAPACITY_UNKNOWN_EXTERNAL,
                              live_sounds > kStockSounds ? KILN_LIMIT_OBSERVE_EXPANDED : KILN_LIMIT_OBSERVE_NONE,
                              KILN_LIMIT_REFUSAL_NONE, phase, std::string(), sound_contribs);
            }
        }

        if (check_curves) {
            if (!need_curve_retract && prev_bytes_ticket && live_curve_bytes == kStockCurveBytes && lim->cancel) {
                lim->cancel(start_copy.owner, prev_bytes_ticket, KILN_LIMIT_REFUSAL_NONE, ks("bound curves fit at stock"));
                prev_bytes_ticket = 0;
            }
            if (need_curve_retract) {
                if (prev_curves_ticket && lim->cancel) {
                    lim->cancel(start_copy.owner, prev_curves_ticket, KILN_LIMIT_REFUSAL_BACKING_FAILED,
                                ks(curve_retract_why));
                }
                if (prev_bytes_ticket && lim->cancel) {
                    lim->cancel(start_copy.owner, prev_bytes_ticket, KILN_LIMIT_REFUSAL_BACKING_FAILED,
                                ks(curve_retract_why));
                }
                observe_limit(lim, start_copy.owner, kCurvesKey, gen, kStockCurves, live_curves, game_curves, 0, 0,
                              KILN_CAPACITY_UNKNOWN_EXTERNAL,
                              KILN_LIMIT_OBSERVE_REFUSAL | KILN_LIMIT_OBSERVE_EXTERNAL_UNKNOWN,
                              KILN_LIMIT_REFUSAL_BACKING_FAILED, phase, curve_retract_why, curve_contribs);
                observe_limit(lim, start_copy.owner, kCurveBytesKey, gen, kStockCurveBytes, live_curve_bytes,
                              game_curve_bytes, 0, max_slack, KILN_CAPACITY_UNKNOWN_EXTERNAL,
                              KILN_LIMIT_OBSERVE_REFUSAL | KILN_LIMIT_OBSERVE_EXTERNAL_UNKNOWN,
                              KILN_LIMIT_REFUSAL_BACKING_FAILED, phase, curve_retract_why, curve_byte_contribs);
            } else {
                bool commit_failed = false;
                if (prev_curves_ticket && lim->commit) {
                    KilnLimitCommit cm{};
                    cm.size = sizeof cm;
                    cm.flags = live_curves > kStockCurves ? KILN_LIMIT_COMMIT_EXPANDED : KILN_LIMIT_COMMIT_NONE;
                    cm.owner = start_copy.owner;
                    cm.ticket = prev_curves_ticket;
                    cm.actual_capacity = live_curves;
                    cm.actual_game_used = game_curves;
                    cm.actual_kiln_used = mod_curves;
                    cm.actual_reserved = KILN_LIMIT_KEEP_PREPARED;
                    cm.phase = ks(phase);
                    if (lim->commit(&cm, nullptr) != KILN_OK) commit_failed = true;
                } else {
                    observe_limit(lim, start_copy.owner, kCurvesKey, gen, kStockCurves, live_curves, game_curves,
                                  mod_curves, 0, curves_known ? KILN_CAPACITY_VALID : KILN_CAPACITY_UNKNOWN_EXTERNAL,
                                  live_curves > kStockCurves ? KILN_LIMIT_OBSERVE_EXPANDED : KILN_LIMIT_OBSERVE_NONE,
                                  KILN_LIMIT_REFUSAL_NONE, phase, std::string(), curve_contribs);
                }
                if (prev_bytes_ticket && lim->commit) {
                    KilnLimitCommit cm{};
                    cm.size = sizeof cm;
                    cm.flags = live_curve_bytes > kStockCurveBytes ? KILN_LIMIT_COMMIT_EXPANDED : KILN_LIMIT_COMMIT_NONE;
                    cm.owner = start_copy.owner;
                    cm.ticket = prev_bytes_ticket;
                    cm.actual_capacity = live_curve_bytes;
                    cm.actual_game_used = game_curve_bytes;
                    cm.actual_kiln_used = mod_curve_bytes;
                    cm.actual_reserved = KILN_LIMIT_KEEP_PREPARED;
                    cm.phase = ks(phase);
                    if (lim->commit(&cm, nullptr) != KILN_OK) commit_failed = true;
                } else {
                    observe_limit(lim, start_copy.owner, kCurveBytesKey, gen, kStockCurveBytes, live_curve_bytes,
                                  game_curve_bytes, mod_curve_bytes, max_slack,
                                  curve_bytes_known ? KILN_CAPACITY_VALID : KILN_CAPACITY_UNKNOWN_EXTERNAL,
                                  live_curve_bytes > kStockCurveBytes ? KILN_LIMIT_OBSERVE_EXPANDED
                                                                      : KILN_LIMIT_OBSERVE_NONE,
                                  KILN_LIMIT_REFUSAL_NONE, phase, std::string(), curve_byte_contribs);
                }
                if (commit_failed) {
                    curve_retract_why = "VFX curve reservation expired before renderer verification";
                    if (prev_curves_ticket && lim->cancel)
                        lim->cancel(start_copy.owner, prev_curves_ticket, KILN_LIMIT_REFUSAL_BACKING_FAILED,
                                    ks(curve_retract_why));
                    if (prev_bytes_ticket && lim->cancel)
                        lim->cancel(start_copy.owner, prev_bytes_ticket, KILN_LIMIT_REFUSAL_BACKING_FAILED,
                                    ks(curve_retract_why));
                    need_curve_retract = true;
                    live_curves = std::min(live_curves, kStockCurves);
                    live_curve_bytes = std::min(live_curve_bytes, kStockCurveBytes);
                    std::lock_guard lock(g_mu);
                    g_committed_curves = live_curves;
                    g_committed_curve_bytes = live_curve_bytes;
                } else if (live_curves > kStockCurves || live_curve_bytes > kStockCurveBytes) {
                    KV_I("vfx: curve backing verified at %u curves / %u B (%u / %u B stock): %u+%u curves, %llu+%llu B",
                         live_curves, live_curve_bytes, kStockCurves, kStockCurveBytes, game_curves, mod_curves,
                         static_cast<unsigned long long>(game_curve_bytes),
                         static_cast<unsigned long long>(mod_curve_bytes));
                }
            }
        }
    }

    if (check_sounds) {
        push_assets_sound_limit(start_copy.api, start_copy.owner, live_sounds, game_sounds, gen,
                                need_sound_retract || mod_sounds > 0 || live_sounds > kStockSounds);
    }
    if (check_curves) {
        push_assets_curve_limit(start_copy.api, start_copy.owner, live_curves, live_curve_bytes, game_curves,
                                game_curve_bytes, gen,
                                need_curve_retract || mod_curves > 0 || mod_curve_bytes > 0 ||
                                    live_curves > kStockCurves || live_curve_bytes > kStockCurveBytes);
    }

    if (need_sound_retract) {
        KV_W("vfx: %s; retracting oversized mod sounds before enumeration", sound_retract_why.c_str());
        if (start_copy.on_retract_sounds) {
            start_copy.on_retract_sounds(live_sounds, target_sounds, sound_retract_why.c_str(), start_copy.retract_user);
        }
    }
    if (need_curve_retract) {
        KV_W("vfx: %s; retracting oversized mod curves before enumeration", curve_retract_why.c_str());
        if (start_copy.on_retract_curves) {
            start_copy.on_retract_curves(live_curves, live_curve_bytes, target_curves, target_curve_bytes,
                                         curve_retract_why.c_str(), start_copy.retract_user);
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

bool install_init_hook_locked(std::string* why) {
    if (g_init_hook_installed) return true;
    if (!g_init_rva) {
        if (why) *why = "caps/VfxInitResources unavailable";
        return false;
    }
    if (!g_init_hook.install<KilnRegisters>(g_start.api, g_start.owner, g_init_rva, &on_vfx_init,
                                            "caps/VfxInitResources")) {
        if (why) *why = std::string("could not hook caps/VfxInitResources: ") + g_init_hook.error();
        return false;
    }
    g_init_hook_installed = true;
    return true;
}

bool install_curve_guards_locked(std::string* why) {
    if (g_curve_hooks_installed) return install_init_hook_locked(why);
    if (!g_init_rva || !g_buf_create_rva || !g_curve_buf_ret_rva || !g_alloc_init_rva || !g_curve_alloc_ret_rva) {
        if (why) *why = "vfx.curve_room hook targets unavailable";
        return false;
    }
    g_curve_buf_ret_atomic.store(g_curve_buf_ret_rva, std::memory_order_release);
    g_curve_alloc_ret_atomic.store(g_curve_alloc_ret_rva, std::memory_order_release);
    g_curve_alloc_off_atomic.store(static_cast<uintptr_t>(g_curve_live_offsets.curve_alloc), std::memory_order_release);

    if (!g_alloc_hook.install(g_start.api, g_start.owner, g_alloc_init_rva,
                              reinterpret_cast<void*>(&on_curve_alloc_init), "vfx/OffsetAllocatorInit")) {
        if (why) *why = std::string("could not hook vfx/OffsetAllocatorInit: ") + g_alloc_hook.error();
        return false;
    }
    if (!g_buf_hook.install(g_start.api, g_start.owner, g_buf_create_rva,
                            reinterpret_cast<void*>(&on_curve_gpu_buffer_create), "vfx/GpuBufferCreate")) {
        g_alloc_hook.revoke();
        if (why) *why = std::string("could not hook vfx/GpuBufferCreate: ") + g_buf_hook.error();
        return false;
    }
    if (!install_init_hook_locked(why)) {
        g_buf_hook.revoke();
        g_alloc_hook.revoke();
        return false;
    }
    g_curve_hooks_installed = true;
    return true;
}

// Forward declaration for when_resources_ready curve-bytes refinement before VfxCreateSystem runs.
RoomAnswer request_room_internal(const RoomRequest& req, bool allow_during_ready);

void KILN_CALL on_resources_ready(void*) {
    RuntimeStart start_copy{};
    bool check_curves = false, check_sounds = false;
    {
        std::lock_guard lock(g_mu);
        if (!g_started) {
            g_resources.store(true, std::memory_order_release);
            return;
        }
        start_copy = g_start;
        check_curves = g_committed_mod_curves > 0 || g_committed_mod_curve_bytes > 0 || g_curve_written;
        check_sounds = g_committed_mod_sounds > 0 || g_sound_written;
    }

    // Refine exact vanilla curve bytes (which are not in the KFC directory header) and vanilla sound counts
    // from kiln.assets right after ResourceService::Init and BEFORE VfxCreateSystem runs!
    const auto* ia = get_service<KilnAssetsInternalApi>(
        start_copy.api, KILN_ASSETS_INTERNAL_SERVICE, KILN_ASSETS_INTERNAL_VERSION,
        offsetof(KilnAssetsInternalApi, vfx_sound_layers) + sizeof(void*));

    if (check_curves && ia && ia->vfx_curve_layers) {
        struct CurveUsage {
            uint64_t game_bytes = 0, mod_bytes = 0, replaced_bytes = 0;
            uint32_t game_count = 0, added_curves = 0, max_slack = 0;
            bool any = false, valid = true;
        } usage;
        ia->vfx_curve_layers(
            [](const KilnAssetsCurveLayer* layer, void* user) {
                auto& u = *static_cast<CurveUsage*>(user);
                if (!layer || !layer->game_count ||
                    (layer->is_override && layer->replaced_bytes > layer->game_bytes) ||
                    !kiln::limits_util::checked_add(u.mod_bytes, layer->curve_bytes, &u.mod_bytes) ||
                    !kiln::limits_util::checked_add(u.replaced_bytes, layer->replaced_bytes, &u.replaced_bytes)) {
                    u.valid = false;
                    return;
                }
                u.any = true;
                u.game_count = layer->game_count;
                u.game_bytes = layer->game_bytes;
                u.max_slack = std::max({u.max_slack, layer->game_max_slack, oa_alloc_slack(layer->curve_bytes)});
                if (!layer->is_override) ++u.added_curves;
            },
            &usage);
        if (usage.any && usage.valid && usage.replaced_bytes <= usage.game_bytes) {
            const uint64_t eff_game_bytes = usage.game_bytes - usage.replaced_bytes;
            bool need_upgrade = false;
            RoomRequest upgrade_req{};
            uint32_t gen = 0;
            bool written_now = false;
            {
                std::lock_guard lock(g_mu);
                if (g_started && g_renderer_count == 0) {
                    g_game_curves = usage.game_count;
                    g_committed_mod_curves = usage.added_curves;
                    g_game_curve_bytes = eff_game_bytes;
                    g_committed_mod_curve_bytes = usage.mod_bytes;
                    g_committed_max_curve_slack = usage.max_slack;
                    g_curves_archive_known = true;
                    g_curve_bytes_archive_known = true;
                    gen = g_generation;
                    written_now = g_curve_written;

                    uint64_t total_b = 0, need_b = 0;
                    const bool ok_b = kiln::limits_util::checked_add(eff_game_bytes, usage.mod_bytes, &total_b) &&
                                      oa_min_buffer_bytes(total_b, usage.max_slack, &need_b);
                    if (!ok_b || (usage.game_count + usage.added_curves) > g_target_curves ||
                        need_b > g_target_curve_bytes) {
                        need_upgrade = true;
                        upgrade_req.game_sounds = g_game_sounds;
                        upgrade_req.mod_added_sounds = g_committed_mod_sounds;
                        upgrade_req.sounds_archive_known = g_sounds_archive_known;
                        upgrade_req.sound_contributors = g_staged_sound_contribs;
                        upgrade_req.game_curves = usage.game_count;
                        upgrade_req.mod_added_curves = usage.added_curves;
                        upgrade_req.game_curve_bytes = eff_game_bytes;
                        upgrade_req.mod_added_curve_bytes = usage.mod_bytes;
                        upgrade_req.max_curve_slack = usage.max_slack;
                        upgrade_req.curves_archive_known = true;
                        upgrade_req.curve_bytes_archive_known = true;
                        upgrade_req.curve_contributors = g_staged_curve_contribs;
                        upgrade_req.curve_byte_contributors = g_staged_curve_byte_contribs;
                    }
                }
            }
            if (need_upgrade) {
                (void)request_room_internal(upgrade_req, /*allow_during_ready=*/true);
            } else if (!written_now) {
                const auto* lim = limits_api(start_copy.api);
                observe_limit(lim, start_copy.owner, kCurvesKey, gen, kStockCurves, kStockCurves, usage.game_count,
                              usage.added_curves, 0, KILN_CAPACITY_VALID, KILN_LIMIT_OBSERVE_NONE,
                              KILN_LIMIT_REFUSAL_NONE, "resources_ready", std::string(), {});
                observe_limit(lim, start_copy.owner, kCurveBytesKey, gen, kStockCurveBytes, kStockCurveBytes,
                              eff_game_bytes, usage.mod_bytes, usage.max_slack, KILN_CAPACITY_VALID,
                              KILN_LIMIT_OBSERVE_NONE, KILN_LIMIT_REFUSAL_NONE, "resources_ready", std::string(), {});
            }
        }
    }

    if (check_sounds && ia && ia->vfx_sound_layers) {
        struct SoundUsage {
            uint32_t game_sounds = 0;
            std::set<std::array<uint8_t, 16>> added;
            bool any = false;
        } usage;
        ia->vfx_sound_layers(
            [](const KilnAssetsSoundLayer* layer, void* user) {
                auto& u = *static_cast<SoundUsage*>(user);
                if (!layer || !layer->game_sound_count) return;
                u.any = true;
                u.game_sounds = layer->game_sound_count;
                if (!layer->in_game_baseline) {
                    std::array<uint8_t, 16> g{};
                    std::memcpy(g.data(), layer->sound_guid, 16);
                    u.added.insert(g);
                }
            },
            &usage);
        if (usage.any) {
            bool need_upgrade = false;
            RoomRequest upgrade_req{};
            {
                std::lock_guard lock(g_mu);
                if (g_started && g_renderer_count == 0) {
                    const uint32_t eff_added = std::max<uint32_t>(g_committed_mod_sounds,
                                                                  static_cast<uint32_t>(usage.added.size()));
                    g_game_sounds = usage.game_sounds;
                    g_committed_mod_sounds = eff_added;
                    g_sounds_archive_known = true;
                    if (usage.game_sounds + eff_added > g_target_sounds) {
                        need_upgrade = true;
                        upgrade_req.game_sounds = usage.game_sounds;
                        upgrade_req.mod_added_sounds = eff_added;
                        upgrade_req.sounds_archive_known = true;
                        upgrade_req.sound_contributors = g_staged_sound_contribs;
                        upgrade_req.game_curves = g_game_curves;
                        upgrade_req.mod_added_curves = g_committed_mod_curves;
                        upgrade_req.game_curve_bytes = g_game_curve_bytes;
                        upgrade_req.mod_added_curve_bytes = g_committed_mod_curve_bytes;
                        upgrade_req.max_curve_slack = g_committed_max_curve_slack;
                        upgrade_req.curves_archive_known = g_curves_archive_known;
                        upgrade_req.curve_bytes_archive_known = g_curve_bytes_archive_known;
                        upgrade_req.curve_contributors = g_staged_curve_contribs;
                        upgrade_req.curve_byte_contributors = g_staged_curve_byte_contribs;
                    }
                }
            }
            if (need_upgrade) {
                (void)request_room_internal(upgrade_req, /*allow_during_ready=*/true);
            }
        }
    }

    g_resources.store(true, std::memory_order_release);
}

uint32_t refusal_code_for(PlanStatus st) noexcept {
    switch (st) {
        case PlanStatus::UnknownArchive: return KILN_LIMIT_REFUSAL_EXTERNAL_UNKNOWN;
        case PlanStatus::Overflow: return KILN_LIMIT_REFUSAL_OVERFLOW;
        case PlanStatus::ExceedsMax: return KILN_LIMIT_REFUSAL_EXCEEDS_MAX;
        default: return KILN_LIMIT_REFUSAL_UNQUALIFIED;
    }
}

RoomAnswer request_room_internal(const RoomRequest& req, bool allow_during_ready) {
    if (!allow_during_ready) watch_resources();
    RoomAnswer ans{};
    ans.sounds_capacity = kStockSounds;
    ans.curves_capacity = kStockCurves;
    ans.curve_bytes_capacity = kStockCurveBytes;

    const KilnApi* api = nullptr;
    KilnOwner owner = 0;
    uint32_t gen = 0;
    uint32_t max_sounds_ov = 0, max_curves_ov = 0;
    uint64_t max_bytes_ov = 0, dev_vram = 0;
    bool sound_qual = false, sound_for = false;
    bool curve_qual = false, curve_for = false;
    std::string sound_off_why, curve_off_why;
    bool sound_already_fits = false, curve_already_fits = false;
    uint32_t cur_target_sounds = kStockSounds, cur_target_curves = kStockCurves, cur_target_bytes = kStockCurveBytes;

    {
        std::lock_guard lock(g_mu);
        if (!g_started) {
            ans.sounds_why = ans.curves_why = "effect_room has not started";
            return ans;
        }
        api = g_start.api;
        owner = g_start.owner;
        gen = g_generation;
        max_sounds_ov = g_start.max_sounds_override;
        max_curves_ov = g_start.max_curves_override;
        max_bytes_ov = g_start.max_curve_bytes_override;
        dev_vram = g_device_vram;

        if (!allow_during_ready && g_resources.load(std::memory_order_acquire)) {
            ans.sounds_capacity = g_committed_sounds;
            ans.curves_capacity = g_committed_curves;
            ans.curve_bytes_capacity = g_committed_curve_bytes;
            ans.sounds_why = ans.curves_why = "game resources already started; effect tables stay at current size until next start";
            return ans;
        }

        // Re-check live code bytes before planning in case another loader modified bytes between start() and on_ready().
        HookCode code(g_start);
        if (g_sound_qualified && !g_sound_written && sound_group_foreign(code)) {
            g_sound_foreign = true;
            g_sound_off_why = "VFX sound constructor operands were already modified by another loader";
        }
        if (g_curve_qualified && !g_curve_written && curve_group_foreign(code)) {
            g_curve_foreign = true;
            g_curve_off_why = "VFX curve constructor operands were already modified by another loader";
        }
        sound_qual = g_sound_qualified;
        sound_for = g_sound_foreign;
        sound_off_why = g_sound_off_why;
        curve_qual = g_curve_qualified;
        curve_for = g_curve_foreign;
        curve_off_why = g_curve_off_why;

        g_game_sounds = req.game_sounds;
        g_sounds_archive_known = req.sounds_archive_known;
        g_game_curves = req.game_curves;
        g_game_curve_bytes = req.game_curve_bytes;
        g_curves_archive_known = req.curves_archive_known;
        g_curve_bytes_archive_known = req.curve_bytes_archive_known;

        cur_target_sounds = g_target_sounds;
        cur_target_curves = g_target_curves;
        cur_target_bytes = g_target_curve_bytes;

        // Reuse already-staged targets if new demand fits without re-patching.
        if (g_sound_written) {
            uint64_t dem = 0;
            if (req.sounds_archive_known &&
                kiln::limits_util::checked_add(uint64_t{req.game_sounds}, uint64_t{req.mod_added_sounds}, &dem) &&
                dem <= g_target_sounds) {
                g_committed_mod_sounds = req.mod_added_sounds;
                g_staged_sound_contribs = req.sound_contributors;
                sound_already_fits = true;
            }
        }
        if (g_curve_written) {
            uint64_t dem_c = 0, raw_b = 0, dem_b = 0;
            if (req.curves_archive_known && req.curve_bytes_archive_known &&
                kiln::limits_util::checked_add(uint64_t{req.game_curves}, uint64_t{req.mod_added_curves}, &dem_c) &&
                dem_c <= g_target_curves &&
                kiln::limits_util::checked_add(req.game_curve_bytes, req.mod_added_curve_bytes, &raw_b) &&
                oa_min_buffer_bytes(raw_b, req.max_curve_slack, &dem_b) && dem_b <= g_target_curve_bytes) {
                g_committed_mod_curves = req.mod_added_curves;
                g_committed_mod_curve_bytes = req.mod_added_curve_bytes;
                g_committed_max_curve_slack = req.max_curve_slack;
                g_staged_curve_contribs = req.curve_contributors;
                g_staged_curve_byte_contribs = req.curve_byte_contributors;
                curve_already_fits = true;
            }
        }
    }

    const KilnLimitsInternalApi* lim = limits_api(api);

    // ======== PART A: vfx.sounds (independent table) ========
    if (sound_already_fits) {
        ans.sounds_ok = true;
        ans.sounds_expanded = cur_target_sounds > kStockSounds;
        ans.sounds_capacity = cur_target_sounds;
    } else {
        SoundPlanInput sp{};
        sp.game_sounds = req.game_sounds;
        sp.mod_added_sounds = req.mod_added_sounds;
        sp.max_override = max_sounds_ov;
        sp.archive_known = req.sounds_archive_known;
        sp.qualified = sound_qual;
        sp.foreign = sound_for;
        const SoundPlanResult plan = plan_sounds(sp);

        if (plan.status != PlanStatus::Stock && req.mod_added_sounds > 0) {
            push_assets_sound_limit(api, owner, kStockSounds, req.game_sounds, gen, true);
        }

        if (plan.status == PlanStatus::Stock) {
            {
                std::lock_guard lock(g_mu);
                g_committed_mod_sounds = req.mod_added_sounds;
                g_staged_sound_contribs = req.sound_contributors;
            }
            if (lim) {
                observe_limit(lim, owner, kSoundsKey, gen, kStockSounds, kStockSounds, req.game_sounds,
                              req.mod_added_sounds, 0,
                              req.sounds_archive_known ? KILN_CAPACITY_VALID : KILN_CAPACITY_UNKNOWN_EXTERNAL,
                              req.sounds_archive_known ? KILN_LIMIT_OBSERVE_NONE : KILN_LIMIT_OBSERVE_EXTERNAL_UNKNOWN,
                              KILN_LIMIT_REFUSAL_NONE, "boot", std::string(), req.sound_contributors);
            }
            ans.sounds_ok = true;
            ans.sounds_expanded = false;
            ans.sounds_capacity = kStockSounds;
        } else if (plan.status != PlanStatus::Expand) {
            const uint32_t rc = refusal_code_for(plan.status);
            uint32_t obs_flags = KILN_LIMIT_OBSERVE_REFUSAL;
            uint32_t readiness = KILN_CAPACITY_VALID;
            switch (plan.status) {
                case PlanStatus::UnknownArchive:
                    obs_flags |= KILN_LIMIT_OBSERVE_EXTERNAL_UNKNOWN;
                    readiness = KILN_CAPACITY_UNKNOWN_EXTERNAL;
                    ans.sounds_why = "game VFX sound baseline is unknown; refusing sound table extension";
                    break;
                case PlanStatus::Foreign:
                    ans.sounds_why = sound_off_why.empty() ? "foreign sound constructor operands detected" : sound_off_why;
                    break;
                case PlanStatus::Unqualified:
                    ans.sounds_why = sound_off_why.empty() ? "build is not qualified for vfx.sound_room" : sound_off_why;
                    break;
                case PlanStatus::Overflow:
                    ans.sounds_why = "VFX sound demand overflowed arithmetic";
                    break;
                case PlanStatus::ExceedsMax:
                default:
                    ans.sounds_why = "VFX sound demand " + std::to_string(plan.demand) + " exceeds maximum " +
                                     std::to_string(plan.eff_max);
                    break;
            }
            if (lim) {
                observe_limit(lim, owner, kSoundsKey, gen, kStockSounds, kStockSounds, req.game_sounds,
                              req.mod_added_sounds, 0, readiness, obs_flags, rc, "boot", ans.sounds_why,
                              req.sound_contributors);
            }
        } else if (!lim || !lim->observe || !lim->lookup) {
            ans.sounds_why = "kiln.internal.limits service unavailable; VFX sounds stay at stock";
            KV_W("vfx: %s", ans.sounds_why.c_str());
        } else {
            bool key_ok = false;
            const bool active_writer = key_is_active_writer(lim, kSoundsKey, &key_ok);
            if (!key_ok) {
                ans.sounds_why = "vfx.sounds is absent from kiln.internal.limits catalogue; staying at stock";
                KV_W("vfx: %s", ans.sounds_why.c_str());
            } else {
                uint64_t restage_ticket = 0;
                bool restage_ok = true;
                {
                    std::lock_guard lock(g_mu);
                    if (g_sound_written) {
                        HookCode code(g_start);
                        if (!restore_sound_group(code, g_target_sounds, g_sound_handles)) {
                            restage_ok = false;
                            ans.sounds_why = "could not re-stage sound constructor group cleanly";
                        } else {
                            g_sound_written = false;
                            g_target_sounds = kStockSounds;
                            restage_ticket = std::exchange(g_sound_ticket, 0);
                        }
                    }
                }
                if (restage_ticket && lim->cancel) {
                    lim->cancel(owner, restage_ticket, KILN_LIMIT_REFUSAL_NONE, ks("re-staging larger sound table"));
                }

                uint32_t target = plan.capacity;
                uint64_t ticket = 0;
                bool prepared_ok = restage_ok;

                if (prepared_ok && active_writer) {
                    if (!lim->prepare || !lim->commit || !lim->cancel) {
                        prepared_ok = false;
                        ans.sounds_why = "kiln.internal.limits transaction methods unavailable";
                    } else {
                        std::vector<KilnLimitContribution> contribs;
                        contribs.reserve(req.sound_contributors.size());
                        for (const Contributor& c : req.sound_contributors) {
                            contribs.push_back(KilnLimitContribution{ks(c.mod), c.quantity, KILN_LIMIT_CONTRIB_CANDIDATE, 0u});
                        }
                        KilnLimitPrepareRequest preq{};
                        preq.size = sizeof preq;
                        preq.owner = owner;
                        preq.key = ks(kSoundsKey);
                        preq.scope = scope_for(gen);
                        preq.stock_capacity = kStockSounds;
                        preq.current_capacity = kStockSounds;
                        preq.floor_capacity = kStockSounds;
                        preq.max_capacity = plan.eff_max;
                        preq.game_used = req.game_sounds;
                        preq.kiln_used = 0;
                        preq.reserved = 0;
                        preq.requested_add = req.mod_added_sounds;
                        preq.contributions = contribs.empty() ? nullptr : contribs.data();
                        preq.contribution_count = contribs.size();
                        preq.phase = ks("boot");

                        KilnLimitPrepareReply prep{};
                        prep.size = sizeof prep;
                        const KilnResult prc = lim->prepare(&preq, &prep);
                        if (prc != KILN_OK || !prep.admitted || !prep.ticket || prep.proposed_capacity < plan.demand ||
                            prep.proposed_capacity > kMaxSounds) {
                            if (prep.ticket)
                                lim->cancel(owner, prep.ticket, KILN_LIMIT_REFUSAL_BACKING_FAILED,
                                            ks("invalid sound grant"));
                            ans.sounds_why = prep.reason[0] ? std::string(prep.reason)
                                                            : "kiln.internal.limits refused vfx.sounds extension";
                            KV_W("vfx: sound table extension refused: %s", ans.sounds_why.c_str());
                            prepared_ok = false;
                        } else {
                            target = static_cast<uint32_t>(prep.proposed_capacity);
                            ticket = prep.ticket;
                        }
                    }
                }

                if (prepared_ok) {
                    std::string guard_why;
                    PatchOutcome po{};
                    {
                        std::lock_guard lock(g_mu);
                        if (!allow_during_ready && g_resources.load(std::memory_order_acquire)) {
                            po = {PatchStatus::Late, "resources already started", 0};
                        } else if (!install_init_hook_locked(&guard_why)) {
                            po = {PatchStatus::WriteFailed, guard_why.c_str(), 0};
                        } else {
                            HookCode code(g_start);
                            po = apply_sound_group(code, target,
                                                   !allow_during_ready && g_resources.load(std::memory_order_acquire),
                                                   g_sound_handles);
                            if (po.status == PatchStatus::Installed) {
                                g_sound_written = true;
                                g_target_sounds = target;
                                g_committed_mod_sounds = req.mod_added_sounds;
                                g_sound_ticket = ticket;
                                g_staged_sound_contribs = req.sound_contributors;
                            }
                        }
                    }
                    if (po.status != PatchStatus::Installed) {
                        const std::string reason =
                            !guard_why.empty()
                                ? guard_why
                                : std::string("sound patch group failed at ") + (po.what ? po.what : "site");
                        if (ticket && lim->cancel) {
                            lim->cancel(owner, ticket, KILN_LIMIT_REFUSAL_BACKING_FAILED, ks(reason));
                        }
                        KV_W("vfx: %s; VFX sounds stay at stock %u", reason.c_str(), kStockSounds);
                        ans.sounds_why = reason;
                    } else {
                        if (!active_writer) {
                            observe_limit(lim, owner, kSoundsKey, gen, kStockSounds, target, req.game_sounds,
                                          req.mod_added_sounds, 0, KILN_CAPACITY_VALID, KILN_LIMIT_OBSERVE_EXPANDED,
                                          KILN_LIMIT_REFUSAL_NONE, "boot", std::string(), req.sound_contributors);
                        }
                        KV_I("vfx: staged sound table %u (%u stock) for %u game + %u mods", target, kStockSounds,
                             req.game_sounds, req.mod_added_sounds);
                        ans.sounds_ok = true;
                        ans.sounds_expanded = true;
                        ans.sounds_capacity = target;
                    }
                }
            }
        }
    }

    // ======== PART B: vfx.curves + vfx.curve.bytes (independent dimensions, one checked curve constructor group) ========
    if (curve_already_fits) {
        ans.curves_ok = true;
        ans.curves_expanded = cur_target_curves > kStockCurves;
        ans.curve_bytes_expanded = cur_target_bytes > kStockCurveBytes;
        ans.curves_capacity = cur_target_curves;
        ans.curve_bytes_capacity = cur_target_bytes;
    } else {
        CurvePlanInput cp{};
        cp.game_curves = req.game_curves;
        cp.mod_added_curves = req.mod_added_curves;
        cp.game_bytes = req.game_curve_bytes;
        cp.mod_added_bytes = req.mod_added_curve_bytes;
        cp.max_curve_slack = req.max_curve_slack;
        cp.device_vram_bytes = dev_vram;
        cp.max_curves_override = max_curves_ov;
        cp.max_bytes_override = max_bytes_ov;
        cp.curves_archive_known = req.curves_archive_known;
        cp.bytes_archive_known = req.curve_bytes_archive_known;
        cp.qualified = curve_qual;
        cp.foreign = curve_for;
        const CurvePlanResult plan = plan_curves(cp);

        if (plan.status != PlanStatus::Stock && (req.mod_added_curves > 0 || req.mod_added_curve_bytes > 0)) {
            push_assets_curve_limit(api, owner, kStockCurves, kStockCurveBytes, req.game_curves, req.game_curve_bytes,
                                    gen, true);
        }

        if (plan.status == PlanStatus::Stock) {
            {
                std::lock_guard lock(g_mu);
                g_committed_mod_curves = req.mod_added_curves;
                g_committed_mod_curve_bytes = req.mod_added_curve_bytes;
                g_committed_max_curve_slack = req.max_curve_slack;
                g_staged_curve_contribs = req.curve_contributors;
                g_staged_curve_byte_contribs = req.curve_byte_contributors;
            }
            if (lim) {
                observe_limit(lim, owner, kCurvesKey, gen, kStockCurves, kStockCurves, req.game_curves,
                              req.mod_added_curves, 0,
                              req.curves_archive_known ? KILN_CAPACITY_VALID : KILN_CAPACITY_UNKNOWN_EXTERNAL,
                              req.curves_archive_known ? KILN_LIMIT_OBSERVE_NONE : KILN_LIMIT_OBSERVE_EXTERNAL_UNKNOWN,
                              KILN_LIMIT_REFUSAL_NONE, "boot", std::string(), req.curve_contributors);
                observe_limit(lim, owner, kCurveBytesKey, gen, kStockCurveBytes, kStockCurveBytes, req.game_curve_bytes,
                              req.mod_added_curve_bytes, req.max_curve_slack,
                              req.curve_bytes_archive_known ? KILN_CAPACITY_VALID : KILN_CAPACITY_UNKNOWN_EXTERNAL,
                              req.curve_bytes_archive_known ? KILN_LIMIT_OBSERVE_NONE
                                                            : KILN_LIMIT_OBSERVE_EXTERNAL_UNKNOWN,
                              KILN_LIMIT_REFUSAL_NONE, "boot", std::string(), req.curve_byte_contributors);
            }
            ans.curves_ok = true;
            ans.curves_expanded = false;
            ans.curve_bytes_expanded = false;
            ans.curves_capacity = kStockCurves;
            ans.curve_bytes_capacity = kStockCurveBytes;
        } else if (plan.status != PlanStatus::Expand) {
            const uint32_t rc = refusal_code_for(plan.status);
            uint32_t obs_flags = KILN_LIMIT_OBSERVE_REFUSAL;
            uint32_t readiness = KILN_CAPACITY_VALID;
            switch (plan.status) {
                case PlanStatus::UnknownArchive:
                    obs_flags |= KILN_LIMIT_OBSERVE_EXTERNAL_UNKNOWN;
                    readiness = KILN_CAPACITY_UNKNOWN_EXTERNAL;
                    ans.curves_why = "game VFX curve baseline is unknown; refusing curve table and buffer extension";
                    break;
                case PlanStatus::Foreign:
                    ans.curves_why = curve_off_why.empty() ? "foreign curve constructor operands detected" : curve_off_why;
                    break;
                case PlanStatus::Unqualified:
                    ans.curves_why = curve_off_why.empty() ? "build is not qualified for vfx.curve_room" : curve_off_why;
                    break;
                case PlanStatus::Overflow:
                    ans.curves_why = "VFX curve demand overflowed arithmetic";
                    break;
                case PlanStatus::ExceedsMax:
                default:
                    ans.curves_why = "VFX curve demand (" + std::to_string(plan.curves_demand) + " curves, " +
                                     std::to_string(plan.bytes_demand) + " B) exceeds maximum (" +
                                     std::to_string(plan.eff_max_curves) + " curves, " +
                                     std::to_string(plan.eff_max_bytes) + " B)";
                    break;
            }
            if (lim) {
                observe_limit(lim, owner, kCurvesKey, gen, kStockCurves, kStockCurves, req.game_curves,
                              req.mod_added_curves, 0, readiness, obs_flags, rc, "boot", ans.curves_why,
                              req.curve_contributors);
                observe_limit(lim, owner, kCurveBytesKey, gen, kStockCurveBytes, kStockCurveBytes, req.game_curve_bytes,
                              req.mod_added_curve_bytes, req.max_curve_slack, readiness, obs_flags, rc, "boot",
                              ans.curves_why, req.curve_byte_contributors);
            }
        } else if (!lim || !lim->observe || !lim->lookup) {
            ans.curves_why = "kiln.internal.limits service unavailable; VFX curves stay at stock";
            KV_W("vfx: %s", ans.curves_why.c_str());
        } else {
            bool c_key_ok = false, b_key_ok = false;
            const bool c_active = key_is_active_writer(lim, kCurvesKey, &c_key_ok);
            const bool b_active = key_is_active_writer(lim, kCurveBytesKey, &b_key_ok);
            if (!c_key_ok || !b_key_ok) {
                ans.curves_why = "vfx.curves or vfx.curve.bytes absent from kiln.internal.limits catalogue; staying at stock";
                KV_W("vfx: %s", ans.curves_why.c_str());
            } else {
                uint64_t old_c_ticket = 0, old_b_ticket = 0;
                bool restage_ok = true;
                {
                    std::lock_guard lock(g_mu);
                    if (g_curve_written) {
                        HookCode code(g_start);
                        if (!restore_curve_group(code, g_target_curves, g_target_curve_bytes, g_curve_handles)) {
                            restage_ok = false;
                            ans.curves_why = "could not re-stage curve constructor group cleanly";
                        } else {
                            g_curve_written = false;
                            g_target_curves = kStockCurves;
                            g_target_curve_bytes = kStockCurveBytes;
                            old_c_ticket = std::exchange(g_curves_ticket, 0);
                            old_b_ticket = std::exchange(g_curve_bytes_ticket, 0);
                        }
                    }
                }
                if (old_c_ticket && lim->cancel)
                    lim->cancel(owner, old_c_ticket, KILN_LIMIT_REFUSAL_NONE, ks("re-staging curve table"));
                if (old_b_ticket && lim->cancel)
                    lim->cancel(owner, old_b_ticket, KILN_LIMIT_REFUSAL_NONE, ks("re-staging curve byte buffer"));

                uint32_t target_c = plan.curves_capacity;
                uint32_t target_b = plan.bytes_capacity;
                uint64_t c_ticket = 0, b_ticket = 0;
                bool prepared_ok = restage_ok;

                if (prepared_ok && plan.curves_expanded && c_active) {
                    if (!lim->prepare || !lim->commit || !lim->cancel) {
                        prepared_ok = false;
                        ans.curves_why = "kiln.internal.limits transaction methods unavailable";
                    } else {
                        std::vector<KilnLimitContribution> contribs;
                        contribs.reserve(req.curve_contributors.size());
                        for (const Contributor& c : req.curve_contributors)
                            contribs.push_back(KilnLimitContribution{ks(c.mod), c.quantity, KILN_LIMIT_CONTRIB_CANDIDATE, 0u});
                        KilnLimitPrepareRequest preq{};
                        preq.size = sizeof preq;
                        preq.owner = owner;
                        preq.key = ks(kCurvesKey);
                        preq.scope = scope_for(gen);
                        preq.stock_capacity = kStockCurves;
                        preq.current_capacity = kStockCurves;
                        preq.floor_capacity = kStockCurves;
                        preq.max_capacity = plan.eff_max_curves;
                        preq.game_used = req.game_curves;
                        preq.kiln_used = 0;
                        preq.reserved = 0;
                        preq.requested_add = req.mod_added_curves;
                        preq.contributions = contribs.empty() ? nullptr : contribs.data();
                        preq.contribution_count = contribs.size();
                        preq.phase = ks("boot");

                        KilnLimitPrepareReply prep{};
                        prep.size = sizeof prep;
                        const KilnResult prc = lim->prepare(&preq, &prep);
                        if (prc != KILN_OK || !prep.admitted || !prep.ticket ||
                            prep.proposed_capacity < plan.curves_demand || prep.proposed_capacity > kMaxCurves) {
                            if (prep.ticket)
                                lim->cancel(owner, prep.ticket, KILN_LIMIT_REFUSAL_BACKING_FAILED,
                                            ks("invalid curve count grant"));
                            ans.curves_why = prep.reason[0] ? std::string(prep.reason)
                                                            : "kiln.internal.limits refused vfx.curves extension";
                            KV_W("vfx: curve table extension refused: %s", ans.curves_why.c_str());
                            prepared_ok = false;
                        } else {
                            target_c = static_cast<uint32_t>(prep.proposed_capacity);
                            c_ticket = prep.ticket;
                        }
                    }
                }

                if (prepared_ok && plan.bytes_expanded && b_active) {
                    if (!lim->prepare || !lim->commit || !lim->cancel) {
                        prepared_ok = false;
                        ans.curves_why = "kiln.internal.limits transaction methods unavailable";
                    } else {
                        std::vector<KilnLimitContribution> contribs;
                        contribs.reserve(req.curve_byte_contributors.size());
                        for (const Contributor& c : req.curve_byte_contributors)
                            contribs.push_back(KilnLimitContribution{ks(c.mod), c.quantity, KILN_LIMIT_CONTRIB_CANDIDATE, 0u});
                        KilnLimitPrepareRequest preq{};
                        preq.size = sizeof preq;
                        preq.flags = KILN_LIMIT_PREPARE_BYTE_HEAP;
                        preq.owner = owner;
                        preq.key = ks(kCurveBytesKey);
                        preq.scope = scope_for(gen);
                        preq.stock_capacity = kStockCurveBytes;
                        preq.current_capacity = kStockCurveBytes;
                        preq.floor_capacity = kStockCurveBytes;
                        preq.max_capacity = plan.eff_max_bytes;
                        preq.game_used = req.game_curve_bytes;
                        preq.kiln_used = 0;
                        preq.reserved = req.max_curve_slack;
                        preq.requested_add = req.mod_added_curve_bytes;
                        preq.contributions = contribs.empty() ? nullptr : contribs.data();
                        preq.contribution_count = contribs.size();
                        preq.phase = ks("boot");

                        KilnLimitPrepareReply prep{};
                        prep.size = sizeof prep;
                        const KilnResult prc = lim->prepare(&preq, &prep);
                        if (prc != KILN_OK || !prep.admitted || !prep.ticket ||
                            prep.proposed_capacity < plan.bytes_demand || prep.proposed_capacity > kMaxCurveBytes ||
                            (prep.proposed_capacity % kCurveBytesQuantum) != 0) {
                            if (prep.ticket)
                                lim->cancel(owner, prep.ticket, KILN_LIMIT_REFUSAL_BACKING_FAILED,
                                            ks("invalid curve byte grant"));
                            if (c_ticket)
                                lim->cancel(owner, c_ticket, KILN_LIMIT_REFUSAL_BACKING_FAILED,
                                            ks("sibling vfx.curve.bytes refused"));
                            c_ticket = 0;
                            ans.curves_why = prep.reason[0] ? std::string(prep.reason)
                                                            : "kiln.internal.limits refused vfx.curve.bytes extension";
                            KV_W("vfx: curve memory extension refused: %s", ans.curves_why.c_str());
                            prepared_ok = false;
                        } else {
                            target_b = static_cast<uint32_t>(prep.proposed_capacity);
                            b_ticket = prep.ticket;
                        }
                    }
                }

                if (prepared_ok) {
                    std::string guard_why;
                    PatchOutcome po{};
                    {
                        std::lock_guard lock(g_mu);
                        if (!allow_during_ready && g_resources.load(std::memory_order_acquire)) {
                            po = {PatchStatus::Late, "resources already started", 0};
                        } else if (!install_curve_guards_locked(&guard_why)) {
                            po = {PatchStatus::WriteFailed, guard_why.c_str(), 0};
                        } else {
                            HookCode code(g_start);
                            po = apply_curve_group(code, target_c, target_b,
                                                   !allow_during_ready && g_resources.load(std::memory_order_acquire),
                                                   g_curve_handles);
                            if (po.status == PatchStatus::Installed) {
                                g_curve_written = true;
                                g_target_curves = target_c;
                                g_target_curve_bytes = target_b;
                                g_committed_mod_curves = req.mod_added_curves;
                                g_committed_mod_curve_bytes = req.mod_added_curve_bytes;
                                g_committed_max_curve_slack = req.max_curve_slack;
                                g_curves_ticket = c_ticket;
                                g_curve_bytes_ticket = b_ticket;
                                g_staged_curve_contribs = req.curve_contributors;
                                g_staged_curve_byte_contribs = req.curve_byte_contributors;
                            }
                        }
                    }
                    if (po.status != PatchStatus::Installed) {
                        const std::string reason =
                            !guard_why.empty()
                                ? guard_why
                                : std::string("curve patch group failed at ") + (po.what ? po.what : "site");
                        if (c_ticket && lim->cancel)
                            lim->cancel(owner, c_ticket, KILN_LIMIT_REFUSAL_BACKING_FAILED, ks(reason));
                        if (b_ticket && lim->cancel)
                            lim->cancel(owner, b_ticket, KILN_LIMIT_REFUSAL_BACKING_FAILED, ks(reason));
                        KV_W("vfx: %s; VFX curves stay at stock %u / %u B", reason.c_str(), kStockCurves,
                             kStockCurveBytes);
                        ans.curves_why = reason;
                    } else {
                        if (!c_active || !plan.curves_expanded) {
                            observe_limit(lim, owner, kCurvesKey, gen, kStockCurves, target_c, req.game_curves,
                                          req.mod_added_curves, 0, KILN_CAPACITY_VALID,
                                          target_c > kStockCurves ? KILN_LIMIT_OBSERVE_EXPANDED : KILN_LIMIT_OBSERVE_NONE,
                                          KILN_LIMIT_REFUSAL_NONE, "boot", std::string(), req.curve_contributors);
                        }
                        if (!b_active || !plan.bytes_expanded) {
                            observe_limit(lim, owner, kCurveBytesKey, gen, kStockCurveBytes, target_b,
                                          req.game_curve_bytes, req.mod_added_curve_bytes, req.max_curve_slack,
                                          KILN_CAPACITY_VALID,
                                          target_b > kStockCurveBytes ? KILN_LIMIT_OBSERVE_EXPANDED
                                                                      : KILN_LIMIT_OBSERVE_NONE,
                                          KILN_LIMIT_REFUSAL_NONE, "boot", std::string(), req.curve_byte_contributors);
                        }
                        KV_I("vfx: staged curve backing %u curves / %u B (%u / %u B stock) for %u+%u curves, %llu+%llu B",
                             target_c, target_b, kStockCurves, kStockCurveBytes, req.game_curves, req.mod_added_curves,
                             static_cast<unsigned long long>(req.game_curve_bytes),
                             static_cast<unsigned long long>(req.mod_added_curve_bytes));
                        ans.curves_ok = true;
                        ans.curves_expanded = target_c > kStockCurves;
                        ans.curve_bytes_expanded = target_b > kStockCurveBytes;
                        ans.curves_capacity = target_c;
                        ans.curve_bytes_capacity = target_b;
                    }
                }
            }
        }
    }

    return ans;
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
        // ---- Sound room qualification ----
        const bool s_feat = s.api->feature && s.api->feature(ks(kSoundFeature));
        const bool s_qual = s.api->feature && s.api->feature(ks(kSoundQualified));
        const bool s_syms = code.symbol("caps/VfxInitResources", &g_init_rva) &&
                            read_sound_live_offsets(code, &g_sound_live_offsets);
        if (!s_feat || !s_syms) {
            g_sound_qualified = false;
            g_sound_off_why = "vfx.sound_room signatures did not resolve on this build";
        } else if (!s_qual) {
            g_sound_qualified = false;
            g_sound_off_why = "vfx.sound_room is not qualified on this game build yet";
        } else {
            g_sound_qualified = true;
            g_state_offset_atomic.store(static_cast<uintptr_t>(g_sound_live_offsets.init_state),
                                        std::memory_order_relaxed);
            g_sound_foreign = sound_group_foreign(code);
            if (g_sound_foreign) {
                g_sound_off_why = "VFX sound constructor operands were already modified by another loader";
            }
        }

        // ---- Curve room qualification ----
        const bool c_feat = s.api->feature && s.api->feature(ks(kCurveFeature));
        const bool c_qual = s.api->feature && s.api->feature(ks(kCurveQualified));
        const bool c_syms = code.symbol("caps/VfxInitResources", &g_init_rva) &&
                            code.symbol("vfx/GpuBufferCreate", &g_buf_create_rva) &&
                            code.symbol("vfx/CurveBufferReturn", &g_curve_buf_ret_rva) &&
                            code.symbol("vfx/OffsetAllocatorInit", &g_alloc_init_rva) &&
                            code.symbol("vfx/CurveAllocatorReturn", &g_curve_alloc_ret_rva) &&
                            read_curve_live_offsets(code, &g_curve_live_offsets);
        if (!c_feat || !c_syms) {
            g_curve_qualified = false;
            g_curve_off_why = "vfx.curve_room signatures did not resolve on this build";
        } else if (!c_qual) {
            g_curve_qualified = false;
            g_curve_off_why = "vfx.curve_room is not qualified on this game build yet";
        } else {
            g_curve_qualified = true;
            g_state_offset_atomic.store(static_cast<uintptr_t>(g_curve_live_offsets.init_state),
                                        std::memory_order_relaxed);
            g_curve_foreign = curve_group_foreign(code);
            if (g_curve_foreign) {
                g_curve_off_why = "VFX curve constructor operands were already modified by another loader";
            }
        }

        // Optional VRAM policy offsets (shared with texture_pool_hook.cpp & mesh_room_runtime.cpp).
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
    if (!assets || !assets->when_resources_ready ||
        assets->when_resources_ready(&on_resources_ready, nullptr) != KILN_OK) {
        return false;
    }
    std::lock_guard lock(g_mu);
    return g_told_ready = true;
}

RoomAnswer request_room(const RoomRequest& req) { return request_room_internal(req, /*allow_during_ready=*/false); }

void note_committed_mods(uint32_t game_sounds, uint32_t mod_sounds, bool sounds_known, uint32_t game_curves,
                         uint32_t mod_curves, uint64_t game_curve_bytes, uint64_t mod_curve_bytes,
                         uint32_t max_curve_slack, bool curves_known, bool curve_bytes_known) {
    std::lock_guard lock(g_mu);
    g_game_sounds = game_sounds;
    g_committed_mod_sounds = mod_sounds;
    g_sounds_archive_known = sounds_known;
    g_game_curves = game_curves;
    g_committed_mod_curves = mod_curves;
    g_game_curve_bytes = game_curve_bytes;
    g_committed_mod_curve_bytes = mod_curve_bytes;
    g_committed_max_curve_slack = max_curve_slack;
    g_curves_archive_known = curves_known;
    g_curve_bytes_archive_known = curve_bytes_known;
}

ActiveState active_state() {
    std::lock_guard lock(g_mu);
    ActiveState st{};
    st.committed_sounds = g_committed_sounds;
    st.game_sounds = g_game_sounds;
    st.committed_mod_sounds = g_committed_mod_sounds;
    st.max_next_sounds = g_start.max_sounds_override ? std::min(kMaxSounds, g_start.max_sounds_override) : kMaxSounds;
    st.sounds_archive_known = g_sounds_archive_known;
    st.sounds_next_start_growable = g_started && g_sound_qualified && !g_sound_foreign && g_sounds_archive_known;

    st.committed_curves = g_committed_curves;
    st.game_curves = g_game_curves;
    st.committed_mod_curves = g_committed_mod_curves;
    st.max_next_curves = g_start.max_curves_override ? std::min(kMaxCurves, g_start.max_curves_override) : kMaxCurves;
    st.curves_archive_known = g_curves_archive_known;

    st.committed_curve_bytes = g_committed_curve_bytes;
    st.game_curve_bytes = g_game_curve_bytes;
    st.committed_mod_curve_bytes = g_committed_mod_curve_bytes;
    st.committed_max_curve_slack = g_committed_max_curve_slack;
    uint64_t max_b = device_max_curve_bytes(g_device_vram);
    if (g_start.max_curve_bytes_override > 0) {
        max_b = std::min<uint64_t>(
            max_b, kiln::limits_util::checked_align_down(g_start.max_curve_bytes_override, kCurveBytesQuantum));
    }
    st.max_next_curve_bytes = max_b;
    st.curve_bytes_archive_known = g_curve_bytes_archive_known;
    st.curves_next_start_growable =
        g_started && g_curve_qualified && !g_curve_foreign && g_curves_archive_known && g_curve_bytes_archive_known;

    st.renderer_verified = g_renderer_verified;
    st.renderer_generation = g_generation;
    return st;
}

void forget() {
    const KilnApi* api = nullptr;
    KilnOwner owner = 0;
    uint64_t s_ticket = 0, c_ticket = 0, b_ticket = 0;
    uint32_t gen = 0;
    {
        std::lock_guard lock(g_mu);
        if (!g_started) return;
        api = g_start.api;
        owner = g_start.owner;
        s_ticket = std::exchange(g_sound_ticket, 0);
        c_ticket = std::exchange(g_curves_ticket, 0);
        b_ticket = std::exchange(g_curve_bytes_ticket, 0);
        gen = g_generation;
        if (!g_resources.load(std::memory_order_acquire)) {
            HookCode code(g_start);
            if (g_sound_written && restore_sound_group(code, g_target_sounds, g_sound_handles)) {
                g_sound_written = false;
                g_target_sounds = kStockSounds;
                g_committed_sounds = kStockSounds;
            }
            if (g_curve_written && restore_curve_group(code, g_target_curves, g_target_curve_bytes, g_curve_handles)) {
                g_curve_written = false;
                g_target_curves = kStockCurves;
                g_target_curve_bytes = kStockCurveBytes;
                g_committed_curves = kStockCurves;
                g_committed_curve_bytes = kStockCurveBytes;
            }
        }
        g_committed_mod_sounds = 0;
        g_committed_mod_curves = 0;
        g_committed_mod_curve_bytes = 0;
        g_committed_max_curve_slack = 0;
        g_staged_sound_contribs.clear();
        g_staged_curve_contribs.clear();
        g_staged_curve_byte_contribs.clear();
    }
    if (const auto* lim = limits_api(api); lim && lim->cancel) {
        if (s_ticket) lim->cancel(owner, s_ticket, KILN_LIMIT_REFUSAL_NONE, ks("boot build discarded"));
        if (c_ticket) lim->cancel(owner, c_ticket, KILN_LIMIT_REFUSAL_NONE, ks("boot build discarded"));
        if (b_ticket) lim->cancel(owner, b_ticket, KILN_LIMIT_REFUSAL_NONE, ks("boot build discarded"));
    }
    push_assets_sound_limit(api, owner, kStockSounds, 0, gen, false);
    push_assets_curve_limit(api, owner, kStockCurves, kStockCurveBytes, 0, 0, gen, false);
}

#ifdef KILN_VFX_EFFECT_ROOM_TEST
void reset_for_test() {
    std::lock_guard lock(g_mu);
    g_start = {};
    g_started = g_told_ready = false;
    g_sound_qualified = g_sound_foreign = g_sound_written = false;
    g_sound_off_why.clear();
    g_curve_qualified = g_curve_foreign = g_curve_written = false;
    g_curve_off_why.clear();
    g_curve_hooks_installed = g_init_hook_installed = false;
    g_init_rva = g_buf_create_rva = g_curve_buf_ret_rva = g_alloc_init_rva = g_curve_alloc_ret_rva = 0;
    g_sound_live_offsets = {};
    g_curve_live_offsets = {};
    g_dev_props_off = g_dev_mem_off = 0;
    g_sound_handles = {};
    g_curve_handles = {};
    g_buf_hook = {};
    g_alloc_hook = {};
    g_init_hook = {};
    g_resources.store(false);
    g_seen_sys.store(0);
    g_hooks_atomic.store(nullptr);
    g_state_offset_atomic.store(0);
    g_curve_alloc_off_atomic.store(0);
    g_curve_buf_ret_atomic.store(0);
    g_curve_alloc_ret_atomic.store(0);
    g_target_sounds = g_committed_sounds = kStockSounds;
    g_game_sounds = g_committed_mod_sounds = 0;
    g_sounds_archive_known = false;
    g_sound_ticket = 0;
    g_staged_sound_contribs.clear();
    g_target_curves = g_committed_curves = kStockCurves;
    g_game_curves = g_committed_mod_curves = 0;
    g_curves_archive_known = false;
    g_curves_ticket = 0;
    g_staged_curve_contribs.clear();
    g_target_curve_bytes = g_committed_curve_bytes = kStockCurveBytes;
    g_game_curve_bytes = g_committed_mod_curve_bytes = 0;
    g_committed_max_curve_slack = 0;
    g_curve_bytes_archive_known = false;
    g_curve_bytes_ticket = 0;
    g_staged_curve_byte_contribs.clear();
    g_generation = g_renderer_count = 0;
    g_renderer_verified = false;
    g_device_vram = 0;
    g_gpu_made_bytes = 0;
    g_gpu_buffer = 0;
    g_gpu_backing_failed = false;
    g_gpu_failed_target = 0;
    g_alloc_backing_failed = false;
    g_curve_records_inited = kStockCurves;
    g_gpu_made_thread = {};
}
#endif

}  // namespace kvx::effect_room
