// SPDX-License-Identifier: MIT
// gate: binder localRender (client hair/beard ColorGradientRegistry map sizing and replacement; never reaches another player)
// Portable core of body.gradients (LIMITS.md row 3, DESIGN.md "The 32 colour gradients", PLAN-1.md §1d).
// Standard C++20 only: no Windows headers, no direct game addresses, runnable in host tests under ASan/UBSan.
//
// The game's ColorGradientRegistry constructs an open-addressing HashMap<u32, u32> with request=32 (64 buckets) and
// allowGrow=0 (grow_allocator=NULL). On version change, GradientRefill clears the map and inserts every colour row
// whose 16-byte colorGradient GUID is nonzero. At the 33rd distinct colour, GradientInsert returns capacity (64);
// GradientRefill sets the destination slot pointer to NULL, acquires a texture handle, and writes through NULL.
//
// This core intercepts GradientRefill at the version boundary:
//  - On steady frames where the source version has not changed, returns immediately (no allocations, no locks, no IPC).
//  - On clean inputs fitting stock capacity with no duplicate IDs and stock table size, passes through to the game's
//    original GradientRefill bit-for-bit and records the observation with kiln.internal.limits.
//  - Otherwise counts distinct nonzero-GUID colour IDs (last-winner deduplication, fixing duplicate-ID handle leaks),
//    prepares the exact hash capacity through kiln.internal.limits (body.gradients), checks RenderTextureLoader and
//    TexHandlePool room before acquiring any texture, builds the complete replacement map using the game's own
//    GradientMapCreateFallible, allocator and linear-probe rule, rolls back every acquired handle on any failure
//    (leaving the old map and old version intact and usable), swaps atomically, releases old handles/buffers once,
//    and publishes the new version last.
//  - When kiln.internal.limits is unavailable or refuses expansion above stock size, keeps stock size and refuses
//    oversized refills cleanly without executing the crashing native insertion.
#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <utility>
#include <vector>

#include "../../core/src/limits_internal.h"
#include "services/kiln_limits_util.hpp"

namespace kiln::gradroom {

inline constexpr size_t kGradientMapBytes = 88;  // kiln-game-value: sigdb body/gradient_map.count_rel (HashMap<u32, u32> ends at count_rel + 4, verified in Layout::valid)
inline constexpr uint64_t kMaxGradientCapacity = 65536;  // kiln-game-value: not a game value: matches limits.def row 3 max_representable
inline constexpr uint64_t kMaxReasonableRows = 1000000;  // kiln-game-value: not a game value: sanity guard against corrupt span count

// Every offset and stock constant comes from sigdb on the running client build.
struct Layout {
    int64_t reg_size = -1;            // body/gradient_reg.size (0x78)
    int64_t reg_render_system = -1;   // body/gradient_reg.render_system (0x08)
    int64_t reg_source = -1;          // body/gradient_reg.source (0x10)
    int64_t reg_map = -1;             // body/gradient_reg.map (0x18)
    int64_t reg_version = -1;         // body/gradient_reg.version (0x70)
    int64_t init_request = -1;        // body/gradient_init.request (32)
    int64_t map_bits = -1;            // relative to reg_map (0x08)
    int64_t map_capacity = -1;        // relative to reg_map (0x10)
    int64_t map_keys = -1;            // relative to reg_map (0x28)
    int64_t map_values = -1;          // relative to reg_map (0x40)
    int64_t map_threshold = -1;       // relative to reg_map (0x50)
    int64_t map_count = -1;           // relative to reg_map (0x54)
    int64_t row_stride = -1;          // body/gradient_row.stride (0x24)
    int64_t row_guid = -1;            // body/gradient_row.guid (0x14)
    uint64_t row_type_hash = 0;       // body/gradient_row.type_hash (0x3002d39d)
    int64_t render_tex_loader = -1;   // body/render.tex_loader (0x16430)
    int64_t render_tex_handles = -1;  // body/render.tex_handles (0x164d0)
    int64_t loader_free_count = -1;   // body/tex_loader.free_count (0x5a0)
    int64_t loader_map = -1;          // body/tex_loader.map (0x5d8)
    int64_t loader_key_shift = -1;    // body/tex_loader.key_shift (5 => 32 B ResourceKey)
    int64_t pool_max_chunks = -1;     // body/tex_pool.max_chunks (0x18)
    int64_t pool_slots_per_chunk = -1;// body/tex_pool.slots_per_chunk (0x40)
    int64_t pool_live_count = -1;     // body/tex_pool.live_count (0x58)

