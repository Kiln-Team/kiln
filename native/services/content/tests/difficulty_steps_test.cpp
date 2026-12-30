// SPDX-License-Identifier: MIT
// Host test for LIMITS.md row 39 (ui.difficulty.steps, PROOF-menus.md):
//   - real kiln::limits::LimitsEngine (no yes-to-everything stand-in)
//   - real boot_bridge.cpp private preview, expansion staging and stock-32 failure replay over keen::FbUiBundle
//   - real BaseDynamicArray<float, 32> Copy / CopyCtor / Assign / OptAssign / ItemAssign / Free / Panel lifecycle
//   - 4-block pre-reserved slab allocator (zero fallback OS allocations, 4 distinct concurrent addresses, zero leaks)
//   - all edge counts (0, 1, 17, 31, 32, 33, 59, 64, 65, 129, 166, 217, 256, 257, 4096, 4097), all 27 sliders,
//     durability/worldRefreshTime permanent 32 cap, excluded callers, every failure injection, second open & second world.
#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "../../../core/src/services/limits_engine.h"
#include "../gamedata.h"
#include "../registry/boot_hooks.h"
#include "../registry/difficulty_steps.h"
#include "../registry/difficulty_steps_core.h"
#include "../registry/schema_ir.h"
#include "../registry/stage.h"

namespace kc::rbtest {
extern const char* const kUiOptions[29];
void ui_bundle_types();
std::vector<uint8_t> ui_bundle_bytes();
std::vector<float> ui_steps(size_t i);
}  // namespace kc::rbtest

namespace {

using namespace kc::registry;
using namespace kc::registry::difficulty_steps;

int g_checks = 0;
int g_failures = 0;

void check(bool ok, const std::string& what) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
    }
}

// ---- Real kiln::limits::LimitsEngine fixture ----
struct RealLimitsFixture {
    std::unique_ptr<kiln::limits::LimitsEngine> engine;
    KilnLimitsInternalApi api{};
    bool owner_alive = true;
    bool force_prepare_deny = false;
    bool force_stale_commit = false;
    uint32_t prepares = 0;
    uint32_t commits = 0;
    uint32_t cancels = 0;

    static RealLimitsFixture*& active() {
        static RealLimitsFixture* cur = nullptr;
        return cur;
    }

    RealLimitsFixture() {
        engine = std::make_unique<kiln::limits::LimitsEngine>(
            [](KilnOwner o) { return o != 0 && (!active() || active()->owner_alive); }, nullptr);
        kiln::limits::EngineMeta meta{};
        meta.side = KILN_SIDE_CLIENT;
        meta.boot_id = "diff-steps-test";
        meta.kiln_version = "test";
        engine->set_meta(meta);

        api.header = {sizeof api, KILN_LIMITS_INTERNAL_VERSION};
        api.lookup = [](KilnStr key, KilnLimitDescriptor* out) -> KilnResult {
            return active()->engine->lookup(key, out);
        };
        api.prepare = [](const KilnLimitPrepareRequest* req, KilnLimitPrepareReply* out) -> KilnResult {
            auto* f = active();
            ++f->prepares;
            if (f->force_prepare_deny) {
                const uint32_t sz = out->size;
                std::memset(out, 0, sizeof *out);
                out->size = sz;
                out->admitted = 0;
                out->refusal_code = KILN_LIMIT_REFUSAL_NOT_EXTENDABLE;
                std::snprintf(out->reason, sizeof out->reason, "injected prepare refusal");
                return KILN_OK;
            }
            return f->engine->prepare(req, out);
        };
        api.commit = [](const KilnLimitCommit* cm, uint64_t* rev) -> KilnResult {
            auto* f = active();
            ++f->commits;
            if (f->force_stale_commit) return KILN_ERR_INVALID_ARGUMENT;
            return f->engine->commit(cm, rev);
        };
        api.cancel = [](KilnOwner o, uint64_t ticket, uint32_t code, KilnStr why) -> KilnResult {
            ++active()->cancels;
            return active()->engine->cancel(o, ticket, code, why);
        };
        api.observe = [](const KilnLimitObserve* obs, uint64_t* rev) -> KilnResult {
            return active()->engine->observe(obs, rev);
        };
        api.end = [](KilnOwner o, KilnStr key, const KilnLimitScope* sc) -> KilnResult {
            return active()->engine->end(o, key, sc);
        };
        active() = this;
    }

    ~RealLimitsFixture() {
        if (active() == this) active() = nullptr;
    }
};

// ---- Synthetic executable code & hook fixture ----
struct SyntheticCodeFixture {
    static constexpr uintptr_t kBase = 0x140000000ull;
    static constexpr uintptr_t kCopyAddr = kBase + 0x10000;
    static constexpr uintptr_t kGrowAddr = kBase + 0x10200;
    static constexpr uintptr_t kSiteBase = kBase + 0x20000;

    std::array<uintptr_t, kVerifiedSiteCount> sites{};
    std::map<uintptr_t, std::array<uint8_t, 5>> orig_bytes;
    std::map<uintptr_t, uint32_t> code_states;
    bool hook_installed = false;
    bool fail_install = false;
    bool foreign_after_install = false;
    bool corrupt_site_during_install = false;
    uint32_t install_calls = 0;
    uint32_t revoke_calls = 0;

    SyntheticCodeFixture() {
        code_states[kCopyAddr] = Controller::kCodeOriginal;
        for (size_t i = 0; i < kVerifiedSiteCount; ++i) {
            const uintptr_t s = kSiteBase + i * 0x40;
            sites[i] = s;
            std::array<uint8_t, 5> b{};
            b[0] = 0xE8u;
            const int32_t disp = static_cast<int32_t>(static_cast<intptr_t>(kCopyAddr) - static_cast<intptr_t>(s + 5));
            std::memcpy(b.data() + 1, &disp, 4);
            orig_bytes[s] = b;
            code_states[s] = Controller::kCodeOriginal;
        }
    }

    HookOps ops() {
        HookOps h{};
        h.user = this;
        h.read_original = [](uintptr_t addr, void* dst, size_t n, void* u) -> bool {
            auto* f = static_cast<SyntheticCodeFixture*>(u);
            auto it = f->orig_bytes.find(addr);
            if (it == f->orig_bytes.end() || n != 5) return false;
            std::memcpy(dst, it->second.data(), 5);
            return true;
        };
        h.code_state_is = [](uintptr_t addr, size_t, uint32_t expected, void* u) -> bool {
            auto* f = static_cast<SyntheticCodeFixture*>(u);
            auto it = f->code_states.find(addr);
            return it != f->code_states.end() && it->second == expected;
        };
        h.install_copy_hook = [](uintptr_t target, void* u) -> bool {
            auto* f = static_cast<SyntheticCodeFixture*>(u);
            ++f->install_calls;
            if (f->fail_install || target != kCopyAddr) return false;
            f->hook_installed = true;
            f->code_states[kCopyAddr] = f->foreign_after_install ? 2u : Controller::kCodeManaged;
            if (f->corrupt_site_during_install) f->code_states[f->sites[5]] = 2u;
            return true;
        };
        h.revoke_copy_hook = [](void* u) {
            auto* f = static_cast<SyntheticCodeFixture*>(u);
            ++f->revoke_calls;
            f->hook_installed = false;
            f->code_states[kCopyAddr] = Controller::kCodeOriginal;
        };
        return h;
    }

