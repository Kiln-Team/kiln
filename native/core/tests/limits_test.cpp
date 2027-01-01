// SPDX-License-Identifier: MIT
// Host test of kiln.limits, kiln.internal.limits, kiln_limits_util.hpp, limits.def and LimitsEngine (ASan/UBSan).
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "services/limits_engine.h"

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::fprintf(stderr, "FAIL %s\n", what);
    }
}

KilnStr ks(const char* s) { return s ? KilnStr{s, std::strlen(s)} : KilnStr{nullptr, 0}; }

// ---- Mock PatchTarget for ordered patch-group and every rollback prefix ----
struct MockPatchTarget final : kiln::limits_util::PatchTarget {
    std::vector<uint8_t> mem;
    uintptr_t base = 0x10000;
    struct PatchRec {
        uintptr_t addr;
        std::vector<uint8_t> orig;
        std::vector<uint8_t> repl;
    };
    std::map<KilnHandle, PatchRec> live_patches;
    KilnHandle next_handle = 1;
    std::vector<uintptr_t> write_order;
    std::vector<uintptr_t> undo_order;
    int fail_on_patch_index = -1;       // 0-based apply call index to fail
    bool throw_on_fail = false;         // simulate exception after partial write
    bool corrupt_on_fail = false;       // write replacement before returning false
    int fail_unpatch_handle = -1;       // handle whose revert_patch fails (tests fallback_restore)
    uintptr_t foreign_edit_addr = 0;    // overwrite with foreign byte when rollback starts
    bool fail_read = false;
    uintptr_t change_after_first_write = 0;

    explicit MockPatchTarget(size_t n = 256) : mem(n, 0xCC) {}

    void put_u32(size_t off, uint32_t v) { std::memcpy(mem.data() + off, &v, 4); }
    uint32_t get_u32(size_t off) const {
        uint32_t v = 0;
        std::memcpy(&v, mem.data() + off, 4);
        return v;
    }

    bool read_bytes(uintptr_t addr, void* out, size_t n) override {
        if (fail_read || addr < base || addr - base + n > mem.size()) return false;
        std::memcpy(out, mem.data() + (addr - base), n);
        return true;
    }

    bool apply_patch(uintptr_t addr, const void* bytes, size_t n, KilnHandle* out_handle) override {
        const int call = static_cast<int>(write_order.size());
        write_order.push_back(addr);
        if (addr < base || addr - base + n > mem.size()) return false;
        if (call == fail_on_patch_index) {
            if (corrupt_on_fail) std::memcpy(mem.data() + (addr - base), bytes, n);
            if (foreign_edit_addr >= base && foreign_edit_addr - base + 4 <= mem.size()) {
                const uint32_t foreign = 0xDEADBEEFu;
                std::memcpy(mem.data() + (foreign_edit_addr - base), &foreign, 4);
            }
            if (throw_on_fail) throw std::runtime_error("simulated OOM during patch record allocation");
            return false;
        }
        PatchRec rec{addr, {}, {}};
        rec.orig.assign(mem.data() + (addr - base), mem.data() + (addr - base) + n);
        rec.repl.assign(static_cast<const uint8_t*>(bytes), static_cast<const uint8_t*>(bytes) + n);
        std::memcpy(mem.data() + (addr - base), bytes, n);
        const KilnHandle h = next_handle++;
        live_patches.emplace(h, std::move(rec));
        if (call == 0 && change_after_first_write) put_u32(change_after_first_write - base, 9999);
        *out_handle = h;
        return true;
    }

    bool revert_patch(KilnHandle handle) override {
        auto it = live_patches.find(handle);
        if (it == live_patches.end()) return false;
        undo_order.push_back(it->second.addr);
        if (static_cast<int>(handle) == fail_unpatch_handle) {
            live_patches.erase(it);
            return false;
        }
        // Only restore if bytes still match replacement (realistic hooks check).
        const size_t off = it->second.addr - base;
        if (std::memcmp(mem.data() + off, it->second.repl.data(), it->second.repl.size()) == 0) {
            std::memcpy(mem.data() + off, it->second.orig.data(), it->second.orig.size());
        }
        live_patches.erase(it);
        return true;
    }

    bool fallback_restore(uintptr_t addr, const void* bytes, size_t n) override {
        if (addr < base || addr - base + n > mem.size()) return false;
        std::memcpy(mem.data() + (addr - base), bytes, n);
        return true;
    }
};

