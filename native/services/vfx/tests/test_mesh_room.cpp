// SPDX-License-Identifier: MIT
// Pure host tests for vfx.mesh.bytes (mesh_room.{h,cpp} + cook/budget.cpp):
// proof of stock fault, 19,860 vs 19,861, +64 KiB, max offset 0x7fff0000, alignment, duplicate blobs across
// distinct mesh GUIDs, GUID replacement, paired patch over real client 27410447 instructions, failure on second edit,
// rollback failure invariant (gpu >= store), foreign size, unknown archive, retraction planning and late admission.
#include "mesh_room.h"
#include "cook/vfxcook.h"

#include <cstdio>
#include <cstring>
#include <map>
#include <new>
#include <string>
#include <vector>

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
constexpr uintptr_t kBase = kImage + 0x19b0b0;
// Exact client 27410447 RVAs inside caps/VfxCreateSystem (0x19a8a0):
constexpr uintptr_t kGpuSite = kImage + 0x19b0b6;
constexpr uintptr_t kStoreSite = kImage + 0x19b133;
constexpr uintptr_t kGpuImm = kGpuSite + kGpuBytesImmOffset;
constexpr uintptr_t kStoreImm = kStoreSite + kStoreBytesImmOffset;

std::vector<uint8_t> parse_hex(const char* text) {
    std::vector<uint8_t> out;
    for (const char* p = text; *p;) {
        if (*p == ' ') {
            ++p;
            continue;
        }
        unsigned v = 0;
        std::sscanf(p, "%2x", &v);
        out.push_back(static_cast<uint8_t>(v));
        p += 2;
    }
    return out;
}

enum class FailMode { None, Refuse, WriteThenRefuse, WriteThenThrow };

struct FakeCode final : Code {
    std::vector<uint8_t> bytes = std::vector<uint8_t>(0x100, 0xcc);
    std::map<std::string, uintptr_t> symbols{
        {"vfx/MeshGpuBytesSite", kGpuSite},
        {"vfx/MeshStoreBytesSite", kStoreSite},
    };
    std::map<std::string, int64_t> constants{
        {"vfx/mesh.gpu_bytes", kStockMeshBytes},
        {"vfx/mesh.store_bytes", kStockMeshBytes},
        {"vfx/mesh.blocks", kStockMeshBlocks},
        {"caps/vfx.init_state", 0x2138},
        {"vfx/sys.mesh_buf", 0x618},
        {"vfx/sys.mesh_store", 0x630},
        {"vfx/mesh_store.base_offset", 0x4a0},
        {"vfx/mesh_store.alloc_offset", 0x08},
    };
    FailMode fail = FailMode::None;
    int fail_at = -1;
    int patches = 0, unpatches = 0, fallbacks = 0;
    std::vector<uintptr_t> stuck;
    bool lying_unpatch = false;
    std::map<KilnHandle, std::pair<uintptr_t, std::vector<uint8_t>>> backups;
    KilnHandle next = 1;

    FakeCode() {
        // Exact client 27410447 bytes at 0x19b0b6 (mov qword [rsp+0x78], 0x1100000) and 0x19b133 (mov dword [rsp+0x7c], 0x1100000)
        put(kGpuSite, "48 c7 44 24 78 00 00 10 01 89 4d 80 0f 11 83 00 06 00 00");
        put(kStoreSite, "c7 44 24 7c 00 00 10 01 0f 11 83 20 06 00 00 c7 45 80 00 04 00 00");
    }

    void put(uintptr_t at, const char* hex) {
        const auto v = parse_hex(hex);
        std::memcpy(bytes.data() + (at - kBase), v.data(), v.size());
    }
    bool inside(uintptr_t at, size_t n) const {
        return at >= kBase && at - kBase <= bytes.size() && n <= bytes.size() - (at - kBase);
    }
    uint32_t u32(uintptr_t at) const {
        uint32_t v = 0;
        std::memcpy(&v, bytes.data() + (at - kBase), sizeof v);
        return v;
    }
    void poke(uintptr_t at, uint32_t v) { std::memcpy(bytes.data() + (at - kBase), &v, sizeof v); }
    bool is_stuck(uintptr_t at) const {
        for (uintptr_t s : stuck)
            if (s == at) return true;
        return false;
    }

