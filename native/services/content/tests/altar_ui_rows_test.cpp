// SPDX-License-Identifier: MIT
// Host test for LIMITS.md row 96 (ui.altar.rows inner list + ui.altar.borders read-only diagnostic):
//   - real kiln::limits::LimitsEngine (no stand-in)
//   - real altar_ui_guard.cpp (arm, tap_fillGuard callback, on_world_event) + altar_ui_rows_core.h
//   - faithful native BaseDynamicArray<UiAltarInfo, 32> Resize / Grow / Copy / Assign / InsertionSort /
//     OuterSwap / LookupById / JournalTitle / Focus / Rebuild / Teardown lifecycle
//   - all counts (0, 1, 16, 17, 31, 32, 33, 34, 35, 59, 64, 65, 97, 127, 128, 129, 217, 254, 255, attempted 256)
//   - topologies (17+16, 33+1, two long groups, 16 mixed groups, reverse insertion sort, 64->256 assign,
//     old snapshot across rebuild, second world reusing identical UI address)
//   - all failure injections & borders diagnostic cases (0+0, 16+16, 31+2, 32+0, 32+1, 33+0, 0+33, 128+1,
//     disabled, unreadable, checked overflow, guard canaries, unchanged 144-byte preview).
#define __except(x) catch (...)
#include "../registry/altar_ui_guard.cpp"
#undef __except

#include "../../../core/src/services/limits.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace kc::registry::altar_ui {
// ---- Row 96b (ui.altar.borders): read-only diagnostic calculation over fixed 32-slot CPU upload ----
namespace borders {

inline constexpr uint64_t kBorderUploadCap = 32;
inline constexpr size_t kBorderUploadBytes = 0x400;     // kiln-game-value: sigdb ui.altar_borders (read-only diagnostic constant: 32 x 2 float4 fixed border upload)
inline constexpr size_t kBorderExtentsOffset = 0x200;   // kiln-game-value: sigdb ui.altar_borders (read-only diagnostic constant: second 32-float4 slice offset)
inline constexpr size_t kBorderPreviewBytes = 0x90;     // kiln-game-value: not a game value: host diagnostic fixture constant for separate 144 B placement preview

struct BorderViewInput {
    bool readable = false;
    bool config_enabled = false;
    uint64_t active_count = 0;
    uint64_t viz_count = 0;
};

struct BorderBudget {
    bool known = false;
    bool enabled = false;
    bool overflow = false;
    uint64_t demand = 0;
    uint64_t active_accepted = 0;
    uint64_t viz_accepted = 0;
    uint64_t accepted = 0;
    uint64_t skipped = 0;
};

// Computes border demand at the input spans without inferring from the capped 32-slot upload output.
// Disabled views consume 0; unreadable or overflowing inputs remain unknown.
inline BorderBudget compute_border_budget(const BorderViewInput& in) noexcept {
    BorderBudget out{};
    if (!in.readable) return out;
    if (!in.config_enabled) {
        out.known = true;
        out.enabled = false;
        return out;
    }
    uint64_t total = 0;
    if (!kiln::limits_util::checked_add(in.active_count, in.viz_count, &total)) {
        out.known = false;
        out.enabled = true;
        out.overflow = true;
        return out;
    }
    out.known = true;
    out.enabled = true;
    out.demand = total;
    out.active_accepted = std::min(in.active_count, kBorderUploadCap);
    out.viz_accepted = std::min(in.viz_count, kBorderUploadCap - out.active_accepted);
    out.accepted = out.active_accepted + out.viz_accepted;
    out.skipped = out.demand - out.accepted;
    return out;
}

}  // namespace borders

}  // namespace kc::registry::altar_ui

namespace {

using namespace kc::registry::altar_ui;

int g_checks = 0;
int g_failures = 0;

void check(bool ok, const std::string& what) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
    }
}

// ---- Exact native layouts (PROOF-menus.md) ----
struct UiAltarInfo {
    uint32_t entity_id = 0;       // +0x00
    uint32_t pad0 = 0;            // +0x04
    const char* name_ptr = nullptr;  // +0x08 (borrowed)
    uint64_t name_len = 0;        // +0x10
    uint64_t name_hash = 0;       // +0x18
    uint32_t level = 0;           // +0x20
    uint32_t pad1 = 0;            // +0x24
    double pos[3] = {0, 0, 0};    // +0x28, +0x30, +0x38
    uint8_t deactivating = 0;     // +0x40
    uint8_t pad2[7] = {};         // +0x41..+0x47
};
static_assert(sizeof(UiAltarInfo) == kRowStride);
static_assert(offsetof(UiAltarInfo, deactivating) == 0x40);

struct AltarArray {
    UiAltarInfo* data = nullptr;  // +0x00
    uint64_t count = 0;           // +0x08
    uint64_t capacity = 0;        // +0x10
    uintptr_t grow = 0;           // +0x18
    uint64_t alloc = 0;           // +0x20
    UiAltarInfo inline_buf[32]{}; // +0x28..+0x927
};
static_assert(offsetof(AltarArray, count) == 0x08);
static_assert(offsetof(AltarArray, capacity) == 0x10);
static_assert(offsetof(AltarArray, grow) == 0x18);
static_assert(offsetof(AltarArray, alloc) == 0x20);
static_assert(offsetof(AltarArray, inline_buf) == 0x28);

struct UiBaseEntry {
    uint8_t guid[16]{};           // +0x00
    uint8_t head_pad[0x18]{};     // +0x10..+0x27
    AltarArray altars{};          // +0x28..+0x94F
    uint8_t mid_pad[0x08]{};      // +0x950..+0x957
    uint32_t npcs[64]{};          // +0x958..+0xA57 (independent 64-slot NPC list)
    uint32_t npc_count = 0;       // +0xA58
    uint8_t mask_pad[0x2C]{};     // +0xA5C..+0xA87
    uint32_t mask_values[64]{};   // +0xA88..+0xB87 (repopulated from 64-bit mask)
    uint32_t mask_count = 0;      // +0xB88
    uint32_t revision = 0;        // +0xB8C
    const char* summary_name = nullptr;  // +0xB90
    uint64_t summary_name_len = 0;       // +0xB98
    uint64_t summary_mask64 = 0;         // +0xBA0
    uint8_t tail_pad[0x20]{};     // +0xBA8..+0xBC7
};
static_assert(offsetof(UiBaseEntry, altars) == 0x28);
static_assert(sizeof(UiBaseEntry) == 0xBC8);

struct alignas(16) UiCollection {
    uint8_t head[0x100]{};
    UiBaseEntry* bases = nullptr;  // +0x100
    uint64_t count = 0;            // +0x108
    UiBaseEntry storage[32]{};     // outer inline array (32 entries of 0xBC8)
};

constexpr Layout kTestGuardLayout{
    static_cast<int64_t>(offsetof(UiCollection, bases)),
    static_cast<int64_t>(offsetof(UiCollection, count)),
    static_cast<int64_t>(sizeof(UiBaseEntry)),
    static_cast<int64_t>(offsetof(UiBaseEntry, altars)),
    static_cast<int64_t>(offsetof(AltarArray, alloc)),
};

constexpr RowLayout kTestRowLayout{0x10, 0x20, 32, 32, 0x28, 8, 0x10};
constexpr uintptr_t kGrowAddr = 0x1402fc090ULL;
constexpr uintptr_t kResizeAddr = 0x1403043e0ULL;

// ---- Exact native BaseDynamicArray<UiAltarInfo, 32> operations (PROOF-menus.md) ----
uint64_t g_fatal_traps = 0;

using AllocFn = void* (*)(void* self, size_t size, size_t align, uint8_t mode, uint8_t opts) noexcept;
using FreeFn = void (*)(void* self, void* ptr, uint8_t flags) noexcept;

void native_init_row(AltarArray& a, uintptr_t grow_fn = kGrowAddr) {
    a.data = a.inline_buf;
    a.count = 0;
    a.capacity = 32;
    a.grow = grow_fn;
    a.alloc = 0;
    for (auto& slot : a.inline_buf) slot = UiAltarInfo{};
}

bool native_resize(AltarArray& a, uint64_t new_cap, uint8_t allow_fail) {
    const uint64_t old_cap = a.capacity;
    if (new_cap == old_cap) return true;
    const uint64_t keep = std::min(a.count, new_cap);
    UiAltarInfo* old_data = a.data;
    const bool has_inline_flag = (a.alloc & 1ULL) != 0;
    void* alloc_obj = reinterpret_cast<void*>(a.alloc & ~1ULL);

    // Inline shrink or zero-capacity free.
    if (new_cap <= 32) {
        UiAltarInfo* dst = new_cap ? a.inline_buf : nullptr;
        if (old_data && old_cap > 32) {
            if (keep && dst) std::memmove(dst, old_data, static_cast<size_t>(keep) * sizeof(UiAltarInfo));
            if (alloc_obj) {
                auto** vt = *reinterpret_cast<void***>(alloc_obj);
                auto free_fn = reinterpret_cast<FreeFn>(vt[kTestRowLayout.free_slot / 8]);
                free_fn(alloc_obj, old_data, 0);
            }
        }
        a.data = dst;
        a.count = keep;
        a.capacity = new_cap ? (has_inline_flag ? 32 : new_cap) : 0;
        if (new_cap && !dst) a.data = a.inline_buf;
        return true;
    }

    // Heap allocation (> 32): requires non-null tagged allocator (else failfast 0x2a).
    if (!alloc_obj || !has_inline_flag) {
        if (!allow_fail) ++g_fatal_traps;
        return false;
    }
    auto** vt = *reinterpret_cast<void***>(alloc_obj);
    auto alloc_fn = reinterpret_cast<AllocFn>(vt[kTestRowLayout.alloc_slot / 8]);
    void* mem = alloc_fn(alloc_obj, static_cast<size_t>(new_cap) * sizeof(UiAltarInfo), 16, allow_fail ? 4 : 0, 0);
    if (!mem) {
        if (!allow_fail) ++g_fatal_traps;
        return false;
    }
    if (keep && old_data) std::memcpy(mem, old_data, static_cast<size_t>(keep) * sizeof(UiAltarInfo));
    // Resize obtains new storage BEFORE freeing old storage (PROOF-menus.md b43140 / 3044d2 -> 304540).
    if (old_data && old_cap > 32) {
        auto free_fn = reinterpret_cast<FreeFn>(vt[kTestRowLayout.free_slot / 8]);
        free_fn(alloc_obj, old_data, 0);
    }
    a.data = static_cast<UiAltarInfo*>(mem);
    a.count = keep;
    a.capacity = new_cap;
    return true;
}

