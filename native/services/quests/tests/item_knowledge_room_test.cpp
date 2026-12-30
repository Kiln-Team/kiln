// SPDX-License-Identifier: MIT
// Host unit & integration tests for LIMITS.md row 127 (knowledge.items): item_knowledge_room.h +
// item_knowledge_room.cpp against the real kiln::limits::LimitsEngine under ASan/UBSan.
#include <windows.h>  // tests/host/windows.h

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "../item_knowledge_room.cpp"
#include "../../../core/src/services/limits_engine.h"

namespace kiln::knowledge {
const KilnApi* g_api = nullptr;
KilnOwner g_owner = 11;
std::vector<std::string> t_logs;
void logf(int, const char* fmt, ...) {
    char b[1024];
    va_list a;
    va_start(a, fmt);
    std::vsnprintf(b, sizeof b, fmt, a);
    va_end(a);
    t_logs.emplace_back(b);
}
bool copy_guarded(void* dst, const void* src, size_t n) {
    if (!dst || !src) return false;
    std::memcpy(dst, src, n);
    return true;
}
}  // namespace kiln::knowledge

namespace {

using namespace kiln::item_knowledge_room;
using namespace kiln::knowledge;

int g_checks = 0;

void check(bool ok, const char* msg) {
    ++g_checks;
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        std::exit(1);
    }
}

struct SyntheticImage final : public Code {
    static constexpr uintptr_t kBase = 0x140000000ull;
    static constexpr size_t kSiteOff = 0x200;
    static constexpr size_t kCtorOff = 0x480;

    std::vector<uint8_t> mem;
    std::unordered_map<std::string, uintptr_t> syms;
    std::unordered_map<std::string, int64_t> consts;

    bool fail_apply = false;
    bool fail_revert = false;
    bool fail_fallback = false;
    int apply_calls = 0;
    int revert_calls = 0;
    struct Rec {
        uintptr_t at = 0;
        std::vector<uint8_t> before;
        bool active = false;
    };
    std::unordered_map<KilnHandle, Rec> patches;
    KilnHandle next_h = 1;

    SyntheticImage() : mem(0x1000, 0xCC) { reset(); }

    void reset() {
        mem.assign(0x1000, 0xCC);
        syms.clear();
        consts.clear();
        patches.clear();
        next_h = 1;
        fail_apply = fail_revert = fail_fallback = false;
        apply_calls = revert_calls = 0;

        consts["quests/item_knowledge.init_req"] = kStockItemRowCap;
        syms["quests/ItemKnowledgeMapInitSite"] = kBase + kSiteOff;
        syms["quests/ItemKnowledgeMapCreate"] = kBase + kCtorOff;

        uint8_t* p = mem.data() + kSiteOff;
        std::memcpy(p, kXorR9dR9d, 3);
        std::memcpy(p + 3, kInitMiddle, 6);
        const uint32_t req = kStockItemRowCap;
        std::memcpy(p + 9, &req, 4);
        std::memcpy(p + 13, kInitTail, 9);
        const int32_t rel = static_cast<int32_t>(kCtorOff - (kSiteOff + kInitSiteLength));
        std::memcpy(p + 22, &rel, 4);
        std::memcpy(mem.data() + kCtorOff + kGrowOffset, kGrowBranch, sizeof kGrowBranch);
    }

    uint8_t* ptr(uintptr_t addr, size_t n) {
        if (addr < kBase || addr - kBase + n > mem.size()) return nullptr;
        return mem.data() + (addr - kBase);
    }