void test_catalogue_validation() {
    using namespace kiln::limits;
    check(kLimitCount >= kRegisterRowCount, "catalogue covers the register");
    check(kCatalogueCheck.ok, "compiled limits.def passes consteval validation");

    // Verify the spelled keys from DESIGN.md and PLAN-1..4.md resolve cleanly.
    const char* const spelled[] = {
        "animation.bodies", "animation.graph.bytes", "animation.pose.bytes", "body.gradients",
        "building.materials.0", "building.materials.walls", "building.preview", "building.selector.0",
        "content.items", "content.recipes", "creator.options", "impact.heap.bytes", "knowledge.items",
        "knowledge.triggers", "knowledge.world", "map.display.markers", "map.menu.altars", "map.tombstones",
        "recipes.ui.seen", "recipes.ui.state", "recipes.unlocked.0.42", "recipes.workshop.42", "recipes.workshops",
        "render.clusters", "render.decals",
        "render.feedback", "render.fog.tiles", "render.material.pbr", "render.material.grid", "render.models",
        "render.stream.hashes", "render.stream.shapes", "render.texture.records", "render.view.queues",
        "save.knowledge", "ui.altar.borders", "ui.altar.rows", "ui.crafting.tabs", "ui.dialog.texts",
        "ui.dialog.voices", "ui.difficulty.steps", "ui.texture.bytes", "ui.texture.keys", "ui.texture.loads",
        "ui.widgets.hit", "vfx.curve.bytes", "vfx.curves", "vfx.mesh.bytes", "vfx.mesh.records", "vfx.sounds",
        "vfx.texture.records", "water.display.bytes", "water.display.messages", "world.base.areas",
        "world.callbacks", "world.programs", "world.store.instances",
    };
    for (const char* key : spelled) {
        const size_t idx = lookup_descriptor(key);
        if (idx == kLimitCount) std::fprintf(stderr, "missing spelled key: %s\n", key);
        check(idx < kLimitCount, "spelled key resolves in catalogue");
    }
    // Exact specialization wins over family wildcard: render.material.pbr (4096) vs render.material.grid (128).
    check(kLimitDescriptors[lookup_descriptor("render.material.pbr")].stock_default == 4096,
          "render.material.pbr resolves to exact PBR descriptor (4096)");
    check(kLimitDescriptors[lookup_descriptor("render.material.grid")].stock_default == 128,
          "render.material.grid resolves to effect family descriptor (128)");
    {
        const auto& rec = kLimitDescriptors[lookup_descriptor("vfx.mesh.records")];
        check(rec.stock_default == 1023 && (rec.flags & DescExcludesNullSlot) != 0 && (rec.flags & DescActiveWriter) == 0,
              "vfx.mesh.records excludes reserved slot 0 (1,023 usable)");
    }
    check(kLimitDescriptors[lookup_descriptor("ui.texture.keys")].stock_default == 0,
          "directory count plus 128 has no fixed stock capacity");
    check(kLimitDescriptors[lookup_descriptor("world.programs")].element_size == 0,
          "world program stride varies by build");
    for (const char* key : {"content.items", "content.recipes"})
        check(kLimitDescriptors[lookup_descriptor(key)].scope == ScopeKind::World, "each world has an item list and a recipe list of its own");
    // Reject bad runtime keys (uppercase, pointer hex, empty, trailing dot, wildcard).
    check(lookup_descriptor("VFX.mesh.bytes") == kLimitCount, "uppercase key rejected");
    check(lookup_descriptor("recipes.workshop.0x7ff712345678") == kLimitCount, "pointer-like suffix rejected");
    check(lookup_descriptor("recipes.workshop.*") == kLimitCount, "literal wildcard rejected at runtime");
    check(lookup_descriptor("unknown.key") == kLimitCount, "unknown key rejected");

    // Only finished writers can be active.
    std::set<std::string> active;
    for (size_t i = 0; i < kLimitCount; ++i)
        if ((kLimitDescriptors[i].flags & DescActiveWriter) != 0) active.emplace(kLimitDescriptors[i].key);
    check(active == std::set<std::string>{"vfx.mesh.bytes", "animation.pose.bytes", "body.gradients", "creator.options",
                                          "world.callbacks", "vfx.curves", "vfx.curve.bytes", "vfx.sounds",
                                          "recipes.workshop.*", "recipes.unlocked.*", "recipes.workshops",
                                          "recipes.ui.state", "recipes.ui.seen", "knowledge.items",
                                          "ui.difficulty.steps", "ui.altar.rows", "content.items", "content.recipes"},
          "only the finished writers have DescActiveWriter");
    {
        const auto& diff = kLimitDescriptors[lookup_descriptor("ui.difficulty.steps")];
        check(diff.element_size == 4 && diff.stock_default == 32 && diff.max_value == 4096 &&
                  diff.scope == ScopeKind::Process && diff.binding == BindingMethod::GrowOwnedStorage &&
                  (diff.flags & (DescActiveWriter | DescPow2 | DescDoubleOnGrow | DescPeakOnly)) ==
                      (DescActiveWriter | DescPow2 | DescDoubleOnGrow | DescPeakOnly),
              "ui.difficulty.steps descriptor matches menus lane contract");
        const auto& rows = kLimitDescriptors[lookup_descriptor("ui.altar.rows")];
        check(rows.element_size == 72 && rows.stock_default == 32 && rows.max_value == 255 &&
                  rows.class_mask == ClassB && rows.binding == BindingMethod::GrowOwnedStorage &&
                  (rows.flags & (DescActiveWriter | DescPeakOnly | DescPow2)) == (DescActiveWriter | DescPeakOnly) &&
                  rows.site_group == "ui.altar_paging" && rows.sibling_key.empty(),
              "ui.altar.rows descriptor matches menus lane contract");
        const auto& borders = kLimitDescriptors[lookup_descriptor("ui.altar.borders")];
        check(borders.stock_default == 32 && borders.max_value == 32 && borders.class_mask == ClassC &&
                  borders.decision == Decision::CannotExtend && borders.binding == BindingMethod::None &&
                  (borders.flags & DescActiveWriter) == 0 && (borders.flags & DescPeakOnly) != 0 &&
                  borders.site_group == "ui.altar_borders" && borders.sibling_key.empty(),
              "ui.altar.borders descriptor is read-only fixed 32/32 and decoupled from ui.altar.rows");
    }

    // Negative compile/runtime catalogue validation tests.
    LimitDescriptor base_d = kLimitDescriptors[0];
    base_d.prereq_key = "";
    base_d.sibling_key = "";
    {
        LimitDescriptor dup[2] = {base_d, base_d};
        check(validate_catalogue(dup, 2, false).error == CatalogueError::DuplicateKey, "rejects duplicate key");
    }
    {
        LimitDescriptor bad_u = base_d;
        bad_u.unit = Unit::Invalid;
        check(validate_catalogue(&bad_u, 1, false).error == CatalogueError::UnsupportedUnit, "rejects unsupported unit");
    }
    {
        LimitDescriptor no_msrc = base_d;
        no_msrc.measure_source = "";
        check(validate_catalogue(&no_msrc, 1, false).error == CatalogueError::EmptyField, "rejects missing measure_source");
    }
    {
        LimitDescriptor grow_e = base_d;
        grow_e.key = "save.illegal";
        grow_e.class_mask = ClassE;
        grow_e.decision = Decision::Extend1;
        grow_e.binding = BindingMethod::SizeAtCreation;
        check(validate_catalogue(&grow_e, 1, false).error == CatalogueError::GrowableClassE, "rejects growable E row");
    }
    {
        LimitDescriptor placeholder = base_d;
        placeholder.key = "future.placeholder";
        placeholder.decision = Decision::Extend3;
        placeholder.flags |= DescActiveWriter;
        check(validate_catalogue(&placeholder, 1, false).error == CatalogueError::InactivePlaceholder,
              "rejects active future placeholder");
        placeholder = kLimitDescriptors[lookup_descriptor("knowledge.world")];
        placeholder.flags |= DescActiveWriter;
        check(validate_catalogue(&placeholder, 1, false).error == CatalogueError::InactivePlaceholder,
              "local cache writers cannot activate world knowledge");
    }
    {
        LimitDescriptor cyc[2] = {base_d, base_d};
        cyc[0].key = "a.one";
        cyc[0].prereq_key = "a.two";
        cyc[1].key = "a.two";
        cyc[1].prereq_key = "a.one";
        check(validate_catalogue(cyc, 2, false).error == CatalogueError::PrerequisiteCycle, "rejects prerequisite cycle");
    }
    {
        LimitDescriptor miss = base_d;
        miss.prereq_key = "no.such.prereq";
        check(validate_catalogue(&miss, 1, false).error == CatalogueError::MissingReference, "rejects missing prereq");
    }
}