bool native_grow(AltarArray& a, uint64_t needed, uint8_t allow_fail) {
    uint64_t cap = std::max<uint64_t>(a.capacity, 1);
    while (cap < needed) cap *= 2;
    if (cap == a.capacity) return true;
    return native_resize(a, cap, allow_fail);
}

// b43140: AltarRowsAssign — resizes ONLY when too small (unchecked), preserves dst tag & larger cap on shorter assign.
void native_assign(AltarArray& dst, const UiAltarInfo* src_data, uint64_t src_count) {
    dst.count = 0;
    if (src_count == 0) return;
    if (dst.capacity < src_count) {
        uint64_t cap = std::max<uint64_t>(dst.capacity, 1);
        while (cap < src_count) cap *= 2;
        (void)native_resize(dst, cap, 0);
    }
    if (dst.data) std::memcpy(dst.data, src_data, static_cast<size_t>(src_count) * sizeof(UiAltarInfo));
    dst.count = src_count;
}

// b43200: copies header tag & capacity, clears dst cap = 0, calls Resize(dst, src.cap, 0), then Assign.
void native_copy_entry(UiBaseEntry& dst, const UiBaseEntry& src) {
    std::memcpy(dst.guid, src.guid, 16);
    dst.npc_count = src.npc_count;
    std::memcpy(dst.npcs, src.npcs, sizeof dst.npcs);
    dst.mask_count = src.mask_count;
    std::memcpy(dst.mask_values, src.mask_values, sizeof dst.mask_values);
    dst.revision = src.revision;
    dst.summary_name = src.summary_name;
    dst.summary_name_len = src.summary_name_len;
    dst.summary_mask64 = src.summary_mask64;

    dst.altars.data = dst.altars.inline_buf;
    dst.altars.count = 0;
    dst.altars.capacity = 0;
    dst.altars.grow = src.altars.grow;
    dst.altars.alloc = src.altars.alloc;
    if (src.altars.capacity > 0) (void)native_resize(dst.altars, src.altars.capacity, 0);
    native_assign(dst.altars, src.altars.data, src.altars.count);
}

void native_assign_entry(UiBaseEntry& dst, const UiBaseEntry& src) {
    std::memcpy(dst.guid, src.guid, 16);
    dst.npc_count = src.npc_count;
    std::memcpy(dst.npcs, src.npcs, sizeof dst.npcs);
    dst.mask_count = src.mask_count;
    std::memcpy(dst.mask_values, src.mask_values, sizeof dst.mask_values);
    dst.revision = src.revision;
    dst.summary_name = src.summary_name;
    dst.summary_name_len = src.summary_name_len;
    dst.summary_mask64 = src.summary_mask64;
    native_assign(dst.altars, src.altars.data, src.altars.count);
}

void native_destroy_entry(UiBaseEntry& e) {
    (void)native_resize(e.altars, 0, 0);
    e.altars.alloc = 0;
}

// 874eb0: outer swap — tests capacity - 1 > 31, moves/swaps data/count/capacity, rebases inline storage, swaps alloc.
void native_outer_swap(UiBaseEntry& a, UiBaseEntry& b) {
    std::swap(a.guid, b.guid);
    std::swap(a.revision, b.revision);
    std::swap(a.summary_name, b.summary_name);
    std::swap(a.summary_name_len, b.summary_name_len);
    std::swap(a.summary_mask64, b.summary_mask64);

    const bool a_heap = (a.altars.capacity > 0) && ((a.altars.capacity - 1) > 31);
    const bool b_heap = (b.altars.capacity > 0) && ((b.altars.capacity - 1) > 31);
    UiAltarInfo tmp_buf[32]{};
    if (!a_heap) std::memcpy(tmp_buf, a.altars.inline_buf, sizeof tmp_buf);

    UiAltarInfo* a_data = a.altars.data;
    uint64_t a_count = a.altars.count, a_cap = a.altars.capacity, a_alloc = a.altars.alloc;
    uintptr_t a_grow = a.altars.grow;

    if (!b_heap) {
        std::memcpy(a.altars.inline_buf, b.altars.inline_buf, sizeof tmp_buf);
        a.altars.data = a.altars.inline_buf;
    } else {
        a.altars.data = b.altars.data;
    }
    a.altars.count = b.altars.count;
    a.altars.capacity = b.altars.capacity;
    a.altars.grow = b.altars.grow;
    a.altars.alloc = b.altars.alloc;

    if (!a_heap) {
        std::memcpy(b.altars.inline_buf, tmp_buf, sizeof tmp_buf);
        b.altars.data = b.altars.inline_buf;
    } else {
        b.altars.data = a_data;
    }
    b.altars.count = a_count;
    b.altars.capacity = a_cap;
    b.altars.grow = a_grow;
    b.altars.alloc = a_alloc;
}

// b11af0: insertion sort for B <= 16 using stack pivot + shifting via native_assign_entry.
struct JournalSnapshot {
    std::vector<UiBaseEntry> bases;
    ~JournalSnapshot() {
        for (auto& e : bases) native_destroy_entry(e);
    }
};

std::unique_ptr<JournalSnapshot> native_take_journal_snapshot(const UiCollection& ui) {
    auto snap = std::make_unique<JournalSnapshot>();
    snap->bases.resize(static_cast<size_t>(ui.count));
    for (size_t i = 0; i < snap->bases.size(); ++i) native_copy_entry(snap->bases[i], ui.bases[i]);
    return snap;
}

void native_insertion_sort(JournalSnapshot& snap, bool (*less_fn)(const UiBaseEntry&, const UiBaseEntry&),
                           std::set<uintptr_t>* observed_pivot_ptrs = nullptr) {
    const size_t n = snap.bases.size();
    for (size_t i = 1; i < n; ++i) {
        UiBaseEntry pivot{};
        native_copy_entry(pivot, snap.bases[i]);
        if (observed_pivot_ptrs && pivot.altars.capacity > 32)
            observed_pivot_ptrs->insert(reinterpret_cast<uintptr_t>(pivot.altars.data));
        size_t j = i;
        while (j > 0 && less_fn(pivot, snap.bases[j - 1])) {
            native_assign_entry(snap.bases[j], snap.bases[j - 1]);
            --j;
        }
        native_assign_entry(snap.bases[j], pivot);
        native_destroy_entry(pivot);  // inline pivot release b11ea4
    }
}

// d7f6b0: copies base into stack temporary, scans inner list by dword ID, reads +0x40 on hit, releases on both exits.
bool native_lookup_by_id(const UiBaseEntry& src, uint32_t entity_id, bool* out_deactivating,
                         uintptr_t* out_copy_data = nullptr) {
    UiBaseEntry tmp{};
    native_copy_entry(tmp, src);
    if (out_copy_data) *out_copy_data = reinterpret_cast<uintptr_t>(tmp.altars.data);
    bool found = false;
    for (uint64_t i = 0; i < tmp.altars.count; ++i) {
        if (tmp.altars.data[i].entity_id == entity_id) {
            if (out_deactivating) *out_deactivating = (tmp.altars.data[i].deactivating != 0);
            found = true;
            break;  // hit exit -> inline free d7f996
        }
    }
    native_destroy_entry(tmp);  // miss exit d7f8e6 / hit exit d7f996
    return found;
}

// c76f93-c77145: journal title scan (skips empty names, strictly higher level replaces candidate,
// named deactivating altar branches to special formatter).
struct TitleResult {
    std::string title;
    bool special_deactivating = false;
    uint32_t level = 0;
};

TitleResult native_journal_title(const UiBaseEntry& snap_row) {
    const UiAltarInfo* best = nullptr;
    for (uint64_t i = 0; i < snap_row.altars.count; ++i) {
        const UiAltarInfo& a = snap_row.altars.data[i];
        if (!a.name_ptr || a.name_len == 0) continue;
        if (a.deactivating) return {std::string(a.name_ptr, a.name_len) + " (deactivating)", true, a.level};
        if (!best || a.level > best->level) best = &a;
    }
    if (!best) return {"", false, 0};
    return {std::string(best->name_ptr, best->name_len), false, best->level};
}

// c7720a/1d & c77378-c773a4: re-resolve live row by GUID, read first altar's position.
bool native_focus_first_pos(const UiCollection& live, const uint8_t target_guid[16], double out_pos[3]) {
    for (uint64_t i = 0; i < live.count; ++i) {
        if (std::memcmp(live.bases[i].guid, target_guid, 16) == 0) {
            if (live.bases[i].altars.count == 0) return false;
            std::memcpy(out_pos, live.bases[i].altars.data[0].pos, 3 * sizeof(double));
            return true;
        }
    }
    return false;
}

// 320e30: rebuild clears old inner arrays, resets count, initializes B rows.
void native_rebuild_bases(UiCollection& ui, size_t B, uintptr_t grow_fn = kGrowAddr) {
    if (ui.bases) {
        for (uint64_t i = 0; i < ui.count; ++i) native_destroy_entry(ui.bases[i]);
    }
    ui.bases = ui.storage;
    ui.count = 0;
    for (size_t i = 0; i < B; ++i) {
        ui.storage[i] = UiBaseEntry{};
        native_init_row(ui.storage[i].altars, grow_fn);
    }
    ui.count = B;
}

void native_teardown_bases(UiCollection& ui) {
    if (ui.bases) {
        for (uint64_t i = 0; i < ui.count; ++i) native_destroy_entry(ui.bases[i]);
    }
    ui.count = 0;
}

// ---- Host MemoryOps with optional fault injection ----
struct FaultMem {
    int fail_write_on = -1;  // 1-based write index to fail (-1 = never)
    int writes = 0;
    int fail_read_on = -1;
    int reads = 0;