    bool symbol(const char* name, uintptr_t* out) override {
        auto it = syms.find(name);
        if (it == syms.end()) return false;
        *out = it->second;
        return true;
    }
    bool constant(const char* name, int64_t* out) override {
        auto it = consts.find(name);
        if (it == consts.end()) return false;
        *out = it->second;
        return true;
    }
    bool read_bytes(uintptr_t addr, void* out, size_t n) override {
        uint8_t* p = ptr(addr, n);
        if (!p) return false;
        std::memcpy(out, p, n);
        return true;
    }
    bool apply_patch(uintptr_t addr, const void* bytes, size_t n, KilnHandle* out) override {
        ++apply_calls;
        if (fail_apply) return false;
        uint8_t* p = ptr(addr, n);
        if (!p) return false;
        const KilnHandle h = next_h++;
        patches[h] = {addr, std::vector<uint8_t>(p, p + n), true};
        std::memcpy(p, bytes, n);
        if (out) *out = h;
        return true;
    }
    bool revert_patch(KilnHandle h) override {
        ++revert_calls;
        if (fail_revert) return false;
        auto it = patches.find(h);
        if (it == patches.end() || !it->second.active) return false;
        uint8_t* p = ptr(it->second.at, it->second.before.size());
        if (!p) return false;
        std::memcpy(p, it->second.before.data(), it->second.before.size());
        it->second.active = false;
        return true;
    }
    bool fallback_restore(uintptr_t addr, const void* bytes, size_t n) override {
        if (fail_fallback) return false;
        uint8_t* p = ptr(addr, n);
        if (!p) return false;
        std::memcpy(p, bytes, n);
        return true;
    }
};

// ---- Pure planner & PatchGroup tests ----

void test_planner() {
    // Clean game & stock boundaries (including real player log low 4,335 items & stock 4,607 rows)
    for (const auto& [g, m] : {std::pair{4335u, 0u}, {4607u, 0u}, {4607u, 392u}, {4607u, 393u}, {5000u, 0u}}) {
        PlanInput in{g, m, kStockItemRowCap, true, false, false, false};
        const PlanResult r = plan_item_knowledge(in);
        check(r.status == PlanStatus::Stock && !r.needs_patch && r.target_capacity == kStockItemRowCap &&
                  r.estimated_extra_bytes == 0,
              "<= 5,000 rows plans Stock with zero patches and zero extra bytes");
    }

    // 5,001 .. 7,281 (including reported 8-pack count 6,096): 8,192 capacity, 0 extra bytes!
    for (const uint32_t total : {5001u, 6096u, 7281u}) {
        PlanInput in{4607u, total - 4607u, kStockItemRowCap, true, false, false, false};
        const PlanResult r = plan_item_knowledge(in);
        check(r.status == PlanStatus::Expand && r.needs_patch && r.target_capacity == 8192u &&
                  r.estimated_extra_bytes == 0u,
              "5,001..7,281 rows expands to 8,192 with 0 extra bytes");
    }

    // Planner headroom alone must never claim the next native growth step.
    for (const uint32_t total : {7282u, 8192u}) {
        PlanInput in{4607u, total - 4607u, kStockItemRowCap, true, false, false, false};
        const PlanResult r = plan_item_knowledge(in);
        check(r.status == PlanStatus::Expand && r.needs_patch && r.target_capacity == 8192u &&
                  r.buckets == 16384 && r.estimated_extra_bytes == 0u,
              "7,282..8,192 rows use the existing buckets");
    }

    // 8,193 .. 16,384: 16,384 capacity, +251,904 B for 16,384 -> 65,536 rehash!
    for (const uint32_t total : {8193u, 10000u, 16384u}) {
        PlanInput in{4607u, total - 4607u, kStockItemRowCap, true, false, false, false};
        const PlanResult r = plan_item_knowledge(in);
        check(r.status == PlanStatus::Expand && r.needs_patch && r.target_capacity == 16384u &&
                  r.buckets == 65536 && r.estimated_extra_bytes == kFirstRehashExtraBytes,
              "8,193..16,384 rows plans 16,384 with +251,904 B rehash cost");
    }

    // > 16,384 -> ExceedsMax
    {
        PlanInput in{4607u, 16385u - 4607u, kStockItemRowCap, true, false, false, false};
        check(plan_item_knowledge(in).status == PlanStatus::ExceedsMax, "16,385 rows exceeds max");
    }

    // Unqualified / late / foreign
    {
        PlanInput in{4607u, 1489u, kStockItemRowCap, false, false, false, false};
        check(plan_item_knowledge(in).status == PlanStatus::Unqualified, "unqualified refuses");
    }
    {
        PlanInput in{4607u, 1489u, kStockItemRowCap, true, false, true, false};
        check(plan_item_knowledge(in).status == PlanStatus::Late, "late world-started refuses");
    }
    {
        PlanInput in{4607u, 1489u, kStockItemRowCap, true, true, false, false};
        check(plan_item_knowledge(in).status == PlanStatus::Foreign, "foreign site refuses");
    }

    // Already expanded at 8,192: <= 8,192 returns Stock; 9,500 upgrades accounting without re-patching
    {
        PlanInput in{4607u, 2000u, 8192u, true, true, true, true};
        const PlanResult r = plan_item_knowledge(in);
        check(r.status == PlanStatus::Stock && r.target_capacity == 8192u && !r.needs_patch,
              "already-expanded 8,192 fits 6,607 without patching");
    }
    {
        PlanInput in{4607u, 4893u, 8192u, true, true, true, true};
        const PlanResult r = plan_item_knowledge(in);
        check(r.status == PlanStatus::Expand && r.target_capacity == 16384u && !r.needs_patch,
              "already-expanded 8,192 raises accounting to 16,384 without re-patching");
    }
}

