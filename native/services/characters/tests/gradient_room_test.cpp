// SPDX-License-Identifier: MIT
// Host unit tests for body.gradients (gradient_room_core.h) under ASan/UBSan.
// Exercises a real kiln::limits::LimitsEngine against a simulated ColorGradientRegistry, HashMap<u32, u32>,
// RenderTextureLoader and TexHandlePool matching the exact verified client binary layout.
#include "../gradient_room_core.h"

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <vector>

#include "../../../core/src/services/limits_engine.h"

using namespace kiln::gradroom;

#define CHECK(x)                                                                  \
    do {                                                                          \
        if (!(x)) {                                                               \
            std::fprintf(stderr, "%s:%d: CHECK FAILED: %s\n", __FILE__, __LINE__, \
                         #x);                                                     \
            std::exit(1);                                                         \
        }                                                                         \
    } while (0)

namespace {

// Verified client layout (identical across all 7 client builds 26404966..27410447).
Layout make_layout() {
    Layout L{};
    L.reg_size = 0x78;
    L.reg_render_system = 0x08;
    L.reg_source = 0x10;
    L.reg_map = 0x18;
    L.reg_version = 0x70;
    L.init_request = 32;
    L.map_bits = 0x08;
    L.map_capacity = 0x10;
    L.map_keys = 0x28;
    L.map_values = 0x40;
    L.map_threshold = 0x50;
    L.map_count = 0x54;
    L.row_stride = 0x24;
    L.row_guid = 0x14;
    L.row_type_hash = 0x3002d39dull;
    L.render_tex_loader = 0x16430;
    L.render_tex_handles = 0x164d0;
    L.loader_free_count = 0x5a0;
    L.loader_map = 0x5d8;
    L.loader_key_shift = 5;
    L.pool_max_chunks = 0x18;
    L.pool_slots_per_chunk = 0x40;
    L.pool_live_count = 0x58;
    CHECK(L.valid());
    return L;
}

// Adapter wiring a real kiln::limits::LimitsEngine to KilnLimitsInternalApi.
struct LimitsBridge {
    kiln::limits::LimitsEngine engine{
        [](KilnOwner o) { return o != 0; },
        nullptr,
    };
    bool force_refuse = false;
    bool fail_commit = false;
    static inline LimitsBridge* active = nullptr;

    static KilnResult KILN_CALL fn_lookup(KilnStr k, KilnLimitDescriptor* out) { return active->engine.lookup(k, out); }
    static KilnResult KILN_CALL fn_prepare(const KilnLimitPrepareRequest* r, KilnLimitPrepareReply* out) {
        if (active->force_refuse) {
            const uint32_t sz = out->size;
            std::memset(out, 0, sizeof(*out));
            out->size = sz;
            out->admitted = 0;
            out->refusal_code = KILN_LIMIT_REFUSAL_EXCEEDS_MAX;
            std::snprintf(out->reason, sizeof(out->reason), "forced test refusal");
            return KILN_OK;
        }
        return active->engine.prepare(r, out);
    }
    static KilnResult KILN_CALL fn_commit(const KilnLimitCommit* r, uint64_t* rev) { return active->fail_commit ? static_cast<KilnResult>(KILN_ERR_REVOKED) : active->engine.commit(r, rev); }
    static KilnResult KILN_CALL fn_cancel(KilnOwner o, uint64_t t, uint32_t c, KilnStr why) {
        return active->engine.cancel(o, t, c, why);
    }
    static KilnResult KILN_CALL fn_observe(const KilnLimitObserve* r, uint64_t* rev) {
        return active->engine.observe(r, rev);
    }
    static KilnResult KILN_CALL fn_end(KilnOwner o, KilnStr k, const KilnLimitScope* s) {
        return active->engine.end(o, k, s);
    }

    KilnLimitsInternalApi table{
        {sizeof(KilnLimitsInternalApi), KILN_LIMITS_INTERNAL_VERSION},
        &fn_lookup, &fn_prepare, &fn_commit, &fn_cancel, &fn_observe, &fn_end,
    };

    LimitsBridge() { active = this; }
    ~LimitsBridge() { active = nullptr; }
};

struct ColorRow {
    uint32_t color_id = 0;
    uint8_t pad[0x10]{};
    uint8_t guid[16]{};
};
static_assert(sizeof(ColorRow) == 0x24);

std::array<uint8_t, 16> make_guid(uint32_t seed) {
    std::array<uint8_t, 16> g{};
    if (seed == 0) return g;
    for (int i = 0; i < 4; ++i) {
        const uint32_t v = seed * 0x9e3779b1u + static_cast<uint32_t>(i + 1) * 0x85ebca6bu;
        std::memcpy(g.data() + i * 4, &v, 4);
    }
    return g;
}

ColorRow make_row(uint32_t id, uint32_t guid_seed) {
    ColorRow r{};
    r.color_id = id;
    const auto g = make_guid(guid_seed);
    std::memcpy(r.guid, g.data(), 16);
    return r;
}

struct SimMapStorage {
    std::vector<uint64_t> bits;
    std::vector<uint32_t> keys;
    std::vector<uint32_t> values;
};

struct SimWorld {
    Layout L = make_layout();
    uint32_t source_version = 0;
    std::vector<ColorRow> rows;

    // Track allocated map buffers (ensures every buffer allocated by GradientMapCreateFallible is freed once).
    std::map<uintptr_t, SimMapStorage*> live_maps;
    uint64_t map_alloc_count = 0;
    uint64_t map_free_count = 0;
    bool fail_next_map_alloc = false;

    // Simulated RenderSystem with RenderTextureLoader + TexHandlePool.
    uint64_t handle_max_chunks = 1;
    uint64_t handle_slots_per_chunk = 1024;
    uint64_t loader_capacity = 512;
    uint32_t next_handle = 1;
    std::map<uint32_t, std::array<uint8_t, 16>> live_handles;         // handle -> guid
    std::map<std::array<uint8_t, 16>, uint32_t> loader_refcounts;     // guid -> refcount
    uint64_t total_acquires = 0;
    uint64_t total_releases = 0;
    uint64_t double_releases = 0;
    int fail_acquire_after = -1;  // if >= 0, fail when acquires_in_call reaches this
    int acquires_since_reset = 0;
    uintptr_t fail_write_at = 0;
    bool unknown_pool = false;

    // Backing bytes for simulated RenderSystem + RenderTextureLoader (so read_texture_room reads real engine offsets!).
    std::vector<uint8_t> render_sys_mem;
    std::vector<uint8_t> loader_mem;
    std::vector<uint64_t> loader_map_bits;
    std::vector<TexResourceKey> loader_map_keys;

    // Simulated registries
    uint64_t dummy_allocator = 0x11112222ull;
    uint64_t native_passthrough_calls = 0;
    bool native_crash_triggered = false;

    SimWorld() : render_sys_mem(0x17000, 0), loader_mem(0x700, 0), loader_map_bits(16, 0), loader_map_keys(1024) {
        sync_render_mem();
    }

    ~SimWorld() {
        for (auto& [_, s] : live_maps) delete s;
        live_maps.clear();
    }

    void sync_render_mem() {
        // Write loader pointer at render_sys + 0x16430
        const uintptr_t ld_ptr = reinterpret_cast<uintptr_t>(loader_mem.data());
        std::memcpy(render_sys_mem.data() + L.render_tex_loader, &ld_ptr, 8);
        // Write TexHandlePool fields at render_sys + 0x164d0
        const size_t pool = static_cast<size_t>(L.render_tex_handles);
        const uint64_t live_h = live_handles.size();
        std::memcpy(render_sys_mem.data() + pool + L.pool_max_chunks, &handle_max_chunks, 8);
        std::memcpy(render_sys_mem.data() + pool + L.pool_slots_per_chunk, &handle_slots_per_chunk, 8);
        std::memcpy(render_sys_mem.data() + pool + L.pool_live_count, &live_h, 8);

        // Write RenderTextureLoader free_count and embedded 1024-bucket HashMap at loader + 0x5d8
        const uint64_t used_guids = loader_refcounts.size();
        const uint64_t free_slots = used_guids <= loader_capacity ? (loader_capacity - used_guids) : 0;
        std::memcpy(loader_mem.data() + L.loader_free_count, &free_slots, 8);

        std::fill(loader_map_bits.begin(), loader_map_bits.end(), 0ull);
        std::fill(loader_map_keys.begin(), loader_map_keys.end(), TexResourceKey{});
        size_t slot = 0;
        for (const auto& [g, rc] : loader_refcounts) {
            if (rc == 0 || slot >= loader_map_keys.size()) continue;
            loader_map_bits[slot >> 6] |= (uint64_t{1} << (slot & 63u));
            std::memcpy(loader_map_keys[slot].guid, g.data(), 16);
            loader_map_keys[slot].type_hash = L.row_type_hash;
            loader_map_keys[slot].pad = 0;
            ++slot;
        }
        const size_t lm = static_cast<size_t>(L.loader_map);
        const uintptr_t bits_p = reinterpret_cast<uintptr_t>(loader_map_bits.data());
        const uintptr_t keys_p = reinterpret_cast<uintptr_t>(loader_map_keys.data());
        const uint64_t cap = loader_map_keys.size();
        const uint32_t thresh = static_cast<uint32_t>(loader_capacity);
        const uint32_t cnt = static_cast<uint32_t>(slot);
        std::memcpy(loader_mem.data() + lm + L.map_bits, &bits_p, 8);
        std::memcpy(loader_mem.data() + lm + L.map_capacity, &cap, 8);
        std::memcpy(loader_mem.data() + lm + L.map_keys, &keys_p, 8);
        std::memcpy(loader_mem.data() + lm + L.map_threshold, &thresh, 4);
        std::memcpy(loader_mem.data() + lm + L.map_count, &cnt, 4);
    }

    struct Registry {
        alignas(16) uint8_t bytes[0x78]{};
    };

    void init_registry(Registry& reg) {
        std::memset(reg.bytes, 0, sizeof(reg.bytes));
        const uintptr_t alloc_p = reinterpret_cast<uintptr_t>(&dummy_allocator);
        const uintptr_t rsys_p = reinterpret_cast<uintptr_t>(render_sys_mem.data());
        const uintptr_t src_p = reinterpret_cast<uintptr_t>(this);
        std::memcpy(reg.bytes + 0, &alloc_p, 8);
        std::memcpy(reg.bytes + L.reg_render_system, &rsys_p, 8);
        std::memcpy(reg.bytes + L.reg_source, &src_p, 8);
        CHECK(map_create(reinterpret_cast<uintptr_t>(reg.bytes + L.reg_map), alloc_p, 32, 0));
    }

    void destroy_registry(Registry& reg, RefillEngine& engine) {
        const uintptr_t addr = reinterpret_cast<uintptr_t>(reg.bytes);
        engine.on_destroy(addr);
        reg_clear(addr);
        map_dtor(addr + static_cast<uintptr_t>(L.reg_map));
    }

    bool map_create(uintptr_t map_addr, uintptr_t allocator, uint64_t request, uint8_t /*allow_grow*/) {
        map_dtor(map_addr);
        if (fail_next_map_alloc) {
            fail_next_map_alloc = false;
            return false;
        }
        if (!allocator) return false;
        uint64_t base = std::max<uint64_t>(16, request);
        uint64_t p2 = 1;
        while (p2 < base) p2 <<= 1;
        const uint64_t buckets = p2 * 2;
        auto* st = new SimMapStorage();
        st->bits.assign((buckets + 63) / 64, 0ull);
        st->keys.assign(buckets, 0u);
        st->values.assign(buckets, 0u);
        const uintptr_t bits_p = reinterpret_cast<uintptr_t>(st->bits.data());
        const uintptr_t keys_p = reinterpret_cast<uintptr_t>(st->keys.data());
        const uintptr_t vals_p = reinterpret_cast<uintptr_t>(st->values.data());
        live_maps[bits_p] = st;
        ++map_alloc_count;

        uint8_t* m = reinterpret_cast<uint8_t*>(map_addr);
        std::memset(m, 0, kGradientMapBytes);
        std::memcpy(m + L.map_bits, &bits_p, 8);
        std::memcpy(m + L.map_capacity, &buckets, 8);
        std::memcpy(m + L.map_keys, &keys_p, 8);
        std::memcpy(m + L.map_values, &vals_p, 8);
        const uint32_t thresh = static_cast<uint32_t>(request);
        const uint32_t cnt = 0;
        std::memcpy(m + L.map_threshold, &thresh, 4);
        std::memcpy(m + L.map_count, &cnt, 4);
        return true;
    }

    void map_dtor(uintptr_t map_addr) {
        uint8_t* m = reinterpret_cast<uint8_t*>(map_addr);
        uintptr_t bits_p = 0;
        std::memcpy(&bits_p, m + L.map_bits, 8);
        if (bits_p) {
            auto it = live_maps.find(bits_p);
            CHECK(it != live_maps.end());
            delete it->second;
            live_maps.erase(it);
            ++map_free_count;
        }
        std::memset(m, 0, kGradientMapBytes);
    }

    void reg_clear(uintptr_t reg_addr) {
        uint8_t* m = reinterpret_cast<uint8_t*>(reg_addr + L.reg_map);
        uintptr_t bits_p = 0, vals_p = 0;
        uint64_t cap = 0;
        std::memcpy(&bits_p, m + L.map_bits, 8);
        std::memcpy(&cap, m + L.map_capacity, 8);
        std::memcpy(&vals_p, m + L.map_values, 8);
        if (bits_p && vals_p && cap) {
            auto* bits = reinterpret_cast<uint64_t*>(bits_p);
            auto* vals = reinterpret_cast<uint32_t*>(vals_p);
            for (uint64_t i = 0; i < cap; ++i) {
                if ((bits[i >> 6] >> (i & 63u)) & 1ull) {
                    tex_release(&vals[i]);
                }
            }
            std::memset(bits, 0, ((cap + 63) / 64) * 8);
        }
        const uint32_t zero = 0;
        std::memcpy(m + L.map_count, &zero, 4);
    }

    uint32_t tex_acquire(const TexResourceKey& rk) {
        if (fail_acquire_after >= 0 && acquires_since_reset >= fail_acquire_after) return 0u;
        ++acquires_since_reset;
        ++total_acquires;
        // Verify we never exceed RenderTextureLoader or TexHandlePool room!
        CHECK(live_handles.size() < handle_max_chunks * handle_slots_per_chunk);
        std::array<uint8_t, 16> g{};
        std::memcpy(g.data(), rk.guid, 16);
        const bool already = loader_refcounts.count(g) > 0;
        if (!already) CHECK(loader_refcounts.size() < loader_capacity);
        loader_refcounts[g] += 1;
        const uint32_t h = next_handle++;
        live_handles[h] = g;
        sync_render_mem();
        return h;
    }

    void tex_release(uint32_t* hp) {
        if (!hp || *hp == 0) return;
        const uint32_t h = *hp;
        *hp = 0;
        auto it = live_handles.find(h);
        if (it == live_handles.end()) {
            ++double_releases;
            return;
        }
        const auto g = it->second;
        live_handles.erase(it);
        auto lit = loader_refcounts.find(g);
        CHECK(lit != loader_refcounts.end() && lit->second > 0);
        if (--lit->second == 0) loader_refcounts.erase(lit);
        ++total_releases;
        sync_render_mem();
    }

    // Faithful simulation of unmodified native GradientRefill: crashes (sets flag) if distinct > threshold!
    void run_native_refill(uintptr_t reg_addr) {
        ++native_passthrough_calls;
        reg_clear(reg_addr);
        uint8_t* m = reinterpret_cast<uint8_t*>(reg_addr + L.reg_map);
        uintptr_t bits_p = 0, keys_p = 0, vals_p = 0;
        uint64_t cap = 0;
        uint32_t thresh = 0, cnt = 0;
        std::memcpy(&bits_p, m + L.map_bits, 8);
        std::memcpy(&cap, m + L.map_capacity, 8);
        std::memcpy(&keys_p, m + L.map_keys, 8);
        std::memcpy(&vals_p, m + L.map_values, 8);
        std::memcpy(&thresh, m + L.map_threshold, 4);
        std::memcpy(&cnt, m + L.map_count, 4);
        auto* bits = reinterpret_cast<uint64_t*>(bits_p);
        auto* keys = reinterpret_cast<uint32_t*>(keys_p);
        auto* vals = reinterpret_cast<uint32_t*>(vals_p);

        for (const auto& r : rows) {
            if (kiln::gradroom::detail::is_zero_guid(r.guid)) continue;
            uint64_t idx = r.color_id & (cap - 1);
            bool found = false;
            for (uint64_t s = 0; s < cap; ++s) {
                const bool occ = ((bits[idx >> 6] >> (idx & 63u)) & 1ull) != 0;
                if (!occ) {
                    if (cnt >= thresh) {
                        native_crash_triggered = true;  // NULL deref at mov [rdi], eax!
                        return;
                    }
                    bits[idx >> 6] |= (uint64_t{1} << (idx & 63u));
                    keys[idx] = r.color_id;
                    ++cnt;
                    found = true;
                    break;
                }
                if (keys[idx] == r.color_id) {
                    found = true;
                    break;
                }
                idx = (idx + 1) & (cap - 1);
            }
            if (!found) {
                native_crash_triggered = true;
                return;
            }
            TexResourceKey rk{};
            std::memcpy(rk.guid, r.guid, 16);
            rk.type_hash = L.row_type_hash;
            vals[idx] = tex_acquire(rk);
        }
        std::memcpy(m + L.map_count, &cnt, 4);
        std::memcpy(reinterpret_cast<uint8_t*>(reg_addr + L.reg_version), &source_version, 4);
    }

    struct CallCtx {
        SimWorld* world = nullptr;
        uintptr_t reg_addr = 0;
        std::vector<std::array<uint8_t, 16>> resident;
    };

    Ops make_ops(CallCtx& ctx) {
        Ops ops{};
        ops.read_mem = [](uintptr_t a, void* d, size_t n, void*) {
            if (!a || !d) return false;
            std::memcpy(d, reinterpret_cast<const void*>(a), n);
            return true;
        };
        ops.write_mem = [](uintptr_t a, const void* s, size_t n, void* u) {
            auto* w = static_cast<CallCtx*>(u)->world;
            if (w->fail_write_at == a) {
                w->fail_write_at = 0;
                return false;
            }
            if (!a || !s) return false;
            std::memcpy(reinterpret_cast<void*>(a), s, n);
            return true;
        };
        ops.get_rows = [](uintptr_t /*src*/, ColorRowSpan* out_span, uint32_t* out_ver, void* u) {
            auto* w = static_cast<CallCtx*>(u)->world;
            out_span->data = w->rows.empty() ? 0 : reinterpret_cast<uintptr_t>(w->rows.data());
            out_span->count = w->rows.size();
            *out_ver = w->source_version;
            return true;
        };
        ops.map_create_fallible = [](uintptr_t m, uintptr_t a, uint64_t req, uint8_t g, void* u) {
            return static_cast<CallCtx*>(u)->world->map_create(m, a, req, g);
        };
        ops.map_dtor = [](uintptr_t m, void* u) { static_cast<CallCtx*>(u)->world->map_dtor(m); };
        ops.tex_acquire = [](uintptr_t /*rs*/, const TexResourceKey& k, void* u) {
            return static_cast<CallCtx*>(u)->world->tex_acquire(k);
        };
        ops.tex_release = [](uintptr_t /*rs*/, uint32_t* h, void* u) {
            static_cast<CallCtx*>(u)->world->tex_release(h);
        };
        ops.call_original = [](void* u) {
            auto* c = static_cast<CallCtx*>(u);
            c->world->run_native_refill(c->reg_addr);
            return true;
        };
        ops.query_texture_room = [](uintptr_t rs, const Layout& lay, TextureRoom* out, void* u) {
            auto* c = static_cast<CallCtx*>(u);
            Ops ro{};
            ro.read_mem = [](uintptr_t a, void* d, size_t n, void*) {
                std::memcpy(d, reinterpret_cast<const void*>(a), n);
                return true;
            };
            if (c->world->unknown_pool || !read_texture_room(ro, lay, rs, out, &c->resident)) return false;
            out->is_guid_resident = [](const uint8_t g[16], void* ru) {
                for (const auto& r : *static_cast<const std::vector<std::array<uint8_t, 16>>*>(ru))
                    if (std::memcmp(r.data(), g, 16) == 0) return true;
                return false;
            };
            out->resident_user = &c->resident;
            return true;
        };
        ops.user = &ctx;
        return ops;
    }

    RefillStats refill(RefillEngine& eng, Registry& reg) {
        acquires_since_reset = 0;
        sync_render_mem();
        CallCtx ctx{this, reinterpret_cast<uintptr_t>(reg.bytes), {}};
        Ops ops = make_ops(ctx);
        return eng.on_refill(ctx.reg_addr, L, ops);
    }

    uint32_t lookup(Registry& reg, uint32_t color_id) {
        CallCtx ctx{this, reinterpret_cast<uintptr_t>(reg.bytes), {}};
        Ops ops = make_ops(ctx);
        return lookup_in_map(ops, L, ctx.reg_addr + static_cast<uintptr_t>(L.reg_map), color_id);
    }

    uint32_t version_of(const Registry& reg) const {
        uint32_t v = 0;
        std::memcpy(&v, reg.bytes + L.reg_version, 4);
        return v;
    }
};

void test_native_fault_repro() {
    // Prove the unmodified native GradientRefill crashes at colour 33.
    SimWorld w;
    SimWorld::Registry reg;
    w.init_registry(reg);
    w.source_version = 1;
    for (uint32_t i = 1; i <= 33; ++i) w.rows.push_back(make_row(100 + i, i));
    w.run_native_refill(reinterpret_cast<uintptr_t>(reg.bytes));
    CHECK(w.native_crash_triggered);
    RefillEngine dummy;
    w.destroy_registry(reg, dummy);
    CHECK(w.live_handles.empty() && w.live_maps.empty() && w.double_releases == 0);
}

void test_boundaries_0_31_32_33_64_65() {
    LimitsBridge lb;
    RefillEngine eng;
    eng.attach_limits(&lb.table, 42);
    SimWorld w;
    SimWorld::Registry reg;
    w.init_registry(reg);

    // 0 colours
    w.source_version = 1;
    w.rows.clear();
    auto st = w.refill(eng, reg);
    CHECK(st.outcome == RefillOutcome::StockPassthrough && st.distinct_eligible == 0 && !st.expanded);
    CHECK(w.version_of(reg) == 1 && w.live_handles.empty());

    // Unchanged version -> fast-path UpToDate (zero acquires, zero passthrough)
    const uint64_t prev_pass = w.native_passthrough_calls;
    st = w.refill(eng, reg);
    CHECK(st.outcome == RefillOutcome::UpToDate && w.native_passthrough_calls == prev_pass);

    // 31 colours -> StockPassthrough
    w.source_version = 2;
    w.rows.clear();
    for (uint32_t i = 1; i <= 31; ++i) w.rows.push_back(make_row(1000 + i, i));
    st = w.refill(eng, reg);
    CHECK(st.outcome == RefillOutcome::StockPassthrough && st.distinct_eligible == 31 && !st.expanded);
    CHECK(w.live_handles.size() == 31 && !w.native_crash_triggered);
    for (uint32_t i = 1; i <= 31; ++i) CHECK(w.lookup(reg, 1000 + i) != 0);

    // 32 colours -> StockPassthrough (exact stock boundary)
    w.source_version = 3;
    w.rows.push_back(make_row(1032, 32));
    st = w.refill(eng, reg);
    CHECK(st.outcome == RefillOutcome::StockPassthrough && st.distinct_eligible == 32 && !st.expanded);
    CHECK(w.live_handles.size() == 32 && !w.native_crash_triggered);
    for (uint32_t i = 1; i <= 32; ++i) CHECK(w.lookup(reg, 1000 + i) != 0);

    // 33 colours -> Replaced, 32 -> 64 colours (128 buckets)!
    w.source_version = 4;
    w.rows.push_back(make_row(1033, 33));
    st = w.refill(eng, reg);
    CHECK(st.outcome == RefillOutcome::Replaced && st.distinct_eligible == 33 && st.expanded);
    CHECK(st.installed_capacity == 64 && st.installed_buckets == 128);
    CHECK(w.version_of(reg) == 4 && w.live_handles.size() == 33 && w.live_maps.size() == 1);
    CHECK(!w.native_crash_triggered);
    for (uint32_t i = 1; i <= 33; ++i) {
        const uint32_t h = w.lookup(reg, 1000 + i);
        CHECK(h != 0 && w.live_handles[h] == make_guid(i));
    }
    // Verify public kiln.limits get_room reports exact live room!
    KilnCapacityInfo room{};
    room.size = sizeof(room);
    CHECK(lb.engine.get_room(KilnStr{"body.gradients", 14}, KILN_CAPACITY_NO_WORLD_KIND, &room) == KILN_OK);
    CHECK(room.readiness == KILN_CAPACITY_VALID && room.capacity == 64 && room.game_used == 32 && room.kiln_used == 1 &&
          room.reserved == 0 && (room.flags & KILN_CAPACITY_EXPANDED) != 0);

    // 64 colours -> fits existing 64-colour / 128-bucket map (KEEP_EXISTING: no needless growth when demand fits)
    w.source_version = 5;
    for (uint32_t i = 34; i <= 64; ++i) w.rows.push_back(make_row(1000 + i, i));
    st = w.refill(eng, reg);
    CHECK(st.outcome == RefillOutcome::Replaced && st.distinct_eligible == 64 && st.installed_capacity == 64 &&
          st.installed_buckets == 128);
    CHECK(w.live_handles.size() == 64 && w.live_maps.size() == 1);
    for (uint32_t i = 1; i <= 64; ++i) CHECK(w.lookup(reg, 1000 + i) != 0);

    // 65 colours -> exceeds 64, grows with 1/8 margin (65 + 9 = 74 -> 128 colours / 256 buckets)
    w.source_version = 6;
    w.rows.push_back(make_row(1065, 65));
    st = w.refill(eng, reg);
    CHECK(st.outcome == RefillOutcome::Replaced && st.distinct_eligible == 65 && st.installed_capacity == 128 &&
          st.installed_buckets == 256 && st.expanded);
    CHECK(w.live_handles.size() == 65 && w.live_maps.size() == 1);
    for (uint32_t i = 1; i <= 65; ++i) {
        const uint32_t h = w.lookup(reg, 1000 + i);
        CHECK(h != 0 && w.live_handles[h] == make_guid(i));
    }

    // Teardown: destroys all handles and map buffers and ends instance in limits engine
    w.destroy_registry(reg, eng);
    CHECK(w.live_handles.empty() && w.loader_refcounts.empty() && w.live_maps.empty());
    CHECK(w.double_releases == 0 && w.map_alloc_count == w.map_free_count);
    CHECK(eng.live_instances() == 0);
    CHECK(lb.engine.get_room(KilnStr{"body.gradients", 14}, KILN_CAPACITY_NO_WORLD_KIND, &room) == KILN_OK);
    CHECK(room.readiness == KILN_CAPACITY_NOT_READY);
}

void test_duplicate_id_and_absent_gradient() {
    LimitsBridge lb;
    RefillEngine eng;
    eng.attach_limits(&lb.table, 42);
    SimWorld w;
    SimWorld::Registry reg;
    w.init_registry(reg);

    // 35 rows: 20 transparent/zero-GUID rows + 15 eligible rows with 3 duplicate colorIds (12 distinct).
    w.source_version = 10;
    for (uint32_t i = 1; i <= 20; ++i) w.rows.push_back(make_row(2000 + i, 0));  // all-zero GUID
    for (uint32_t i = 1; i <= 12; ++i) w.rows.push_back(make_row(3000 + i, i));
    // Overwrite colorIds 3001, 3002, 3003 with new GUIDs 901, 902, 903!
    w.rows.push_back(make_row(3001, 901));
    w.rows.push_back(make_row(3002, 902));
    w.rows.push_back(make_row(3003, 903));

    auto st = w.refill(eng, reg);
    CHECK(st.outcome == RefillOutcome::Replaced && st.saw_duplicate && st.distinct_eligible == 12 && !st.expanded);
    CHECK(w.live_handles.size() == 12 && w.total_acquires == 12);  // losing duplicates never acquired/leaked!
    // Zero-GUID colours must not be present
    for (uint32_t i = 1; i <= 20; ++i) CHECK(w.lookup(reg, 2000 + i) == 0);
    // Winning GUIDs must be mapped for 3001..3003
    for (uint32_t i = 1; i <= 3; ++i) {
        const uint32_t h = w.lookup(reg, 3000 + i);
        CHECK(h != 0 && w.live_handles[h] == make_guid(900 + i));
    }

    // Second refill (changed version): 3001 gets yet another texture GUID 999!
    w.source_version = 11;
    w.rows.clear();
    w.rows.push_back(make_row(3001, 999));
    for (uint32_t i = 2; i <= 12; ++i) w.rows.push_back(make_row(3000 + i, i));
    const uint32_t old_h = w.lookup(reg, 3001);
    st = w.refill(eng, reg);
    // Clean non-duplicate 12-colour refill at stock capacity passes through to native GradientRefill bit-for-bit!
    CHECK(st.outcome == RefillOutcome::StockPassthrough && st.distinct_eligible == 12);
    CHECK(w.live_handles.size() == 12 && w.live_handles.count(old_h) == 0);  // old handle released once
    const uint32_t new_h = w.lookup(reg, 3001);
    CHECK(new_h != 0 && new_h != old_h && w.live_handles[new_h] == make_guid(999));

    w.destroy_registry(reg, eng);
    CHECK(w.live_handles.empty() && w.live_maps.empty() && w.double_releases == 0);
}

void test_rollback_after_partial_acquisition_and_alloc_failure() {
    LimitsBridge lb;
    RefillEngine eng;
    eng.attach_limits(&lb.table, 42);
    SimWorld w;
    SimWorld::Registry reg;
    w.init_registry(reg);

    // Seed v1 with 35 colours (expands to 64).
    w.source_version = 1;
    for (uint32_t i = 1; i <= 35; ++i) w.rows.push_back(make_row(500 + i, i));
    auto st = w.refill(eng, reg);
    CHECK(st.outcome == RefillOutcome::Replaced && w.version_of(reg) == 1 && w.live_handles.size() == 35);
    std::map<uint32_t, uint32_t> v1_handles;
    for (uint32_t i = 1; i <= 35; ++i) v1_handles[500 + i] = w.lookup(reg, 500 + i);

    // v2 with 50 colours fails on 20th texture acquisition: all 19 acquired handles rolled back, v1 stays intact!
    w.source_version = 2;
    w.rows.clear();
    for (uint32_t i = 1; i <= 50; ++i) w.rows.push_back(make_row(600 + i, 500 + i));
    w.fail_acquire_after = 19;
    const uint64_t rel_before = w.total_releases;
    st = w.refill(eng, reg);
    w.fail_acquire_after = -1;
    CHECK(st.outcome == RefillOutcome::TextureAcquireFailed);
    CHECK(w.total_releases - rel_before == 19);  // every acquired handle released exactly once!
    CHECK(w.version_of(reg) == 1);               // version NOT updated!
    CHECK(w.live_handles.size() == 35 && w.live_maps.size() == 1);
    for (uint32_t i = 1; i <= 35; ++i) CHECK(w.lookup(reg, 500 + i) == v1_handles[500 + i]);

    // v2 fails map allocation: old v1 stays intact!
    w.fail_next_map_alloc = true;
    st = w.refill(eng, reg);
    CHECK(st.outcome == RefillOutcome::AllocationFailed && w.version_of(reg) == 1);
    CHECK(w.live_handles.size() == 35 && w.live_maps.size() == 1);
    for (uint32_t i = 1; i <= 35; ++i) CHECK(w.lookup(reg, 500 + i) == v1_handles[500 + i]);

    // The old map is still the only owner if any step of publication fails.
    for (auto off : {w.L.reg_map, w.L.reg_version}) {
        w.fail_write_at = reinterpret_cast<uintptr_t>(reg.bytes) + off;
        st = w.refill(eng, reg);
        CHECK(st.outcome == RefillOutcome::Unreadable && w.version_of(reg) == 1);
        CHECK(w.live_handles.size() == 35 && w.live_maps.size() == 1 && !w.double_releases);
        for (uint32_t i = 1; i <= 35; ++i) CHECK(w.lookup(reg, 500 + i) == v1_handles[500 + i]);
    }
    lb.fail_commit = true;
    st = w.refill(eng, reg);
    CHECK(st.outcome == RefillOutcome::RefusedByLimits && w.version_of(reg) == 1);
    CHECK(w.live_handles.size() == 35 && w.live_maps.size() == 1 && !w.double_releases);
    lb.fail_commit = false;
    w.unknown_pool = true;
    const auto before = w.total_acquires;
    st = w.refill(eng, reg);
    CHECK(st.outcome == RefillOutcome::RefusedTextureRoom && w.total_acquires == before);
    w.unknown_pool = false;

    // Retry v2 now succeeds!
    st = w.refill(eng, reg);
    CHECK(st.outcome == RefillOutcome::Replaced && w.version_of(reg) == 2 && w.live_handles.size() == 50);
    for (uint32_t i = 1; i <= 50; ++i) CHECK(w.lookup(reg, 600 + i) != 0);

    w.destroy_registry(reg, eng);
    CHECK(w.live_handles.empty() && w.live_maps.empty() && w.double_releases == 0);
}

void test_texture_room_refusal_and_resident_reuse() {
    LimitsBridge lb;
    RefillEngine eng;
    eng.attach_limits(&lb.table, 42);
    SimWorld w;
    w.loader_capacity = 40;  // tight loader pool!
    SimWorld::Registry reg;
    w.init_registry(reg);

    // First refill: 35 distinct GUIDs -> fits 40 loader slots!
    w.source_version = 1;
    for (uint32_t i = 1; i <= 35; ++i) w.rows.push_back(make_row(100 + i, i));
    auto st = w.refill(eng, reg);
    CHECK(st.outcome == RefillOutcome::Replaced && w.loader_refcounts.size() == 35);

    // Second refill: 10 brand-new GUIDs (needs 10 loader slots, only 5 free) -> refused BEFORE acquiring any!
    w.source_version = 2;
    w.rows.clear();
    for (uint32_t i = 1; i <= 35; ++i) w.rows.push_back(make_row(100 + i, i));
    for (uint32_t i = 36; i <= 45; ++i) w.rows.push_back(make_row(100 + i, i));
    const uint64_t acq_before = w.total_acquires;
    st = w.refill(eng, reg);
    CHECK(st.outcome == RefillOutcome::RefusedTextureRoom && st.refusal_code == KILN_LIMIT_REFUSAL_PREREQUISITE_FAILED);
    CHECK(w.total_acquires == acq_before && w.version_of(reg) == 1 && w.live_handles.size() == 35);

    // Third refill: 35 already-resident GUIDs + only 3 new GUIDs (needs 3 <= 5 free!) -> SUCCEEDS!
    w.source_version = 3;
    w.rows.clear();
    for (uint32_t i = 1; i <= 38; ++i) w.rows.push_back(make_row(100 + i, i));
    st = w.refill(eng, reg);
    CHECK(st.outcome == RefillOutcome::Replaced && w.version_of(reg) == 3 && w.live_handles.size() == 38);

    // Fourth refill: handle pool full (lower handle capacity so overlap doesn't fit) -> refused BEFORE acquiring!
    w.handle_slots_per_chunk = 50;  // 38 live -> only 12 free handles, need 38 for replacement overlap
    w.source_version = 4;
    const uint64_t acq_before2 = w.total_acquires;
    st = w.refill(eng, reg);
    CHECK(st.outcome == RefillOutcome::RefusedTextureRoom && w.total_acquires == acq_before2 && w.version_of(reg) == 3);

    w.destroy_registry(reg, eng);
    CHECK(w.live_handles.empty() && w.live_maps.empty() && w.double_releases == 0);
}

void test_missing_or_refusing_limits_and_two_instances() {
    // 1. Missing kiln.internal.limits service: <=32 works at stock size, 33 refused cleanly without crashing!
    {
        RefillEngine eng;  // no limits attached
        SimWorld w;
        SimWorld::Registry reg;
        w.init_registry(reg);

        w.source_version = 1;
        for (uint32_t i = 1; i <= 32; ++i) w.rows.push_back(make_row(i, i));
        auto st = w.refill(eng, reg);
        CHECK(st.outcome == RefillOutcome::StockPassthrough && w.live_handles.size() == 32);

        w.source_version = 2;
        w.rows.push_back(make_row(33, 33));
        st = w.refill(eng, reg);
        CHECK(st.outcome == RefillOutcome::RefusedNoLimits && !w.native_crash_triggered);
        CHECK(w.version_of(reg) == 1 && w.live_handles.size() == 32);

        w.destroy_registry(reg, eng);
        CHECK(w.live_handles.empty() && w.live_maps.empty());
    }

    // 2. Refusing kiln.internal.limits + two concurrent instances (pre-game + in-game client)
    {
        LimitsBridge lb;
        RefillEngine eng;
        eng.attach_limits(&lb.table, 42);
        SimWorld w;
        SimWorld::Registry reg_a, reg_b;
        w.init_registry(reg_a);
        w.init_registry(reg_b);

        w.source_version = 1;
        for (uint32_t i = 1; i <= 40; ++i) w.rows.push_back(make_row(i, i));

        lb.force_refuse = true;
        auto st = w.refill(eng, reg_a);
        CHECK(st.outcome == RefillOutcome::RefusedByLimits && !w.native_crash_triggered && w.version_of(reg_a) == 0);

        lb.force_refuse = false;
        st = w.refill(eng, reg_a);
        CHECK(st.outcome == RefillOutcome::Replaced && st.installed_capacity == 64 && w.version_of(reg_a) == 1);
        auto st_b = w.refill(eng, reg_b);
        CHECK(st_b.outcome == RefillOutcome::Replaced && st_b.installed_capacity == 64 && w.version_of(reg_b) == 1);
        CHECK(eng.live_instances() == 2 && w.live_handles.size() == 80 && w.loader_refcounts.size() == 40);

        w.destroy_registry(reg_a, eng);
        CHECK(eng.live_instances() == 1 && w.live_handles.size() == 40 && w.loader_refcounts.size() == 40);
        // Recreate instance at same address as reg_a -> gets fresh instance_id and works cleanly!
        w.init_registry(reg_a);
        st = w.refill(eng, reg_a);
        CHECK(st.outcome == RefillOutcome::Replaced && eng.live_instances() == 2);

        w.destroy_registry(reg_a, eng);
        w.destroy_registry(reg_b, eng);
        CHECK(eng.live_instances() == 0 && w.live_handles.empty() && w.loader_refcounts.empty() && w.live_maps.empty());
        CHECK(w.double_releases == 0 && w.map_alloc_count == w.map_free_count);
    }
}

}  // namespace

int main() {
    test_native_fault_repro();
    test_boundaries_0_31_32_33_64_65();
    test_duplicate_id_and_absent_gradient();
    test_rollback_after_partial_acquisition_and_alloc_failure();
    test_texture_room_refusal_and_resident_reuse();
    test_missing_or_refusing_limits_and_two_instances();
    std::printf("gradient_room_test ok\n");
    return 0;
}