    Controller::Qualification qual(int64_t cfg_steps = 0x78) const {
        Controller::Qualification q{};
        q.layout = Layout{cfg_steps, 0x10, 0x20, 32, 32, 0x28, 8, 16};
        q.copy_addr = kCopyAddr;
        q.grow_addr = kGrowAddr;
        q.call_sites = sites;
        return q;
    }
};

// ---- Injectable OS backing for OOM on exact block index ----
struct CountingBacking {
    int fail_at = -1;  // 0-based allocation index to fail (-1 = never fail)
    int allocs = 0;
    int frees = 0;
    std::set<void*> live;

    Backing ops() {
        return Backing{
            [](size_t size, size_t align, void* u) -> void* {
                auto* b = static_cast<CountingBacking*>(u);
                const int idx = b->allocs++;
                if (idx == b->fail_at) return nullptr;
                void* p = ::operator new(size, std::align_val_t{align}, std::nothrow);
                if (p) b->live.insert(p);
                return p;
            },
            [](void* ptr, size_t align, void* u) {
                auto* b = static_cast<CountingBacking*>(u);
                if (!ptr) return;
                assert(b->live.erase(ptr) == 1);
                ++b->frees;
                ::operator delete(ptr, std::align_val_t{align});
            },
            this,
        };
    }
};

// ---- Exact native BaseDynamicArray<float, 32> & SliderConfig / Item / Focus simulation ----
// Layout verified by limits_3_menus_sigdb_test.py: +0 data, +8 count, +16 cap, +24 grow, +32 alloc, +40 float[32].
struct NativeFloatArray {
    float* data = nullptr;
    uint64_t count = 0;
    uint64_t capacity = 32;
    uintptr_t grow = 0;
    uint64_t alloc_word = 0;
    float inline_buf[32]{};

    void init_fresh(uintptr_t grow_addr) {
        data = inline_buf;
        count = 0;
        capacity = 32;
        grow = grow_addr;
        alloc_word = 0;
        std::memset(inline_buf, 0, sizeof inline_buf);
    }

    bool is_inline() const { return data == inline_buf; }
};
static_assert(offsetof(NativeFloatArray, capacity) == 0x10);
static_assert(offsetof(NativeFloatArray, grow) == 0x18);
static_assert(offsetof(NativeFloatArray, alloc_word) == 0x20);
static_assert(offsetof(NativeFloatArray, inline_buf) == 0x28);

struct alignas(16) NativeSliderConfig {
    uint8_t prefix[0x78]{};
    NativeFloatArray steps;
};
static_assert(offsetof(NativeSliderConfig, steps) == 0x78);

// Exact engine BaseDynamicArray<float, 32>::Resize (0x39c8f0) semantics:
// Allocates new storage BEFORE freeing old storage; traps if alloc_word & ~1 == 0 and new_cap > 32!
bool native_resize(NativeFloatArray& arr, uint64_t new_cap, bool allow_fail, bool* hit_fatal = nullptr) {
    if (new_cap == 0) {
        if (!arr.is_inline() && arr.data) {
            const uintptr_t iface_addr = static_cast<uintptr_t>(arr.alloc_word & ~uint64_t{1});
            assert(iface_addr != 0);
            auto** vtbl = *reinterpret_cast<void***>(iface_addr);
            using FreeFn = void (*)(void*, void*, uint8_t);
            reinterpret_cast<FreeFn>(vtbl[2])(reinterpret_cast<void*>(iface_addr), arr.data, 0);
        }
        arr.data = arr.inline_buf;
        arr.count = 0;
        arr.capacity = 32;
        return true;
    }
    if (new_cap <= arr.capacity) return true;
    if (new_cap <= 32) {
        arr.capacity = 32;
        return true;
    }
    uint64_t pow2 = 32;
    while (pow2 < new_cap) pow2 <<= 1;

    const uintptr_t iface_addr = static_cast<uintptr_t>(arr.alloc_word & ~uint64_t{1});
    if (!iface_addr) {
        if (hit_fatal) *hit_fatal = true;
        if (!allow_fail) return false;
        return false;
    }
    auto** vtbl = *reinterpret_cast<void***>(iface_addr);
    using AllocFn = void* (*)(void*, size_t, size_t, uint8_t, uint8_t);
    using FreeFn = void (*)(void*, void*, uint8_t);
    // Native Resize ALWAYS allocates new storage BEFORE freeing old storage!
    void* fresh = reinterpret_cast<AllocFn>(vtbl[1])(reinterpret_cast<void*>(iface_addr),
                                                     static_cast<size_t>(pow2 * 4), 16, allow_fail ? 4 : 0, 0);
    if (!fresh) {
        if (hit_fatal && !allow_fail) *hit_fatal = true;
        return false;
    }
    if (arr.count > 0) std::memcpy(fresh, arr.data, static_cast<size_t>(arr.count * 4));
    float* old_ptr = arr.data;
    const bool was_inline = arr.is_inline();
    arr.data = static_cast<float*>(fresh);
    arr.capacity = pow2;
    if (!was_inline && old_ptr) {
        reinterpret_cast<FreeFn>(vtbl[2])(reinterpret_cast<void*>(iface_addr), old_ptr, 0);
    }
    return true;
}

// Native ui/DifficultyStepsCopy: runs our entry hook first, then native copy (grows if span.size() > 32).
bool native_copy(Controller& ctrl, uintptr_t caller_pc, NativeSliderConfig& cfg, const std::vector<float>& span,
                 bool* hit_fatal = nullptr) {
    MemoryOps mem{
        [](uintptr_t addr, void* dst, size_t n, void*) {
            std::memcpy(dst, reinterpret_cast<const void*>(addr), n);
            return true;
        },
        [](uintptr_t addr, const void* src, size_t n, void*) {
            std::memcpy(reinterpret_cast<void*>(addr), src, n);
            return true;
        },
        nullptr,
    };
    (void)ctrl.handle_copy_entry(caller_pc, reinterpret_cast<uintptr_t>(&cfg), mem);
    if (span.size() > cfg.steps.capacity) {
        if (!native_resize(cfg.steps, span.size(), false, hit_fatal)) return false;
    }
    if (!span.empty()) std::memcpy(cfg.steps.data, span.data(), span.size() * sizeof(float));
    cfg.steps.count = span.size();
    return true;
}

// Native CopyCtor (0xcb63a0): propagates src.alloc_word EVEN for inline copies, then allocates & copies!
bool native_copy_ctor(NativeFloatArray& dst, const NativeFloatArray& src, uintptr_t grow_addr, bool* hit_fatal = nullptr) {
    dst.init_fresh(grow_addr);
    dst.alloc_word = src.alloc_word;  // key invariant verified in PROOF-menus.md!
    if (src.count > dst.capacity) {
        if (!native_resize(dst, src.count, false, hit_fatal)) return false;
    }
    if (src.count > 0) std::memcpy(dst.data, src.data, static_cast<size_t>(src.count * 4));
    dst.count = src.count;
    return true;
}