void test_patch_group() {
    SyntheticImage img;
    const auto orig = img.mem;

    const ProbeResult p0 = probe_item_knowledge_code(img);
    check(p0.stock() && p0.site_addr == SyntheticImage::kBase + SyntheticImage::kSiteOff, "stock site probes cleanly");

    // Apply & restore
    PatchState st{};
    const PatchOutcome po = apply_item_knowledge_growth(img, false, &st);
    check(po.status == PatchStatus::Installed && st.installed, "apply installs mov r9b, 1");
    check(std::memcmp(img.mem.data() + SyntheticImage::kSiteOff, kMovR9b1, 3) == 0, "first 3 bytes flipped to 41 B1 01");
    check(std::memcmp(img.mem.data() + SyntheticImage::kSiteOff + 3, orig.data() + SyntheticImage::kSiteOff + 3, 23) == 0,
          "remaining 23 bytes of InitSite untouched");
    check(restore_item_knowledge_growth(img, st) && !st.installed && img.mem == orig, "restore returns exact stock bytes");

    // Late refusal writes nothing
    check(apply_item_knowledge_growth(img, true, &st).status == PatchStatus::Late && img.mem == orig, "late refuses");

    // Foreign request immediate (5001)
    img.reset();
    const uint32_t bad_req = 5001u;
    std::memcpy(img.mem.data() + SyntheticImage::kSiteOff + 9, &bad_req, 4);
    check(probe_item_knowledge_code(img).foreign_req &&
              apply_item_knowledge_growth(img, false, &st).status == PatchStatus::Foreign,
          "foreign immediate 5001 refused");

    // Foreign grow opcode (90 90 90)
    img.reset();
    std::memset(img.mem.data() + SyntheticImage::kSiteOff, 0x90, 3);
    check(probe_item_knowledge_code(img).foreign_grow &&
              apply_item_knowledge_growth(img, false, &st).status == PatchStatus::Foreign,
          "foreign grow opcode refused");

    // Wrong call rel32 target
    img.reset();
    img.mem[SyntheticImage::kSiteOff + 22] ^= 1u;
    check(!probe_item_knowledge_code(img).resolved &&
              apply_item_knowledge_growth(img, false, &st).status == PatchStatus::Differs,
          "wrong call rel32 target refused as Differs");

    // Write failure rolls back cleanly
    img.reset();
    img.fail_apply = true;
    check(apply_item_knowledge_growth(img, false, &st).status == PatchStatus::WriteFailed && img.mem == orig,
          "write failure leaves stock bytes intact");

    // Restore falls back to direct write if revert_patch fails, and reports false if both fail
    img.reset();
    check(apply_item_knowledge_growth(img, false, &st).status == PatchStatus::Installed, "install for fallback test");
    img.fail_revert = true;
    check(restore_item_knowledge_growth(img, st) && img.mem == orig, "fallback_restore succeeds when revert_patch fails");

    img.reset();
    check(apply_item_knowledge_growth(img, false, &st).status == PatchStatus::Installed, "install for double-fail test");
    img.fail_revert = true;
    img.fail_fallback = true;
    check(!restore_item_knowledge_growth(img, st) && st.installed, "restore reports failure when both revert and fallback fail");
}