    static bool read_cb(uintptr_t addr, void* dst, size_t n, void* user) noexcept {
        auto* m = static_cast<FaultMem*>(user);
        ++m->reads;
        if (m->fail_read_on > 0 && m->reads == m->fail_read_on) return false;
        std::memcpy(dst, reinterpret_cast<const void*>(addr), n);
        return true;
    }
    static bool write_cb(uintptr_t addr, const void* src, size_t n, void* user) noexcept {
        auto* m = static_cast<FaultMem*>(user);
        ++m->writes;
        if (m->fail_write_on > 0 && m->writes == m->fail_write_on) return false;
        std::memcpy(reinterpret_cast<void*>(addr), src, n);
        return true;
    }
    MemoryOps ops() { return {&read_cb, &write_cb, this}; }
};

// ---- Real kiln::limits::LimitsEngine fixture ----
struct RealLimitsFixture {
    std::unique_ptr<kiln::limits::LimitsEngine> engine;
    KilnLimitsInternalApi api{};
    bool force_prepare_deny = false;
    bool force_stale_commit = false;
    AltarRowsController* stop_on_commit = nullptr;
    UiCollection* rebuild_on_commit = nullptr;
    uint32_t prepares = 0, commits = 0, cancels = 0, observes = 0, ends = 0;

    static RealLimitsFixture*& active() {
        static RealLimitsFixture* f = nullptr;
        return f;
    }

    RealLimitsFixture() {
        engine = std::make_unique<kiln::limits::LimitsEngine>([](KilnOwner o) { return o != 0; }, nullptr);
        kiln::limits::EngineMeta meta{};
        meta.side = KILN_SIDE_CLIENT;
        meta.boot_id = "altar-rows-test";
        meta.kiln_version = "test";
        engine->set_meta(meta);

        api.header = {sizeof api, KILN_LIMITS_INTERNAL_VERSION};
        api.lookup = [](KilnStr key, KilnLimitDescriptor* out) -> KilnResult {
            return active()->engine->lookup(key, out);
        };
        api.prepare = [](const KilnLimitPrepareRequest* r, KilnLimitPrepareReply* out) -> KilnResult {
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
            return f->engine->prepare(r, out);
        };
        api.commit = [](const KilnLimitCommit* cm, uint64_t* rev) -> KilnResult {
            auto* f = active();
            ++f->commits;
            if (f->force_stale_commit) return KILN_ERR_INVALID_ARGUMENT;
            const auto result = f->engine->commit(cm, rev);
            if (f->stop_on_commit) f->stop_on_commit->on_world_event(KILN_WORLD_STOPPING, 1);
            if (f->rebuild_on_commit) native_rebuild_bases(*f->rebuild_on_commit, 1);
            return result;
        };
        api.cancel = [](KilnOwner o, uint64_t ticket, uint32_t code, KilnStr why) -> KilnResult {
            ++active()->cancels;
            return active()->engine->cancel(o, ticket, code, why);
        };
        api.observe = [](const KilnLimitObserve* obs, uint64_t* rev) -> KilnResult {
            ++active()->observes;
            return active()->engine->observe(obs, rev);
        };
        api.end = [](KilnOwner o, KilnStr key, const KilnLimitScope* sc) -> KilnResult {
            ++active()->ends;
            return active()->engine->end(o, key, sc);
        };
        active() = this;
    }

    ~RealLimitsFixture() {
        if (active() == this) active() = nullptr;
    }
};

// Simulates the full native 31d9b0..31dc0e fill loop body for one altar entity.
FillResult native_fill_one(AltarRowsController& ctrl, UiCollection& ui, size_t base_idx, const UiAltarInfo& altar,
                           const uint8_t altar_guid[16], uint64_t mask_bits, FaultMem& mem) {
    const FillResult res = ctrl.handle_fill(reinterpret_cast<uintptr_t>(&ui), base_idx, mem.ops());
    if (res.index >= ui.count) return res;  // jae AltarUiNext -> skip!
    UiBaseEntry& entry = ui.bases[base_idx];
    if (entry.altars.count + 1 > entry.altars.capacity) {
        const bool grew = native_grow(entry.altars, entry.altars.count + 1, 0);
        if (!grew) return res;
    }
    entry.altars.data[entry.altars.count] = altar;
    ++entry.altars.count;

    // 31db02: nonempty name updates summary.
    if (altar.name_ptr && altar.name_len > 0) {
        entry.summary_name = altar.name_ptr;
        entry.summary_name_len = altar.name_len;
    }
    // 31db26 -> ec8bb0: clears and repopulates +a88 list from 64-bit mask (at most 64 four-byte values).
    entry.summary_mask64 |= mask_bits;
    entry.mask_count = 0;
    for (uint32_t bit = 0; bit < 64; ++bit) {
        if (entry.summary_mask64 & (uint64_t{1} << bit)) entry.mask_values[entry.mask_count++] = bit;
    }
    // 31db2b-31db93 & 478990: accept first GUID if empty, else keep minimum under native memcmp, advance revision on change.
    bool empty_guid = true;
    for (uint8_t b : entry.guid)
        if (b != 0) empty_guid = false;
    if (empty_guid || std::memcmp(altar_guid, entry.guid, 16) < 0) {
        std::memcpy(entry.guid, altar_guid, 16);
        ++entry.revision;
    }
    return res;
}

std::array<uint8_t, 16> make_guid(uint8_t first, uint32_t id) {
    std::array<uint8_t, 16> g{};
    g[0] = first;
    g[12] = static_cast<uint8_t>((id >> 24) & 0xff);
    g[13] = static_cast<uint8_t>((id >> 16) & 0xff);
    g[14] = static_cast<uint8_t>((id >> 8) & 0xff);
    g[15] = static_cast<uint8_t>(id & 0xff);
    return g;
}

// ---- Test 1: Clean counts (0..32, 17+16 split) and full count ladder (33..255, attempted 256) ----
void test_counts_and_real_limits() {
    RealLimitsFixture lim;
    AltarRowsController ctrl;
    ctrl.on_world_event(KILN_WORLD_STARTED, 1);
    AltarRowsController::Qualification q{kTestGuardLayout, kTestRowLayout, kGrowAddr, kResizeAddr, true};
    std::string why;
    check(ctrl.qualify(q, &lim.api, 7, {}, &why), "controller qualifies cleanly");

    auto ui = std::make_unique<UiCollection>();
    FaultMem mem;
    static const char* kNames[] = {"North", "South", "East", "West"};

    // Clean counts: 0, 1, 16, 17, 31, 32 -> ZERO allocations, ZERO limits IPC, ZERO tagged headers!
    for (uint32_t n : {0u, 1u, 16u, 17u, 31u, 32u}) {
        native_rebuild_bases(*ui, 1);
        for (uint32_t i = 0; i < n; ++i) {
            UiAltarInfo a{};
            a.entity_id = 100 + i;
            a.name_ptr = kNames[i % 4];
            a.name_len = std::strlen(a.name_ptr);
            a.level = 1 + (i % 8);
            const auto g = make_guid(0x50, i + 1);
            const auto r = native_fill_one(ctrl, *ui, 0, a, g.data(), uint64_t{1} << (i % 64), mem);
            check(r.index == 0 && r.action == FillAction::PassthroughBelowCap, "clean fill passthrough");
        }
        check(ui->bases[0].altars.count == n && ui->bases[0].altars.capacity == 32 &&
                  ui->bases[0].altars.alloc == 0 && ui->bases[0].altars.data == ui->bases[0].altars.inline_buf,
              "clean count " + std::to_string(n) + " stays inline with null allocator");
        check(ctrl.total_os_allocs() == 0 && ctrl.batch_count() == 0 && lim.prepares == 0 && lim.observes == 0,
              "clean count " + std::to_string(n) + " makes zero allocations and zero limits calls");
        native_teardown_bases(*ui);
    }

    // 17 + 16 split across two groups: total 33 in world, max 17 in one group -> ZERO allocations!
    native_rebuild_bases(*ui, 2);
    for (uint32_t i = 0; i < 17; ++i) {
        UiAltarInfo a{};
        a.entity_id = i + 1;
        const auto g = make_guid(0x20, i + 1);
        (void)native_fill_one(ctrl, *ui, 0, a, g.data(), 1, mem);
    }
    for (uint32_t i = 0; i < 16; ++i) {
        UiAltarInfo a{};
        a.entity_id = 100 + i;
        const auto g = make_guid(0x30, i + 1);
        (void)native_fill_one(ctrl, *ui, 1, a, g.data(), 1, mem);
    }
    check(ui->bases[0].altars.count == 17 && ui->bases[1].altars.count == 16 &&
              ctrl.total_os_allocs() == 0 && lim.prepares == 0,
          "17+16 split stays completely clean (zero allocs, zero IPC)");
    native_teardown_bases(*ui);

    // Full ladder: 33, 34, 35, 59, 64, 65, 97, 127, 128, 129, 217, 254, 255, and attempted 256!
    const uint32_t targets[] = {33, 34, 35, 59, 64, 65, 97, 127, 128, 129, 217, 254, 255};
    for (uint32_t n : targets) {
        native_rebuild_bases(*ui, 1);
        for (uint32_t i = 0; i < n; ++i) {
            UiAltarInfo a{};
            a.entity_id = 1000 + i;
            a.name_ptr = kNames[i % 4];
            a.name_len = std::strlen(a.name_ptr);
            a.level = 1 + (i % 8);
            a.pos[0] = static_cast<double>(i);
            const auto g = make_guid(0x50, i + 1);
            const auto r = native_fill_one(ctrl, *ui, 0, a, g.data(), uint64_t{1} << (i % 64), mem);
            check(r.index == 0, "fill succeeds up to " + std::to_string(n));
        }
        check(ui->bases[0].altars.count == n && ui->bases[0].altars.capacity == 255 &&
                  ui->bases[0].altars.data != ui->bases[0].altars.inline_buf,
              "expanded row holds " + std::to_string(n) + " altars with cap 255");
        const auto before = lim.observes;
        ctrl.flush_peak();
        ctrl.flush_peak();
        check(lim.observes == before + (n > 33), "only one report per new high, outside the fill loop");
        check(ctrl.reported_peak() == n, "real LimitsEngine peak tracks " + std::to_string(n));
        check(ui->bases[0].altars.data[0].entity_id == 1000 &&
                  ui->bases[0].altars.data[n - 1].entity_id == 1000 + n - 1,
              "all " + std::to_string(n) + " records preserved in exact insertion order");
        if (n == 255) {
            // Attempted 256th altar: MUST explicitly redirect to count=1 (never fall through to Grow)!
            const uint64_t traps_before = g_fatal_traps;
            UiAltarInfo extra{};
            extra.entity_id = 9999;
            const auto g = make_guid(0x01, 9999);
            const auto r256 = native_fill_one(ctrl, *ui, 0, extra, g.data(), 1, mem);
            check(r256.index == 1 && r256.action == FillAction::SkippedOwnedFull,
                  "attempted 256th altar explicitly returns outer count (skip)");
            check(ui->bases[0].altars.count == 255 && g_fatal_traps == traps_before,
                  "256th attempt never grows or hits 0x2a trap");
            check(ctrl.reported_peak() == 255 && ctrl.skipped_attempts() == 1,
                  "skipped 256th attempt counted separately from admitted peak 255");
            // Check real LimitsEngine snapshot: peak_used == 255, refusal recorded, readiness NOT_READY (PeakOnly)!
            KilnCapacityInfo cap_info{};
            cap_info.size = sizeof cap_info;
            const KilnResult grc = lim.engine->get_room(
                KilnStr{"ui.altar.rows", 13}, KILN_CAPACITY_NO_WORLD_KIND, &cap_info);
            check(grc == KILN_OK && cap_info.readiness == KILN_CAPACITY_NOT_READY && cap_info.capacity == 0 &&
                      (cap_info.flags & KILN_CAPACITY_EXPANDED) != 0,
                  "PeakOnly ui.altar.rows does not advertise live room");
            const std::string json = lim.engine->snapshot_json();
            check(json.find("\"effectiveCapacity\":255") != std::string::npos ||
                      json.find("\"effectiveCapacity\": 255") != std::string::npos,
                  "LimitsEngine report records effectiveCapacity 255");
            check(json.find("\"peakUsed\": 255") != std::string::npos ||
                      json.find("\"peakUsed\":255") != std::string::npos,
                  "LimitsEngine report records peakUsed 255 (not 256)");
            check(json.find("exceeds_max") != std::string::npos,
                  "LimitsEngine report records exceeds_max refusal for 256th attempt");
        }
        native_teardown_bases(*ui);
        check(ctrl.total_active_leases() == 0, "zero leases remain after teardown");
    }
    // Warm reuse: B=1 across all 13 ladder runs used ONLY 1 batch of 5 slots = 5 OS allocs (90 KiB)!
    check(ctrl.batch_count() == 1 && ctrl.total_os_allocs() == 5 && lim.prepares == 1 && lim.commits == 1,
          "repeated builds reuse warmed 5-slot (90 KiB) batch with cached single admission");
    ctrl.on_world_event(KILN_WORLD_STOPPING, 1);
    check(ctrl.total_os_allocs() == 5 && ctrl.total_os_frees() == 5, "all OS blocks freed cleanly on world end");
    ctrl.drain_all_idle_for_test();
}