    bool valid() const noexcept {
        if (reg_size < 0 || reg_render_system < 0 || reg_source < 0 || reg_map < 0 || reg_version < 0) return false;
        if (reg_map + static_cast<int64_t>(kGradientMapBytes) > reg_size) return false;
        if (reg_version + 4 > reg_size) return false;
        if (init_request < 16 || init_request > static_cast<int64_t>(kMaxGradientCapacity)) return false;
        if (map_bits < 0 || map_capacity < 0 || map_keys < 0 || map_values < 0 || map_threshold < 0 || map_count < 0)
            return false;
        if (map_bits + 8 > static_cast<int64_t>(kGradientMapBytes) ||
            map_capacity + 8 > static_cast<int64_t>(kGradientMapBytes) ||
            map_keys + 8 > static_cast<int64_t>(kGradientMapBytes) ||
            map_values + 8 > static_cast<int64_t>(kGradientMapBytes) ||
            map_threshold + 4 > static_cast<int64_t>(kGradientMapBytes) ||
            map_count + 4 != static_cast<int64_t>(kGradientMapBytes))
            return false;
        if (row_stride < 20 || row_guid < 4 || row_guid + 16 > row_stride || row_type_hash == 0) return false;
        if (render_tex_loader < 0 || render_tex_handles < 0) return false;
        if (loader_free_count < 0 || loader_map < 0 || loader_key_shift != 5) return false;
        if (pool_max_chunks < 0 || pool_slots_per_chunk < 0 || pool_live_count < 0) return false;
        return true;
    }
};

struct ColorRowSpan {
    uintptr_t data = 0;
    uint64_t count = 0;
};

struct TexResourceKey {
    uint8_t guid[16]{};
    uint64_t type_hash = 0;
    uint64_t pad = 0;
};
// kiln-game-value: sigdb body/tex_loader.key_shift (1 << 5 = 32-byte RenderTextureLoader ResourceKey, checked in Layout::valid)
static_assert(sizeof(TexResourceKey) == 32, "TexResourceKey is 32 bytes (shift 5)");

struct TextureRoom {
    bool known = false;
    uint64_t handle_free = 0;
    uint64_t loader_free = 0;
    uint64_t loader_map_free = 0;
    bool (*is_guid_resident)(const uint8_t guid[16], void* user) = nullptr;
    void* resident_user = nullptr;
};

struct Ops {
    bool (*read_mem)(uintptr_t addr, void* dst, size_t n, void* user) = nullptr;
    bool (*write_mem)(uintptr_t addr, const void* src, size_t n, void* user) = nullptr;
    bool (*get_rows)(uintptr_t source, ColorRowSpan* out_span, uint32_t* out_version, void* user) = nullptr;
    bool (*map_create_fallible)(uintptr_t map_addr, uintptr_t allocator, uint64_t request, uint8_t allow_grow, void* user) = nullptr;
    void (*map_dtor)(uintptr_t map_addr, void* user) = nullptr;
    uint32_t (*tex_acquire)(uintptr_t render_sys, const TexResourceKey& key, void* user) = nullptr;
    void (*tex_release)(uintptr_t render_sys, uint32_t* handle, void* user) = nullptr;
    bool (*call_original)(void* user) = nullptr;
    bool (*query_texture_room)(uintptr_t render_sys, const Layout& layout, TextureRoom* out, void* user) = nullptr;
    void* user = nullptr;
};

enum class RefillOutcome : uint8_t {
    UpToDate = 0,          // source empty or version unchanged: fast-path no-op
    StockPassthrough = 1,  // <= stock, no duplicates, stock capacity: ran original GradientRefill
    Replaced = 2,          // built complete replacement map and swapped atomically
    RefusedByLimits = 3,   // kiln.internal.limits refused expansion; old map/version untouched
    RefusedNoLimits = 4,   // kiln.internal.limits unavailable and demand > current capacity; old untouched
    RefusedTextureRoom = 5,// RenderTextureLoader or TexHandlePool lacks room; old untouched
    AllocationFailed = 6,  // GradientMapCreateFallible failed; old untouched
    TextureAcquireFailed = 7, // TextureAcquire returned 0; all acquired handles rolled back, old untouched
    Unreadable = 8,        // registry, rows or map memory could not be read/written
};

struct RefillStats {
    RefillOutcome outcome = RefillOutcome::UpToDate;
    uint64_t scanned_rows = 0;
    uint64_t distinct_eligible = 0;
    uint64_t target_capacity = 0;
    uint64_t installed_capacity = 0;
    uint64_t installed_buckets = 0;
    uint32_t new_version = 0;
    bool saw_duplicate = false;
    bool expanded = false;
    uint32_t refusal_code = KILN_LIMIT_REFUSAL_NONE;
};

namespace detail {

inline bool is_zero_guid(const uint8_t g[16]) noexcept {
    uint64_t lo = 0, hi = 0;
    std::memcpy(&lo, g, 8);
    std::memcpy(&hi, g + 8, 8);
    return (lo | hi) == 0;
}

template <typename T>
inline bool rd(const Ops& ops, uintptr_t addr, T* out) noexcept {
    return ops.read_mem && addr && ops.read_mem(addr, out, sizeof(T), ops.user);
}

template <typename T>
inline bool wr(const Ops& ops, uintptr_t addr, const T& v) noexcept {
    return ops.write_mem && addr && ops.write_mem(addr, &v, sizeof(T), ops.user);
}

inline KilnStr kstr(const char* s) noexcept { return KilnStr{s, s ? std::strlen(s) : 0}; }

struct GuidKey {
    std::array<uint8_t, 16> bytes{};
    bool operator==(const GuidKey& o) const noexcept { return bytes == o.bytes; }
};

struct GuidHash {
    size_t operator()(const GuidKey& k) const noexcept {
        uint64_t lo = 0, hi = 0;
        std::memcpy(&lo, k.bytes.data(), 8);
        std::memcpy(&hi, k.bytes.data() + 8, 8);
        constexpr uint64_t kHashMix = 0x9e3779b97f4a7c15ull;  // kiln-game-value: not a game value: splitmix64 mixing constant
        return static_cast<size_t>(lo ^ (hi * kHashMix));
    }
};

struct EligibleRow {
    uint32_t color_id = 0;
    std::array<uint8_t, 16> guid{};
};

}  // namespace detail

// Exact engine lookup over a HashMap<u32, u32> built by GradientMapCreate/Fallible (matches body/GradientLookup).
inline uint32_t lookup_in_map(const Ops& ops, const Layout& L, uintptr_t map_addr, uint32_t color_id) noexcept {
    if (!L.valid() || !ops.read_mem || !map_addr) return 0;
    uint32_t count = 0;
    uint64_t cap = 0;
    uintptr_t bits = 0, keys = 0, values = 0;
    if (!detail::rd(ops, map_addr + static_cast<uintptr_t>(L.map_count), &count) || count == 0) return 0;
    if (!detail::rd(ops, map_addr + static_cast<uintptr_t>(L.map_capacity), &cap) || cap == 0 ||
        !kiln::limits_util::is_power_of_two(cap))
        return 0;
    if (!detail::rd(ops, map_addr + static_cast<uintptr_t>(L.map_bits), &bits) || !bits) return 0;
    if (!detail::rd(ops, map_addr + static_cast<uintptr_t>(L.map_keys), &keys) || !keys) return 0;
    if (!detail::rd(ops, map_addr + static_cast<uintptr_t>(L.map_values), &values) || !values) return 0;

    const uint64_t mask = cap - 1;
    uint64_t idx = static_cast<uint64_t>(color_id) & mask;
    for (uint64_t step = 0; step < cap; ++step) {
        uint64_t word = 0;
        if (!detail::rd(ops, bits + static_cast<uintptr_t>((idx >> 6) * 8), &word)) return 0;
        if (((word >> (idx & 63u)) & 1ull) == 0) return 0;
        uint32_t k = 0;
        if (!detail::rd(ops, keys + static_cast<uintptr_t>(idx * 4), &k)) return 0;
        if (k == color_id) {
            uint32_t v = 0;
            return detail::rd(ops, values + static_cast<uintptr_t>(idx * 4), &v) ? v : 0;
        }
        idx = (idx + 1) & mask;
    }
    return 0;
}

// Releases every texture handle a map holds, once each. For a map no registry points at any more.
inline void release_handles(const Ops& ops, const Layout& L, uintptr_t render_sys, uintptr_t map_addr) noexcept {
    uint64_t cap = 0;
    uintptr_t bits = 0, values = 0;
    if (!ops.tex_release || !detail::rd(ops, map_addr + static_cast<uintptr_t>(L.map_capacity), &cap) ||
        cap > 2 * kMaxGradientCapacity || !detail::rd(ops, map_addr + static_cast<uintptr_t>(L.map_bits), &bits) || !bits ||
        !detail::rd(ops, map_addr + static_cast<uintptr_t>(L.map_values), &values) || !values)
        return;
    for (uint64_t w = 0; w < (cap + 63) / 64; ++w) {
        uint64_t word = 0;
        if (!detail::rd(ops, bits + static_cast<uintptr_t>(w * 8), &word)) return;
        for (; word; word &= word - 1) {
            const uint64_t idx = (w << 6) + static_cast<unsigned>(std::countr_zero(word));
            uint32_t h = 0;
            if (idx < cap && detail::rd(ops, values + static_cast<uintptr_t>(idx * 4), &h) && h != 0)
                ops.tex_release(render_sys, &h, ops.user);
        }
    }
}

// Helper to query live RenderTextureLoader + TexHandlePool room directly from RenderSystem memory via Ops::read_mem.
// Populates resident_guids so callers know how many distinct new loader slots a refill actually needs.
inline bool read_texture_room(const Ops& ops, const Layout& L, uintptr_t render_sys, TextureRoom* out,
                              std::vector<std::array<uint8_t, 16>>* resident_guids) noexcept {
    if (!out || !L.valid() || !ops.read_mem || !render_sys) return false;
    *out = TextureRoom{};
    if (resident_guids) resident_guids->clear();

    // 1. TexHandlePool embedded at render_sys + render_tex_handles.
    const uintptr_t pool = render_sys + static_cast<uintptr_t>(L.render_tex_handles);
    uint64_t max_chunks = 0, slots_per_chunk = 0, live_handles = 0;
    if (!detail::rd(ops, pool + static_cast<uintptr_t>(L.pool_max_chunks), &max_chunks) ||
        !detail::rd(ops, pool + static_cast<uintptr_t>(L.pool_slots_per_chunk), &slots_per_chunk) ||
        !detail::rd(ops, pool + static_cast<uintptr_t>(L.pool_live_count), &live_handles))
        return false;
    uint64_t handle_cap = 0;
    if (!kiln::limits_util::checked_mul(max_chunks, slots_per_chunk, &handle_cap)) return false;
    out->handle_free = live_handles <= handle_cap ? (handle_cap - live_handles) : 0;

    // 2. RenderTextureLoader pointer at render_sys + render_tex_loader.
    uintptr_t loader = 0;
    if (!detail::rd(ops, render_sys + static_cast<uintptr_t>(L.render_tex_loader), &loader) || !loader) return false;
    uint64_t loader_free = 0;
    if (!detail::rd(ops, loader + static_cast<uintptr_t>(L.loader_free_count), &loader_free)) return false;
    const uintptr_t lmap = loader + static_cast<uintptr_t>(L.loader_map);
    uint32_t lmap_threshold = 0, lmap_count = 0;
    uint64_t lmap_cap = 0;
    uintptr_t lmap_bits = 0, lmap_keys = 0;
    if (!detail::rd(ops, lmap + static_cast<uintptr_t>(L.map_threshold), &lmap_threshold) ||
        !detail::rd(ops, lmap + static_cast<uintptr_t>(L.map_count), &lmap_count) ||
        !detail::rd(ops, lmap + static_cast<uintptr_t>(L.map_capacity), &lmap_cap) ||
        !detail::rd(ops, lmap + static_cast<uintptr_t>(L.map_bits), &lmap_bits) ||
        !detail::rd(ops, lmap + static_cast<uintptr_t>(L.map_keys), &lmap_keys))
        return false;
    out->loader_free = loader_free;
    out->loader_map_free = lmap_count <= lmap_threshold ? static_cast<uint64_t>(lmap_threshold - lmap_count) : 0;

    // Scan occupied slots of loader_map to collect already-resident gradient GUIDs (at most a few hundred entries).
    if (resident_guids && lmap_count > 0 && lmap_bits && lmap_keys && lmap_cap > 0 && lmap_cap <= kMaxGradientCapacity &&
        kiln::limits_util::is_power_of_two(lmap_cap)) {
        const size_t key_stride = size_t{1} << static_cast<unsigned>(L.loader_key_shift);
        const uint64_t words = (lmap_cap + 63) / 64;
        for (uint64_t w = 0; w < words; ++w) {
            uint64_t bits_word = 0;
            if (!detail::rd(ops, lmap_bits + static_cast<uintptr_t>(w * 8), &bits_word)) break;
            while (bits_word != 0) {
                const unsigned bit = static_cast<unsigned>(std::countr_zero(bits_word));
                bits_word &= (bits_word - 1);
                const uint64_t idx = (w << 6) + bit;
                if (idx >= lmap_cap) break;
                TexResourceKey rk{};
                if (ops.read_mem(lmap_keys + static_cast<uintptr_t>(idx * key_stride), &rk, sizeof(rk), ops.user) &&
                    rk.type_hash == L.row_type_hash && !detail::is_zero_guid(rk.guid)) {
                    std::array<uint8_t, 16> g{};
                    std::memcpy(g.data(), rk.guid, 16);
                    resident_guids->push_back(g);
                }
            }
        }
    }
    out->known = true;
    return true;
}

class RefillEngine {
public:
    static constexpr const char* kLimitKey = "body.gradients";