// Native Assign (0xce8a10): preserves dst.alloc_word; grows dst if src.count > dst.capacity (allocates BEFORE freeing old!).
bool native_assign(NativeFloatArray& dst, const NativeFloatArray& src, bool* hit_fatal = nullptr) {
    if (src.count > dst.capacity) {
        if (!native_resize(dst, src.count, false, hit_fatal)) return false;
    }
    if (src.count > 0) std::memcpy(dst.data, src.data, static_cast<size_t>(src.count * 4));
    dst.count = src.count;
    return true;
}

struct NativeOptionalItem {
    bool has_value = false;
    NativeFloatArray steps;
    void init_empty(uintptr_t grow_addr) {
        has_value = false;
        steps.init_fresh(grow_addr);
    }
    void destroy() {
        if (has_value) {
            native_resize(steps, 0, false);
            has_value = false;
        }
    }
};

// Native ItemAssign (panel focus replacement: slider -> slider or checkbox/disengaged -> slider -> checkbox).
bool native_item_assign(NativeOptionalItem& focus, const NativeOptionalItem& incoming, uintptr_t grow_addr,
                        bool* hit_fatal = nullptr) {
    if (!incoming.has_value) {
        focus.destroy();
        return true;
    }
    if (!focus.has_value) {
        focus.has_value = true;
        return native_copy_ctor(focus.steps, incoming.steps, grow_addr, hit_fatal);
    }
    return native_assign(focus.steps, incoming.steps, hit_fatal);
}

// Helpers for boot_bridge tests.
map::RegistryMap shipped(const std::string& registry) {
    const std::string here = __FILE__;
    std::ifstream in(here.substr(0, here.rfind('/')) + "/../../../../regmap/common/" + registry + ".json");
    std::stringstream text;
    text << in.rdbuf();
    map::RegistryMap m;
    std::vector<std::string> errs;
    if (!map::load_common(map::json::parse(text.str()), &m, &errs) || !errs.empty())
        throw std::runtime_error("shipped regmap failed for " + registry);
    return m;
}

Value float_list(size_t n, float start = 0.25f, float step = 0.05f) {
    std::vector<Value> v;
    v.reserve(n);
    for (size_t i = 0; i < n; ++i) v.push_back(Value::number(start + step * static_cast<float>(i)));
    return Value::of_list(std::move(v));
}

ChainRow replace_row(const std::string& mod, const Value& v, uint32_t n = 0) {
    ChainRow c;
    c.kind = WriterKind::Registry;
    c.mod = c.who = mod;
    c.source = "content/" + mod + ".json";
    c.stage = Stage::Alter;
    c.n = n;
    c.list = ListOp::Replace;
    c.list_values = v.list;
    return c;
}

ChainRow append_row(const std::string& mod, const Value& v, uint32_t n = 0) {
    ChainRow c;
    c.kind = WriterKind::Registry;
    c.mod = c.who = mod;
    c.source = "content/" + mod + ".json";
    c.stage = Stage::Alter;
    c.n = n;
    c.list = ListOp::Append;
    c.list_values = v.list;
    return c;
}

ChainRow clear_row(const std::string& mod, uint32_t n = 0) {
    ChainRow c;
    c.kind = WriterKind::Registry;
    c.mod = c.who = mod;
    c.source = "content/" + mod + ".json";
    c.stage = Stage::Alter;
    c.n = n;
    c.list = ListOp::Clear;
    return c;
}

// ---- Test 1: Edge numbers, real LimitsEngine sizing & peak-only contract ----
void test_edge_numbers_and_real_limits() {
    struct EdgeCase {
        uint64_t n;
        bool want_ok;
        uint64_t want_cap;
        bool want_hook;
    };
    const EdgeCase cases[] = {
        {1, true, 32, false},      {17, true, 32, false},     {31, true, 32, false},
        {32, true, 32, false},     {33, true, 64, true},      {59, true, 64, true},
        {64, true, 64, true},      {65, true, 128, true},     {129, true, 256, true},
        {166, true, 256, true},    {217, true, 256, true},    {256, true, 256, true},
        {257, true, 512, true},    {4096, true, 4096, true},  {4097, false, 32, false},
    };

    for (const auto& tc : cases) {
        RealLimitsFixture lim;
        SyntheticCodeFixture code;
        CountingBacking back;
        Controller ctrl;
        std::string why;
        check(ctrl.qualify(code.qual(), code.ops(), &lim.api, 7, back.ops(), &why),
              "qualify succeeds for n=" + std::to_string(tc.n) + " (" + why + ")");

        PlanRequest req{};
        req.max_steps = tc.n;
        req.contributors.push_back({"fine-sliders", tc.n});
        const PlanOutcome res = ctrl.stage_and_commit(req);
        check(res.ok == tc.want_ok && res.capacity == tc.want_cap,
              "edge n=" + std::to_string(tc.n) + ": ok=" + std::to_string(res.ok) + " cap=" + std::to_string(res.capacity));
        check(code.hook_installed == tc.want_hook && ctrl.active() == tc.want_hook,
              "edge n=" + std::to_string(tc.n) + ": hook/active matches clean-game invariant");
        if (!tc.want_hook) {
            check(back.allocs == 0 && back.live.empty() && code.install_calls == 0 && lim.prepares == 0,
                  "clean/rejected n=" + std::to_string(tc.n) + ": zero allocations, zero hooks, zero tickets");
        } else {
            check(back.allocs == 4 && back.live.size() == 4 && code.install_calls == 1 &&
                      lim.prepares == 1 && lim.commits == 1 && lim.cancels == 0,
                  "expanded n=" + std::to_string(tc.n) + ": 4 blocks, 1 hook, 1 prepare+commit");
            // Peak-only limit must NOT advertise live room via public get_room (not_ready zeros capacity,
            // sets EXPANDED flag; backed effectiveCapacity & peakUsed appear in snapshot_json).
            KilnCapacityInfo info{};
            info.size = sizeof info;
            const KilnResult gr = lim.engine->get_room(KilnStr{"ui.difficulty.steps", 19},
                                                       KILN_CAPACITY_NO_WORLD_KIND, &info);
            const std::string snap = lim.engine->snapshot_json();
            check(gr == KILN_OK && info.readiness == KILN_CAPACITY_NOT_READY && info.capacity == 0 &&
                      (info.flags & KILN_CAPACITY_EXPANDED) != 0 &&
                      snap.find("\"effectiveCapacity\":" + std::to_string(tc.want_cap)) != std::string::npos &&
                      snap.find("\"peakUsed\":" + std::to_string(tc.n)) != std::string::npos,
                  "peak-only ui.difficulty.steps reports NotReady with backed capacity in snapshot");
            check(release_idle_slab(ctrl.slab()) && back.live.empty(),
                  "releasing idle slab frees all 4 blocks cleanly");
        }
    }
}