    bool symbol(const char* name, uintptr_t* out) override {
        auto it = symbols.find(name);
        if (it == symbols.end()) return false;
        *out = it->second;
        return true;
    }
    bool constant(const char* name, int64_t* out) override {
        auto it = constants.find(name);
        if (it == constants.end()) return false;
        *out = it->second;
        return true;
    }
    bool read_bytes(uintptr_t at, void* out, size_t n) override {
        if (!inside(at, n)) return false;
        std::memcpy(out, bytes.data() + (at - kBase), n);
        return true;
    }
    bool apply_patch(uintptr_t at, const void* data, size_t n, KilnHandle* out) override {
        const int call = patches++;
        const FailMode how = call == fail_at ? fail : FailMode::None;
        if (how == FailMode::Refuse) return false;
        if (!inside(at, n)) return false;
        std::vector<uint8_t> before(bytes.begin() + (at - kBase), bytes.begin() + (at - kBase) + n);
        std::memcpy(bytes.data() + (at - kBase), data, n);
        if (how == FailMode::WriteThenRefuse) return false;
        if (how == FailMode::WriteThenThrow) throw std::bad_alloc();
        backups[next] = {at, std::move(before)};
        *out = next++;
        return true;
    }
    bool revert_patch(KilnHandle h) override {
        ++unpatches;
        auto it = backups.find(h);
        if (it == backups.end()) return false;
        const auto [at, before] = it->second;
        backups.erase(it);
        if (lying_unpatch || is_stuck(at)) return true;
        std::memcpy(bytes.data() + (at - kBase), before.data(), before.size());
        return true;
    }
    bool fallback_restore(uintptr_t at, const void* data, size_t n) override {
        ++fallbacks;
        if (!inside(at, n) || is_stuck(at)) return false;
        std::memcpy(bytes.data() + (at - kBase), data, n);
        return true;
    }
};

kvb::Guid make_guid(uint8_t tag) {
    kvb::Guid g{};
    g.b[0] = tag;
    g.b[15] = 0x42;
    return g;
}