    void attach_limits(const KilnLimitsInternalApi* limits, KilnOwner owner) noexcept {
        std::lock_guard lk(mu_);
        limits_ = limits;
        owner_ = owner;
    }

    // Main GradientRefill override logic.
    RefillStats on_refill(uintptr_t reg_addr, const Layout& L, const Ops& ops) noexcept {
        RefillStats st{};
        if (!L.valid() || !reg_addr || !ops.read_mem || !ops.write_mem || !ops.get_rows) {
            st.outcome = RefillOutcome::Unreadable;
            return st;
        }

        uintptr_t allocator = 0, render_sys = 0, source = 0;
        uint32_t cur_version = 0;
        if (!detail::rd(ops, reg_addr, &allocator) ||
            !detail::rd(ops, reg_addr + static_cast<uintptr_t>(L.reg_render_system), &render_sys) ||
            !detail::rd(ops, reg_addr + static_cast<uintptr_t>(L.reg_source), &source) ||
            !detail::rd(ops, reg_addr + static_cast<uintptr_t>(L.reg_version), &cur_version)) {
            st.outcome = RefillOutcome::Unreadable;
            return st;
        }

        // Fast path: version unchanged or source has no colour collection yet.
        ColorRowSpan span{};
        uint32_t new_version = 0;
        if (!ops.get_rows(source, &span, &new_version, ops.user) || new_version == cur_version) {
            st.outcome = RefillOutcome::UpToDate;
            st.new_version = cur_version;
            return st;
        }
        st.new_version = new_version;
        st.scanned_rows = span.count;

        const uintptr_t reg_map_addr = reg_addr + static_cast<uintptr_t>(L.reg_map);
        uint32_t cur_threshold = 0;
        if (!detail::rd(ops, reg_map_addr + static_cast<uintptr_t>(L.map_threshold), &cur_threshold)) {
            st.outcome = RefillOutcome::Unreadable;
            return st;
        }
        const uint64_t stock_cap = static_cast<uint64_t>(L.init_request);
        const uint64_t cur_cap = cur_threshold ? static_cast<uint64_t>(cur_threshold) : stock_cap;

        // Validate row span arithmetic and deduplicate distinct eligible colour IDs (last-winner).
        uint64_t total_row_bytes = 0;
        if (span.count > 0 && (!span.data || !kiln::limits_util::checked_mul(span.count, static_cast<uint64_t>(L.row_stride), &total_row_bytes))) {
            st.outcome = RefillOutcome::Unreadable;
            return st;
        }
        if (span.count > kMaxReasonableRows) {
            st.outcome = RefillOutcome::Unreadable;
            return st;
        }

        std::vector<detail::EligibleRow> entries;
        std::unordered_map<uint32_t, size_t> id_to_idx;
        bool saw_duplicate = false;
        try {
            entries.reserve(static_cast<size_t>(std::min<uint64_t>(span.count, 1024ull)));
            id_to_idx.reserve(static_cast<size_t>(std::min<uint64_t>(span.count, 1024ull)));
            for (uint64_t i = 0; i < span.count; ++i) {
                const uintptr_t row = span.data + static_cast<uintptr_t>(i * static_cast<uint64_t>(L.row_stride));
                uint32_t color_id = 0;
                uint8_t guid[16]{};
                if (!detail::rd(ops, row, &color_id) ||
                    !ops.read_mem(row + static_cast<uintptr_t>(L.row_guid), guid, sizeof(guid), ops.user)) {
                    st.outcome = RefillOutcome::Unreadable;
                    return st;
                }
                if (detail::is_zero_guid(guid)) continue;  // transparent or absent gradient: skipped
                auto it = id_to_idx.find(color_id);
                if (it != id_to_idx.end()) {
                    saw_duplicate = true;
                    std::memcpy(entries[it->second].guid.data(), guid, 16);
                } else {
                    detail::EligibleRow er{};
                    er.color_id = color_id;
                    std::memcpy(er.guid.data(), guid, 16);
                    id_to_idx.emplace(color_id, entries.size());
                    entries.push_back(er);
                }
            }
        } catch (...) {
            st.outcome = RefillOutcome::AllocationFailed;
            return st;
        }

        const uint64_t distinct = entries.size();
        st.distinct_eligible = distinct;
        st.saw_duplicate = saw_duplicate;

        const uint32_t instance_id = instance_id_for(reg_addr);
        const KilnLimitScope scope{KILN_LIMIT_SCOPE_INSTANCE, KILN_CAPACITY_NO_WORLD_KIND, 1u, instance_id};
        const KilnLimitsInternalApi* limits = nullptr;
        KilnOwner owner = 0;
        {
            std::lock_guard lk(mu_);
            limits = limits_;
            owner = owner_;
        }

        // Clean game bit-for-bit passthrough: fits stock capacity, map is stock capacity, no duplicate-ID leak.
        if (distinct <= stock_cap && cur_cap == stock_cap && !saw_duplicate && ops.call_original) {
            ops.call_original(ops.user);
            if (limits && limits->observe && owner) {
                KilnLimitObserve obs{};
                obs.size = sizeof(obs);
                obs.flags = KILN_LIMIT_OBSERVE_NONE;
                obs.owner = owner;
                obs.key = detail::kstr(kLimitKey);
                obs.scope = scope;
                obs.readiness = KILN_CAPACITY_VALID;
                obs.stock_capacity = stock_cap;
                obs.effective_capacity = stock_cap;
                obs.game_used = distinct;
                obs.kiln_used = 0;
                obs.reserved = 0;
                obs.phase = detail::kstr("refill");
                limits->observe(&obs, nullptr);
            }
            st.outcome = RefillOutcome::StockPassthrough;
            st.target_capacity = stock_cap;
            st.installed_capacity = stock_cap;
            st.expanded = false;
            return st;
        }

        // Replacement-map path requires the engine map & texture ops.
        if (!allocator || !ops.map_create_fallible || !ops.map_dtor ||
            (distinct > 0 && (!ops.tex_acquire || !ops.tex_release))) {
            st.outcome = RefillOutcome::Unreadable;
            return st;
        }

        // 1. Prepare sizing and admission through kiln.internal.limits.
        const uint64_t game_used = std::min<uint64_t>(distinct, stock_cap);
        const uint64_t kiln_add = distinct > stock_cap ? (distinct - stock_cap) : 0;
        uint64_t ticket = 0;
        uint64_t target_request = cur_cap;

        if (limits && limits->prepare && owner) {
            KilnLimitPrepareRequest req{};
            req.size = sizeof(req);
            req.flags = (distinct <= cur_cap) ? KILN_LIMIT_PREPARE_KEEP_EXISTING : KILN_LIMIT_PREPARE_NONE;
            req.owner = owner;
            req.key = detail::kstr(kLimitKey);
            req.scope = scope;
            req.stock_capacity = stock_cap;
            req.current_capacity = cur_cap;
            req.floor_capacity = stock_cap;
            req.max_capacity = kMaxGradientCapacity;
            req.game_used = game_used;
            req.kiln_used = 0;
            req.reserved = 0;
            req.requested_add = kiln_add;
            req.phase = detail::kstr("refill");

            KilnLimitPrepareReply rep{};
            rep.size = sizeof(rep);
            const KilnResult rc = limits->prepare(&req, &rep);
            if (rc != KILN_OK || rep.admitted == 0 || rep.ticket == 0) {
                st.refusal_code =
                    rep.refusal_code ? rep.refusal_code : static_cast<uint32_t>(KILN_LIMIT_REFUSAL_NOT_EXTENDABLE);
                // Keep stock size: refuse any refill that requires more room than currently allocated.
                st.outcome = RefillOutcome::RefusedByLimits;
                return st;
            }
            ticket = rep.ticket;
            target_request = std::max<uint64_t>(rep.proposed_capacity, distinct);
        } else {
            // Limits service unavailable: stock size stays; refuse anything exceeding current capacity cleanly.
            if (distinct > cur_cap) {
                st.refusal_code = KILN_LIMIT_REFUSAL_NOT_EXTENDABLE;
                st.outcome = RefillOutcome::RefusedNoLimits;
                return st;
            }
            target_request = cur_cap;
        }
        st.target_capacity = target_request;

        const auto cancel_ticket = [&](uint32_t code, const char* why) noexcept {
            st.refusal_code = code;
            if (ticket && limits && limits->cancel && owner) {
                limits->cancel(owner, ticket, code, detail::kstr(why));
                ticket = 0;
            }
        };

        // 2. Check RenderTextureLoader and TexHandlePool room BEFORE acquiring any texture.
        if (distinct > 0 && ops.query_texture_room) {
            TextureRoom tr{};
            if (!ops.query_texture_room(render_sys, L, &tr, ops.user) || !tr.known) {
                cancel_ticket(KILN_LIMIT_REFUSAL_PREREQUISITE_FAILED, "render texture room unreadable");
                st.outcome = RefillOutcome::RefusedTextureRoom;
                return st;
            }
            // Count distinct new GUIDs not already resident in RenderTextureLoader.
            uint64_t new_guids = 0;
            try {
                std::unordered_map<detail::GuidKey, bool, detail::GuidHash> uniq_guids;
                uniq_guids.reserve(entries.size());
                for (const auto& e : entries) {
                    detail::GuidKey gk{e.guid};
                    if (uniq_guids.emplace(gk, true).second) {
                        const bool resident = tr.is_guid_resident && tr.is_guid_resident(e.guid.data(), tr.resident_user);
                        if (!resident) ++new_guids;
                    }
                }
            } catch (...) {
                cancel_ticket(KILN_LIMIT_REFUSAL_BACKING_FAILED, "gradient refill scratch allocation failed");
                st.outcome = RefillOutcome::AllocationFailed;
                return st;
            }
            if (tr.handle_free < distinct || tr.loader_free < new_guids || tr.loader_map_free < new_guids) {
                cancel_ticket(KILN_LIMIT_REFUSAL_PREREQUISITE_FAILED, "render texture pool lacks room");
                st.outcome = RefillOutcome::RefusedTextureRoom;
                return st;
            }
        }

        // 3. Allocate a complete replacement HashMap<u32, u32> using the game's fallible constructor & allocator.
        alignas(16) uint8_t tmp_map[kGradientMapBytes]{};
        const uintptr_t tmp_addr = reinterpret_cast<uintptr_t>(tmp_map);
        if (!ops.map_create_fallible(tmp_addr, allocator, target_request, 0, ops.user)) {
            ops.map_dtor(tmp_addr, ops.user);
            cancel_ticket(KILN_LIMIT_REFUSAL_BACKING_FAILED, "gradient map allocation failed");
            st.outcome = RefillOutcome::AllocationFailed;
            return st;
        }

        uintptr_t tmp_bits = 0, tmp_keys = 0, tmp_values = 0;
        uint64_t tmp_cap = 0;
        uint32_t tmp_threshold = 0, tmp_count = 0;
        if (!detail::rd(ops, tmp_addr + static_cast<uintptr_t>(L.map_bits), &tmp_bits) ||
            !detail::rd(ops, tmp_addr + static_cast<uintptr_t>(L.map_capacity), &tmp_cap) ||
            !detail::rd(ops, tmp_addr + static_cast<uintptr_t>(L.map_keys), &tmp_keys) ||
            !detail::rd(ops, tmp_addr + static_cast<uintptr_t>(L.map_values), &tmp_values) ||
            !detail::rd(ops, tmp_addr + static_cast<uintptr_t>(L.map_threshold), &tmp_threshold) ||
            !detail::rd(ops, tmp_addr + static_cast<uintptr_t>(L.map_count), &tmp_count) ||
            tmp_cap == 0 || !kiln::limits_util::is_power_of_two(tmp_cap) || tmp_threshold < distinct ||
            tmp_count != 0 || (distinct > 0 && (!tmp_bits || !tmp_keys || !tmp_values))) {
            ops.map_dtor(tmp_addr, ops.user);
            cancel_ticket(KILN_LIMIT_REFUSAL_BACKING_FAILED, "gradient map constructor returned invalid storage");
            st.outcome = RefillOutcome::AllocationFailed;
            return st;
        }

        // 4. Acquire textures and insert into tmp_map with the game's exact key & (cap-1) linear-probe rule.
        std::vector<uint64_t> inserted_buckets;
        try {
            inserted_buckets.reserve(entries.size());
        } catch (...) {
            ops.map_dtor(tmp_addr, ops.user);
            cancel_ticket(KILN_LIMIT_REFUSAL_BACKING_FAILED, "gradient refill rollback list allocation failed");
            st.outcome = RefillOutcome::AllocationFailed;
            return st;
        }

        const auto rollback_tmp = [&]() noexcept {
            for (uint64_t bidx : inserted_buckets) {
                uint32_t h = 0;
                if (detail::rd(ops, tmp_values + static_cast<uintptr_t>(bidx * 4), &h) && h != 0) {
                    ops.tex_release(render_sys, &h, ops.user);
                    detail::wr(ops, tmp_values + static_cast<uintptr_t>(bidx * 4), uint32_t{0});
                }
            }
            ops.map_dtor(tmp_addr, ops.user);
        };

        const uint64_t mask = tmp_cap - 1;
        uint32_t populated = 0;
        for (const auto& e : entries) {
            TexResourceKey rk{};
            std::memcpy(rk.guid, e.guid.data(), 16);
            rk.type_hash = L.row_type_hash;
            rk.pad = 0;
            uint32_t handle = ops.tex_acquire(render_sys, rk, ops.user);
            if (handle == 0) {
                rollback_tmp();
                cancel_ticket(KILN_LIMIT_REFUSAL_BACKING_FAILED, "gradient texture acquire failed");
                st.outcome = RefillOutcome::TextureAcquireFailed;
                return st;
            }

            uint64_t idx = static_cast<uint64_t>(e.color_id) & mask;
            bool placed = false;
            for (uint64_t step = 0; step < tmp_cap; ++step) {
                const uintptr_t word_addr = tmp_bits + static_cast<uintptr_t>((idx >> 6) * 8);
                uint64_t word = 0;
                if (!detail::rd(ops, word_addr, &word)) {
                    ops.tex_release(render_sys, &handle, ops.user);
                    rollback_tmp();
                    cancel_ticket(KILN_LIMIT_REFUSAL_BACKING_FAILED, "gradient map write failed");
                    st.outcome = RefillOutcome::Unreadable;
                    return st;
                }
                const uint64_t bit = uint64_t{1} << (idx & 63u);
                if ((word & bit) == 0) {
                    word |= bit;
                    if (!detail::wr(ops, word_addr, word) ||
                        !detail::wr(ops, tmp_keys + static_cast<uintptr_t>(idx * 4), e.color_id) ||
                        !detail::wr(ops, tmp_values + static_cast<uintptr_t>(idx * 4), handle)) {
                        ops.tex_release(render_sys, &handle, ops.user);
                        rollback_tmp();
                        cancel_ticket(KILN_LIMIT_REFUSAL_BACKING_FAILED, "gradient map store failed");
                        st.outcome = RefillOutcome::Unreadable;
                        return st;
                    }
                    inserted_buckets.push_back(idx);
                    ++populated;
                    placed = true;
                    break;
                }
                uint32_t existing_key = 0;
                if (detail::rd(ops, tmp_keys + static_cast<uintptr_t>(idx * 4), &existing_key) &&
                    existing_key == e.color_id) {
                    uint32_t old_handle = 0;
                    if (detail::rd(ops, tmp_values + static_cast<uintptr_t>(idx * 4), &old_handle) && old_handle != 0)
                        ops.tex_release(render_sys, &old_handle, ops.user);
                    if (!detail::wr(ops, tmp_values + static_cast<uintptr_t>(idx * 4), handle)) {
                        ops.tex_release(render_sys, &handle, ops.user);
                        rollback_tmp();
                        cancel_ticket(KILN_LIMIT_REFUSAL_BACKING_FAILED, "gradient map value replace failed");
                        st.outcome = RefillOutcome::Unreadable;
                        return st;
                    }
                    placed = true;
                    break;
                }
                idx = (idx + 1) & mask;
            }
            if (!placed) {
                ops.tex_release(render_sys, &handle, ops.user);
                rollback_tmp();
                cancel_ticket(KILN_LIMIT_REFUSAL_BACKING_FAILED, "gradient map probe table full");
                st.outcome = RefillOutcome::AllocationFailed;
                return st;
            }
        }
        if (!detail::wr(ops, tmp_addr + static_cast<uintptr_t>(L.map_count), populated)) {
            rollback_tmp();
            cancel_ticket(KILN_LIMIT_REFUSAL_BACKING_FAILED, "gradient map count store failed");
            st.outcome = RefillOutcome::Unreadable;
            return st;
        }

        // 5. Publish: the new map's bytes, the version, then the reservation. The old map keeps its handles and storage until
        // all three hold, so a step that fails puts its bytes back and the game goes on with it.
        alignas(16) uint8_t old_map[kGradientMapBytes]{};
        if (!ops.read_mem(reg_map_addr, old_map, sizeof(old_map), ops.user)) {
            rollback_tmp();
            cancel_ticket(KILN_LIMIT_REFUSAL_BACKING_FAILED, "gradient map read failed");
            st.outcome = RefillOutcome::Unreadable;
            return st;
        }
        const uintptr_t version_addr = reg_addr + static_cast<uintptr_t>(L.reg_version);
        const auto restore_old = [&]() noexcept {
            (void)ops.write_mem(reg_map_addr, old_map, sizeof(old_map), ops.user);
            (void)detail::wr(ops, version_addr, cur_version);
            rollback_tmp();
        };
        if (!ops.write_mem(reg_map_addr, tmp_map, sizeof(tmp_map), ops.user) || !detail::wr(ops, version_addr, new_version)) {
            restore_old();
            cancel_ticket(KILN_LIMIT_REFUSAL_BACKING_FAILED, "gradient map publish write failed");
            st.outcome = RefillOutcome::Unreadable;
            return st;
        }

        const bool expanded = tmp_threshold > stock_cap;
        if (ticket && limits && limits->commit && owner) {
            KilnLimitCommit cm{};
            cm.size = sizeof(cm);
            cm.flags = expanded ? KILN_LIMIT_COMMIT_EXPANDED : KILN_LIMIT_COMMIT_NONE;
            cm.owner = owner;
            cm.ticket = ticket;
            cm.actual_capacity = tmp_threshold;
            cm.actual_game_used = game_used;
            cm.actual_kiln_used = kiln_add;
            cm.actual_reserved = 0;
            cm.phase = detail::kstr("refill");
            if (limits->commit(&cm, nullptr) != KILN_OK) {
                restore_old();
                cancel_ticket(KILN_LIMIT_REFUSAL_BACKING_FAILED, "gradient map reservation expired");
                st.outcome = RefillOutcome::RefusedByLimits;
                return st;
            }
            ticket = 0;
        }

        // The old map has no reader now: its handles go one by one, then its storage.
        release_handles(ops, L, render_sys, reinterpret_cast<uintptr_t>(old_map));
        ops.map_dtor(reinterpret_cast<uintptr_t>(old_map), ops.user);

        st.outcome = RefillOutcome::Replaced;
        st.installed_capacity = tmp_threshold;
        st.installed_buckets = tmp_cap;
        st.expanded = expanded;
        return st;
    }