// ---- Test 2: Four concurrent overlapping blocks, short->long focus, excluded callers, 2nd open & 2nd world ----
void test_native_panel_lifecycle_and_four_blocks() {
    RealLimitsFixture lim;
    SyntheticCodeFixture code;
    CountingBacking back;
    Controller ctrl;
    check(ctrl.qualify(code.qual(), code.ops(), &lim.api, 7, back.ops()), "qualify panel lifecycle");
    const PlanOutcome sr = ctrl.stage_and_commit({217, {{"fine-sliders", 217}}, false});
    check(sr.ok && sr.capacity == 256 && back.allocs == 4, "staged 256-step slab (4 x 1 KiB)");

    // Verify all 27 verified call sites seed the allocator word, and 7 excluded callers pass straight through.
    const std::vector<float> s17(17, 1.0f), s59(59, 0.5f), s217(217, 0.25f), s1(1, 2.0f);
    for (size_t i = 0; i < kVerifiedSiteCount; ++i) {
        NativeSliderConfig cfg{};
        cfg.steps.init_fresh(SyntheticCodeFixture::kGrowAddr);
        bool fatal = false;
        check(native_copy(ctrl, code.sites[i] + 5, cfg, s217, &fatal) && !fatal && cfg.steps.count == 217 &&
                  cfg.steps.capacity == 256 && !cfg.steps.is_inline(),
              "verified site " + std::to_string(i) + " copies 217 steps safely");
        native_resize(cfg.steps, 0, false);
    }
    check(active_leases(ctrl.slab()) == 0, "zero leases after all 27 single-site copies");

    // 7 excluded call sites (foreign return PCs) MUST pass straight through with alloc_word == 0.
    for (size_t e = 0; e < 7; ++e) {
        NativeSliderConfig foreign_cfg{};
        foreign_cfg.steps.init_fresh(SyntheticCodeFixture::kGrowAddr);
        bool fatal = false;
        const uintptr_t foreign_pc = SyntheticCodeFixture::kBase + 0x90000 + e * 0x20;
        check(native_copy(ctrl, foreign_pc, foreign_cfg, s17, &fatal) && !fatal &&
                  foreign_cfg.steps.alloc_word == 0 && foreign_cfg.steps.is_inline(),
              "excluded caller " + std::to_string(e) + " stays completely untouched");
    }
    // Non-fresh header (foreign allocator or non-zero count) is never overwritten.
    {
        NativeSliderConfig dirty{};
        dirty.steps.init_fresh(SyntheticCodeFixture::kGrowAddr);
        dirty.steps.alloc_word = 0xDEADBEEF00001001ull;
        MemoryOps mem{
            [](uintptr_t a, void* d, size_t n, void*) { std::memcpy(d, reinterpret_cast<const void*>(a), n); return true; },
            [](uintptr_t a, const void* s, size_t n, void*) { std::memcpy(reinterpret_cast<void*>(a), s, n); return true; },
            nullptr,
        };
        check(ctrl.handle_copy_entry(code.sites[0] + 5, reinterpret_cast<uintptr_t>(&dirty), mem) ==
                  EntryDecision::UnexpectedHeader && dirty.steps.alloc_word == 0xDEADBEEF00001001ull,
              "foreign allocator header is left untouched");
    }

    // Drive full UI transitions across 2 opens and 2 worlds:
    //   17 -> 217 (short->long focus!), 59 -> 217 (4 concurrent distinct addresses!), 217 -> 1 -> 217 -> checkbox toggle -> no hover -> reopen -> 2nd world
    const uint64_t os_allocs_before = ctrl.slab().os_allocs.load();
    for (int world = 0; world < 2; ++world) {
        for (int open = 0; open < 2; ++open) {
            NativeOptionalItem focus{};
            focus.init_empty(SyntheticCodeFixture::kGrowAddr);

            // Helper: build slider config + item, assign into focus (tracking live distinct addresses!).
            auto hover_slider = [&](size_t site_idx, const std::vector<float>& vals, size_t* peak_distinct) {
                NativeSliderConfig cfg{};
                cfg.steps.init_fresh(SyntheticCodeFixture::kGrowAddr);
                bool fatal = false;
                check(native_copy(ctrl, code.sites[site_idx] + 5, cfg, vals, &fatal) && !fatal,
                      "Copy succeeds for len=" + std::to_string(vals.size()));
                // Even a short slider (<= 32) MUST be tagged while expansion is active!
                check(cfg.steps.alloc_word == tagged_allocator_word(ctrl.slab()),
                      "approved caller seeds allocator tag even for short slider");
                NativeOptionalItem item{};
                item.init_empty(SyntheticCodeFixture::kGrowAddr);
                item.has_value = true;
                check(native_copy_ctor(item.steps, cfg.steps, SyntheticCodeFixture::kGrowAddr, &fatal) && !fatal,
                      "CopyCtor propagates tag and copies steps");
                // Record distinct heap addresses held right before focus Assign (plus during Assign peak!).
                std::set<const void*> addrs;
                if (focus.has_value && !focus.steps.is_inline()) addrs.insert(focus.steps.data);
                if (!cfg.steps.is_inline()) addrs.insert(cfg.steps.data);
                if (!item.steps.is_inline()) addrs.insert(item.steps.data);
                check(native_item_assign(focus, item, SyntheticCodeFixture::kGrowAddr, &fatal) && !fatal,
                      "ItemAssign into focus succeeds");
                if (focus.has_value && !focus.steps.is_inline()) addrs.insert(focus.steps.data);
                if (peak_distinct) *peak_distinct = addrs.size();
                // Destructors for item and cfg run at end of widget builder; focus survives until next hover / PanelEnd.
                item.destroy();
                native_resize(cfg.steps, 0, false);
            };

            // 1. Short -> Long (17 -> 217): short slider stays inline (0 leases) with tag propagated, then 217 grows focus!
            hover_slider(0, s17, nullptr);
            check(focus.has_value && focus.steps.count == 17 && focus.steps.is_inline() && active_leases(ctrl.slab()) == 0,
                  "short 17-step focus stays inline with 0 slab leases");
            hover_slider(1, s217, nullptr);
            check(focus.has_value && focus.steps.count == 217 && !focus.steps.is_inline() &&
                      active_leases(ctrl.slab()) == 1,
                  "17 -> 217 focus switch allocates from slab without null-allocator trap");

            // 2. Replace 217 with checkbox/toggle (disengaged optional) -> releases focus cleanly!
            NativeOptionalItem toggle{};
            toggle.init_empty(SyntheticCodeFixture::kGrowAddr);
            check(native_item_assign(focus, toggle, SyntheticCodeFixture::kGrowAddr) && !focus.has_value &&
                      active_leases(ctrl.slab()) == 0,
                  "checkbox/toggle clears focus and returns slab lease");

            // 3. Critical 4-block peak: 59 (cap 64, lease #1) -> 217 (cfg lease #2, item lease #3, focus new 256 lease #4 before old 64 freed!)
            hover_slider(2, s59, nullptr);
            check(focus.steps.capacity == 64 && active_leases(ctrl.slab()) == 1, "59-step focus holds 64-float block");
            size_t distinct_during_59_to_217 = 0;
            hover_slider(3, s217, &distinct_during_59_to_217);
            check(distinct_during_59_to_217 == 4 && ctrl.slab().peak_leases.load() == 4,
                  "59 -> 217 focus replacement holds 4 distinct 16-aligned blocks simultaneously");
            check(focus.steps.count == 217 && focus.steps.capacity == 256 && active_leases(ctrl.slab()) == 1,
                  "after 59 -> 217 return only focus holds 1 lease");

            // 4. 217 -> 1 -> 217 -> toggle -> no hover -> PanelEnd
            hover_slider(4, s1, nullptr);
            check(focus.steps.count == 1 && focus.steps.capacity == 256 && active_leases(ctrl.slab()) == 1,
                  "217 -> 1 retains focus capacity cleanly");
            hover_slider(5, s217, nullptr);
            check(focus.steps.count == 217 && active_leases(ctrl.slab()) == 1, "1 -> 217 restores 217 steps");
            check(native_item_assign(focus, toggle, SyntheticCodeFixture::kGrowAddr) && active_leases(ctrl.slab()) == 0,
                  "toggle clears focus cleanly");
            // PanelEnd on no-hover empty focus is a safe no-op.
            focus.destroy();
            check(active_leases(ctrl.slab()) == 0, "zero leases after PanelEnd");
        }
    }
    check(ctrl.slab().os_allocs.load() == os_allocs_before && ctrl.slab().refused_allocs.load() == 0,
          "zero OS allocations and zero allocation refusals across repeated opens and second world");

    // Exhaustion check: 5th simultaneous allocation returns nullptr with ZERO fallback OS allocation.
    {
        auto** vtbl = const_cast<void**>(reinterpret_cast<const void* const*>(ctrl.slab().vtable));
        using AllocFn = void* (*)(void*, size_t, size_t, uint8_t, uint8_t);
        using FreeFn = void (*)(void*, void*, uint8_t);
        void* held[4]{};
        for (int i = 0; i < 4; ++i) held[i] = reinterpret_cast<AllocFn>(vtbl[1])(&ctrl.slab(), 256 * 4, 16, 4, 0);
        check(held[0] && held[1] && held[2] && held[3], "all 4 pre-reserved blocks lease");
        check(!release_idle_slab(ctrl.slab()), "slab refuses teardown while leases are active");
        void* fifth = reinterpret_cast<AllocFn>(vtbl[1])(&ctrl.slab(), 256 * 4, 16, 4, 0);
        check(fifth == nullptr && ctrl.slab().os_allocs.load() == os_allocs_before,
              "5th concurrent lease returns nullptr with zero fallback OS allocation");
        // Foreign & duplicate frees are safely ignored.
        float dummy[4]{};
        reinterpret_cast<FreeFn>(vtbl[2])(&ctrl.slab(), dummy, 0);
        for (int i = 0; i < 4; ++i) reinterpret_cast<FreeFn>(vtbl[2])(&ctrl.slab(), held[i], 0);
        reinterpret_cast<FreeFn>(vtbl[2])(&ctrl.slab(), held[0], 0);  // duplicate free
        check(active_leases(ctrl.slab()) == 0 && ctrl.slab().ignored_frees.load() == 2,
              "foreign and duplicate frees ignored safely");
    }
    check(release_idle_slab(ctrl.slab()) && back.live.empty(), "idle slab tears down with zero leaks");
}