// ---- Test 2: Topologies (33+1, two long groups, 16 mixed groups, sort, 64->256 assign, GUID/title/focus/lookup/swap) ----
void test_topologies_sort_snapshots_and_consumers() {
    RealLimitsFixture lim;
    AltarRowsController ctrl;
    ctrl.on_world_event(KILN_WORLD_STARTED, 1);
    AltarRowsController::Qualification q{kTestGuardLayout, kTestRowLayout, kGrowAddr, kResizeAddr, true};
    check(ctrl.qualify(q, &lim.api, 8), "qualify topology controller");

    auto ui = std::make_unique<UiCollection>();
    FaultMem mem;

    // 2a. 33 + 1 split: sibling gets tagged with batch | 1 while keeping inline pointer, count=1, cap=32!
    native_rebuild_bases(*ui, 2);
    {
        UiAltarInfo a1{};
        a1.entity_id = 777;
        a1.name_ptr = "ShortBase";
        a1.name_len = 9;
        a1.level = 3;
        a1.pos[0] = 10.0;
        const auto g1 = make_guid(0x10, 1);
        (void)native_fill_one(ctrl, *ui, 1, a1, g1.data(), 1, mem);
    }
    for (uint32_t i = 0; i < 33; ++i) {
        UiAltarInfo a{};
        a.entity_id = 200 + i;
        a.name_ptr = (i == 32) ? "" : "LongBase";  // empty name at 33!
        a.name_len = std::strlen(a.name_ptr);
        a.level = (i == 10) ? 5 : ((i == 20) ? 5 : 2);  // tied level 5
        a.pos[0] = 100.0 + i;
        a.deactivating = (i == 32) ? 1 : 0;  // pending deletion at 33!
        const auto g = make_guid(i == 32 ? 0x05 : 0x50, i + 1);  // smaller 33rd GUID!
        const auto r = native_fill_one(ctrl, *ui, 0, a, g.data(), (i == 32) ? ~uint64_t{0} : (uint64_t{1} << i), mem);
        check(r.index == 0, "33+1 long base fills");
    }
    check(ui->bases[0].altars.count == 33 && ui->bases[0].altars.capacity == 255, "33+1 group 0 expanded to 255");
    check(ui->bases[1].altars.count == 1 && ui->bases[1].altars.capacity == 32 &&
              ui->bases[1].altars.data == ui->bases[1].altars.inline_buf &&
              ui->bases[1].altars.alloc == ui->bases[0].altars.alloc && (ui->bases[1].altars.alloc & 1ULL) == 1,
          "33+1 sibling row keeps inline ptr/count/cap=32 while carrying same tagged batch allocator");
    // Smaller 33rd GUID updated base GUID & advanced revision!
    check(ui->bases[0].guid[0] == 0x05 && ui->bases[0].revision == 2,
          "smaller 33rd GUID updates base GUID under native comparator and advances revision");
    // Empty name at 33 kept previous nonempty summary name; full 64-bit mask produced 64 four-byte values!
    check(std::string_view(ui->bases[0].summary_name, ui->bases[0].summary_name_len) == "LongBase" &&
              ui->bases[0].mask_count == 64,
          "empty name at 33 preserves summary name and full 64-bit mask populates 64 values");
    // Lookup hit (including deactivating flag at +0x40 on altar #33!) and miss exits release cleanly!
    {
        bool deact = false;
        uintptr_t lookup_ptr = 0;
        const bool hit = native_lookup_by_id(ui->bases[0], 232, &deact, &lookup_ptr);
        check(hit && deact && lookup_ptr != reinterpret_cast<uintptr_t>(ui->bases[0].altars.data),
              "lookup hit at altar 33 reads +0x40 deactivating flag from independent copy");
        uintptr_t miss_ptr = 0;
        const bool miss = native_lookup_by_id(ui->bases[0], 99999, &deact, &miss_ptr);
        check(!miss && miss_ptr != reinterpret_cast<uintptr_t>(ui->bases[0].altars.data),
              "lookup miss releases independent copy cleanly");
    }
    // Outer swap both directions (heap <-> inline, then inline <-> heap)!
    {
        const UiAltarInfo* orig_heap = ui->bases[0].altars.data;
        native_outer_swap(ui->bases[0], ui->bases[1]);
        check(ui->bases[0].altars.data == ui->bases[0].altars.inline_buf && ui->bases[0].altars.count == 1 &&
                  ui->bases[1].altars.data == orig_heap && ui->bases[1].altars.count == 33,
              "outer swap heap <-> inline rebases inline buffer and transfers heap pointer");
        native_outer_swap(ui->bases[0], ui->bases[1]);
        check(ui->bases[0].altars.data == orig_heap && ui->bases[0].altars.count == 33 &&
                  ui->bases[1].altars.data == ui->bases[1].altars.inline_buf && ui->bases[1].altars.count == 1,
              "outer swap back inline <-> heap preserves both rows intact");
    }

    // Journal title scan: named deactivating altar vs higher/tied levels, plus map focus by GUID (first altar pos).
    {
        auto snap = native_take_journal_snapshot(*ui);
        check(snap->bases[0].altars.data != ui->bases[0].altars.data, "snapshot has independent data pointer");
        // Altar 33 has empty name -> skipped; altar 10 (level 5) wins over tied altar 20 (level 5) & level 2.
        const auto t1 = native_journal_title(snap->bases[0]);
        check(!t1.special_deactivating && t1.title == "LongBase" && t1.level == 5,
              "journal title skips empty-named deactivating altar and keeps first highest tied level");
        // Give altar 33 a name while deactivating -> triggers special deactivating branch!
        snap->bases[0].altars.data[32].name_ptr = "FadingAltar";
        snap->bases[0].altars.data[32].name_len = 11;
        const auto t2 = native_journal_title(snap->bases[0]);
        check(t2.special_deactivating && t2.title == "FadingAltar (deactivating)",
              "named deactivating altar branches to special formatter");
        // Focus resolves live row by GUID and reads FIRST altar's position (100.0).
        double pos[3]{};
        check(native_focus_first_pos(*ui, ui->bases[0].guid, pos) && pos[0] == 100.0,
              "map focus resolves live row by GUID and reads first altar position");
        // Larger 33rd GUID does NOT overwrite smaller existing GUID or bump revision!
        const uint32_t rev_before = ui->bases[0].revision;
        UiAltarInfo a34{};
        a34.entity_id = 300;
        const auto big_g = make_guid(0x99, 34);
        (void)native_fill_one(ctrl, *ui, 0, a34, big_g.data(), 0, mem);
        check(ui->bases[0].guid[0] == 0x05 && ui->bases[0].revision == rev_before,
              "larger GUID leaves minimum GUID and revision unchanged");
    }
    native_teardown_bases(*ui);
    check(ctrl.total_active_leases() == 0, "zero leases after 33+1 teardown");

    // 2b. Two long groups (45 + 65): tests ExpandedFirstPressure + ExpandedSibling + per-group peak == 65 (NOT 110!).
    native_rebuild_bases(*ui, 2);
    for (uint32_t i = 0; i < 45; ++i) {
        UiAltarInfo a{};
        a.entity_id = 10 + i;
        const auto g = make_guid(0x40, i + 1);
        const auto r = native_fill_one(ctrl, *ui, 0, a, g.data(), 0, mem);
        if (i == 32) check(r.action == FillAction::ExpandedFirstPressure, "group 0 triggers first pressure");
    }
    for (uint32_t i = 0; i < 65; ++i) {
        UiAltarInfo a{};
        a.entity_id = 500 + i;
        const auto g = make_guid(0x30, i + 1);
        const auto r = native_fill_one(ctrl, *ui, 1, a, g.data(), 0, mem);
        if (i == 32) check(r.action == FillAction::ExpandedSibling, "group 1 expands via pre-tagged sibling path");
    }
    check(ui->bases[0].altars.count == 45 && ui->bases[1].altars.count == 65 && ctrl.reported_peak() == 65,
          "two long groups (45 + 65) publish per-group peak 65 (not sum 110)");
    native_teardown_bases(*ui);
    check(ctrl.total_active_leases() == 0, "zero leases after two long groups");

    // 2c. 16 mixed groups + reverse insertion sort with previously inline destinations & 64 -> 256 assignment!
    native_rebuild_bases(*ui, 16);
    // Group 0..7 are short inline (1..32); group 8..15 are long (59, 64, 65, 97, 127, 129, 217, 255),
    // and GUIDs are strictly DESCENDING so insertion sort reverses the entire array (moving long rows
    // over previously inline destinations AND later overwriting a 64-cap destination with a 217/255-altar row!).
    const uint32_t group_sizes[16] = {1, 5, 16, 17, 20, 28, 31, 32, 59, 64, 65, 97, 127, 129, 217, 255};
    for (size_t b = 0; b < 16; ++b) {
        for (uint32_t i = 0; i < group_sizes[b]; ++i) {
            UiAltarInfo a{};
            a.entity_id = static_cast<uint32_t>(b * 1000 + i);
            a.level = static_cast<uint32_t>(b + 1);
            a.pos[0] = static_cast<double>(b * 100 + i);
            const auto g = make_guid(static_cast<uint8_t>(0xF0 - b * 10), i + 1);
            (void)native_fill_one(ctrl, *ui, b, a, g.data(), 0, mem);
        }
    }
    check(ctrl.total_live_blocks_reserved() == 35, "16 mixed groups reserve exactly 2*16+3 = 35 blocks (630 KiB)");
    check(g_fatal_traps == 0, "zero fatal traps filling 16 mixed groups");

    // Take journal snapshot, run reverse insertion sort, and also explicitly test 64 -> 256 assignment on an inline dest!
    {
        auto snap = native_take_journal_snapshot(*ui);
        std::set<uintptr_t> src_ptrs, snap_ptrs, pivot_ptrs;
        for (size_t b = 0; b < 16; ++b) {
            if (ui->bases[b].altars.capacity > 32) src_ptrs.insert(reinterpret_cast<uintptr_t>(ui->bases[b].altars.data));
            if (snap->bases[b].altars.capacity > 32)
                snap_ptrs.insert(reinterpret_cast<uintptr_t>(snap->bases[b].altars.data));
        }
        // All live source and snapshot pointers must be completely disjoint!
        for (uintptr_t p : src_ptrs) check(!snap_ptrs.count(p), "source and snapshot pointers differ");

        // Sort strictly by ascending GUID (complete reverse of initial order!).
        native_insertion_sort(
            *snap, [](const UiBaseEntry& a, const UiBaseEntry& b) { return std::memcmp(a.guid, b.guid, 16) < 0; },
            &pivot_ptrs);
        check(g_fatal_traps == 0 && ctrl.total_refused_allocs() == 0,
              "reverse insertion sort across 16 mixed groups completes with zero OOM/traps");
        check(!pivot_ptrs.empty(), "insertion sort exercised heap pivot blocks");
        for (size_t b = 0; b < 16; ++b)
            check(snap->bases[b].altars.count == group_sizes[15 - b],
                  "sorted snapshot row " + std::to_string(b) + " has exact reversed count");

        // Explicitly exercise retained 64 -> 256 assignment on a previously inline destination!
        UiBaseEntry dest{};
        native_copy_entry(dest, ui->bases[0]);  // 1-altar inline row carrying batch | 1!
        check(dest.altars.capacity == 32 && dest.altars.data == dest.altars.inline_buf,
              "inline copy destination starts at cap 32 with batch tag");
        native_assign_entry(dest, ui->bases[8]);  // 59 altars -> rounds 32 -> 64!
        check(dest.altars.capacity == 64 && dest.altars.count == 59, "59-altar assign rounds inline dest to 64");
        native_assign_entry(dest, ui->bases[1]);  // 5 altars -> preserves cap 64!
        check(dest.altars.capacity == 64 && dest.altars.count == 5, "shorter assign preserves retained cap 64");
        native_assign_entry(dest, ui->bases[14]);  // 217 altars -> grows 64 -> 256 (alloc new before free old)!
        check(dest.altars.capacity == 256 && dest.altars.count == 217, "217-altar assign grows retained 64 -> 256");
        native_destroy_entry(dest);

        // Keep `snap` ALIVE through a FULL UI rebuild (source clears old leases, acquires distinct Batch #1)!
        const size_t batches_before_rebuild = ctrl.batch_count();
        native_rebuild_bases(*ui, 2);
        for (uint32_t i = 0; i < 40; ++i) {
            UiAltarInfo a{};
            a.entity_id = 5000 + i;
            const auto g = make_guid(0x60, i + 1);
            (void)native_fill_one(ctrl, *ui, 0, a, g.data(), 0, mem);
        }
        check(ctrl.batch_count() == batches_before_rebuild + 1,
              "rebuild while old snapshot is live acquires a distinct batch without disturbing old batch");
        check(snap->bases[0].altars.count == 255 && snap->bases[0].altars.data[254].entity_id == 15 * 1000 + 254,
              "old snapshot retains its exact old count and bytes through rebuild");
        check(ui->bases[0].altars.alloc != snap->bases[0].altars.alloc,
              "new rebuild uses distinct allocator tag from retained old snapshot");
    }
    // Old snapshot just dropped! All its leases returned cleanly.
    native_teardown_bases(*ui);
    check(ctrl.total_active_leases() == 0 && ctrl.total_allocs() == ctrl.total_frees(),
          "zero leases left and one release per block after snapshot + rebuild teardown");

    // Repeated frames in same world: bounded warm memory (zero new OS allocs after warm batches exist!).
    const uint64_t os_allocs_warm = ctrl.total_os_allocs();
    for (int frame = 0; frame < 5; ++frame) {
        native_rebuild_bases(*ui, 3);
        for (uint32_t i = 0; i < 40; ++i) {
            UiAltarInfo a{};
            a.entity_id = 8000 + i;
            const auto g = make_guid(0x22, i + 1);
            (void)native_fill_one(ctrl, *ui, 0, a, g.data(), 0, mem);
        }
        auto snap = native_take_journal_snapshot(*ui);
        (void)native_lookup_by_id(ui->bases[0], 8039, nullptr);
    }
    native_teardown_bases(*ui);
    check(ctrl.total_os_allocs() == os_allocs_warm && ctrl.total_active_leases() == 0,
          "repeated frames reuse warmed batches with zero extra OS allocations");

    // Second world reusing the EXACT SAME UiCollection address:
    // Case A: live snapshot from World 1 STILL alive across world transition -> World 2 gets distinct batch!
    native_rebuild_bases(*ui, 1);
    for (uint32_t i = 0; i < 50; ++i) {
        UiAltarInfo a{};
        a.entity_id = 9000 + i;
        const auto g = make_guid(0x70, i + 1);
        (void)native_fill_one(ctrl, *ui, 0, a, g.data(), 0, mem);
    }
    {
        auto w1_snap = native_take_journal_snapshot(*ui);
        const uint64_t w1_tag = w1_snap->bases[0].altars.alloc;
        native_teardown_bases(*ui);
        ctrl.on_world_event(KILN_WORLD_STOPPING, 1);
        ctrl.on_world_event(KILN_WORLD_STARTED, 2);
        check(ctrl.reported_peak() == 0 && lim.ends == 1, "world change resets peak and ends world 1 in LimitsEngine");

        // World 2 uses the IDENTICAL `ui.get()` pointer!
        native_rebuild_bases(*ui, 1);
        for (uint32_t i = 0; i < 36; ++i) {
            UiAltarInfo a{};
            a.entity_id = 9500 + i;
            const auto g = make_guid(0x71, i + 1);
            (void)native_fill_one(ctrl, *ui, 0, a, g.data(), 0, mem);
        }
        check(ui->bases[0].altars.alloc != w1_tag && ui->bases[0].altars.count == 36 && ctrl.reported_peak() == 36,
              "world 2 at identical UI address leaves live world 1 snapshot untouched and resets peak to 36");
        ctrl.on_world_event(KILN_WORLD_STOPPING, 1);
        check(ctrl.world_gen() == 2 && ctrl.reported_peak() == 36, "late stop cannot close the new world");
        check(w1_snap->bases[0].altars.count == 50 && w1_snap->bases[0].altars.data[49].entity_id == 9049,
              "world 1 snapshot survives world 2 reuse with intact data");
    }
    check(ctrl.total_live_blocks_reserved() == 5,
          "the last old journal free releases all buffers before world 2 stops");
    ctrl.on_world_event(KILN_WORLD_STOPPING, 2);
    check(ctrl.total_live_blocks_reserved() == 5, "the source is still owned during world teardown");
    native_teardown_bases(*ui);
    check(ctrl.total_active_leases() == 0 && ctrl.total_allocs() == ctrl.total_frees() &&
              ctrl.total_os_allocs() == ctrl.total_os_frees() && ctrl.total_os_allocs() > 0,
          "zero leases and zero OS buffer leaks across two worlds");
    ctrl.drain_all_idle_for_test();
}