void test_proof_of_fault_and_sizing() {
    // 1. Proof of fault on stock baseline: stock 0x1100000 leaves 19,860 B after 17,789,548 + 16,384.
    kvb::Budget stock_budget;
    check(stock_budget.room_mesh_bytes() == 19860, "stock leaves exactly 19,860 B after 17,789,548 + 16,384");
    kvb::BudgetNeed over1;
    over1.mesh_entries.push_back({make_guid(1), 19861, false, 0, "bigpack"});
    std::string why;
    check(!stock_budget.try_add(over1, &why) && why == "mesh memory (bytes): needs 19861, 19860 left",
          "proof of fault: stock budget refuses 19,861 B with exact refusal line");

    // 2. Clean game (0 B) and exact fit (19,860 B) stay at stock with ZERO expansion.
    PlanInput in{};
    in.game_bytes = kGameMeshBytes;
    in.mod_added_bytes = 0;
    auto r0 = compute_plan(in);
    check(r0.status == PlanStatus::Stock && r0.capacity == kStockMeshBytes && !r0.expanded, "clean game keeps stock");

    in.mod_added_bytes = 19860;
    auto r1 = compute_plan(in);
    check(r1.status == PlanStatus::Stock && r1.capacity == kStockMeshBytes && !r1.expanded,
          "19,860 B added is exact fit -> zero expansion");

    // 3. 19,861 B added extends by 64 KiB to 17,891,328 B (0x1110000).
    in.mod_added_bytes = 19861;
    auto r2 = compute_plan(in);
    check(r2.status == PlanStatus::Expand && r2.capacity == 17891328u && r2.expanded,
          "19,861 B added extends to 17,891,328 B (0x1110000)");

    // 4. +65,536 B (+64 KiB) extends to 17,891,328 B (DESIGN.md section 1 exact number).
    in.mod_added_bytes = 65536;
    auto r3 = compute_plan(in);
    check(r3.status == PlanStatus::Expand && r3.capacity == 17891328u && r3.expanded,
          "+64 KiB added extends to 17,891,328 B");

    // 5. Maximum offset 0x7fff0000 trims headroom cleanly; +1 past it refuses; overflow refuses.
    in.mod_added_bytes = kMaxMeshBytes - kGameMeshBytes - kMeshReserveBytes;
    auto rmax = compute_plan(in);
    check(rmax.status == PlanStatus::Expand && rmax.capacity == kMaxMeshBytes && rmax.trimmed_headroom,
          "exact demand at 0x7fff0000 trims headroom and succeeds");

    in.mod_added_bytes = kMaxMeshBytes - kGameMeshBytes - kMeshReserveBytes + 1;
    auto rover = compute_plan(in);
    check(rover.status == PlanStatus::ExceedsMax && rover.capacity == kStockMeshBytes && !rover.expanded,
          "1 byte past 0x7fff0000 refuses");

    in.mod_added_bytes = UINT64_MAX - 10;
    auto rov = compute_plan(in);
    check(rov.status == PlanStatus::Overflow && rov.capacity == kStockMeshBytes, "u64 overflow refuses");

    // 6. Unknown archive, foreign size, unqualified build, device VRAM policy.
    PlanInput unk{};
    unk.game_bytes = kGameMeshBytes;
    unk.mod_added_bytes = 65536;
    unk.archive_known = false;
    check(compute_plan(unk).status == PlanStatus::UnknownArchive, "unknown archive refuses positive extended room");
    unk.mod_added_bytes = 0;
    check(compute_plan(unk).status == PlanStatus::Stock, "unknown archive with 0 mods keeps clean stock");

    PlanInput foreign{};
    foreign.game_bytes = kGameMeshBytes;
    foreign.mod_added_bytes = 65536;
    foreign.foreign = true;
    check(compute_plan(foreign).status == PlanStatus::Foreign, "foreign bytes refuse patching");

    PlanInput unqual{};
    unqual.game_bytes = kGameMeshBytes;
    unqual.mod_added_bytes = 65536;
    unqual.qualified = false;
    check(compute_plan(unqual).status == PlanStatus::Unqualified, "unqualified build refuses patching");

    check(device_max_bytes(0) == kMaxMeshBytes, "unknown VRAM falls back to kMaxMeshBytes");
    check(device_max_bytes(uint64_t{8} << 30) == kMaxMeshBytes, "8 GiB VRAM caps at kMaxMeshBytes");
    check(device_max_bytes(uint64_t{128} << 20) == (32u << 20), "128 MiB VRAM caps single mesh buffer at 32 MiB");
    check(device_max_bytes(uint64_t{32} << 20) == kStockMeshBytes, "tiny VRAM floors at stock 17 MiB");
}

void test_alignment_and_offsets() {
    check(offsets_fit(17891328u, 0, 140, 4), "quad at offset 0 fits");
    check(offsets_fit(kMaxMeshBytes, 0x7fff0000u - 28u * 10u, 28u * 10u, 8), "28-aligned mesh at max 0x7fff0000 fits");
    check(!offsets_fit(17891328u, 14, 140, 4), "non-28-aligned vertex offset rejected");
    check(!offsets_fit(17891328u, 17891300u, 140, 4), "transfer past buffer end rejected");
    check(!offsets_fit(kMaxMeshBytes + 65536u, 0, 140, 4), "capacity past signed int32 max rejected");
    check(!offsets_fit(17891328u, 0, 28, 2), "vertexCount*28 > size rejected");
}