    // Called before ColorGradientRegistry is destroyed: retires the instance handle in kiln.internal.limits.
    void on_destroy(uintptr_t reg_addr) noexcept {
        if (!reg_addr) return;
        uint32_t instance_id = 0;
        const KilnLimitsInternalApi* limits = nullptr;
        KilnOwner owner = 0;
        {
            std::lock_guard lk(mu_);
            auto it = instances_.find(reg_addr);
            if (it == instances_.end()) return;
            instance_id = it->second;
            instances_.erase(it);
            limits = limits_;
            owner = owner_;
        }
        if (limits && limits->end && owner) {
            const KilnLimitScope scope{KILN_LIMIT_SCOPE_INSTANCE, KILN_CAPACITY_NO_WORLD_KIND, 1u, instance_id};
            limits->end(owner, detail::kstr(kLimitKey), &scope);
        }
    }

    void reset_all() noexcept {
        std::vector<uint32_t> ids;
        const KilnLimitsInternalApi* limits = nullptr;
        KilnOwner owner = 0;
        {
            std::lock_guard lk(mu_);
            ids.reserve(instances_.size());
            for (const auto& [_, id] : instances_) ids.push_back(id);
            instances_.clear();
            limits = limits_;
            owner = owner_;
        }
        if (limits && limits->end && owner) {
            for (uint32_t id : ids) {
                const KilnLimitScope scope{KILN_LIMIT_SCOPE_INSTANCE, KILN_CAPACITY_NO_WORLD_KIND, 1u, id};
                limits->end(owner, detail::kstr(kLimitKey), &scope);
            }
        }
    }

    size_t live_instances() const noexcept {
        std::lock_guard lk(mu_);
        return instances_.size();
    }

private:
    uint32_t instance_id_for(uintptr_t reg_addr) noexcept {
        std::lock_guard lk(mu_);
        auto it = instances_.find(reg_addr);
        if (it != instances_.end()) return it->second;
        const uint32_t id = ++next_instance_id_;
        instances_.emplace(reg_addr, id);
        return id;
    }

    mutable std::mutex mu_;
    const KilnLimitsInternalApi* limits_ = nullptr;
    KilnOwner owner_ = 0;
    uint32_t next_instance_id_ = 0;
    std::unordered_map<uintptr_t, uint32_t> instances_;
};

}  // namespace kiln::gradroom