// ---- Test 3: Failure injections (every write, bad Grow/guard, stale commit, foreign sibling, tagged full, B=17, OOM) ----
void test_failure_injections() {
    auto ui = std::make_unique<UiCollection>();

    // 3a. Failure before EACH header write during first pressure (B=2 -> writes: 1=sibling alloc, 2=target alloc, 3=target cap, 4=target data).
    for (int fail_w = 1; fail_w <= 4; ++fail_w) {
        RealLimitsFixture lim;
        AltarRowsController ctrl;
        ctrl.on_world_event(KILN_WORLD_STARTED, 1);
        AltarRowsController::Qualification q{kTestGuardLayout, kTestRowLayout, kGrowAddr, kResizeAddr, true};
        check(ctrl.qualify(q, &lim.api, 11), "qualify write-fail " + std::to_string(fail_w));
        native_rebuild_bases(*ui, 2);
        FaultMem ok_mem;
        for (uint32_t i = 0; i < 32; ++i) {
            UiAltarInfo a{};
            a.entity_id = i + 1;
            const auto g = make_guid(0x10, i + 1);
            (void)native_fill_one(ctrl, *ui, 0, a, g.data(), 0, ok_mem);
        }
        UiBaseEntry snap0 = ui->bases[0];
        UiBaseEntry snap1 = ui->bases[1];
        FaultMem bad_mem;
        bad_mem.fail_write_on = fail_w;
        UiAltarInfo a33{};
        a33.entity_id = 33;
        const auto g33 = make_guid(0x10, 33);
        const auto res = native_fill_one(ctrl, *ui, 0, a33, g33.data(), 0, bad_mem);
        check(res.index == 2 && res.action == FillAction::SkippedWriteFailed,
              "write failure #" + std::to_string(fail_w) + " redirects to outer count");
        check(std::memcmp(&ui->bases[0], &snap0, sizeof snap0) == 0 &&
                  std::memcmp(&ui->bases[1], &snap1, sizeof snap1) == 0,
              "write failure #" + std::to_string(fail_w) + " rolls back all headers byte-for-byte");
        check(ctrl.total_active_leases() == 0, "write failure #" + std::to_string(fail_w) + " releases staged lease");
        ctrl.drain_all_idle_for_test();
    }

    // 3b. Sibling write failure (cap write & data write) explicitly redirects to outer count!
    for (int fail_w : {1, 2}) {
        RealLimitsFixture lim;
        AltarRowsController ctrl;
        ctrl.on_world_event(KILN_WORLD_STARTED, 1);
        AltarRowsController::Qualification q{kTestGuardLayout, kTestRowLayout, kGrowAddr, kResizeAddr, true};
        check(ctrl.qualify(q, &lim.api, 12), "qualify sibling write-fail");
        native_rebuild_bases(*ui, 2);
        FaultMem ok_mem;
        for (uint32_t i = 0; i < 33; ++i) {
            UiAltarInfo a{};
            a.entity_id = i + 1;
            const auto g = make_guid(0x10, i + 1);
            (void)native_fill_one(ctrl, *ui, 0, a, g.data(), 0, ok_mem);
        }
        for (uint32_t i = 0; i < 32; ++i) {
            UiAltarInfo a{};
            a.entity_id = 100 + i;
            const auto g = make_guid(0x20, i + 1);
            (void)native_fill_one(ctrl, *ui, 1, a, g.data(), 0, ok_mem);
        }
        const uint64_t leases_before = ctrl.total_active_leases();
        FaultMem bad_mem;
        bad_mem.fail_write_on = fail_w;
        UiAltarInfo a33{};
        a33.entity_id = 133;
        const auto g33 = make_guid(0x20, 33);
        const auto res = native_fill_one(ctrl, *ui, 1, a33, g33.data(), 0, bad_mem);
        check(res.index == 2 && res.action == FillAction::SkippedOwnedFull,
              "sibling write failure #" + std::to_string(fail_w) + " explicitly skips without Grow");
        check(ui->bases[1].altars.capacity == 32 && ui->bases[1].altars.data == ui->bases[1].altars.inline_buf &&
                  ctrl.total_active_leases() == leases_before,
              "sibling write failure rolls back sibling header and releases lease");
        native_teardown_bases(*ui);
        ctrl.drain_all_idle_for_test();
    }

    // 3c. Prepare denial & stale commit.
    for (bool stale_commit : {false, true}) {
        RealLimitsFixture lim;
        lim.force_prepare_deny = !stale_commit;
        lim.force_stale_commit = stale_commit;
        AltarRowsController ctrl;
        ctrl.on_world_event(KILN_WORLD_STARTED, 1);
        AltarRowsController::Qualification q{kTestGuardLayout, kTestRowLayout, kGrowAddr, kResizeAddr, true};
        check(ctrl.qualify(q, &lim.api, 13), "qualify limits failure");
        native_rebuild_bases(*ui, 1);
        FaultMem mem;
        for (uint32_t i = 0; i < 32; ++i) {
            UiAltarInfo a{};
            a.entity_id = i + 1;
            const auto g = make_guid(0x10, i + 1);
            (void)native_fill_one(ctrl, *ui, 0, a, g.data(), 0, mem);
        }
        UiAltarInfo a33{};
        a33.entity_id = 33;
        const auto g33 = make_guid(0x10, 33);
        const auto res = native_fill_one(ctrl, *ui, 0, a33, g33.data(), 0, mem);
        check(res.index == 1 && res.action == FillAction::SkippedRefusedLimits &&
                  ui->bases[0].altars.count == 32 && ui->bases[0].altars.alloc == 0 &&
                  ctrl.total_active_leases() == 0,
              stale_commit ? "stale commit cancels ticket, releases lease, and skips at 32"
                           : "prepare denial allocates nothing and skips at 32");
        if (!stale_commit) check(ctrl.total_os_allocs() == 0, "prepare denial allocates zero OS blocks");
        if (stale_commit) check(lim.cancels == 1, "stale commit cancels open ticket");
        ctrl.drain_all_idle_for_test();
    }

    for (const bool stop : {false, true}) {
        RealLimitsFixture lim;
        AltarRowsController ctrl;
        ctrl.on_world_event(KILN_WORLD_STARTED, 1);
        AltarRowsController::Qualification q{kTestGuardLayout, kTestRowLayout, kGrowAddr, kResizeAddr, true};
        check(ctrl.qualify(q, &lim.api, 13), "qualify stop/rebuild during commit");
        native_rebuild_bases(*ui, 1);
        ui->bases[0].altars.count = 32;
        if (stop) lim.stop_on_commit = &ctrl;
        else lim.rebuild_on_commit = ui.get();
        FaultMem mem;
        auto r = ctrl.handle_fill(reinterpret_cast<uintptr_t>(ui.get()), 0, mem.ops());
        check(r.index == 1 && !mem.writes && ctrl.total_active_leases() == 0 &&
              !ctrl.total_live_blocks_reserved() && !ui->bases[0].altars.alloc,
              "stop or same-address rebuild during admission leaves no stale writes, leases or buffers");
        if (stop) {
            r = ctrl.handle_fill(reinterpret_cast<uintptr_t>(ui.get()), 0, mem.ops());
            check(r.index == 1 && lim.prepares == 1 && lim.ends == 1, "no admission after stop");
        }
        ctrl.drain_all_idle_for_test();
    }

    // 3d. Bad Grow pointer, foreign sibling allocator, foreign target allocator, B = 17, and OOM at every block!
    {
        RealLimitsFixture lim;
        AltarRowsController ctrl;
        ctrl.on_world_event(KILN_WORLD_STARTED, 1);
        AltarRowsController::Qualification q{kTestGuardLayout, kTestRowLayout, kGrowAddr, kResizeAddr, true};
        check(ctrl.qualify(q, &lim.api, 14), "qualify invariant refusal checks");
        FaultMem mem;

        // Bad Grow pointer -> stock skip, zero allocs.
        native_rebuild_bases(*ui, 1, kGrowAddr + 0x10);
        ui->bases[0].altars.count = 32;
        const auto r_grow = ctrl.handle_fill(reinterpret_cast<uintptr_t>(ui.get()), 0, mem.ops());
        check(r_grow.index == 1 && r_grow.action == FillAction::SkippedStockUnqualified && ctrl.total_os_allocs() == 0,
              "unexpected Grow pointer refuses expansion and skips cleanly");

        // Foreign sibling allocator -> entire batch refused!
        native_rebuild_bases(*ui, 2);
        ui->bases[0].altars.count = 32;
        ui->bases[1].altars.alloc = 0x2001ULL;  // foreign allocator on sibling!
        const auto r_sib = ctrl.handle_fill(reinterpret_cast<uintptr_t>(ui.get()), 0, mem.ops());
        check(r_sib.index == 2 && r_sib.action == FillAction::SkippedStockUnqualified &&
                  ui->bases[0].altars.alloc == 0 && ui->bases[1].altars.alloc == 0x2001ULL &&
                  ctrl.total_os_allocs() == 0,
              "foreign sibling allocator blocks batch expansion and keeps 32.14 skip");

        // Foreign target allocator -> retains original path (returns base)!
        ui->bases[1].altars.count = 32;
        const auto r_for = ctrl.handle_fill(reinterpret_cast<uintptr_t>(ui.get()), 1, mem.ops());
        check(r_for.index == 1 && r_for.action == FillAction::PassthroughForeign,
              "foreign target allocator retains original path");

        // B = 17 (> kMaxGroups = 16) -> refused cleanly, zero allocs!
        native_rebuild_bases(*ui, 17);
        ui->bases[0].altars.count = 32;
        const auto r_b17 = ctrl.handle_fill(reinterpret_cast<uintptr_t>(ui.get()), 0, mem.ops());
        check(r_b17.index == 17 && r_b17.action == FillAction::SkippedStockUnqualified && ctrl.total_os_allocs() == 0,
              "B = 17 exceeds verified 16-group bound and stays on 32.14 skip");
        native_teardown_bases(*ui);
    }

    // 3e. Fail each of the 35 reservations for the largest collection.
    for (int fail_at = 1; fail_at <= 35; ++fail_at) {
        struct OomState {
            int fail_at = 0;
            int calls = 0;
            int live = 0;
        } oom{fail_at, 0, 0};
        Backing bk{
            [](size_t sz, size_t al, void* u) noexcept -> void* {
                auto* s = static_cast<OomState*>(u);
                if (++s->calls == s->fail_at) return nullptr;
                ++s->live;
                return ::operator new(sz, std::align_val_t{al}, std::nothrow);
            },
            [](void* p, size_t al, void* u) noexcept {
                --static_cast<OomState*>(u)->live;
                ::operator delete(p, std::align_val_t{al});
            },
            &oom,
        };
        RealLimitsFixture lim;
        AltarRowsController ctrl;
        ctrl.on_world_event(KILN_WORLD_STARTED, 1);
        AltarRowsController::Qualification q{kTestGuardLayout, kTestRowLayout, kGrowAddr, kResizeAddr, true};
        check(ctrl.qualify(q, &lim.api, 15, bk), "qualify OOM test");
        native_rebuild_bases(*ui, 16);
        ui->bases[0].altars.count = 32;
        FaultMem mem;
        const auto r = ctrl.handle_fill(reinterpret_cast<uintptr_t>(ui.get()), 0, mem.ops());
        check(r.index == 16 && r.action == FillAction::SkippedRefusedBacking &&
                  ui->bases[0].altars.alloc == 0 && lim.cancels == 1 && oom.live == 0,
              "OOM at block #" + std::to_string(fail_at) + " rolls back all blocks, cancels ticket, and skips at 32");
    }

    // 3f. Ignored foreign/inline/duplicate frees on BatchSlab never corrupt active_leases!
    {
        BatchSlab slab{};
        check(init_batch(slab, kTestRowLayout, kTestGuardLayout), "init standalone BatchSlab");
        check(reserve_idle_batch_slots(slab, 5), "reserve 5 blocks");
        void* p = detail::allocate_slot(&slab, kBlockBytes, 16, 0, 0);
        check(p != nullptr && slab.active_leases.load() == 1, "direct lease works");
        // Foreign & inline pointers ignored.
        int dummy = 0;
        detail::release_slot(&slab, &dummy, 0);
        detail::release_slot(&slab, nullptr, 0);
        check(slab.active_leases.load() == 1 && slab.ignored_frees.load() == 1, "foreign free safely ignored");
        // Normal free then duplicate free ignored.
        detail::release_slot(&slab, p, 0);
        detail::release_slot(&slab, p, 0);
        check(slab.active_leases.load() == 0 && slab.total_frees.load() == 1 && slab.ignored_frees.load() == 2,
              "duplicate free safely ignored");
        // Exhausting all 5 slots returns nullptr with ZERO fallback OS allocations!
        void* leased[5]{};
        const uint64_t os_before = slab.os_allocs.load();
        for (int i = 0; i < 5; ++i) leased[i] = detail::allocate_slot(&slab, kBlockBytes, 16, 0, 0);
        void* sixth = detail::allocate_slot(&slab, kBlockBytes, 16, 0, 0);
        check(sixth == nullptr && slab.os_allocs.load() == os_before && slab.refused_allocs.load() == 1,
              "exhausted batch slab refuses cleanly with zero fallback OS allocations");
        for (int i = 0; i < 5; ++i) detail::release_slot(&slab, leased[i], 0);
        (void)release_idle_batch_buffers(slab);
        check(slab.os_allocs.load() == slab.os_frees.load(), "standalone BatchSlab drains cleanly");
    }
}