void test_checked_arithmetic_and_sizing() {
    using namespace kiln::limits_util;
    uint64_t v = 0;
    check(checked_add(10, 20, &v) && v == 30, "checked_add normal");
    check(!checked_add(UINT64_MAX, 1, &v), "checked_add overflow");
    check(!checked_add3(UINT64_MAX - 5, 3, 3, &v), "checked_add3 overflow");
    check(!checked_sub(5, 6, &v), "checked_sub underflow");
    check(!checked_mul(UINT64_MAX / 2 + 1, 2, &v), "checked_mul overflow");
    check(checked_ceil_div(0, 8, &v) && v == 0, "ceil_div 0");
    check(checked_ceil_div(1, 8, &v) && v == 1, "ceil_div 1/8");
    check(checked_ceil_div(8, 8, &v) && v == 1, "ceil_div 8/8");
    check(checked_ceil_div(UINT64_MAX, 8, &v) && v == (UINT64_MAX / 8) + 1, "ceil_div UINT64_MAX no overflow");
    check(!checked_ceil_div(10, 0, &v), "ceil_div by 0 rejected");
    check(!checked_align_up(UINT64_MAX - 5, 16, &v), "align_up overflow");
    check(checked_next_pow2(0, &v) && v == 1, "next_pow2(0)");
    check(checked_next_pow2(65, &v) && v == 128, "next_pow2(65)");
    check(!checked_next_pow2((uint64_t{1} << 63) + 1, &v), "next_pow2 overflow");
    uint32_t u32 = 0;
    check(checked_narrow(UINT32_MAX, &u32) && u32 == UINT32_MAX, "narrow u32 max");
    check(!checked_narrow(uint64_t{UINT32_MAX} + 1, &u32), "narrow u32 overflow rejected");
    uint16_t u16 = 0;
    check(!checked_narrow(65536, &u16), "narrow u16 overflow rejected");

    // 1. VFX mesh bytes (DESIGN.md exact numbers): baseline 17,789,548 + 16,384 reserve, stock 17,825,792.
    {
        SizePolicy p{};
        p.stock = 17825792;
        p.quantum = 65536;
        p.max_representable = 0x7FFFFFFF;
        p.byte_heap_margin = true;
        // Clean
        p.changed = false;
        p.added_bytes = 0;
        auto r0 = compute_size(17789548, 16384, p);
        check(r0.status == SizeStatus::Ok && r0.capacity == 17825792 && !r0.expanded, "vfx mesh clean keeps stock");
        // Exact fit: +19,860 B
        p.changed = true;
        p.added_bytes = 19860;
        auto r1 = compute_size(17789548 + 19860, 16384, p);
        check(r1.status == SizeStatus::Ok && r1.capacity == 17825792 && !r1.expanded, "vfx mesh +19860 exact fit");
        // +19,861 B -> +64 KiB quantum
        p.added_bytes = 19861;
        auto r2 = compute_size(17789548 + 19861, 16384, p);
        check(r2.status == SizeStatus::Ok && r2.capacity == 17891328 && r2.expanded, "vfx mesh +19861 extends to 17891328");
        // +65,536 B mesh -> exact DESIGN.md 17,891,328 B
        p.added_bytes = 65536;
        auto r3 = compute_size(17789548 + 65536, 16384, p);
        check(r3.status == SizeStatus::Ok && r3.capacity == 17891328 && r3.expanded, "vfx mesh +65536 gives 17891328");
        // Never auto-double a GPU byte heap.
        p.double_on_grow = true;
        auto bad = compute_size(17789548 + 65536, 16384, p);
        check(bad.status == SizeStatus::InvalidPolicy, "byte_heap + double_on_grow rejected");
    }

    // 2. Animation pose bytes (DESIGN.md exact numbers): J=104 -> s=5008; 26=130208 fits 128 KiB; 27=135216 -> 155,648.
    {
        SizePolicy p{};
        p.stock = 131072;
        p.quantum = 4096;
        p.changed = true;
        auto r26 = compute_size(26 * 5008, 0, p);
        check(r26.status == SizeStatus::Ok && r26.capacity == 131072 && !r26.expanded, "pose 26*5008 fits stock 128 KiB");
        auto r27 = compute_size(27 * 5008, 0, p);
        check(r27.status == SizeStatus::Ok && r27.capacity == 155648 && r27.expanded, "pose 27*5008 gives 155648");
        auto r10 = compute_size(10 * 12304, 0, p);
        check(r10.status == SizeStatus::Ok && r10.capacity == 131072 && !r10.expanded, "pose 10*12304 fits stock");
        auto r11 = compute_size(11 * 12304, 0, p);
        check(r11.status == SizeStatus::Ok && r11.capacity == 155648 && r11.expanded, "pose 11*12304 gives 155648");
    }

    // 3. Hash map load rules: half load (body.gradients 32/33), three-quarter load (96/97), leave-one-empty, null slot sentinel.
    {
        HashMapRule half{1, 2, 0, false, true};
        SizePolicy p{};
        p.stock = 32;
        p.changed = true;
        auto h32 = compute_hash_size(32, 0, p, half);
        check(h32.status == SizeStatus::Ok && h32.admissible == 32 && h32.buckets == 64 && !h32.expanded, "gradients 32 stays 64 buckets");
        auto h33 = compute_hash_size(33, 0, p, half);
        check(h33.status == SizeStatus::Ok && h33.admissible == 64 && h33.buckets == 128 && h33.request == 64 && h33.expanded,
              "gradients 33 gives request 64 / 128 buckets");

        p.max_representable = 63;
        check(compute_hash_size(33, 0, p, half).status == SizeStatus::ExceedsMax,
              "constructor rounding cannot exceed the admissible ceiling");
        p.max_representable = 100;
        auto exact = compute_hash_size(64, 0, p, half);
        check(exact.status == SizeStatus::Ok && exact.admissible == 64 && exact.trimmed_headroom,
              "trim extra hash buckets when the exact demand fits");
        check(compute_hash_size(0, 0, {}, half).buckets == 0, "no demand or stock needs no allocation");
        check(compute_hash_size(1, 0, p, half, 32).status == SizeStatus::ExceedsMax,
              "bucket limit cannot silently shrink a stock map");
        p.max_representable = 31;
        check(compute_size(1, 0, p).status == SizeStatus::ExceedsMax, "baseline respects device ceiling");

        HashMapRule tq{3, 4, 0, false, false};
        uint64_t b = 0, adm = 0;
        check(buckets_for_admissible(96, tq, &b) && b == 128 && admissible_from_buckets(b, tq, &adm) && adm == 96,
              "3/4 load 96 -> 128 buckets");
        check(buckets_for_admissible(97, tq, &b) && b == 256 && admissible_from_buckets(b, tq, &adm) && adm == 192,
              "3/4 load 97 -> 256 buckets");

        HashMapRule one_empty{0, 0, 0, true, false};
        check(buckets_for_admissible(2047, one_empty, &b) && b == 2048, "leave-one-empty 2047 -> 2048");
        check(buckets_for_admissible(2048, one_empty, &b) && b == 4096, "leave-one-empty 2048 -> 4096");

        HashMapRule null_slot{1, 1, 1, false, false};
        check(admissible_from_buckets(16384, null_slot, &adm) && adm == 16383, "null slot excluded from 16384 -> 16383");
        check(admissible_from_buckets(4096, null_slot, &adm) && adm == 4095, "null slot excluded from 4096 -> 4095");
    }

    // 4. Headroom trimming vs refusal at max_representable + even rounding (recipes 513 -> 578).
    {
        SizePolicy p{};
        p.stock = 512;
        p.quantum = 2;
        p.changed = true;
        auto r513 = compute_size(513, 0, p);
        check(r513.status == SizeStatus::Ok && r513.capacity == 578, "recipes 513 with 1/8 margin and even quantum gives 578");
        p.max_representable = 541;  // headroom 578 trimmed to valid even quantum 540 >= 513
        auto rtrim = compute_size(513, 0, p);
        check(rtrim.status == SizeStatus::Ok && rtrim.capacity == 540 && rtrim.trimmed_headroom,
              "tight max trims headroom only to valid quantum");
        p.max_representable = 512;
        auto rref = compute_size(513, 0, p);
        check(rref.status == SizeStatus::ExceedsMax, "N > max refused");
        auto rovf = compute_size(UINT64_MAX - 5, 10, p);
        check(rovf.status == SizeStatus::Overflow, "U + R overflow refused");
    }
}