// ---- Runtime coordinator integration tests against REAL kiln::limits::LimitsEngine ----

struct RuntimeHarness {
    SyntheticImage img;
    KilnApi api{};
    KilnHooksApi hooks{};
    KilnLimitsInternalApi lim{};
    std::unique_ptr<kiln::limits::LimitsEngine> engine;

    bool feature_ok = true, qualified = true;
    bool provide_limits = true;
    bool fail_commit = false;
    uint32_t side = KILN_SIDE_CLIENT;
    unsigned prepared = 0, committed = 0, cancelled = 0, observed = 0;

    static RuntimeHarness* cur;

    static std::string str(KilnStr s) { return s.ptr ? std::string(s.ptr, s.len) : std::string(); }

    void reset(uint32_t s = KILN_SIDE_CLIENT) {
        cur = this;
        side = s;
        feature_ok = qualified = true;
        provide_limits = true;
        fail_commit = false;
        prepared = committed = cancelled = observed = 0;
        img.reset();

        // Reset item_knowledge_room.cpp internal state cleanly between scenarios.
        {
            std::lock_guard lock(g_mu);
            g_qualified = false;
            g_unqualified_why.clear();
            g_world_started.store(false, std::memory_order_release);
            g_expanded = false;
            g_capacity = kStockItemRowCap;
            g_patch = {};
        }
        t_logs.clear();

        engine = std::make_unique<kiln::limits::LimitsEngine>([](KilnOwner o) { return o != 0; }, nullptr);
        kiln::limits::EngineMeta meta{};
        meta.side = side;
        meta.boot_id = "item-know-test";
        meta.kiln_version = "test";
        engine->set_meta(meta);

        hooks = {};
        hooks.header = {sizeof hooks, 2};
        hooks.read = [](uintptr_t at, void* out, size_t n) -> KilnResult {
            return cur->img.read_bytes(at, out, n) ? KILN_OK : KILN_ERR_NOT_FOUND;
        };
        hooks.patch = [](KilnOwner, uintptr_t at, const void* b, size_t n, KilnHandle* out) -> KilnResult {
            return cur->img.apply_patch(at, b, n, out) ? KILN_OK : KILN_ERR_INTERNAL;
        };
        hooks.unpatch = [](KilnHandle h) -> KilnResult {
            return cur->img.revert_patch(h) ? KILN_OK : KILN_ERR_INTERNAL;
        };
        hooks.write = [](uintptr_t at, const void* b, size_t n) -> KilnResult {
            return cur->img.fallback_restore(at, b, n) ? KILN_OK : KILN_ERR_INTERNAL;
        };

        lim = {};
        lim.header = {sizeof lim, KILN_LIMITS_INTERNAL_VERSION};
        lim.prepare = [](const KilnLimitPrepareRequest* r, KilnLimitPrepareReply* out) -> KilnResult {
            const KilnResult rc = cur->engine->prepare(r, out);
            check(rc == KILN_OK && out->admitted && out->ticket && out->proposed_capacity == r->max_capacity,
                  "real LimitsEngine admits planned knowledge.items capacity");
            ++cur->prepared;
            return rc;
        };
        lim.commit = [](const KilnLimitCommit* cm, uint64_t* rev) -> KilnResult {
            ++cur->committed;
            if (cur->fail_commit) return KILN_ERR_INVALID_ARGUMENT;
            const KilnResult rc = cur->engine->commit(cm, rev);
            check(rc == KILN_OK, "real LimitsEngine commits knowledge.items");
            return rc;
        };
        lim.cancel = [](KilnOwner o, uint64_t t, uint32_t code, KilnStr why) -> KilnResult {
            ++cur->cancelled;
            return cur->engine->cancel(o, t, code, why);
        };
        lim.observe = [](const KilnLimitObserve* obs, uint64_t* rev) -> KilnResult {
            ++cur->observed;
            const KilnResult rc = cur->engine->observe(obs, rev);
            check(rc == KILN_OK, "real LimitsEngine accepts observation");
            return rc;
        };

        api = {};
        api.size = sizeof api;
        api.side = []() -> uint32_t { return cur->side; };
        api.feature = [](KilnStr name) -> bool {
            return (str(name) == "quests.item_knowledge" && cur->feature_ok) ||
                   (str(name) == "qualified/quests.item_knowledge" && cur->qualified);
        };
        api.symbol = [](KilnStr name, uintptr_t* out) -> KilnResult {
            return cur->img.symbol(str(name).c_str(), out) ? KILN_OK : KILN_ERR_NOT_FOUND;
        };
        api.constant = [](KilnStr name, int64_t* out) -> KilnResult {
            return cur->img.constant(str(name).c_str(), out) ? KILN_OK : KILN_ERR_NOT_FOUND;
        };
        api.service = [](KilnStr name, uint32_t) -> const void* {
            const std::string n = str(name);
            if (n == KILN_HOOKS_SERVICE) return &cur->hooks;
            if (n == KILN_LIMITS_INTERNAL_SERVICE) return cur->provide_limits ? &cur->lim : nullptr;
            return nullptr;
        };
        g_api = &api;
        g_owner = 11;
    }