// ---- Test 4: Real altar_ui_guard.cpp arm() + tap_fillGuard callback + independence from ui.altar_borders ----
void test_guard_arm_and_tap_integration() {
    RealLimitsFixture lim;
    static KilnApi api{};
    static KilnCapsApi caps{};
    static KilnHooksApi hooks{};
    static KilnGateFunctionsApi gf_api{};
    static KilnGameTapFn tap_cb = nullptr;
    static void* tap_user = nullptr;
    static bool borders_queried = false, measured = false;
    static uint32_t notices = 0;
    static uint32_t cap_reason = UINT32_MAX;
    constexpr uintptr_t kSite = 0x2000, kNext = kSite + 0x200;
    // cmp r15,[r13+count]; jae next; mov r14,[r13+array]; imul rsi,rax,stride
    static uint8_t code[27]{0x4d, 0x3b, 0xbd, 0, 0, 0, 0, 0x0f, 0x83, 0, 0, 0, 0,
                            0x4d, 0x8b, 0xb5, 0, 0, 0, 0, 0x48, 0x69, 0xf0, 0, 0, 0, 0};
    const int32_t c_cnt = static_cast<int32_t>(kTestGuardLayout.count);
    const int32_t c_rel = static_cast<int32_t>(kNext - kSite - 13);
    const int32_t c_arr = static_cast<int32_t>(kTestGuardLayout.array);
    const int32_t c_str = static_cast<int32_t>(kTestGuardLayout.stride);
    std::memcpy(code + 3, &c_cnt, 4);
    std::memcpy(code + 9, &c_rel, 4);
    std::memcpy(code + 16, &c_arr, 4);
    std::memcpy(code + 23, &c_str, 4);

    static KilnLimitsInternalApi* lim_ptr = &lim.api;
    auto view = [](KilnStr s) { return std::string_view{s.ptr, s.len}; };

    api.size = sizeof api;
    api.side = [] { return uint32_t{KILN_SIDE_CLIENT}; };
    api.service = [](KilnStr n, uint32_t) -> const void* {
        const std::string_view v{n.ptr, n.len};
        if (v == KILN_CAPS_SERVICE) return &caps;
        if (v == KILN_GATE_FUNCTIONS_SERVICE) return &gf_api;
        if (v == KILN_HOOKS_SERVICE) return &hooks;
        if (v == KILN_LIMITS_INTERNAL_SERVICE) return lim_ptr;
        return nullptr;
    };
    api.feature = [](KilnStr n) -> bool {
        const std::string_view v{n.ptr, n.len};
        if (v == "ui.altar_borders") {
            borders_queried = true;
            return false;
        }
        return v == "limits.altar_ui_layout" || v == "ui.altar_paging" || (v == "qualified/ui.altar_paging" && measured);
    };
    api.symbol = [](KilnStr n, uintptr_t* out) -> KilnResult {
        const std::string_view v{n.ptr, n.len};
        if (v == "limits/AltarUiNext") { *out = kNext; return KILN_OK; }
        if (v == "ui/AltarRowsGrow" || v == "limits/AltarUiGrow") { *out = kGrowAddr; return KILN_OK; }
        if (v == "ui/AltarRowsResize" || v == "limits/AltarUiGrowTail") { *out = kResizeAddr; return KILN_OK; }
        if (v == "ui/AltarRowsWrite") { *out = kSite; return KILN_OK; }
        for (const char* name : {"ui/AltarRowsInit", "ui/AltarRowsCopy", "ui/AltarRowsAssign", "ui/AltarRowsSort",
                                 "ui/AltarRowsSwap", "ui/AltarRowsLookup", "ui/AltarRowsJournal"})
            if (v == name) { *out = 0x140800000ULL; return KILN_OK; }
        return KILN_ERR_NOT_FOUND;
    };
    api.constant = [](KilnStr n, int64_t* out) -> KilnResult {
        const std::string_view v{n.ptr, n.len};
        if (v == "limits/ui.array") { *out = kTestGuardLayout.array; return KILN_OK; }
        if (v == "limits/ui.count") { *out = kTestGuardLayout.count; return KILN_OK; }
        if (v == "limits/ui.stride") { *out = kTestGuardLayout.stride; return KILN_OK; }
        if (v == "limits/ui.list") { *out = kTestGuardLayout.list; return KILN_OK; }
        if (v == "limits/ui.used") { *out = kTestGuardLayout.list + 8; return KILN_OK; }
        if (v == "limits/ui.capacity") { *out = kTestGuardLayout.list + 16; return KILN_OK; }
        if (v == "limits/ui.grow") { *out = kTestGuardLayout.list + 24; return KILN_OK; }
        if (v == "limits/ui.allocator") { *out = kTestGuardLayout.allocator; return KILN_OK; }
        if (v == "ui/altararr.cap") { *out = kTestRowLayout.cap; return KILN_OK; }
        if (v == "ui/altararr.alloc") { *out = kTestRowLayout.alloc; return KILN_OK; }
        if (v == "ui/altararr.room") { *out = kTestRowLayout.room; return KILN_OK; }
        if (v == "ui/altararr.room8") { *out = kTestRowLayout.room8; return KILN_OK; }
        if (v == "ui/altararr.buf") { *out = kTestRowLayout.buf; return KILN_OK; }
        if (v == "ui/altararr.alloc_slot") { *out = kTestRowLayout.alloc_slot; return KILN_OK; }
        if (v == "ui/altararr.free_slot") { *out = kTestRowLayout.free_slot; return KILN_OK; }
        return KILN_ERR_NOT_FOUND;
    };
    api.log = [](KilnOwner, int32_t, KilnStr s) {
        if (std::string_view{s.ptr, s.len}.find("Surplus altars were left out") != std::string_view::npos) ++notices;
    };
    caps.header = {sizeof caps, 1};
    caps.find = [](KilnStr, KilnCapRow* row) -> KilnResult { row->state = KILN_CAP_AVAILABLE; return KILN_OK; };
    caps.report = [](KilnOwner, KilnStr n, uint32_t, uint32_t r, KilnStr) -> KilnResult {
        if (std::string_view{n.ptr, n.len} == "limits.altar_ui_guard") cap_reason = r;
        return KILN_OK;
    };
    hooks.header = {sizeof hooks, 2};
    hooks.read_original = [](uintptr_t, void* dst, size_t sz) -> KilnResult {
        std::memcpy(dst, code, sz);
        return KILN_OK;
    };
    hooks.code_state = [](uintptr_t at, size_t, uint32_t* s, uint64_t* gen) -> KilnResult {
        *s = tap_cb ? (at == kSite ? KILN_CODE_MANAGED : KILN_CODE_ORIGINAL) : KILN_CODE_ORIGINAL;
        *gen = 1;
        return KILN_OK;
    };
    gf_api.header = {sizeof gf_api, KILN_GATE_FUNCTIONS_VERSION};
    gf_api.tap_info = [](uint32_t, uint32_t, KilnGameFuncTapInfo* out) -> KilnResult {
        out->address = kSite;
        out->state = KILN_GF_STATE_RESOLVED;
        return KILN_OK;
    };
    gf_api.subscribe_tap = [](KilnOwner, const KilnGameFuncTapDesc*, KilnGameTapFn fn, void* user,
                              KilnHandle* out) -> KilnResult {
        tap_cb = fn;
        tap_user = user;
        *out = 1;
        return KILN_OK;
    };
    gf_api.unsubscribe = [](KilnHandle) -> KilnResult { tap_cb = nullptr; tap_user = nullptr; return KILN_OK; };

    (void)view;
    arm(&api, 42);
    check(cap_reason == KILN_CAP_REASON_NONE && tap_cb != nullptr && !paging_active.load(),
          "arming preserves the original guard until a full row");
    on_world_event(KILN_WORLD_STARTED, 1);
    auto unknown = std::make_unique<UiCollection>();
    native_rebuild_bases(*unknown, 1);
    unknown->bases[0].altars.count = 32;
    KilnRegisters full{};
    full.r13 = reinterpret_cast<uintptr_t>(unknown.get());
    tap_cb(&full, 0, tap_user);
    check(full.r15 == 1 && !lim.prepares && !paging_active, "matching signatures on an unmeasured build keep the guard");
    measured = true;
    paging_checked.clear();
    notices = 0;
    notice_posted.clear();
    full.r15 = 0;
    ++host_thread_id;
    tap_cb(&full, 0, tap_user);
    --host_thread_id;
    check(full.r15 == 1 && !lim.prepares && !paging_active, "unknown UI thread cannot admit a row");
    notices = 0;
    notice_posted.clear();
    check(!borders_queried, "ui.altar_paging qualification never queries or depends on ui.altar_borders");

    // Drive 260 fills through the ACTUAL tap callback: 1..255 accepted, 256..260 redirected (notice once!).
    auto ui = std::make_unique<UiCollection>();
    native_rebuild_bases(*ui, 1);
    for (uint32_t i = 0; i < 260; ++i) {
        KilnRegisters regs{};
        std::memset(&regs, 0x5a, sizeof regs);
        regs.r13 = reinterpret_cast<uintptr_t>(ui.get());
        regs.r15 = 0;
        regs.rax = 0;
        KilnRegisters expect_regs = regs;
        tap_cb(&regs, 0, tap_user);
        if (i == 31) check(!paging_active && !lim.prepares, "32nd fill has no new owner or reservation");
        if (i < 255) {
            check(std::memcmp(&regs, &expect_regs, sizeof regs) == 0, "tap preserves all registers on admitted fill");
            ui->bases[0].altars.data[ui->bases[0].altars.count++].entity_id = i + 1;
        } else {
            expect_regs.r15 = 1;  // redirected to outer count = 1, rax preserved!
            check(std::memcmp(&regs, &expect_regs, sizeof regs) == 0,
                  "tap redirects 256+ to count while preserving every other register");
        }
    }
    check(!borders_queried && lim.observes == 1, "only the first refusal reported inside the tap");
    flush_peak();
    check(lim.observes == 2, "the client tick reports the peak just once");
    check(ui->bases[0].altars.count == 255 && notices == 1 && rows_controller().reported_peak() == 255,
          "live tap fills 255 altars, skips 256..260, and logs once-only notice");
    native_teardown_bases(*ui);
    on_world_event(KILN_WORLD_STOPPING, 1);
    check(rows_controller().total_active_leases() == 0 && rows_controller().total_os_allocs() == rows_controller().total_os_frees(),
          "world stop drains idle buffers cleanly through altar_ui::on_world_event");
    rows_controller().drain_all_idle_for_test();
    altar_subs().fill.reset();
    active.store(false);
    paging_active.store(false);
}