void test_patch_group_and_rollback_prefixes() {
    using namespace kiln::limits_util;
    auto make_sites = [](uintptr_t base) {
        return std::array<PatchSite, 5>{{
            PatchSite::u32("record bytes", base + 0x00, 0x00060000u, 0x000C0000u),
            PatchSite::u32("pending bits", base + 0x10, 2048u, 4096u),
            PatchSite::u32("init loop", base + 0x20, 2048u, 4096u),
            PatchSite::u32("record capacity", base + 0x30, 2048u, 4096u),
            PatchSite::u32("map request", base + 0x40, 2048u, 4096u),
        }};
    };
    auto seed = [](MockPatchTarget& t, const std::array<PatchSite, 5>& s) {
        for (size_t i = 0; i < 5; ++i) {
            uint32_t orig = 0;
            std::memcpy(&orig, s[i].original.data(), 4);
            t.put_u32(s[i].address - t.base, orig);
        }
    };

    // 1. Clean 5-site apply + reverse restore.
    {
        MockPatchTarget t;
        auto sites = make_sites(t.base);
        seed(t, sites);
        KilnHandle handles[5]{};
        auto res = PatchGroup::apply(t, sites.data(), 5, handles, false);
        check(res.status == PatchStatus::Installed, "5-site patch installs cleanly");
        check(t.write_order.size() == 5 && t.write_order[0] == t.base && t.write_order[4] == t.base + 0x40,
              "writes in exact backing-before-bound order");
        check(t.get_u32(0x00) == 0x000C0000u && t.get_u32(0x40) == 4096u, "all sites hold replacement");
        check(PatchGroup::any_foreign(t, sites.data(), 5), "any_foreign detects raised bytes");
        check(PatchGroup::restore(t, sites.data(), 5, handles), "restore puts all five back");
        check(t.undo_order.size() == 5 && t.undo_order[0] == t.base + 0x40 && t.undo_order[4] == t.base,
              "restores in exact reverse order");
        check(t.get_u32(0x00) == 0x00060000u && t.get_u32(0x40) == 2048u, "all sites hold original after restore");
    }

    // 2. Late, overlapping, and foreign preflight reject with zero writes.
    {
        MockPatchTarget t;
        auto sites = make_sites(t.base);
        seed(t, sites);
        KilnHandle handles[5]{};
        check(PatchGroup::apply(t, sites.data(), 5, handles, true).status == PatchStatus::Late, "late rejects");
        check(t.write_order.empty(), "late writes nothing");

        PatchSite overlap[2] = {
            PatchSite::u32("a", t.base + 0x00, 1, 2),
            PatchSite::u32("b", t.base + 0x02, 1, 2),
        };
        check(PatchGroup::apply(t, overlap, 2, handles, false).status == PatchStatus::InvalidSite, "overlap rejected");

        t.put_u32(0x30, 9999u);  // foreign edit on site 3
        auto f = PatchGroup::apply(t, sites.data(), 5, handles, false);
        check(f.status == PatchStatus::ForeignOrDiffers && f.site_index == 3, "foreign preflight rejects site 3");
        check(t.write_order.empty(), "foreign preflight writes nothing");
    }

    {
        MockPatchTarget t;
        auto sites = make_sites(t.base);
        seed(t, sites);
        t.change_after_first_write = sites[1].address;
        KilnHandle handles[5]{};
        auto res = PatchGroup::apply(t, sites.data(), 5, handles, false);
        check(res.status == PatchStatus::ForeignOrDiffers && t.write_order.size() == 1 &&
                  t.get_u32(0x10) == 9999 && t.get_u32(0) == 0x60000,
              "later site changed after preflight stays untouched and prefix rolls back");
    }

    // 3. Every rollback prefix (fail on site 0, 1, 2, 3, 4) + exception + fallback_restore.
    for (int fail_at = 0; fail_at < 5; ++fail_at) {
        MockPatchTarget t;
        auto sites = make_sites(t.base);
        seed(t, sites);
        t.fail_on_patch_index = fail_at;
        t.corrupt_on_fail = (fail_at % 2 == 1);
        t.throw_on_fail = (fail_at == 3);
        KilnHandle handles[5]{};
        auto res = PatchGroup::apply(t, sites.data(), 5, handles, false);
        check(res.status == PatchStatus::WriteFailed && res.site_index == static_cast<size_t>(fail_at),
              "rollback prefix fails cleanly at exact site");
        bool all_orig = true;
        for (size_t i = 0; i < 5; ++i) {
            uint32_t orig = 0;
            std::memcpy(&orig, sites[i].original.data(), 4);
            if (t.get_u32(sites[i].address - t.base) != orig) all_orig = false;
        }
        check(all_orig, "every site restored to original after rollback prefix");
    }

    // 4. Unpatch fails -> fallback_restore restores still-owned bytes cleanly.
    {
        MockPatchTarget t;
        auto sites = make_sites(t.base);
        seed(t, sites);
        t.fail_on_patch_index = 2;
        t.fail_unpatch_handle = 1;  // site 0 revert_patch fails -> fallback_restore saves it
        KilnHandle handles[5]{};
        auto res = PatchGroup::apply(t, sites.data(), 5, handles, false);
        check(res.status == PatchStatus::WriteFailed && t.get_u32(0x00) == 0x00060000u,
              "fallback_restore recovers failed unpatch");
    }

    // 5. Foreign concurrent modification during rollback: never overwrite foreign bytes, report RollbackFailed.
    {
        MockPatchTarget t;
        auto sites = make_sites(t.base);
        seed(t, sites);
        t.fail_on_patch_index = 3;
        t.foreign_edit_addr = t.base + 0x10;  // foreign code modifies site 1 before rollback reaches it
        KilnHandle handles[5]{};
        auto res = PatchGroup::apply(t, sites.data(), 5, handles, false);
        check(res.status == PatchStatus::RollbackFailed, "foreign concurrent edit during rollback gives RollbackFailed");
        check(t.undo_order.size() == 1 && t.undo_order.front() == sites[2].address,
              "never ask the target to revert somebody else's bytes");
        check(t.get_u32(0x10) == 0xDEADBEEFu, "foreign bytes are NOT overwritten during rollback");
        check(t.get_u32(0x20) == 2048u, "site 2 (newer than foreign site 1) was still rolled back");
    }
}

void test_tagged_array_and_live_blocks() {
    using namespace kiln::limits_util;
    const uintptr_t list = 0x20000;
    const size_t inline_off = 0x28;
    const uintptr_t alloc = 0x30000;

    check(TaggedArray::tag_allocator(alloc) == (alloc | 1u), "tag sets bit 0");
    check(TaggedArray::untag_allocator(alloc | 1u) == alloc, "untag clears bit 0");
    check(TaggedArray::is_inline_data(list, list + inline_off, inline_off, 64, 64), "inline pointer detected");
    check(!TaggedArray::should_free_heap(list, list + inline_off, inline_off, 64, 64), "never free inline data");
    check(!TaggedArray::should_free_heap(list, 0, inline_off, 128, 64), "never free null");
    check(TaggedArray::should_free_heap(list, 0x90000, inline_off, 128, 64), "heap buffer may be freed");

    check(TaggedArray::classify_grow(list, list + inline_off, inline_off, 64, 64, 0, alloc) == ArrayGrowDecision::Install,
          "inline without allocator -> Install");
    check(TaggedArray::classify_grow(list, list + inline_off, inline_off, 64, 64, alloc | 1u, alloc) ==
              ArrayGrowDecision::KeepExisting,
          "existing allocator -> KeepExisting");
    check(TaggedArray::classify_grow(list, 0x90000, inline_off, 128, 64, 0, alloc) == ArrayGrowDecision::ForeignHeap,
          "foreign heap without allocator -> ForeignHeap");

    LiveBlockTracker<4, 16> tracker;
    int a = 1, b = 2, c = 3, d = 4, e = 5;
    check(tracker.try_reserve() && tracker.commit_insert(&a), "live block 1");
    check(tracker.try_reserve() && tracker.commit_insert(&b), "live block 2");
    check(tracker.try_reserve() && tracker.commit_insert(&c), "live block 3");
    check(tracker.try_reserve() && tracker.commit_insert(&d), "live block 4");
    check(!tracker.try_reserve(), "max live blocks enforced");
    check(tracker.contains(&b) && !tracker.contains(&e), "contains checks live set");
    check(!tracker.erase(&e), "foreign free refused");
    check(tracker.erase(&b) && !tracker.erase(&b), "double free refused");
    check(tracker.try_reserve() && tracker.commit_insert(&e), "slot reclaimed after erase");
}