void test_budget_duplicate_blobs_and_guid_replacement() {
    kvb::Budget b;
    // Duplicate blobs across TWO distinct mesh GUIDs must charge TWICE (2 records, 2 * 32,768 B).
    kvb::BudgetNeed dup;
    dup.mesh_entries.push_back({make_guid(1), 32768, false, 0, "pack"});
    dup.mesh_entries.push_back({make_guid(2), 32768, false, 0, "pack"});
    const auto c1 = b.check_add(dup);
    check(!c1.ok && c1.only_mesh_bytes_over && c1.new_meshes == 2 && c1.mesh_bytes_needed == 65536 &&
              c1.total_mesh_bytes == kGameMeshBytes + 65536,
          "nonmutating check charges duplicate blob on 2 distinct GUIDs twice");
    check(b.used_meshes() == 0 && b.used_mesh_bytes() == 0, "failed check_add did not mutate Budget");

    b.set_mesh_bytes_capacity(17891328u);
    const auto c2 = b.check_add(dup);
    check(c2.ok && b.commit_add(dup, &c2), "after raising capacity, both distinct GUIDs commit");
    check(b.used_meshes() == 2 && b.used_mesh_bytes() == 65536, "committed 2 records and 65,536 B");

    // Replacing GUID 1 in place (32,768 -> 16,384) charges 0 records and reduces used bytes by 16,384.
    kvb::BudgetNeed rep;
    rep.mesh_entries.push_back({make_guid(1), 16384, false, 0, "override-mod"});
    const auto c3 = b.check_add(rep);
    check(c3.ok && c3.new_meshes == 0 && c3.mesh_bytes_delta == -16384 && b.commit_add(rep, &c3),
          "replacing mod mesh GUID updates size in place with 0 new records");
    check(b.used_meshes() == 2 && b.used_mesh_bytes() == 49152, "net used mesh bytes dropped to 49,152");

    // Replacing a GAME mesh GUID (original 20,000 -> 50,000 -> 10,000) costs 0 records and net delta only.
    kvb::BudgetNeed game_over1;
    game_over1.mesh_entries.push_back({make_guid(99), 50000, true, 20000, "repl1"});
    const auto c4 = b.check_add(game_over1);
    check(c4.ok && c4.new_meshes == 0 && c4.mesh_bytes_delta == 30000 && b.commit_add(game_over1, &c4),
          "replacing game mesh GUID charges +30,000 B and 0 records");
    check(b.used_meshes() == 2 && b.total_mesh_bytes() == kGameMeshBytes + 49152 + 30000,
          "total mesh bytes accounts for replaced game mesh");

    kvb::BudgetNeed game_over2;
    game_over2.mesh_entries.push_back({make_guid(99), 10000, true, 20000, "repl2"});
    const auto c5 = b.check_add(game_over2);
    check(c5.ok && c5.new_meshes == 0 && c5.mesh_bytes_delta == -40000 && b.commit_add(game_over2, &c5),
          "second replacement of same game GUID charges -40,000 B and 0 records");
    check(b.used_meshes() == 2 && b.total_mesh_bytes() == kGameMeshBytes + 49152 - 10000,
          "shrinking override reduces total below previous total accurately");

    // 1,023 usable record guard (slot 0 reserved): 1,022 fits +1 -> 1,023; 1,023 refuses +1 -> 1,024 independently of bytes.
    kvb::GameCounts almost_full{};
    almost_full.meshes = 1022;
    kvb::Budget b1022(almost_full);
    kvb::BudgetNeed one;
    one.mesh_entries.push_back({make_guid(5), 140, false, 0, "m"});
    const auto c1022 = b1022.check_add(one);
    check(c1022.ok && b1022.commit_add(one, &c1022) && b1022.room_meshes() == 0,
          "1,022 + 1 = 1,023 usable mesh records fits cleanly");
    kvb::BudgetNeed over1024;
    over1024.mesh_entries.push_back({make_guid(6), 140, false, 0, "m2"});
    const auto c1024 = b1022.check_add(over1024);
    check(!c1024.ok && !c1024.only_mesh_bytes_over && c1024.why.find("meshes: needs 1, 0 left") != std::string::npos,
          "1,023 + 1 = 1,024 mesh records refuses independently of mesh bytes");

    kvb::GameCounts full_recs{};
    full_recs.meshes = 1023;
    kvb::Budget rec_b(full_recs);
    const auto cr = rec_b.check_add(one);
    check(!cr.ok && !cr.only_mesh_bytes_over && cr.why.find("meshes: needs 1, 0 left") != std::string::npos,
          "1,023-record guard refuses 1,024th mesh independently of mesh bytes");
}