// ---- Test 3: Failure injection at every single step (unqualified, prepare deny, OOM 0..3, hook conflict, late, stale commit, owner gone) ----
void test_failure_injections() {
    // 3a. Unqualified layout / bad E8 site / foreign Copy entry.
    {
        RealLimitsFixture lim;
        SyntheticCodeFixture code;
        Controller ctrl;
        auto bad_q = code.qual(0x10);  // invalid cfg_steps
        check(!ctrl.qualify(bad_q, code.ops(), &lim.api, 7), "invalid cfg_steps rejected");
        code.orig_bytes[code.sites[3]][0] = 0x90;  // not E8
        check(!ctrl.qualify(code.qual(), code.ops(), &lim.api, 7), "non-E8 call site rejected");
        code.orig_bytes[code.sites[3]][0] = 0xE8;
        code.code_states[SyntheticCodeFixture::kCopyAddr] = 2u;  // FOREIGN
        check(!ctrl.qualify(code.qual(), code.ops(), &lim.api, 7), "foreign Copy entry rejected");
        code.code_states[SyntheticCodeFixture::kCopyAddr] = Controller::kCodeOriginal;
        check(!ctrl.qualify(code.qual(), code.ops(), nullptr, 7), "missing limits API rejected");
    }
    // 3b. Prepare denial -> zero blocks, zero hooks.
    {
        RealLimitsFixture lim;
        SyntheticCodeFixture code;
        CountingBacking back;
        Controller ctrl;
        check(ctrl.qualify(code.qual(), code.ops(), &lim.api, 7, back.ops()), "qualify prepare-deny");
        lim.force_prepare_deny = true;
        const auto sr = ctrl.stage_and_commit({217, {{"mod", 217}}, false});
        check(!sr.ok && !ctrl.active() && !code.hook_installed && back.allocs == 0 && lim.commits == 0,
              "prepare denial leaves zero blocks, zero hooks, zero commits");
    }
    // 3c. Block allocation OOM at EACH of the 4 blocks (0, 1, 2, 3) -> zero leaked blocks, ticket cancelled, zero hooks!
    for (int fail_idx = 0; fail_idx < 4; ++fail_idx) {
        RealLimitsFixture lim;
        SyntheticCodeFixture code;
        CountingBacking back;
        back.fail_at = fail_idx;
        Controller ctrl;
        check(ctrl.qualify(code.qual(), code.ops(), &lim.api, 7, back.ops()), "qualify OOM " + std::to_string(fail_idx));
        const auto sr = ctrl.stage_and_commit({217, {{"mod", 217}}, false});
        check(!sr.ok && sr.refusal_code == KILN_LIMIT_REFUSAL_BACKING_FAILED && back.live.empty() &&
                  !code.hook_installed && lim.cancels == 1 && lim.commits == 0,
              "OOM at block " + std::to_string(fail_idx) + " frees earlier blocks, cancels ticket, installs no hook");
    }
    // 3d. Hook install failure, post-install foreign entry, post-install drifted call site.
    for (int mode = 0; mode < 3; ++mode) {
        RealLimitsFixture lim;
        SyntheticCodeFixture code;
        CountingBacking back;
        if (mode == 0) code.fail_install = true;
        if (mode == 1) code.foreign_after_install = true;
        if (mode == 2) code.corrupt_site_during_install = true;
        Controller ctrl;
        check(ctrl.qualify(code.qual(), code.ops(), &lim.api, 7, back.ops()), "qualify hook-fail " + std::to_string(mode));
        const auto sr = ctrl.stage_and_commit({217, {{"mod", 217}}, false});
        check(!sr.ok && !ctrl.active() && !code.hook_installed && back.live.empty() && lim.cancels == 1 && lim.commits == 0,
              "hook failure mode " + std::to_string(mode) + " unwinds hook, slab and ticket cleanly");
    }
    // 3e. Stale commit -> unwinds hook, frees slab.
    {
        RealLimitsFixture lim;
        SyntheticCodeFixture code;
        CountingBacking back;
        Controller ctrl;
        check(ctrl.qualify(code.qual(), code.ops(), &lim.api, 7, back.ops()), "qualify stale commit");
        lim.force_stale_commit = true;
        const auto sr = ctrl.stage_and_commit({217, {{"mod", 217}}, false});
        check(!sr.ok && !ctrl.active() && !code.hook_installed && code.revoke_calls == 1 && back.live.empty() &&
                  lim.cancels == 1,
              "stale commit unwinds hook and slab, cancels ticket");
    }
    // 3f. Late install after resource exposure & owner revoked.
    {
        RealLimitsFixture lim;
        SyntheticCodeFixture code;
        CountingBacking back;
        Controller ctrl;
        check(ctrl.qualify(code.qual(), code.ops(), &lim.api, 7, back.ops()), "qualify late");
        ctrl.mark_readers_started();
        const auto sr = ctrl.stage_and_commit({64, {{"mod", 64}}, false});
        check(!sr.ok && !ctrl.active() && !code.hook_installed && back.allocs == 0 && lim.prepares == 0,
              "late install after exposure is refused before prepare");
    }
    {
        RealLimitsFixture lim;
        SyntheticCodeFixture code;
        CountingBacking back;
        Controller ctrl;
        check(ctrl.qualify(code.qual(), code.ops(), &lim.api, 7, back.ops()), "qualify owner-gone");
        lim.owner_alive = false;
        const auto sr = ctrl.stage_and_commit({64, {{"mod", 64}}, false});
        check(!sr.ok && !ctrl.active() && back.allocs == 0 && !code.hook_installed, "revoked owner is refused by the limits service");
    }
}