void test_retirement() {
    using namespace kiln::limits;
    std::atomic<bool> alive{true}, pause{false}, checked{false};
    LimitsEngine eng([&](KilnOwner) {
        const bool was_alive = alive.load();
        if (pause) {
            checked = true;
            while (pause) std::this_thread::yield();
        }
        return was_alive;
    });
    KilnCapacityInfo initial{};
    initial.size = sizeof initial;
    check(eng.get_room(ks("body.gradients"), KILN_CAPACITY_NO_WORLD_KIND, &initial) == KILN_OK &&
              initial.readiness == KILN_CAPACITY_NOT_READY && initial.capacity == 0, "before boot there is no room estimate");
    check(eng.get_room(ks("bad..key"), KILN_CAPACITY_NO_WORLD_KIND, &initial) == KILN_ERR_INVALID_ARGUMENT,
          "malformed public key rejected");
    check(eng.get_room(ks("unknown.key"), KILN_CAPACITY_NO_WORLD_KIND, &initial) == KILN_OK &&
              initial.readiness == KILN_CAPACITY_NOT_FOUND, "unknown key is a structured refusal");
    eng.set_boot("first", "1", KILN_SIDE_SERVER);
    check(eng.get_room(ks("body.gradients"), KILN_CAPACITY_NO_WORLD_KIND, &initial) == KILN_OK &&
              initial.readiness == KILN_CAPACITY_NOT_FOUND, "client-only key absent on dedicated server");
    check(eng.get_room(ks("world.programs"), KILN_WORLD_CLIENT, &initial) == KILN_OK &&
              initial.readiness == KILN_CAPACITY_NO_WORLD, "dedicated server cannot have client world");
    eng.set_runtime("test", 1, KILN_SIDE_SERVER, "", false, false);
    check(eng.get_room(ks("animation.pose.bytes"), KILN_CAPACITY_NO_WORLD_KIND, &initial) == KILN_OK &&
              initial.readiness == KILN_CAPACITY_NOT_READY, "unmeasured server build cannot grant room");
    KilnLimitObserve obs{};
    obs.size = sizeof obs;
    obs.owner = 1;
    obs.key = ks("animation.pose.bytes");
    obs.scope = {KILN_LIMIT_SCOPE_PROCESS, KILN_CAPACITY_NO_WORLD_KIND, 0, 0};
    obs.readiness = KILN_CAPACITY_VALID;
    KilnCapacityInfo out{};
    out.size = sizeof out;
    auto ready = [&] {
        return eng.get_room(obs.key, KILN_CAPACITY_NO_WORLD_KIND, &out) == KILN_OK &&
               out.readiness == KILN_CAPACITY_VALID;
    };
    obs.effective_capacity = 0;
    check(eng.observe(&obs, nullptr) == KILN_OK && ready() && out.capacity == 0,
          "zero measured room never inherits the catalogue baseline");
    obs.effective_capacity = 131072;
    check(eng.observe(&obs, nullptr) == KILN_OK && ready(), "first owner publishes room");
    pause = true;
    KilnResult result = KILN_OK;
    std::thread writer([&] { result = eng.observe(&obs, nullptr); });
    while (!checked) std::this_thread::yield();
    alive = false;
    eng.owner_gone(obs.owner);
    pause = false;
    writer.join();
    check(result == KILN_ERR_REVOKED && !ready(), "revocation during registry callback cannot resurrect process room");
    alive = true;
    obs.owner = 2;
    check(eng.observe(&obs, nullptr) == KILN_OK && ready(), "replacement owner can observe same process");
    KilnLimitPrepareRequest req{};
    req.size = sizeof req;
    req.owner = obs.owner;
    req.key = obs.key;
    req.scope = obs.scope;
    KilnLimitPrepareReply reply{};
    reply.size = sizeof reply;
    check(eng.prepare(&req, &reply) == KILN_OK && reply.admitted, "ticket before boot rollback");
    eng.set_boot("second", "2");
    check(!ready() && eng.cancel(2, reply.ticket, 0, {}) == KILN_ERR_NOT_FOUND, "fresh boot drops entries and tickets");
    req.key = ks("world.programs");
    req.scope = {KILN_LIMIT_SCOPE_WORLD, KILN_WORLD_SERVER, 1, 0};
    check(eng.prepare(&req, &reply) == KILN_OK && reply.admitted, "first prepare in new world");
    check(eng.end(2, req.key, &req.scope) == KILN_OK && eng.prepare(&req, &reply) == KILN_ERR_INVALID_ARGUMENT,
          "an end during first prepare retires the generation");
    ++req.scope.generation;
    check(eng.prepare(&req, &reply) == KILN_OK && reply.admitted, "new world generation can prepare");
    KilnLimitScope old = req.scope;
    old.generation = 0;
    check(eng.end(2, req.key, &old) == KILN_ERR_NOT_FOUND, "zero generation cannot retire a newer world");
    eng.shutdown();
    check(eng.observe(&obs, nullptr) == KILN_ERR_REVOKED && eng.prepare(&req, &reply) == KILN_ERR_REVOKED,
          "shutdown rejects late observations and tickets");
}