void test_paired_patch_and_rollback() {
    constexpr uint32_t kTarget = 17891328u;  // 0x1110000
    for (uintptr_t site : {kGpuSite, kStoreSite, kStoreSite + 18}) {
        FakeCode f;
        PairHandles handles{};
        f.poke(site, 0x90909090u);
        check(pair_foreign(f) && apply_pair(f, kTarget, false, handles).status == PatchStatus::Differs &&
                  f.patches == 0, "changed mesh instruction or block count prevents both writes");
    }
    {
        FakeCode f;
        const auto orig = f.bytes;
        PairHandles h{};
        check(!pair_foreign(f), "stock bytes are not foreign");
        const auto r = apply_pair(f, kTarget, false, h);
        check(r.status == PatchStatus::Installed && f.u32(kGpuImm) == kTarget && f.u32(kStoreImm) == kTarget,
              "both paired immediates patched to 0x1110000");
        check(restore_pair(f, kTarget, h) && f.bytes == orig, "restore puts both bytes back exactly");
    }

    // Failure on second edit (all 3 failure modes) must cleanly undo Site 0.
    for (FailMode fm : {FailMode::Refuse, FailMode::WriteThenRefuse, FailMode::WriteThenThrow}) {
        FakeCode f;
        const auto orig = f.bytes;
        f.fail = fm;
        f.fail_at = 1;  // second edit (MeshStoreBytesSite)
        PairHandles h{};
        const auto r = apply_pair(f, kTarget, false, h);
        check(r.status == PatchStatus::WriteFailed && f.bytes == orig,
              "second edit failure rolls back first edit completely");
    }

    // Lying unpatch on rollback is repaired by fallback_restore.
    {
        FakeCode f;
        const auto orig = f.bytes;
        f.fail = FailMode::Refuse;
        f.fail_at = 1;
        f.lying_unpatch = true;
        PairHandles h{};
        const auto r = apply_pair(f, kTarget, false, h);
        check(r.status == PatchStatus::WriteFailed && f.bytes == orig && f.fallbacks > 0,
              "lying unpatch repaired via fallback_restore");
    }

    // Stuck rollback of Site 0 after Site 1 fails: preserves safe invariant gpu >= store!
    {
        FakeCode f;
        f.fail = FailMode::Refuse;
        f.fail_at = 1;
        f.stuck.push_back(kGpuImm);
        PairHandles h{};
        const auto r = apply_pair(f, kTarget, false, h);
        check(r.status == PatchStatus::RollbackFailed && f.u32(kGpuImm) == kTarget && f.u32(kStoreImm) == kStockMeshBytes,
              "rollback failure keeps safe invariant gpu_bytes >= store_bytes");
    }

    // Foreign size on either operand -> ZERO patches written.
    for (uintptr_t imm : {kGpuImm, kStoreImm}) {
        FakeCode f;
        f.poke(imm, 0x2000000u);
        const auto before = f.bytes;
        PairHandles h{};
        check(pair_foreign(f), "modified operand detected as foreign");
        const auto r = apply_pair(f, kTarget, false, h);
        check(r.status == PatchStatus::Foreign && f.patches == 0 && f.bytes == before,
              "foreign live operand causes zero writes");
    }

    // Late construction / wrong blocks / invalid target -> ZERO patches written.
    {
        FakeCode f;
        PairHandles h{};
        check(apply_pair(f, kTarget, true, h).status == PatchStatus::Late && f.patches == 0, "late patch refused");
        check(apply_pair(f, kStockMeshBytes, false, h).status == PatchStatus::InvalidTarget && f.patches == 0,
              "stock target rejected");
        check(apply_pair(f, kTarget + 1, false, h).status == PatchStatus::InvalidTarget && f.patches == 0,
              "unaligned target rejected");
        check(apply_pair(f, 0x80000000u, false, h).status == PatchStatus::InvalidTarget && f.patches == 0,
              "sign-extending target rejected");
        f.constants["vfx/mesh.blocks"] = 0x800;
        check(apply_pair(f, kTarget, false, h).status == PatchStatus::Differs && f.patches == 0,
              "unexpected blocks constant refuses patch");
    }
}