// ---- Test 5: Row 96b (ui.altar.borders) diagnostic cases, 0x400 upload guard canaries & unchanged 144 B preview ----
void test_borders_diagnostic() {
    using namespace kc::registry::altar_ui::borders;

    // Real LimitsEngine descriptor check: Class C fixed 32/32, Unsampled | PeakOnly, NOT ActiveWriter.
    RealLimitsFixture lim;
    KilnLimitDescriptor desc{};
    desc.size = sizeof desc;
    check(lim.engine->lookup(KilnStr{"ui.altar.borders", 16}, &desc) == KILN_OK, "ui.altar.borders descriptor exists");
    check(desc.stock_default == 32 && desc.max_representable == 32 &&
              (desc.flags & kiln::limits::DescActiveWriter) == 0 &&
              (desc.flags & kiln::limits::DescUnsampled) != 0 &&
              (desc.flags & kiln::limits::DescPeakOnly) != 0 &&
              std::string_view(desc.site_group.ptr, desc.site_group.len) == "ui.altar_borders",
          "ui.altar.borders is 32/32 read-only unsampled peak-only with independent site group");

    // Exact diagnostic matrix from PROOF-menus.md: 0+0, 16+16, 31+2, 32+0, 32+1, 33+0, 0+33, 128+1.
    struct Case {
        uint64_t active, viz, demand, act_acc, viz_acc, skipped;
    };
    const Case cases[] = {
        {0, 0, 0, 0, 0, 0},
        {16, 16, 32, 16, 16, 0},
        {31, 2, 33, 31, 1, 1},
        {32, 0, 32, 32, 0, 0},
        {32, 1, 33, 32, 0, 1},
        {33, 0, 33, 32, 0, 1},
        {0, 33, 33, 0, 32, 1},
        {128, 1, 129, 32, 0, 97},
    };

    // Simulate the fixed 0x400-byte CPU upload layout with guard canaries and untouched 144-byte preview.
    struct alignas(16) BorderUploadFrame {
        uint8_t pre_guard[64];
        uint8_t upload[kBorderUploadBytes];  // +0..+0x1FF: float4[32] centers; +0x200..+0x3FF: float4[32] extents/kind
        uint8_t post_guard[64];
        uint8_t preview[kBorderPreviewBytes];  // separate 144-byte placement preview
    };

    for (const Case& c : cases) {
        const BorderBudget b = compute_border_budget({true, true, c.active, c.viz});
        check(b.known && b.enabled && !b.overflow && b.demand == c.demand && b.active_accepted == c.act_acc &&
                  b.viz_accepted == c.viz_acc && b.accepted == c.act_acc + c.viz_acc && b.skipped == c.skipped,
              "border budget " + std::to_string(c.active) + "+" + std::to_string(c.viz));

        BorderUploadFrame frame{};
        std::memset(frame.pre_guard, 0xCC, sizeof frame.pre_guard);
        std::memset(frame.upload, 0x00, sizeof frame.upload);
        std::memset(frame.post_guard, 0xDD, sizeof frame.post_guard);
        for (size_t i = 0; i < sizeof frame.preview; ++i) frame.preview[i] = static_cast<uint8_t>(0xA0 ^ i);
        const std::array<uint8_t, kBorderPreviewBytes> preview_before = [&] {
            std::array<uint8_t, kBorderPreviewBytes> arr{};
            std::memcpy(arr.data(), frame.preview, sizeof frame.preview);
            return arr;
        }();

        // Pack active boxes first (kind 0), then visualization boxes (kind 1), preserving exact input order, capped at 32.
        uint64_t written = 0;
        auto pack = [&](uint64_t id, uint32_t kind) {
            if (written >= kBorderUploadCap) return;
            const float center[4] = {static_cast<float>(id), 1.0f, 2.0f, 3.0f};
            const float extent[4] = {10.0f, 10.0f, 10.0f, static_cast<float>(kind)};
            std::memcpy(frame.upload + written * 16, center, 16);
            std::memcpy(frame.upload + kBorderExtentsOffset + written * 16, extent, 16);
            ++written;
        };
        for (uint64_t i = 0; i < c.active; ++i) pack(i + 1, 0);
        for (uint64_t i = 0; i < c.viz; ++i) pack(1000 + i + 1, 1);

        check(written == b.accepted && written <= kBorderUploadCap, "upload packs exact accepted count <= 32");
        // Verify original order (active first, then viz) and non-overlap of centers & extents.
        for (uint64_t i = 0; i < written; ++i) {
            float c0 = 0.0f, kind_f = -1.0f;
            std::memcpy(&c0, frame.upload + i * 16, 4);
            std::memcpy(&kind_f, frame.upload + kBorderExtentsOffset + i * 16 + 12, 4);
            if (i < b.active_accepted) {
                check(c0 == static_cast<float>(i + 1) && kind_f == 0.0f, "active order & kind preserved");
            } else {
                const uint64_t vi = i - b.active_accepted;
                check(c0 == static_cast<float>(1000 + vi + 1) && kind_f == 1.0f, "viz order & kind preserved");
            }
        }
        // Guard canaries and 144-byte preview untouched!
        for (uint8_t v : frame.pre_guard) check(v == 0xCC, "pre-upload guard untouched");
        for (uint8_t v : frame.post_guard) check(v == 0xDD, "post-upload guard untouched");
        check(std::memcmp(frame.preview, preview_before.data(), sizeof frame.preview) == 0,
              "separate 144-byte placement preview untouched");
        // Demand came from inputs, never inferred from capped `written == 32`.
        if (c.demand > 32) check(b.demand == c.demand && written == 32, "demand measured at input, not capped output");
    }

    // Configuration absent (disabled view consumes 0), unreadable view remains unknown, checked overflow!
    const BorderBudget disabled = compute_border_budget({true, false, 40, 10});
    check(disabled.known && !disabled.enabled && disabled.demand == 0 && disabled.accepted == 0 && disabled.skipped == 0,
          "disabled border view consumes zero");
    const BorderBudget unreadable = compute_border_budget({false, true, 10, 5});
    check(!unreadable.known, "unreadable border inputs remain unknown");
    const BorderBudget ovf1 = compute_border_budget({true, true, UINT64_MAX, 1});
    const BorderBudget ovf2 = compute_border_budget({true, true, (UINT64_MAX / 2) + 1, (UINT64_MAX / 2) + 1});
    check(!ovf1.known && ovf1.overflow && !ovf2.known && ovf2.overflow, "checked overflow fails safely to unknown");
}

}  // namespace

int main() {
    test_counts_and_real_limits();
    test_topologies_sort_snapshots_and_consumers();
    test_failure_injections();
    test_guard_arm_and_tap_integration();
    test_borders_diagnostic();
    std::printf("altar-ui-rows-test: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