// ---- Test 4: Full boot_bridge.cpp integration over keen::FbUiBundle ----
void test_boot_bridge_preview_expand_and_replay() {
    kc::rbtest::ui_bundle_types();
    const map::RegistryMap diff_reg = shipped("difficultyUi");
    const map::RegistryMap intro_reg = shipped("intro");
    const Schema schema = generated_schema();
    const RegistrySpec& diff_rs = schema.registries.at("difficultyUi");
    const RegistrySpec& intro_rs = schema.registries.at("intro");
    const std::vector<uint8_t> base = kc::rbtest::ui_bundle_bytes();
    const char* type = "keen::FbUiBundle";
    KilnAssetKey key{};

    auto bind_ctrl = [](Controller& ctrl) {
        expander() = [&ctrl](const PlanRequest& req) { return ctrl.stage_and_commit(req); };
    };

    // 4a. All 27 verified sliders individually (65 steps) and full pack together (up to 4096) + durability/worldRefreshTime at 32/33!
    {
        RealLimitsFixture lim;
        SyntheticCodeFixture code;
        CountingBacking back;
        Controller ctrl;
        check(ctrl.qualify(code.qual(), code.ops(), &lim.api, 9, back.ops()), "qualify boot_bridge full pack");
        bind_ctrl(ctrl);

        stage::BootResource rb;
        rb.key = key, rb.type = type, rb.side = "client";
        // Unrelated field on keen::FbUiBundle (intro.logoFade) rides alongside difficultyUi.
        ChainRow fade_row;
        fade_row.kind = WriterKind::Registry, fade_row.mod = fade_row.who = "intro-mod";
        fade_row.op.set = true, fade_row.op.value = Value::number(0.5);
        rb.fields.push_back({FieldRef{"intro", "game:intro", "logoFade"}, &intro_reg, &intro_reg.rows.at("logoFade"),
                             intro_rs.fields.at("logoFade"), {fade_row}});

        // All 27 verified sliders: varying lengths including 33, 59, 64, 65, 129, 166, 217, 256, 257, 4096!
        const size_t lengths[] = {33, 59, 64, 65, 129, 166, 217, 256, 257, 4096};
        for (size_t i = 0; i < kVerifiedFields.size(); ++i) {
            const std::string fname(kVerifiedFields[i]);
            const size_t len = lengths[i % (sizeof(lengths) / sizeof(lengths[0]))];
            rb.fields.push_back({FieldRef{"difficultyUi", "game:difficulty_ui", fname}, &diff_reg, &diff_reg.rows.at(fname),
                                 diff_rs.fields.at(fname), {replace_row("full-pack", float_list(len))}});
        }
        // durability at 33 MUST be refused even with 4096 active; worldRefreshTime at 32 MUST succeed!
        rb.fields.push_back({FieldRef{"difficultyUi", "game:difficulty_ui", "durability"}, &diff_reg,
                             &diff_reg.rows.at("durability"), diff_rs.fields.at("durability"),
                             {replace_row("bad-untraced", float_list(33))}});
        rb.fields.push_back({FieldRef{"difficultyUi", "game:difficulty_ui", "worldRefreshTime"}, &diff_reg,
                             &diff_reg.rows.at("worldRefreshTime"), diff_rs.fields.at("worldRefreshTime"),
                             {replace_row("ok-untraced", float_list(32))}});

        std::vector<uint8_t> copy = base;
        std::vector<stage::BootOutcome> out;
        std::vector<std::string> notes;
        const size_t n = boothook::write(key, type, &copy, rb, &out, &notes);
        check(n > 0 && ctrl.active() && ctrl.active_capacity() == 4096 && ctrl.active_peak() == 4096 &&
                  back.allocs == 4 && code.hook_installed,
              "full 27-slider pack stages 4096-step slab and hook once");
        size_t ok_verified = 0;
        bool dur_refused = false, wr_ok = false, fade_ok = false;
        for (const auto& o : out) {
            if (o.field.registry == "intro" && o.field.field == "logoFade") fade_ok = o.ok;
            else if (o.field.field == "durability") dur_refused = !o.ok && o.why.find("at most 32") != std::string::npos;
            else if (o.field.field == "worldRefreshTime") wr_ok = o.ok && o.written.list.size() == 32;
            else if (o.ok) ++ok_verified;
        }
        check(ok_verified == 27 && dur_refused && wr_ok && fade_ok,
              "all 27 verified sliders + worldRefreshTime(32) + intro.logoFade wrote; durability(33) refused");
        // Verify enemyDamage (index 7 in kVerifiedFields -> lengths[7] == 256) readback from mutated FbUiBundle copy.
        nlohmann::json got;
        std::string why;
        check(model::bytes_member(copy.data(), copy.size(), type, "difficultySettings.settingValues.enemyDamage.steps", &got, &why) &&
                  got.size() == lengths[7 % 10],
              "mutated FbUiBundle reads back exact expanded step list");

        // Equal-length > 32 replacement check (before resize split): replacing a 256-step list with a different
        // 256-step list still checks max_items and writes in place when backed, and refuses when unqualified!
        {
            stage::BootResource rb_eq;
            rb_eq.key = key, rb_eq.type = type, rb_eq.side = "client";
            rb_eq.fields.push_back({FieldRef{"difficultyUi", "game:difficulty_ui", "enemyDamage"}, &diff_reg,
                                    &diff_reg.rows.at("enemyDamage"), diff_rs.fields.at("enemyDamage"),
                                    {replace_row("eq-mod", float_list(256, 0.5f, 0.01f))}});
            std::vector<uint8_t> eq_ok = copy;
            std::vector<stage::BootOutcome> eq_out;
            std::vector<std::string> eq_notes;
            (void)boothook::write(key, type, &eq_ok, rb_eq, &eq_out, &eq_notes);
            nlohmann::json eq_got;
            check(eq_out.size() == 1 && eq_out[0].ok &&
                      model::bytes_member(eq_ok.data(), eq_ok.size(), type, "difficultySettings.settingValues.enemyDamage.steps", &eq_got, &why) &&
                      eq_got.size() == 256 && std::fabs(eq_got[0].get<double>() - 0.5) < 1e-5,
                  "equal-length >32 replacement succeeds when backed");
            // Empty (0-step) replace is ALWAYS refused (minItems 1).
            stage::BootResource rb0;
            rb0.key = key, rb0.type = type, rb0.side = "client";
            rb0.fields.push_back({FieldRef{"difficultyUi", "game:difficulty_ui", "enemyDamage"}, &diff_reg,
                                  &diff_reg.rows.at("enemyDamage"), diff_rs.fields.at("enemyDamage"),
                                  {replace_row("empty-mod", float_list(0))}});
            std::vector<uint8_t> eq0 = copy;
            std::vector<stage::BootOutcome> out0;
            std::vector<std::string> notes0;
            (void)boothook::write(key, type, &eq0, rb0, &out0, &notes0);
            check(out0.size() == 1 && !out0[0].ok && eq0 == copy, "0-step replace is refused without modifying blob");
            // Without expansion armed, equal-length 256-step replace is refused before touching bytes!
            expander() = {};
            std::vector<uint8_t> eq_no = copy;
            std::vector<stage::BootOutcome> no_out;
            std::vector<std::string> no_notes;
            (void)boothook::write(key, type, &eq_no, rb_eq, &no_out, &no_notes);
            check(no_out.size() == 1 && !no_out[0].ok && eq_no == copy,
                  "equal-length >32 replacement is refused when expansion is not armed");
        }

        expander() = {};
        check(release_idle_slab(ctrl.slab()) && back.live.empty(), "cleanup full pack slab");
    }

    // 4b. Failure replay preserves prior valid winners, clear+append safety, stacked 31+2, and unrelated working edits!
    {
        RealLimitsFixture lim;
        SyntheticCodeFixture code;
        CountingBacking back;
        Controller ctrl;
        check(ctrl.qualify(code.qual(), code.ops(), &lim.api, 9, back.ops()), "qualify replay");
        lim.force_prepare_deny = true;  // force expansion failure!
        bind_ctrl(ctrl);

        stage::BootResource rb;
        rb.key = key, rb.type = type, rb.side = "client";
        // Slider 1 (enemyDamage): Mod A replaces with 31 steps (valid), Mod B appends 2 -> 33 (exceeds 32!).
        // On failure replay: Mod B rejected, Mod A's 31 survives!
        rb.fields.push_back({FieldRef{"difficultyUi", "game:difficulty_ui", "enemyDamage"}, &diff_reg,
                             &diff_reg.rows.at("enemyDamage"), diff_rs.fields.at("enemyDamage"),
                             {replace_row("mod-a", float_list(31), 0), append_row("mod-b", float_list(2, 5.0f), 1)}});
        // Slider 2 (enemyHealth): Mod A replaces with 20, Mod B clears + appends 50 (> 32!).
        // On failure replay: Mod B's append(50) rejected -> clear leaves 0 (< minItems 1) -> clear dropped too -> Mod A's 20 survives!
        rb.fields.push_back({FieldRef{"difficultyUi", "game:difficulty_ui", "enemyHealth"}, &diff_reg,
                             &diff_reg.rows.at("enemyHealth"), diff_rs.fields.at("enemyHealth"),
                             {replace_row("mod-a", float_list(20), 0), clear_row("mod-b", 1),
                              append_row("mod-b", float_list(50), 2)}});
        // Slider 3 (dayTime): Mod C replaces with 16 (<= 32) -> survives cleanly!
        rb.fields.push_back({FieldRef{"difficultyUi", "game:difficulty_ui", "dayTime"}, &diff_reg,
                             &diff_reg.rows.at("dayTime"), diff_rs.fields.at("dayTime"),
                             {replace_row("mod-c", float_list(16), 0)}});
        // Slider 4 (nightTime): lone Mod D replaces with 217 (> 32) -> rejected; stock steps remain!
        rb.fields.push_back({FieldRef{"difficultyUi", "game:difficulty_ui", "nightTime"}, &diff_reg,
                             &diff_reg.rows.at("nightTime"), diff_rs.fields.at("nightTime"),
                             {replace_row("mod-d", float_list(217), 0)}});

        std::vector<uint8_t> copy = base;
        std::vector<stage::BootOutcome> out;
        std::vector<std::string> notes;
        (void)boothook::write(key, type, &copy, rb, &out, &notes);
        check(!ctrl.active() && !code.hook_installed && back.allocs == 0,
              "replay path leaves zero hooks and zero slab blocks");

        nlohmann::json ed, eh, dt, nt;
        std::string why;
        check(model::bytes_member(copy.data(), copy.size(), type, "difficultySettings.settingValues.enemyDamage.steps", &ed, &why) &&
                  ed.size() == 31,
              "stacked 31+2 replay keeps Mod A's 31 steps");
        check(model::bytes_member(copy.data(), copy.size(), type, "difficultySettings.settingValues.enemyHealth.steps", &eh, &why) &&
                  eh.size() == 20,
              "clear + refused append(50) replay drops clear too and keeps Mod A's 20 steps (never empty!)");
        check(model::bytes_member(copy.data(), copy.size(), type, "difficultySettings.settingValues.dayTime.steps", &dt, &why) &&
                  dt.size() == 16,
              "unrelated 16-step slider survives replay");
        check(model::bytes_member(copy.data(), copy.size(), type, "difficultySettings.settingValues.nightTime.steps", &nt, &why) &&
                  nt.size() == kc::rbtest::ui_steps(17).size(),
              "lone 217-step slider keeps original stock bytes on replay");

        size_t rejected_writers = 0;
        for (const auto& o : out)
            if (o.rejected_writer) ++rejected_writers;
        check(rejected_writers == 4, "exact 4 rejected writers emitted (31+2 append, clear, append 50, lone 217)");
        for (const auto& o : out)
            if (o.ok && o.field.field == "enemyDamage")
                check(o.written.list.size() == 31 && o.writer_values.size() == 1 && o.writer_values[0].list.size() == 31,
                      "the report gets the value after each row that stayed");
        expander() = {};
    }

    // 4c. Edits of 32 or fewer never ask for room, and a resource patch's own long list on another slider does not cost them.
    {
        const auto edit = [&](const char* field, size_t n) {
            stage::BootResource rb;
            rb.key = key, rb.type = type, rb.side = "client";
            rb.fields.push_back({FieldRef{"difficultyUi", "game:difficulty_ui", field}, &diff_reg, &diff_reg.rows.at(field),
                                 diff_rs.fields.at(field), {replace_row("m", float_list(n))}});
            return rb;
        };
        const auto count = [&](const std::vector<uint8_t>& blob, const char* field) -> size_t {
            nlohmann::json got;
            std::string why;
            return model::bytes_member(blob.data(), blob.size(), type, std::string("difficultySettings.settingValues.") + field + ".steps", &got, &why)
                       ? got.size() : 0;
        };
        std::vector<PlanRequest> asked;
        bool room = true;
        expander() = [&](const PlanRequest& req) {
            asked.push_back(req);
            return PlanOutcome{room, room ? uint64_t{64} : uint64_t{32}, 0, {}};
        };
        std::vector<uint8_t> blob = base;
        std::vector<stage::BootOutcome> out;
        std::vector<std::string> notes;
        (void)boothook::write(key, type, &blob, edit("dayTime", 32), &out, &notes);
        check(asked.empty() && out.size() == 1 && out[0].ok && count(blob, "dayTime") == 32, "32 steps are written without asking for room");
        blob = base, out.clear();
        (void)boothook::write(key, type, &blob, edit("enemyDamage", 40), &out, &notes);
        check(asked.size() == 1 && asked[0].max_steps == 40 && !asked[0].external_unknown && asked[0].contributors.size() == 1 &&
                  asked[0].contributors[0] == std::pair<std::string, uint64_t>("m", 40),
              "40 steps ask for room once, under the mod's name");
        for (const bool with_room : {true, false}) {  // the 40 steps stand for a resource patch's list below this edit
            room = with_room, asked.clear(), out.clear();
            std::vector<uint8_t> served = blob;
            (void)boothook::write(key, type, &served, edit("dayTime", 10), &out, &notes);
            check(asked.size() == 1 && asked[0].max_steps == 40 && asked[0].contributors.empty() && out.size() == 1 && out[0].ok &&
                      count(served, "dayTime") == 10 && count(served, "enemyDamage") == 40,
                  std::string("a short edit beside a resource patch's 40 steps is written ") + (with_room ? "with" : "without") + " the room");
        }
        // 1.0's boot_bridge splits raw fields from plain fields; a raw scalar edit on keen::FbUiBundle must not bypass slider expansion.
        {
            const std::string raw_path = "difficultySettings.settingValues.durability.isAvailable";
            auto raw_row = std::make_shared<map::Row>();
            raw_row->field = "raw:" + raw_path, raw_row->conv = "bool", raw_row->paths = {raw_path};
            FieldSpec raw_spec;
            raw_spec.name = raw_row->field, raw_spec.type = FieldType::Bool, raw_spec.ops = FieldOps::Set, raw_spec.side = "client";
            ChainRow raw_edit;
            raw_edit.kind = WriterKind::Registry, raw_edit.mod = raw_edit.who = "raw-mod";
            raw_edit.op.set = true, raw_edit.op.value = Value::boolean(false);
            for (const bool with_room : {true, false}) {
                room = with_room, asked.clear(), out.clear();
                stage::BootResource mixed = edit("enemyDamage", 40);
                stage::BootField rf;
                rf.field = FieldRef{"difficultyUi", "game:difficulty_ui", raw_row->field};
                rf.reg = &diff_reg, rf.row = raw_row.get(), rf.own_row = raw_row, rf.spec = raw_spec, rf.rows = {raw_edit};
                mixed.fields.push_back(std::move(rf));
                std::vector<uint8_t> served = base;
                (void)boothook::write(key, type, &served, mixed, &out, &notes);
                bool slider_ok = false, slider_refused = false, raw_ok = false;
                for (const auto& o : out) {
                    if (o.field.field == "enemyDamage") slider_ok = o.ok, slider_refused = !o.ok;
                    if (o.field.field == raw_row->field) raw_ok = o.ok;
                }
                check(asked.size() == 1 && asked[0].max_steps == 40 && raw_ok &&
                          (with_room ? (slider_ok && count(served, "enemyDamage") == 40)
                                     : (slider_refused && count(served, "enemyDamage") <= 32)),
                      std::string("slider edit beside raw scalar field still asks for room ") + (with_room ? "(granted)" : "(denied)"));
            }
        }
        expander() = {};
    }

    // 4d. Bad relative offset in served blob & equal-length > 32 check before split.
    {
        RealLimitsFixture lim;
        SyntheticCodeFixture code;
        CountingBacking back;
        Controller ctrl;
        check(ctrl.qualify(code.qual(), code.ops(), &lim.api, 9, back.ops()), "qualify bad-rel");
        bind_ctrl(ctrl);

        std::vector<uint8_t> corrupt = base;
        // Corrupt enemyDamage's relative offset to negative out-of-bounds (-0x10000).
        const int32_t bad_rel = -0x10000;
        std::memcpy(corrupt.data() + 0x230 + 4, &bad_rel, 4);
        stage::BootResource rb;
        rb.key = key, rb.type = type, rb.side = "client";
        rb.fields.push_back({FieldRef{"difficultyUi", "game:difficulty_ui", "enemyDamage"}, &diff_reg,
                             &diff_reg.rows.at("enemyDamage"), diff_rs.fields.at("enemyDamage"),
                             {replace_row("m", float_list(64))}});
        std::vector<stage::BootOutcome> out;
        std::vector<std::string> notes;
        const std::vector<uint8_t> before = corrupt;
        (void)boothook::write(key, type, &corrupt, rb, &out, &notes);
        check(out.size() == 1 && !out[0].ok && corrupt == before && !ctrl.active(),
              "bad signed relative offset is rejected before touching blob or limits");

        // Untouched slider with corrupt header: <= 32 edit on dayTime is NOT refused, while > 32 edit grants NO extra room!
        {
            stage::BootResource rb32;
            rb32.key = key, rb32.type = type, rb32.side = "client";
            rb32.fields.push_back({FieldRef{"difficultyUi", "game:difficulty_ui", "dayTime"}, &diff_reg,
                                   &diff_reg.rows.at("dayTime"), diff_rs.fields.at("dayTime"),
                                   {replace_row("m", float_list(10))}});
            std::vector<uint8_t> c2 = corrupt;
            std::vector<stage::BootOutcome> out2;
            std::vector<std::string> notes2;
            (void)boothook::write(key, type, &c2, rb32, &out2, &notes2);
            check(out2.size() == 1 && out2[0].ok && !ctrl.active(),
                  "unreadable external slider does not break <= 32 edits");
        }
        {
            stage::BootResource rb64;
            rb64.key = key, rb64.type = type, rb64.side = "client";
            rb64.fields.push_back({FieldRef{"difficultyUi", "game:difficulty_ui", "dayTime"}, &diff_reg,
                                   &diff_reg.rows.at("dayTime"), diff_rs.fields.at("dayTime"),
                                   {replace_row("m", float_list(64))}});
            std::vector<uint8_t> c3 = corrupt;
            std::vector<stage::BootOutcome> out3;
            std::vector<std::string> notes3;
            (void)boothook::write(key, type, &c3, rb64, &out3, &notes3);
            check(out3.size() == 1 && !out3[0].ok && !ctrl.active() && c3 == corrupt,
                  "external_unknown grants no extra room above 32");
        }
        expander() = {};
    }
}

// ---- Test 5: a player's own menu, never a server's or a save's ----
void test_peer_invariants() {
    const Schema s = generated_schema();
    for (const auto& [name, f] : s.registries.at("difficultyUi").fields)
        check(f.side == "client" && f.joined_client == "localOnly",
              "difficultyUi." + name + " remains client/localOnly (never serialized to server/save)");
}

}  // namespace

int main() {
    try {
        test_edge_numbers_and_real_limits();
        test_native_panel_lifecycle_and_four_blocks();
        test_failure_injections();
        test_boot_bridge_preview_expand_and_replay();
        test_peer_invariants();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "FAIL exception: %s\n", e.what());
        ++g_failures;
    }
    std::printf("difficulty-steps-test: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