    uint64_t room_cap() const {
        KilnCapacityInfo info{};
        info.size = sizeof info;
        const KilnResult rc = engine->get_room(KilnStr{"knowledge.items", 15}, KILN_CAPACITY_NO_WORLD_KIND, &info);
        return rc == KILN_OK && info.readiness == KILN_CAPACITY_VALID ? info.capacity : 0;
    }
};

RuntimeHarness* RuntimeHarness::cur = nullptr;

void test_runtime_real_limits() {
    RuntimeHarness h;

    // 1. Both client AND server sides expand cleanly across all boundaries!
    for (const uint32_t side : {KILN_SIDE_CLIENT, KILN_SIDE_SERVER}) {
        // <= 5,000: ZERO prepares, ZERO patches, ZERO observations!
        h.reset(side);
        const auto orig = h.img.mem;
        item_knowledge_room_main();
        std::string why;
        check(item_row_max(4607, {{"mod-a", 393}}, &why) == 5000u && why.empty(), "<= 5,000 returns 5,000");
        check(h.prepared == 0 && h.committed == 0 && h.observed == 0 && h.img.apply_calls == 0 && h.img.mem == orig,
              "<= 5,000 touches zero bytes and makes zero limits calls");

        check(item_row_max(6096, {}, &why) == 8192 && h.committed == 1, "served rows alone need growth");
        check(item_row_max(6096, {{"more", 75}}, &why) == 8192 && h.img.apply_calls == 1 && h.observed == 1,
              "served plus added rows reuse the constructor and refresh usage");
        h.img.mem[SyntheticImage::kCtorOff + kGrowOffset] ^= 1;
        check(item_row_max(6096, {{"more", 76}}, &why) == 5000 && !why.empty() && h.img.apply_calls == 1,
              "changed constructor cannot reuse committed room");
        h.reset(side);
        h.qualified = false;
        item_knowledge_room_main();
        check(item_row_max(6096, {}, &why) == 5000 && !h.img.apply_calls && !h.prepared,
              "resolved but unqualified refuses growth");
        // 8,193 is the first actual rehash.
        for (const auto& [total, want_cap] : {
                 std::pair{5001u, 8192u}, {6096u, 8192u}, {7281u, 8192u},
                 {7282u, 8192u}, {8192u, 8192u}, {8193u, 16384u}, {10000u, 16384u}, {16384u, 16384u},
             }) {
            h.reset(side);
            item_knowledge_room_main();
            why.clear();
            const uint32_t add = total - 4607u;
            const uint32_t a = add / 2u;
            const uint32_t b = add - a;
            const uint32_t got = item_row_max(4607, {{"pack-a", a}, {"pack-b", b}}, &why);
            check(got == want_cap && why.empty(), "item_row_max returns committed expanded capacity");
            check(h.prepared == 1 && h.committed == 1 && h.cancelled == 0 && h.img.apply_calls == 1,
                  "single prepare, commit, and code patch");
            check(std::memcmp(h.img.mem.data() + SyntheticImage::kSiteOff, kMovR9b1, 3) == 0,
                  "InitSite flipped to 41 B1 01");
            check(h.room_cap() == want_cap, "real LimitsEngine reports exact committed capacity");
        }
    }

    // 2. Idempotent repeat call & second-step accounting upgrade (8,192 -> 16,384 without re-patching!)
    {
        h.reset(KILN_SIDE_CLIENT);
        item_knowledge_room_main();
        std::string why;
        check(item_row_max(4607, {{"mod-a", 1489}}, &why) == 8192u, "first call commits 8,192 for 6,096 rows");
        check(item_row_max(4607, {{"mod-a", 2000}}, &why) == 8192u && h.prepared == 1 && h.img.apply_calls == 1,
              "repeat call <= 8,192 is idempotent");
        check(item_row_max(4607, {{"mod-a", 5000}}, &why) == 16384u && h.prepared == 2 && h.committed == 2 &&
                  h.img.apply_calls == 1 && h.room_cap() == 16384u,
              "upgrade 8,192 -> 16,384 commits higher capacity without re-patching code");
    }

    // 3. Commit failure rolls back code patch back to 45 33 C9, cancels ticket, observes stock refusal!
    {
        h.reset(KILN_SIDE_CLIENT);
        const auto orig = h.img.mem;
        item_knowledge_room_main();
        h.fail_commit = true;
        std::string why;
        check(item_row_max(4607, {{"mod-a", 1489}}, &why) == 5000u && !why.empty(), "commit failure returns 5,000");
        check(h.prepared == 1 && h.committed == 1 && h.cancelled == 1 && h.observed == 1,
              "commit failure cancels ticket and observes stock");
        check(h.img.apply_calls == 1 && h.img.revert_calls == 1 && h.img.mem == orig,
              "commit failure restores exact 45 33 C9 bytes");
        check(h.room_cap() == 0u, "after rollback real LimitsEngine offers no unbacked room");
    }

    // 4. Unqualified build refuses with zero patches
    {
        h.reset(KILN_SIDE_CLIENT);
        const auto orig = h.img.mem;
        h.feature_ok = false;
        item_knowledge_room_main();
        std::string why;
        check(item_row_max(4607, {{"mod-a", 1489}}, &why) == 5000u && !why.empty(), "unqualified returns 5,000");
        check(h.prepared == 0 && h.img.apply_calls == 0 && h.img.mem == orig && h.observed == 1,
              "unqualified writes zero bytes and observes refusal");
    }

    // 5. Foreign code modification refuses with zero patches
    {
        h.reset(KILN_SIDE_CLIENT);
        item_knowledge_room_main();
        std::memset(h.img.mem.data() + SyntheticImage::kSiteOff, 0x90, 3);
        const auto foreign_mem = h.img.mem;
        std::string why;
        check(item_row_max(4607, {{"mod-a", 1489}}, &why) == 5000u && !why.empty(), "foreign site returns 5,000");
        check(h.prepared == 0 && h.img.apply_calls == 0 && h.img.mem == foreign_mem && h.observed == 1,
              "foreign site writes zero bytes");
    }

    // 6. Late world-started refuses with zero patches
    {
        h.reset(KILN_SIDE_CLIENT);
        const auto orig = h.img.mem;
        item_knowledge_room_main();
        item_knowledge_note_world_started();
        std::string why;
        check(item_row_max(4607, {{"mod-a", 1489}}, &why) == 5000u && !why.empty(), "late world-started returns 5,000");
        check(h.prepared == 0 && h.img.apply_calls == 0 && h.img.mem == orig && h.observed == 1,
              "late world-started writes zero bytes");
    }

    // 7. Missing kiln.internal.limits refuses safely with zero patches
    {
        h.reset(KILN_SIDE_CLIENT);
        const auto orig = h.img.mem;
        h.provide_limits = false;
        item_knowledge_room_main();
        std::string why;
        check(item_row_max(4607, {{"mod-a", 1489}}, &why) == 5000u && !why.empty(), "missing limits returns 5,000");
        check(h.img.apply_calls == 0 && h.img.mem == orig, "missing limits writes zero bytes");
    }
}

}  // namespace

int main() {
    test_planner();
    test_patch_group();
    test_runtime_real_limits();
    std::printf("item_knowledge_room_test: %d checks passed\n", g_checks);
    return 0;
}