void test_engine_transactions_and_concurrency() {
    using namespace kiln::limits;
    std::set<KilnOwner> alive_owners{1, 2, 3};
    std::mutex sink_mu;
    std::vector<std::string> reports;

    LimitsEngine eng(
        [&](KilnOwner o) { return alive_owners.count(o) != 0; },
        [&](std::string text) {
            std::lock_guard lk(sink_mu);
            reports.push_back(std::move(text));
        },
        []() { return std::string("2026-12-30T10:00:00Z"); });
    eng.set_boot("0123456789abcdef0123456789abcdef", "2026-12-30T09:59:59.000Z");
    eng.set_runtime("0.2.0-dev.33.45", 4242, KILN_SIDE_CLIENT, std::string(64, 'a'), true, true);
    eng.enable_reporting();

    // Unobserved applicable client limit appears once with unknownUsage=true; server-only/NameOnly omitted.
    {
        const std::string boot_snap = eng.snapshot_json();
        check(boot_snap.find("\"key\":\"vfx.mesh.bytes\"") != std::string::npos &&
                  boot_snap.find("\"unknownUsage\":true") != std::string::npos &&
                  boot_snap.find("\"phase\":\"waiting for observation\"") != std::string::npos,
              "unobserved applicable limit appears in initial snapshot with unknownUsage=true");
        check(boot_snap.find("\"key\":\"core.os_timers\"") == std::string::npos,
              "NameOnly limit not emitted as unobserved placeholder");
    }

    // 1. lookup
    KilnLimitDescriptor desc{};
    desc.size = sizeof desc;
    check(eng.lookup(ks("vfx.mesh.bytes"), &desc) == KILN_OK && desc.stock_default == 17825792 && desc.reserve == 16384,
          "engine lookup vfx.mesh.bytes");
    check(eng.lookup(ks("no.such.limit"), &desc) == KILN_ERR_NOT_FOUND, "engine lookup unknown returns NOT_FOUND");

    // 2. Prerequisite setup: observe render.texture.records (512 cap, 304 game used -> 208 room).
    KilnLimitObserve tex{};
    tex.size = sizeof tex;
    tex.owner = 2;
    tex.key = ks("render.texture.records");
    tex.scope = {KILN_LIMIT_SCOPE_INSTANCE, KILN_CAPACITY_NO_WORLD_KIND, 1, 0};
    tex.readiness = KILN_CAPACITY_VALID;
    tex.stock_capacity = 512;
    tex.effective_capacity = 512;
    tex.game_used = 304;
    tex.kiln_used = 0;
    tex.reserved = 0;
    tex.phase = ks("boot");
    uint64_t rev = 0;
    check(eng.observe(&tex, &rev) == KILN_OK && rev == 1, "observe prerequisite render.texture.records");

    // 3. Prepare body.gradients (33 colours -> 64 admissible / 128 buckets) with prerequisite 10 textures.
    KilnLimitContribution grad_contribs[2] = {
        {ks("Indigo"), 7, KILN_LIMIT_CONTRIB_MOD, 0},
        {ks("Ochre"), 3, KILN_LIMIT_CONTRIB_CANDIDATE, 0},
    };
    KilnLimitDependency grad_dep = {
        ks("render.texture.records"),
        {KILN_LIMIT_SCOPE_INSTANCE, KILN_CAPACITY_NO_WORLD_KIND, 1, 0},
        10,
    };
    KilnLimitPrepareRequest preq{};
    preq.size = sizeof preq;
    preq.owner = 1;
    preq.key = ks("body.gradients");
    preq.scope = {KILN_LIMIT_SCOPE_INSTANCE, KILN_CAPACITY_NO_WORLD_KIND, 1, 0};
    preq.stock_capacity = 32;
    preq.game_used = 23;
    preq.kiln_used = 7;
    preq.requested_add = 3;
    preq.contributions = grad_contribs;
    preq.contribution_count = 2;
    preq.dependencies = &grad_dep;
    preq.dependency_count = 1;
    preq.phase = ks("refill");

    KilnLimitPrepareReply prep{};
    prep.size = sizeof prep;
    check(eng.prepare(&preq, &prep) == KILN_OK && prep.admitted == 1 && prep.needs_extension == 1 &&
              prep.proposed_capacity == 64 && prep.proposed_buckets == 128 && prep.ticket != 0,
          "prepare body.gradients 33 -> 64/128 with prerequisite");

    // A pending charge blocks competing admission but does not change the committed revision.
    KilnCapacityInfo ci{};
    ci.size = sizeof ci;
    check(eng.get_room(ks("render.texture.records"), KILN_CAPACITY_NO_WORLD_KIND, &ci) == KILN_OK &&
              ci.readiness == KILN_CAPACITY_VALID && ci.reserved == 0 && ci.revision == rev,
          "in-flight prerequisite stays out of the public snapshot");
    auto competitor = preq;
    competitor.scope.instance_id = 3;
    auto competing_dep = grad_dep;
    competing_dep.needed_additional = 199;
    competitor.dependencies = &competing_dep;
    KilnLimitPrepareReply other{};
    other.size = sizeof other;
    check(eng.prepare(&competitor, &other) == KILN_OK && !other.admitted &&
              other.refusal_code == KILN_LIMIT_REFUSAL_PREREQUISITE_FAILED,
          "pending prerequisite prevents double admission");
    competing_dep.needed_additional = 198;
    check(eng.prepare(&competitor, &other) == KILN_OK && other.admitted &&
              eng.cancel(1, other.ticket, 0, {}) == KILN_OK, "exact remaining prerequisite balance fits");

    // Conflicting concurrent prepare on same entry is BUSY.
    KilnLimitPrepareReply busy{};
    busy.size = sizeof busy;
    check(eng.prepare(&preq, &busy) == KILN_OK && busy.admitted == 0 && busy.refusal_code == KILN_LIMIT_REFUSAL_BUSY,
          "concurrent prepare on same entry refused BUSY");

    // Cancel releases prerequisite reservation and records refusal (simulating OOM / backing failure).
    check(eng.cancel(2, prep.ticket, KILN_LIMIT_REFUSAL_BACKING_FAILED, ks("wrong owner")) == KILN_ERR_INVALID_ARGUMENT,
          "wrong owner cannot cancel ticket");
    check(eng.cancel(1, prep.ticket, KILN_LIMIT_REFUSAL_BACKING_FAILED, ks("simulated OOM")) == KILN_OK,
          "cancel with OOM succeeds");
    ci.size = sizeof ci;
    check(eng.get_room(ks("render.texture.records"), KILN_CAPACITY_NO_WORLD_KIND, &ci) == KILN_OK && ci.reserved == 0,
          "cancel releases prerequisite reservation");

    // Re-prepare and commit!
    prep.size = sizeof prep;
    check(eng.prepare(&preq, &prep) == KILN_OK && prep.admitted == 1, "re-prepare after OOM cancel succeeds");
    KilnLimitCommit com{};
    com.size = sizeof com;
    com.flags = KILN_LIMIT_COMMIT_EXPANDED;
    com.owner = 1;
    com.ticket = prep.ticket;
    com.actual_capacity = 64;
    com.actual_game_used = KILN_LIMIT_KEEP_PREPARED;
    com.actual_kiln_used = KILN_LIMIT_KEEP_PREPARED;
    com.actual_reserved = KILN_LIMIT_KEEP_PREPARED;
    // Wrong owner commit rejected.
    com.owner = 2;
    check(eng.commit(&com, &rev) == KILN_ERR_INVALID_ARGUMENT, "wrong owner commit rejected");
    com.owner = 1;
    // Undersized actual_capacity rejected without mutating state.
    com.actual_capacity = 30;
    check(eng.commit(&com, &rev) == KILN_ERR_INVALID_ARGUMENT, "undersized actual_capacity commit rejected");
    com.actual_capacity = 64;
    check(eng.commit(&com, &rev) == KILN_OK && rev > 1, "commit body.gradients succeeds");

    // Double commit fails (ticket consumed).
    check(eng.commit(&com, &rev) == KILN_ERR_NOT_FOUND, "stale consumed ticket rejected");

    // Public get_room returns exact snapshot (33 used of 64, 31 room, expanded=true).
    ci.size = sizeof ci;
    check(eng.get_room(ks("body.gradients"), KILN_CAPACITY_NO_WORLD_KIND, &ci) == KILN_OK &&
              ci.readiness == KILN_CAPACITY_VALID && ci.capacity == 64 && ci.game_used == 23 && ci.kiln_used == 10 &&
              ci.reserved == 0 && (ci.flags & KILN_CAPACITY_EXPANDED) != 0,
          "get_room body.gradients matches committed state");
    // Scope mismatch on get_room (world passed for process/instance key, or process for world key, or prediction).
    check(eng.get_room(ks("body.gradients"), KILN_WORLD_SERVER, &ci) == KILN_ERR_INVALID_ARGUMENT,
          "world passed for non-world key rejected");
    check(eng.get_room(ks("world.programs"), KILN_CAPACITY_NO_WORLD_KIND, &ci) == KILN_ERR_INVALID_ARGUMENT,
          "no-world passed for world key rejected");
    check(eng.get_room(ks("world.programs"), KILN_WORLD_PREDICTION, &ci) == KILN_ERR_INVALID_ARGUMENT,
          "prediction world selector rejected");

    tex.reserved = 2;
    check(eng.observe(&tex, nullptr) == KILN_OK && eng.get_room(tex.key, KILN_CAPACITY_NO_WORLD_KIND, &ci) == KILN_OK &&
              ci.reserved == 12, "owner observation preserves committed prerequisite charges");
    tex.reserved = 0;
    check(eng.observe(&tex, nullptr) == KILN_OK, "owner can release its separate reserve");

    // 4. Second renderer instance (instance_id = 1) + end(instance 0) retires instance 0 while instance 1 lives!
    KilnLimitPrepareRequest r2 = preq;
    r2.scope.instance_id = 1;
    r2.dependency_count = 0;
    prep.size = sizeof prep;
    check(eng.prepare(&r2, &prep) == KILN_OK && prep.admitted == 1, "second renderer instance prepares cleanly");
    com.ticket = prep.ticket;
    com.actual_game_used = 22;
    check(eng.commit(&com, &rev) == KILN_OK, "second renderer commits cleanly");
    check(eng.get_room(r2.key, KILN_CAPACITY_NO_WORLD_KIND, &ci) == KILN_OK && ci.game_used == 22 &&
              ci.revision == rev, "latest live renderer wins even with both instances active");
    com.actual_game_used = KILN_LIMIT_KEEP_PREPARED;
    KilnLimitScope s0{KILN_LIMIT_SCOPE_INSTANCE, KILN_CAPACITY_NO_WORLD_KIND, 1, 0};
    check(eng.end(1, ks("body.gradients"), &s0) == KILN_OK, "end first renderer instance");
    // Ended instance releases its 10 prerequisite textures!
    ci.size = sizeof ci;
    check(eng.get_room(ks("render.texture.records"), KILN_CAPACITY_NO_WORLD_KIND, &ci) == KILN_OK && ci.reserved == 0,
          "end releases committed prerequisite reservations");
    // Active second renderer still answers get_room!
    ci.size = sizeof ci;
    check(eng.get_room(ks("body.gradients"), KILN_CAPACITY_NO_WORLD_KIND, &ci) == KILN_OK &&
              ci.readiness == KILN_CAPACITY_VALID && ci.capacity == 64,
          "second renderer remains live after first ended");

    // A prerequisite disappears during preparation, then is replaced under the same key.
    auto later = preq;
    later.scope.instance_id = 4;
    check(eng.prepare(&later, &prep) == KILN_OK && prep.admitted, "prepare before prerequisite end");
    com.ticket = prep.ticket;
    check(eng.end(tex.owner, tex.key, &tex.scope) == KILN_OK && eng.commit(&com, nullptr) != KILN_OK,
          "cannot commit against a retired prerequisite");
    tex.scope.generation = 2;
    check(eng.observe(&tex, nullptr) == KILN_OK && eng.prepare(&later, &prep) == KILN_OK && !prep.admitted,
          "old prerequisite generation cannot be used after rebuild");
    grad_dep.scope.generation = 2;
    KilnLimitDependency duplicates[]{grad_dep, grad_dep};
    duplicates[1].scope.generation = 1;
    later.dependencies = duplicates;
    later.dependency_count = 2;
    check(eng.prepare(&later, &prep) == KILN_OK && !prep.admitted, "duplicate prerequisite generation conflict");
    duplicates[1].scope.generation = 2;
    later.max_capacity = 64;
    check(eng.prepare(&later, &prep) == KILN_OK && prep.admitted, "matching duplicate reservations merge");
    com.ticket = prep.ticket;
    com.actual_capacity = 128;
    check(eng.commit(&com, nullptr) == KILN_ERR_INVALID_ARGUMENT, "commit enforces caller's tighter maximum");
    com.actual_capacity = 64;
    check(eng.commit(&com, nullptr) == KILN_OK && eng.get_room(tex.key, KILN_CAPACITY_NO_WORLD_KIND, &ci) == KILN_OK &&
              ci.reserved == 20, "combined reservation survives a corrected commit");
    tex.scope.generation = 3;
    tex.reserved = 8;
    check(eng.observe(&tex, nullptr) == KILN_OK && eng.end(1, later.key, &later.scope) == KILN_OK &&
              eng.get_room(tex.key, KILN_CAPACITY_NO_WORLD_KIND, &ci) == KILN_OK && ci.reserved == 8,
          "retiring old consumer never frees new renderer reserve");
    grad_dep.scope.generation = 3;
    later.dependencies = &grad_dep;
    later.dependency_count = 1;
    check(eng.prepare(&later, &prep) != KILN_OK, "ended consumer stays retired");
    ++later.scope.generation;
    check(eng.prepare(&later, &prep) == KILN_OK && prep.admitted, "prepare before prerequisite revocation");
    eng.owner_gone(tex.owner);
    com.ticket = prep.ticket;
    check(eng.commit(&com, nullptr) != KILN_OK, "revoking provider cancels dependent ticket");

    // 5. World-scoped entry: world.base.areas safety gate (16 ok, 17 refused, world ended -> WorldEnded, gen 2 fresh).
    KilnLimitPrepareRequest base_req{};
    base_req.size = sizeof base_req;
    base_req.owner = 3;
    base_req.key = ks("world.base.areas");
    base_req.scope = {KILN_LIMIT_SCOPE_WORLD, KILN_WORLD_SERVER, 1, 0};
    base_req.stock_capacity = 16;
    base_req.game_used = 16;
    base_req.requested_add = 1;
    KilnLimitContribution feast = {ks("Feast"), 1, KILN_LIMIT_CONTRIB_CANDIDATE, 0};
    base_req.contributions = &feast;
    base_req.contribution_count = 1;
    prep.size = sizeof prep;
    check(eng.prepare(&base_req, &prep) == KILN_OK && prep.admitted == 0 &&
              prep.refusal_code == KILN_LIMIT_REFUSAL_NOT_EXTENDABLE,
          "world.base.areas 17th area refused by Batch 1 gate");
    check(reports.back().find("\"key\":\"world.base.areas\",\"owner\":\"build\"") != std::string::npos &&
              reports.back().find("\"name\":\"Feast\"") != std::string::npos,
          "prepare flushes first refusal without waiting for another commit");
    // Duplicate refusal deduplicates!
    prep.size = sizeof prep;
    check(eng.prepare(&base_req, &prep) == KILN_OK && prep.admitted == 0, "duplicate refusal recorded");
    check(eng.snapshot_json().find("\"occurrences\":2") != std::string::npos, "repeated refusal deduplicated with occurrences=2");

    // Commit 16 valid base areas on gen 1, then end gen 1, verify WorldEnded, then start gen 2!
    base_req.requested_add = 0;
    prep.size = sizeof prep;
    check(eng.prepare(&base_req, &prep) == KILN_OK && prep.admitted == 1, "16 base areas admitted");
    com.owner = 3;
    com.ticket = prep.ticket;
    com.actual_capacity = 16;
    com.flags = 0;
    check(eng.commit(&com, &rev) == KILN_OK, "commit 16 base areas gen 1");
    KilnLimitScope ws1{KILN_LIMIT_SCOPE_WORLD, KILN_WORLD_SERVER, 1, 0};
    check(eng.end(3, ks(""), &ws1) == KILN_OK, "end all server world gen 1 entries for owner 3");
    ci.size = sizeof ci;
    check(eng.get_room(ks("world.base.areas"), KILN_WORLD_SERVER, &ci) == KILN_OK &&
              ci.readiness == KILN_CAPACITY_WORLD_ENDED,
          "ended world reports WorldEnded");
    // Stale gen 1 prepare rejected after end!
    prep.size = sizeof prep;
    check(eng.prepare(&base_req, &prep) == KILN_ERR_INVALID_ARGUMENT &&
              prep.refusal_code == KILN_LIMIT_REFUSAL_INSTANCE_ENDED,
          "ended generation prepare rejected");
    // Gen 2 starts fresh!
    base_req.scope.generation = 2;
    base_req.game_used = 4;
    prep.size = sizeof prep;
    check(eng.prepare(&base_req, &prep) == KILN_OK && prep.admitted == 1, "gen 2 starts fresh");
    com.ticket = prep.ticket;
    com.actual_capacity = 16;
    check(eng.commit(&com, &rev) == KILN_OK, "gen 2 commits");
    ci.size = sizeof ci;
    check(eng.get_room(ks("world.base.areas"), KILN_WORLD_SERVER, &ci) == KILN_OK &&
              ci.readiness == KILN_CAPACITY_VALID && ci.generation == 2 && ci.game_used == 4,
          "gen 2 get_room returns generation 2 and 4 used");

    // 6. Narrowing beyond u32 -> AccountingMismatch (never saturation/wrap).
    KilnLimitObserve huge{};
    huge.size = sizeof huge;
    huge.owner = 2;
    huge.key = ks("assets.kfc.bytes");
    huge.scope = {KILN_LIMIT_SCOPE_PROCESS, KILN_CAPACITY_NO_WORLD_KIND, 0, 0};
    huge.readiness = KILN_CAPACITY_VALID;
    huge.stock_capacity = 513802240ULL;
    huge.effective_capacity = 5000000000ULL;  // > UINT32_MAX
    huge.game_used = 486877496ULL;
    check(eng.observe(&huge, &rev) == KILN_OK, "observe 64-bit byte limit > u32");
    ci.size = sizeof ci;
    check(eng.get_room(ks("assets.kfc.bytes"), KILN_CAPACITY_NO_WORLD_KIND, &ci) == KILN_OK &&
              ci.readiness == KILN_CAPACITY_ACCOUNTING_MISMATCH && ci.capacity == 0,
          "u32 narrowing overflow returns AccountingMismatch with 0 counts");

    // 7. Peak-only transient list (creator.options): generic get_room is NotReady, JSON carries peakUsed.
    KilnLimitPrepareRequest cr{};
    cr.size = sizeof cr;
    cr.owner = 1;
    cr.key = ks("creator.options");
    cr.scope = {KILN_LIMIT_SCOPE_INSTANCE, KILN_CAPACITY_NO_WORLD_KIND, 1, 0};
    cr.stock_capacity = 64;
    cr.game_used = 25;
    cr.kiln_used = 39;
    cr.requested_add = 1;
    prep.size = sizeof prep;
    check(eng.prepare(&cr, &prep) == KILN_OK && prep.admitted == 1 && prep.proposed_capacity == 128,
          "creator.options 65 -> 128");
    com.owner = 1;
    com.ticket = prep.ticket;
    com.actual_capacity = 128;
    com.flags = KILN_LIMIT_COMMIT_EXPANDED | KILN_LIMIT_COMMIT_PEAK;
    com.peak_used = 65;
    check(eng.commit(&com, &rev) == KILN_OK, "commit creator.options peak");
    ci.size = sizeof ci;
    check(eng.get_room(ks("creator.options"), KILN_CAPACITY_NO_WORLD_KIND, &ci) == KILN_OK &&
              ci.readiness == KILN_CAPACITY_NOT_READY && ci.capacity == 0,
          "transient peak-only list reports NotReady on generic get_room");
    check(eng.snapshot_json().find("\"peakUsed\":65") != std::string::npos, "JSON snapshot records peakUsed=65");

    check(sanitize_text("invalid (C:\\Users\\Ada Smith\\mod)", 64) == "<redacted>" &&
              sanitize_text("source=/home/ada/data", 64) == "<redacted>" &&
              sanitize_text("Player 'Alice'", 64) == "<redacted>" &&
              sanitize_text("account=76561198000000000", 64) == "<redacted>",
          "redact prefixed paths, player labels and account IDs");
    // 8. Sanitization: raw paths and pointer hex strings redacted; contributor list bounded with preserved totals.
    std::vector<KilnLimitContribution> many;
    std::vector<std::string> names;
    names.reserve(24);
    for (int i = 0; i < 24; ++i) {
        names.push_back(i == 0 ? "C:\\Users\\Alice\\mod 0x7ff700112233\nEvil" : ("Mod_" + std::to_string(i)));
        many.push_back({KilnStr{names.back().data(), names.back().size()}, static_cast<uint64_t>(i + 1),
                        KILN_LIMIT_CONTRIB_MOD, 0});
    }
    KilnLimitObserve san{};
    san.size = sizeof san;
    san.owner = 2;
    san.key = ks("vfx.definitions");
    san.scope = {KILN_LIMIT_SCOPE_INSTANCE, KILN_CAPACITY_NO_WORLD_KIND, 1, 0};
    san.readiness = KILN_CAPACITY_VALID;
    san.stock_capacity = 2048;
    san.effective_capacity = 4096;
    san.game_used = 1611;
    san.kiln_used = 300;
    san.contributions = many.data();
    san.contribution_count = many.size();
    check(eng.observe(&san, &rev) == KILN_OK, "observe 24 contributors with unsafe path/pointer");
    const std::string snap = eng.snapshot_json();
    check(snap.find("Alice") == std::string::npos && snap.find("0x7ff700112233") == std::string::npos,
          "raw path and pointer address redacted from snapshot");
    check(snap.find("\"totalContributors\":24") != std::string::npos &&
              snap.find("\"omittedContributors\":8") != std::string::npos &&
              snap.find("\"kilnUsed\":300") != std::string::npos,
          "bounded contributors preserve totals");

    // 9. Owner revocation cleans up tickets and rejects revoked owner.
    alive_owners.erase(3);
    eng.owner_gone(3);
    prep.size = sizeof prep;
    check(eng.prepare(&base_req, &prep) == KILN_ERR_REVOKED, "revoked owner rejected on prepare");

    // 10. Multi-threaded concurrency smoke test (readers + writer under ASan/UBSan).
    std::atomic<bool> stop{false};
    std::thread reader([&] {
        while (!stop.load(std::memory_order_relaxed)) {
            KilnCapacityInfo out{};
            out.size = sizeof out;
            (void)eng.get_room(ks("vfx.definitions"), KILN_CAPACITY_NO_WORLD_KIND, &out);
            (void)eng.get_room(ks("body.gradients"), KILN_CAPACITY_NO_WORLD_KIND, &out);
        }
    });
    for (uint32_t i = 0; i < 64; ++i) {
        san.kiln_used = 300 + i;
        san.contribution_count = 0;
        check(eng.observe(&san, &rev) == KILN_OK, "concurrent observe succeeds");
    }
    stop.store(true, std::memory_order_relaxed);
    reader.join();

    // Reenter the ledger from a report callback, then fail the sink after the next commit.
    size_t calls = 0;
    eng.set_sink([&](std::string) {
        if (++calls == 1) {
            check(eng.observe(&san, nullptr) == KILN_OK, "sink can publish another observation");
        } else {
            throw std::runtime_error("report unavailable");
        }
    });
    check(eng.observe(&san, nullptr) == KILN_OK && calls == 2, "reentrant reports drain and sink failure stays diagnostic");

    // 11. Benchmark static table size + hot get_room latency (no allocations).
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < 10000; ++i) {
        KilnCapacityInfo out{};
        out.size = sizeof out;
        (void)eng.get_room(ks("vfx.definitions"), KILN_CAPACITY_NO_WORLD_KIND, &out);
    }
    const auto us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count();
    eng.shutdown();
    check(eng.snapshot_json().find("\"closed\": true") != std::string::npos, "shutdown marks snapshot closed");
    std::printf("limits_test: catalogue=%zu descriptors (%zu B rodata), 10k get_room=%lld us, reports=%zu\n",
                kLimitCount, sizeof(kLimitDescriptors) + sizeof(kLimitCensus), static_cast<long long>(us),
                reports.size());
}

}  // namespace

int main() {
    test_catalogue_validation();
    test_checked_arithmetic_and_sizing();
    test_patch_group_and_rollback_prefixes();
    test_tagged_array_and_live_blocks();
    test_retirement();
    test_engine_transactions_and_concurrency();
    std::printf("limits_test: %d checks, %d failure(s)\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