void test_retraction_and_late_admission() {
    std::vector<ModMeshGroup> groups{
        {"small_mod", {{{{1}}, 10000, false, 0}}},
        {"huge_mod", {{{{2}}, 40000, false, 0}, {{{3}}, 40000, false, 0}}},  // 2 distinct GUIDs, duplicate blobs = 80 KB
        {"tiny_tail", {{{{4}}, 5000, false, 0}}},
    };
    std::vector<ModRefusal> refusals;
    const auto dropped = plan_retraction(groups, kGameMeshBytes, kStockMeshBytes, kMeshReserveBytes, kGameMeshes,
                                         kStockUsableMeshRecords, &refusals);
    check(dropped.size() == 1 && dropped[0] == "huge_mod",
          "retraction drops only huge_mod while keeping small_mod and tiny_tail (15,000 <= 19,860)");
    check(refusals.size() == 1 && refusals[0].mod == "huge_mod" && refusals[0].needed_bytes == 80000 &&
              refusals[0].room_bytes == 9860 && refusals[0].missing_bytes == 70140 && !refusals[0].records_over,
          "retraction reports exact mod, needed bytes, room left, and missing bytes");

    // Retraction at the 1,022 / 1,023 / 1,024 record boundary: records_over is set and missing_bytes stays 0.
    std::vector<ModMeshGroup> rec_groups{
        {"fit_1023", {{{{10}}, 140, false, 0}}},
        {"over_1024", {{{{11}}, 140, false, 0}}},
    };
    std::vector<ModRefusal> rec_refusals;
    const auto rec_drop = plan_retraction(rec_groups, kGameMeshBytes, kStockMeshBytes, kMeshReserveBytes, 1022u,
                                          kStockUsableMeshRecords, &rec_refusals);
    check(rec_drop.size() == 1 && rec_drop[0] == "over_1024" && rec_refusals.size() == 1 &&
              rec_refusals[0].records_over && rec_refusals[0].needed_records == 1 && rec_refusals[0].room_records == 0 &&
              rec_refusals[0].missing_bytes == 0 && rec_refusals[0].needed_bytes == 0,
          "retraction fits 1,022+1=1,023 and refuses 1,024th as records_over (not missing bytes)");

    // Late admission cases.
    LateInput li{};
    li.game_bytes = kGameMeshBytes;
    li.committed_mod_bytes = 65536;
    li.committed_capacity = 17891328u;  // room left = 17,891,328 - (17,789,548 + 65,536 + 16,384) = 19,860
    li.candidate_added_bytes = 10000;
    auto d1 = admit_late(li);
    check(d1.status == LateStatus::FitsCommitted && d1.committed_room == 19860,
          "late definition within committed headroom fits active renderer");

    li.candidate_added_bytes = 30000;
    li.allow_next_start = true;
    li.next_start_growable = true;
    auto d2 = admit_late(li);
    check(d2.status == LateStatus::WaitForNextStart && d2.missing_bytes == 10140 && d2.next_start_capacity > 17891328u,
          "late definition past committed room waits for next start with explicit capacity");

    li.allow_next_start = false;
    auto d3 = admit_late(li);
    check(d3.status == LateStatus::Refused && d3.missing_bytes == 10140,
          "late REQUIRE_REGISTERED past committed room is refused with missing bytes");

    li.allow_next_start = true;
    li.next_start_growable = false;
    auto d4 = admit_late(li);
    check(d4.status == LateStatus::Refused, "late definition on non-growable build is refused");
}

}  // namespace

int main() {
    test_proof_of_fault_and_sizing();
    test_alignment_and_offsets();
    test_budget_duplicate_blobs_and_guid_replacement();
    test_paired_patch_and_rollback();
    test_retraction_and_late_admission();
    std::printf("test_mesh_room: %d passed, %d failed\n", passes, failures);
    return failures ? 1 : 0;
}
