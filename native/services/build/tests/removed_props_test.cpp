// SPDX-License-Identifier: MIT
// Exhaustive host tests for native/services/build/removed_props.h (ASan+UBSan, no Windows or game dependency).
// Covers: baked scene entity bit helpers, fixed-point conversion and exact matches, KRP1 v2 binary serialization and
// CRC-32 validation, damaged/truncated/oversized files, per-world cap and warning latch, 50k forest-clearing stress
// test, world switching and unknown-world discard on close, Build.Release box filtering, Undo/Redo forget+remember,
// and SceneChunkLoadStep verification/bit-setting logic (multi-word bitsets, idempotency, shifted index / wrong
// template / moved position / OOB rejection, cursor != 0, first-load deferral + OOM guard, two-phase fault atomicity).

#include "../removed_props.h"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <vector>

namespace rp = kb::removed_props;

namespace {

int g_passed = 0;

std::array<uint8_t, 16> make_guid(uint8_t tag, uint8_t sub = 0) {
    std::array<uint8_t, 16> g{};
    for (size_t i = 0; i < 16; ++i) g[i] = static_cast<uint8_t>((tag * 31u + sub * 7u + i) & 0xFFu);
    return g;
}

rp::Entry make_test_entry(uint32_t cell, uint32_t index, uint8_t guid_tag, double x, double y, double z) {
    const uint32_t ent = rp::make_scene_entity(cell, 2u, index);
    const auto g = make_guid(guid_tag);
    const double pos[3] = {x, y, z};
    rp::Entry e{};
    assert(rp::make_entry(ent, g.data(), pos, e));
    return e;
}

// Temp directory per test run under /tmp, removed at exit.
struct TempDir {
    std::filesystem::path path;
    explicit TempDir(const char* name) {
        path = std::filesystem::temp_directory_path() / (std::string("kiln-removed-props-test-") + name);
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
        std::filesystem::create_directories(path, ec);
        assert(!ec);
    }
    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

// Synthetic SceneChunk + SceneEntityChunkResource matching real 27410843 / 27410447 offsets.
struct FakeChunkAndAsset {
    static constexpr rp::ChunkLayout kLayout{
        0x30,  // cell
        0x38,  // destroyed_bits
        0x40,  // destroyed_bits_count
        0x50,  // destroyed_set
        0x54,  // destroyed_ver
        0x8c,  // cursor
        0x18,  // asset_entities
        0x1c,  // asset_entities_count
    };

    alignas(16) std::array<uint8_t, 0xb0> chunk{};
    std::vector<uint64_t> bits;
    std::vector<uint8_t> asset_blob;

    struct SpawnSpec {
        uint16_t tpl_idx;
        double x, y, z;
    };

    void build(uint32_t cell_id, const std::vector<std::array<uint8_t, 16>>& templates,
               const std::vector<SpawnSpec>& spawns, bool alloc_bits = true) {
        chunk.fill(0);
        // Header of SceneEntityChunkResource is 0x8c bytes; pack templates at 0x100, entities after templates.
        const size_t templates_off = 0x100;
        const size_t entities_off = templates_off + templates.size() * rp::kTemplateGuidSize;
        const size_t total = entities_off + spawns.size() * rp::kSpawnEntrySize;
        asset_blob.assign(total, 0u);

        // +0x00: templates BlobArray {i32 rel_off, u32 count}
        if (!templates.empty()) {
            const int32_t rel = static_cast<int32_t>(templates_off - 0);
            std::memcpy(asset_blob.data() + 0, &rel, 4);
        }
        const uint32_t tcount = static_cast<uint32_t>(templates.size());
        std::memcpy(asset_blob.data() + 4, &tcount, 4);

        // +0x18: entities BlobArray {i32 rel_off, u32 count}
        if (!spawns.empty()) {
            const int32_t rel = static_cast<int32_t>(entities_off - 0x18);
            std::memcpy(asset_blob.data() + 0x18, &rel, 4);
        }
        const uint32_t ecount = static_cast<uint32_t>(spawns.size());
        std::memcpy(asset_blob.data() + 0x1c, &ecount, 4);

        for (size_t i = 0; i < templates.size(); ++i)
            std::memcpy(asset_blob.data() + templates_off + i * rp::kTemplateGuidSize, templates[i].data(), 16);

        for (size_t i = 0; i < spawns.size(); ++i) {
            uint8_t* p = asset_blob.data() + entities_off + i * rp::kSpawnEntrySize;
            rp::put_u16(p + 0, spawns[i].tpl_idx);
            int32_t fx = 0, fy = 0, fz = 0;
            assert(rp::pos_to_fixed(spawns[i].x, fx));
            assert(rp::pos_to_fixed(spawns[i].y, fy));
            assert(rp::pos_to_fixed(spawns[i].z, fz));
            const uint32_t ux = static_cast<uint32_t>(fx);
            const uint32_t uy = static_cast<uint32_t>(fy);
            const uint32_t uz = static_cast<uint32_t>(fz);
            rp::put_u16(p + 2, static_cast<uint16_t>(ux & 0xFFFFu));
            rp::put_u16(p + 4, static_cast<uint16_t>(ux >> 16u));
            rp::put_u16(p + 6, static_cast<uint16_t>(uy & 0xFFFFu));
            rp::put_u16(p + 8, static_cast<uint16_t>(uy >> 16u));
            rp::put_u16(p + 10, static_cast<uint16_t>(uz & 0xFFFFu));
            rp::put_u16(p + 12, static_cast<uint16_t>(uz >> 16u));
        }

        std::memcpy(chunk.data() + kLayout.cell, &cell_id, 4);
        if (alloc_bits && !spawns.empty()) {
            const size_t words = (spawns.size() + 63u) / 64u;
            bits.assign(words, 0ull);
            const uintptr_t ptr = reinterpret_cast<uintptr_t>(bits.data());
            const uint64_t bcnt = spawns.size();
            std::memcpy(chunk.data() + kLayout.destroyed_bits, &ptr, 8);
            std::memcpy(chunk.data() + kLayout.destroyed_bits_count, &bcnt, 8);
        } else {
            bits.clear();
        }
    }

    bool bit(uint32_t idx) const { return (bits[idx >> 6u] & (uint64_t{1} << (idx & 63u))) != 0u; }
    void set_bit(uint32_t idx) { bits[idx >> 6u] |= (uint64_t{1} << (idx & 63u)); }

    uint32_t destroyed_set() const {
        uint32_t v = 0;
        std::memcpy(&v, chunk.data() + kLayout.destroyed_set, 4);
        return v;
    }
    uint32_t destroyed_ver() const {
        uint32_t v = 0;
        std::memcpy(&v, chunk.data() + kLayout.destroyed_ver, 4);
        return v;
    }
    void set_destroyed_meta(uint32_t set_count, uint32_t ver) {
        std::memcpy(chunk.data() + kLayout.destroyed_set, &set_count, 4);
        std::memcpy(chunk.data() + kLayout.destroyed_ver, &ver, 4);
    }
    void set_cursor(uint32_t cur) { std::memcpy(chunk.data() + kLayout.cursor, &cur, 4); }
};

void test_entity_bits_and_fixed_point() {
    assert(!rp::is_scene_entity(0u));
    assert(!rp::is_scene_entity(1u));
    assert(!rp::is_scene_entity(0x7FFFFFFFu));
    assert(rp::is_scene_entity(0x80000000u));

    for (uint32_t cell : {0u, 1u, 513u, 2047u}) {
        for (uint32_t gen : {0u, 1u, 2u, 3u}) {
            for (uint32_t idx : {0u, 1u, 63u, 64u, 12345u, 262143u}) {
                const uint32_t e = rp::make_scene_entity(cell, gen, idx);
                assert(rp::is_scene_entity(e));
                assert(rp::scene_cell(e) == cell);
                assert(rp::scene_index(e) == idx);
            }
        }
    }

    int32_t f = 0;
    assert(rp::pos_to_fixed(0.0, f) && f == 0);
    assert(rp::pos_to_fixed(1.5, f) && f == 98304);
    assert(rp::pos_to_fixed(-123.25, f) && f == -8077312);
    assert(std::abs(rp::fixed_to_m(f) - (-123.25)) < 1e-9);
    assert(!rp::pos_to_fixed(std::numeric_limits<double>::quiet_NaN(), f));
    assert(!rp::pos_to_fixed(std::numeric_limits<double>::infinity(), f));
    assert(!rp::pos_to_fixed(-std::numeric_limits<double>::infinity(), f));
    assert(!rp::pos_to_fixed(1e9, f));
    assert(!rp::pos_to_fixed(-1e9, f));

    // A nearby prop of the same type at a shifted index must not be hidden.
    const int32_t a[3] = {100000, -50000, 0};
    const int32_t b_ok[3] = {100000, -50000, 0};
    const int32_t b_bad[3] = {100000 + 1, -50000, 0};
    assert(rp::pos_matches(a, b_ok));
    assert(!rp::pos_matches(a, b_bad));
    const int32_t lo[3] = {INT32_MIN, INT32_MIN, INT32_MIN};
    const int32_t hi[3] = {INT32_MAX, INT32_MAX, INT32_MAX};
    assert(!rp::pos_matches(lo, hi));

    // Dynamic entity rejected by make_entry.
    const auto g = make_guid(1);
    const double p[3] = {10.0, 20.0, 30.0};
    rp::Entry e{};
    assert(!rp::make_entry(0x00123456u, g.data(), p, e));
    ++g_passed;
}

void test_serialization_and_damaged_files() {
    constexpr auto world = "11111111-2222-3333-4444-555555555555";
    // Empty round-trip.
    std::vector<uint8_t> raw;
    std::vector<rp::Entry> parsed;
    std::string err;
    assert(rp::serialize({}, world, raw));
    assert(raw.size() == rp::kHeaderSize + rp::kTrailerSize);
    assert(rp::deserialize(raw.data(), raw.size(), world, parsed, &err));
    assert(parsed.empty());

    // Multi-entry round-trip.
    const std::vector<rp::Entry> items = {
        make_test_entry(0, 0, 1, -10.5, 42.125, 100.0),
        make_test_entry(42, 65, 2, 1234.5678, 88.25, -456.75),
        make_test_entry(2047, 262143, 3, 20000.0, 500.0, 19999.5),
    };
    assert(rp::serialize(items, world, raw));
    assert(raw.size() == rp::kHeaderSize + items.size() * rp::kDiskEntrySize + rp::kTrailerSize);
    assert(rp::deserialize(raw.data(), raw.size(), world, parsed, &err));
    assert(parsed == items);

    // Every corruption mode must be cleanly rejected with a non-empty error and empty output.
    auto expect_bad = [&](std::vector<uint8_t> bad, const char* label) {
        std::vector<rp::Entry> out;
        std::string why;
        const bool ok = rp::deserialize(bad.empty() ? nullptr : bad.data(), bad.size(), world, out, &why);
        if (ok || !out.empty() || why.empty()) {
            std::fprintf(stderr, "FAIL damaged case %s: ok=%d out=%zu why='%s'\n", label, ok, out.size(), why.c_str());
            assert(false);
        }
    };

    assert(!rp::deserialize(raw.data(), raw.size(), "22222222-2222-3333-4444-555555555555", parsed, &err));
    assert(err == "wrong world" && parsed.empty());
    {
        std::vector<uint8_t> bad;
        assert(rp::serialize({items[0], items[0]}, world, bad));
        expect_bad(bad, "duplicate placement");
        assert(rp::serialize({items[1], items[0]}, world, bad));
        expect_bad(bad, "unsorted placements");
    }
    expect_bad({}, "empty");
    expect_bad(std::vector<uint8_t>(raw.begin(), raw.begin() + 20), "short header");
    {
        auto b = raw;
        b[0] = 'X';
        expect_bad(b, "bad magic");
    }
    {
        auto b = raw;
        rp::put_u32(b.data() + 4, rp::kFormatVersion + 1u);
        rp::put_u32(b.data() + b.size() - 4, rp::crc32(b.data(), b.size() - 4));
        expect_bad(b, "future version");
    }
    {
        auto b = raw;
        rp::put_u32(b.data() + 8, 1u);
        rp::put_u32(b.data() + b.size() - 4, rp::crc32(b.data(), b.size() - 4));
        expect_bad(b, "nonzero flags");
    }
    {
        auto b = raw;
        rp::put_u32(b.data() + 16, 32u);
        rp::put_u32(b.data() + b.size() - 4, rp::crc32(b.data(), b.size() - 4));
        expect_bad(b, "wrong entry size");
    }
    {
        auto b = raw;
        b.pop_back();
        expect_bad(b, "truncated trailer");
    }
    {
        auto b = raw;
        b.push_back(0x00);
        expect_bad(b, "trailing byte");
    }
    {
        auto b = raw;
        b[rp::kHeaderSize + 10] ^= 0x01;
        expect_bad(b, "bit flip in payload");
    }
    {
        auto b = raw;
        b.back() ^= 0x80;
        expect_bad(b, "bit flip in crc");
    }
    {
        // Valid CRC, but cell >= 2048.
        auto b = raw;
        rp::put_u16(b.data() + rp::kHeaderSize, 2048u);
        rp::put_u32(b.data() + b.size() - 4, rp::crc32(b.data(), b.size() - 4));
        expect_bad(b, "cell out of range");
    }
    {
        // Valid CRC, but placement index >= 262144.
        auto b = raw;
        rp::put_u32(b.data() + rp::kHeaderSize + 4, 262144u);
        rp::put_u32(b.data() + b.size() - 4, rp::crc32(b.data(), b.size() - 4));
        expect_bad(b, "index out of range");
    }
    {
        // Valid CRC, non-zero record pad.
        auto b = raw;
        rp::put_u16(b.data() + rp::kHeaderSize + 2, 1u);
        rp::put_u32(b.data() + b.size() - 4, rp::crc32(b.data(), b.size() - 4));
        expect_bad(b, "nonzero record pad");
    }
    {
        // Count exceeds custom max_entries.
        std::string why;
        assert(!rp::deserialize(raw.data(), raw.size(), world, parsed, &why, 2u));
        assert(parsed.empty() && !why.empty());
    }
    ++g_passed;
}

void test_store_limit_and_forest_scale() {
    // Small cap: verify update-in-place allowed, first warning once, reset after forget.
    rp::Store s(3);
    bool warn = false;
    assert(s.record(make_test_entry(1, 10, 1, 1, 2, 3), &warn) == rp::RecordResult::Added && !warn);
    assert(s.record(make_test_entry(1, 11, 2, 4, 5, 6), &warn) == rp::RecordResult::Added && !warn);
    assert(s.record(make_test_entry(2, 12, 3, 7, 8, 9), &warn) == rp::RecordResult::Added && !warn);
    assert(s.total_count() == 3);
    // Updating an existing entry at the cap succeeds without warning.
    assert(s.record(make_test_entry(1, 10, 9, 1, 2, 3), &warn) == rp::RecordResult::Updated && !warn);
    assert(s.total_count() == 3);
    // Exceeding cap triggers warning ONCE.
    assert(s.record(make_test_entry(2, 13, 4, 10, 11, 12), &warn) == rp::RecordResult::LimitReached && warn);
    assert(s.record(make_test_entry(2, 14, 5, 13, 14, 15), &warn) == rp::RecordResult::LimitReached && !warn);
    // Forgetting one drops below cap and re-arms the warning latch.
    assert(s.forget(1, 11));
    assert(!s.forget(1, 11));
    assert(s.total_count() == 2);
    assert(s.record(make_test_entry(2, 13, 4, 10, 11, 12), &warn) == rp::RecordResult::Added && !warn);
    assert(s.record(make_test_entry(2, 14, 5, 13, 14, 15), &warn) == rp::RecordResult::LimitReached && warn);

    // Forest-clearing stress test: 50,000 trees across 200 cells, flushed atomically and reloaded.
    TempDir tmp("forest50k");
    rp::Store forest;
    forest.set_dir(tmp.path);
    forest.bind_world("11111111-2222-3333-4444-555555555555");
    for (uint32_t i = 0; i < 50000u; ++i) {
        const uint32_t cell = i % 200u;
        const uint32_t idx = i / 200u;
        assert(forest.record(make_test_entry(cell, idx, static_cast<uint8_t>(i & 0xFFu),
                                             static_cast<double>(i) * 0.25 - 2000.0, 120.5,
                                             static_cast<double>(cell) * 16.0)) == rp::RecordResult::Added);
    }
    assert(forest.total_count() == 50000u);
    assert(forest.cell_count() == 200u);
    std::string err;
    assert(forest.flush(&err, false) && forest.dirty());
    assert(!std::filesystem::exists(forest.file()));
    assert(forest.flush(&err, false) && !forest.dirty());
    // A repeated identical removal is clean. A game save flushes even a just-edited list.
    forest.record(make_test_entry(0, 0, 0, -2000, 120.5, 0));
    assert(!forest.dirty());
    forest.record(make_test_entry(0, 0, 0, -1999, 120.5, 0));
    assert(forest.dirty() && forest.flush(&err) && !forest.dirty());
    // Ensure no temp file left behind.
    assert(!std::filesystem::exists(tmp.path / "11111111-2222-3333-4444-555555555555.removed-props.bin.kiln-tmp"));

    rp::Store reloaded;
    reloaded.set_dir(tmp.path);
    std::string w, info;
    reloaded.bind_world("11111111-2222-3333-4444-555555555555", &w, &info);
    assert(w.empty() && !info.empty());
    assert(reloaded.total_count() == 50000u);
    assert(reloaded.cell_count() == 200u);
    std::vector<rp::Entry> snap;
    reloaded.snapshot_cell(77, snap);
    assert(snap.size() == 250u);
    assert(snap[0].cell == 77 && snap[0].index == 0);
    assert(snap[249].cell == 77 && snap[249].index == 249);
    ++g_passed;
}

void test_world_lifecycle_and_damaged_disk_file() {
    TempDir tmp("worlds");
    rp::Store s;
    s.set_dir(tmp.path);

    // 1. Entry recorded before world GUID is known merges into World A once bound.
    const auto e_pending = make_test_entry(5, 10, 1, 100.0, 50.0, 200.0);
    assert(s.record(e_pending) == rp::RecordResult::Added);
    s.bind_world("aaaa0000-0000-0000-0000-000000000001");
    assert(s.total_count() == 1 && s.dirty());
    assert(s.flush());
    assert(!s.dirty());

    // 2. Switching directly from World A to World B flushes A and starts B clean.
    const auto e_a2 = make_test_entry(5, 11, 2, 102.0, 50.0, 200.0);
    assert(s.record(e_a2) == rp::RecordResult::Added);
    assert(s.dirty());
    s.bind_world("bbbb0000-0000-0000-0000-000000000002");
    assert(s.total_count() == 0 && !s.dirty());
    const auto e_b1 = make_test_entry(9, 20, 3, -50.0, 80.0, 300.0);
    assert(s.record(e_b1) == rp::RecordResult::Added);
    s.close();  // flushes World B and clears state

    // 3. Rebinding to A sees only A's 2 entries (not B's!).
    s.bind_world("aaaa0000-0000-0000-0000-000000000001");
    assert(s.total_count() == 2);
    std::vector<rp::Entry> snap;
    s.snapshot_cell(5, snap);
    assert(snap.size() == 2 && snap[0] == e_pending && snap[1] == e_a2);
    s.snapshot_cell(9, snap);
    assert(snap.empty());
    s.close();

    // 4. Entry recorded while world GUID is unknown and closed BEFORE GUID arrives MUST NOT leak into next world!
    assert(s.record(make_test_entry(7, 99, 7, 1.0, 2.0, 3.0)) == rp::RecordResult::Added);
    s.close();
    assert(s.total_count() == 0);
    s.bind_world("cccc0000-0000-0000-0000-000000000003");
    assert(s.total_count() == 0);
    s.close();

    // 5. Damaged file on disk: even an edit and a close must preserve the original.
    const auto bad_path = tmp.path / "dddd0000-0000-0000-0000-000000000004.removed-props.bin";
    {
        std::ofstream f(bad_path, std::ios::binary);
        f << "not a valid KRP1 file";
    }
    std::string warn, info;
    s.bind_world("dddd0000-0000-0000-0000-000000000004", &warn, &info);
    assert(!warn.empty());
    assert(s.total_count() == 0 && !s.dirty());
    s.record(e_pending);
    assert(!s.flush(&warn) && !warn.empty());
    s.close();
    assert(std::filesystem::file_size(bad_path) == 21u);

    // 6. A copy renamed to match another world must never suppress that world's identical map placements.
    const auto a_file = tmp.path / "aaaa0000-0000-0000-0000-000000000001.removed-props.bin";
    const auto c_file = tmp.path / "cccc0000-0000-0000-0000-000000000003.removed-props.bin";
    std::filesystem::copy_file(a_file, c_file);
    s.bind_world("cccc0000-0000-0000-0000-000000000003", &warn);
    assert(s.total_count() == 0 && warn.find("wrong world") != std::string::npos);
    s.close();

    // 7. Two writers, including an equal-sized edit, and a file deleted while the world is open.
    rp::Store other;
    other.set_dir(tmp.path);
    const auto world = "aaaa0000-0000-0000-0000-000000000001";
    s.bind_world(world);
    other.bind_world(world);
    s.record(make_test_entry(5, 10, 1, 101, 50, 200));
    {
        rp::WriterLock busy(a_file);
        assert(busy.held() && !s.flush(&warn) && s.dirty());
    }
    assert(s.flush());
    other.forget(5, 11);
    assert(!other.flush(&warn) && other.dirty());
    assert(!other.close());
    other.bind_world(world);
    assert(other.total_count() == 2);
    std::filesystem::remove(a_file);
    s.forget(5, 11);
    assert(!s.flush());
    s.close();
    assert(!std::filesystem::exists(a_file));
    ++g_passed;
}

void test_release_box_and_undo_redo() {
    TempDir tmp("release");
    rp::Store s;
    s.set_dir(tmp.path);
    s.bind_world("eeee0000-0000-0000-0000-000000000005");

    const auto inside = make_test_entry(10, 1, 1, 100.0, 50.0, 200.0);
    const auto on_edge = make_test_entry(10, 2, 2, 95.0, 45.0, 195.0);
    const auto outside_x = make_test_entry(10, 3, 3, 105.0, 50.0, 200.0);
    const auto outside_y = make_test_entry(11, 4, 4, 100.0, 55.0, 200.0);
    assert(s.record(inside) == rp::RecordResult::Added);
    assert(s.record(on_edge) == rp::RecordResult::Added);
    assert(s.record(outside_x) == rp::RecordResult::Added);
    assert(s.record(outside_y) == rp::RecordResult::Added);

    // Invalid / inverted box does nothing.
    const double inv_lo[3] = {105.0, 45.0, 195.0}, inv_hi[3] = {95.0, 55.0, 205.0};
    assert(s.release_box(inv_lo, inv_hi) == 0u);
    assert(s.total_count() == 4u);

    // Release [95, 45, 195] .. [105, 55, 205] removes `inside` and `on_edge`, keeps `outside_x` and `outside_y`.
    const double lo[3] = {95.0, 45.0, 195.0}, hi[3] = {105.0, 55.0, 205.0};
    assert(s.release_box(lo, hi) == 2u);
    assert(s.total_count() == 2u);
    std::vector<rp::Entry> snap;
    s.snapshot_cell(10, snap);
    assert(snap.size() == 1 && snap[0] == outside_x);
    s.snapshot_cell(11, snap);
    assert(snap.size() == 1 && snap[0] == outside_y);

    // Undo (forget) removes `outside_x`; Redo (record) puts it back; flush persists exact state.
    assert(s.forget(10, 3));
    assert(s.total_count() == 1u);
    s.snapshot_cell(10, snap);
    assert(snap.empty());
    assert(s.record(outside_x) == rp::RecordResult::Added);
    assert(s.total_count() == 2u);
    assert(s.flush());

    rp::Store s2;
    s2.set_dir(tmp.path);
    s2.bind_world("eeee0000-0000-0000-0000-000000000005");
    assert(s2.total_count() == 2u);
    assert(s2.release_box(lo, hi) == 0u);
    const auto moved = make_test_entry(10, 3, 3, 100.0, 50.0, 200.0);
    assert(s2.record(moved) == rp::RecordResult::Updated);
    assert(s2.release_box(lo, hi) == 1u);
    assert(s2.release_box(lo, hi) == 0u);

    rp::Store full;
    for (uint32_t i = 0; i < rp::kMaxRemovedProps; ++i)
        full.record(make_test_entry(1, i, 1, static_cast<double>(i) / 8, 50, 200));
    size_t examined = 0;
    assert(full.release_box(lo, hi, &examined) == 80u && examined == 80u);
    assert(full.release_box(lo, hi, &examined) == 0u && examined == 0u);
    ++g_passed;
}

void test_apply_to_chunk_happy_idempotent_and_shifted_index() {
    FakeChunkAndAsset fake;
    const auto g_oak = make_guid(10);
    const auto g_pine = make_guid(20);
    const auto g_bush = make_guid(30);

    // 140 spawns spanning 3 uint64 bitset words (bits 0..63, 64..127, 128..139).
    std::vector<FakeChunkAndAsset::SpawnSpec> spawns;
    for (uint32_t i = 0; i < 140; ++i) {
        const uint16_t tpl = static_cast<uint16_t>(i % 3u);
        spawns.push_back({tpl, -200.0 + i * 3.25, 45.5 + (i % 7) * 0.5, 500.0 - i * 1.5});
    }
    fake.build(42, {g_oak, g_pine, g_bush}, spawns, true);
    fake.set_destroyed_meta(1u, 5u);
    fake.set_bit(10);  // simulate one player-chopped tree already destroyed before reload

    auto read_mem = [](void* dst, uintptr_t src, size_t n) noexcept {
        std::memcpy(dst, reinterpret_cast<const void*>(src), n);
        return true;
    };
    auto write_mem = [](uintptr_t dst, const void* src, size_t n) noexcept {
        std::memcpy(reinterpret_cast<void*>(dst), src, n);
        return true;
    };

    const auto chunk_addr = reinterpret_cast<uintptr_t>(fake.chunk.data());
    const auto asset_addr = reinterpret_cast<uintptr_t>(fake.asset_blob.data());

    // Build test entries covering:
    //  - idx 0 (oak, exact match -> set)
    //  - idx 10 (pine, already set by player/previous load -> already_set)
    //  - idx 63 (oak, word 0 high bit, exact match -> set)
    //  - idx 64 (pine, word 1 low bit, exact match -> set)
    //  - idx 130 (pine, word 2 -> set)
    //  - idx 2 (bush, WRONG template GUID -> skipped!)
    //  - idx 5 (bush, SAME template GUID, moved just 0.10 m -> skipped!)
    //  - idx 3 (right placement, wrong cell -> skipped!)
    //  - idx 200 (OOB >= entities_count -> skipped!)
    std::vector<rp::Entry> entries = {
        make_test_entry(42, 0, 10, spawns[0].x, spawns[0].y, spawns[0].z),
        make_test_entry(42, 10, 20, spawns[10].x, spawns[10].y, spawns[10].z),
        make_test_entry(42, 63, 10, spawns[63].x, spawns[63].y, spawns[63].z),
        make_test_entry(42, 64, 20, spawns[64].x, spawns[64].y, spawns[64].z),
        make_test_entry(42, 130, 20, spawns[130].x, spawns[130].y, spawns[130].z),
        make_test_entry(42, 2, 10 /* wrong: asset has bush (30) */, spawns[2].x, spawns[2].y, spawns[2].z),
        make_test_entry(42, 5, 30, spawns[5].x + 0.10, spawns[5].y, spawns[5].z),
        make_test_entry(43, 3, 10, spawns[3].x, spawns[3].y, spawns[3].z),  // wrong cell
        make_test_entry(42, 200, 10, 0.0, 0.0, 0.0),
    };

    rp::ApplyStats st{};
    uint32_t ecount = 0;
    const auto status = rp::apply_to_chunk(chunk_addr, asset_addr, FakeChunkAndAsset::kLayout, entries.data(),
                                           entries.size(), read_mem, write_mem, st, &ecount);
    assert(status == rp::ApplyStatus::Ok);
    assert(ecount == 140u);
    assert(st.bits_set == 4u);
    assert(st.already_set == 1u);
    assert(st.mismatches_skipped == 4u);
    assert(fake.bit(0) && fake.bit(10) && fake.bit(63) && fake.bit(64) && fake.bit(130));
    // Untouched and mismatched plants MUST remain standing (bit == 0)!
    assert(!fake.bit(1) && !fake.bit(2) && !fake.bit(3) && !fake.bit(5) && !fake.bit(62) && !fake.bit(65) && !fake.bit(131));
    assert(fake.destroyed_set() == 1u + 4u);
    assert(fake.destroyed_ver() == 5u + 1u);

    // Re-running with the same entries is 100% idempotent (destroyed_set and destroyed_ver unchanged).
    rp::ApplyStats st2{};
    assert(rp::apply_to_chunk(chunk_addr, asset_addr, FakeChunkAndAsset::kLayout, entries.data(), entries.size(),
                              read_mem, write_mem, st2) == rp::ApplyStatus::Ok);
    assert(st2.bits_set == 0u);
    assert(st2.already_set == 5u);
    assert(st2.mismatches_skipped == st.mismatches_skipped);
    assert(fake.destroyed_set() == 5u);
    assert(fake.destroyed_ver() == 6u);

    // Failed writes to the second word or to metadata can be partial. Restore the previously touched words.
    const std::vector<rp::Entry> extra = {
        make_test_entry(42, 3, 10, spawns[3].x, spawns[3].y, spawns[3].z),
        make_test_entry(42, 65, 30, spawns[65].x, spawns[65].y, spawns[65].z),
    };
    // A damaged count must never be incremented past the end of the bitset.
    fake.set_destroyed_meta(ecount, 6u);
    assert(rp::apply_to_chunk(chunk_addr, asset_addr, FakeChunkAndAsset::kLayout, extra.data(), extra.size(),
                              read_mem, write_mem, st) == rp::ApplyStatus::Faulted);
    assert(!fake.bit(3) && !fake.bit(65) && fake.destroyed_set() == ecount && fake.destroyed_ver() == 6u);
    fake.set_destroyed_meta(5u, 6u);
    const auto original_bits = fake.bits;
    const auto original_chunk = fake.chunk;
    for (int failure : {1, 2, 3}) {
        int writes = 0;
        auto partial = [&](uintptr_t dst, const void* src, size_t n) {
            if (++writes != failure) return write_mem(dst, src, n);
            write_mem(dst, src, n / 2);
            return false;
        };
        assert(rp::apply_to_chunk(chunk_addr, asset_addr, FakeChunkAndAsset::kLayout, extra.data(), extra.size(),
                                  read_mem, partial, st) == rp::ApplyStatus::Faulted);
        assert(fake.bits == original_bits && fake.chunk == original_chunk && st.bits_set == 0);
    }
    auto layout = FakeChunkAndAsset::kLayout;
    layout.destroyed_set = 0x58;  // changed capture points at the base bitset
    assert(!layout.valid());

    // Non-zero cursor returns CursorNonZero and touches nothing.
    fake.set_cursor(1u);
    rp::ApplyStats st3{};
    assert(rp::apply_to_chunk(chunk_addr, asset_addr, FakeChunkAndAsset::kLayout, entries.data(), entries.size(),
                              read_mem, write_mem, st3) == rp::ApplyStatus::CursorNonZero);
    assert(st3.bits_set == 0u);
    ++g_passed;
}

void test_first_load_defer_and_fault_atomicity() {
    FakeChunkAndAsset fake;
    const auto g_oak = make_guid(10);
    fake.build(12, {g_oak}, {{0, 10.0, 20.0, 30.0}, {0, 40.0, 20.0, 30.0}}, /*alloc_bits=*/false);

    auto read_mem = [](void* dst, uintptr_t src, size_t n) noexcept {
        std::memcpy(dst, reinterpret_cast<const void*>(src), n);
        return true;
    };
    auto write_mem = [](uintptr_t dst, const void* src, size_t n) noexcept {
        std::memcpy(reinterpret_cast<void*>(dst), src, n);
        return true;
    };

    const auto chunk_addr = reinterpret_cast<uintptr_t>(fake.chunk.data());
    const auto asset_addr = reinterpret_cast<uintptr_t>(fake.asset_blob.data());
    const std::vector<rp::Entry> entries = {
        make_test_entry(12, 0, 10, 10.0, 20.0, 30.0),
        make_test_entry(12, 1, 10, 40.0, 20.0, 30.0),
    };

    // Unallocated destroyed_bits returns NeedsBitsetAlloc.
    rp::ApplyStats st{};
    uint32_t ecount = 0;
    assert(rp::apply_to_chunk(chunk_addr, asset_addr, FakeChunkAndAsset::kLayout, entries.data(), entries.size(),
                              read_mem, write_mem, st, &ecount) == rp::ApplyStatus::NeedsBitsetAlloc);
    assert(ecount == 2u);

    // A replacement nearby, a bad relative offset, overlapping arrays or impossible counts do not even defer.
    auto mismatch = entries.front();
    mismatch.pos_fixed[0]++;
    assert(rp::apply_to_chunk(chunk_addr, asset_addr, FakeChunkAndAsset::kLayout, &mismatch, 1, read_mem,
                              write_mem, st) == rp::ApplyStatus::Ok);
    for (const auto& [offset, bad] : std::array<std::pair<size_t, uint32_t>, 6>{{
             {0, UINT32_MAX}, {4, UINT32_MAX}, {0x18, 1}, {0x18, 0x100 - 0x18}, {0x18, INT32_MAX},
             {0x1c, rp::kMaxIndices + 1}}}) {
        auto* field = fake.asset_blob.data() + offset;
        const uint32_t saved = rp::get_u32(field);
        rp::put_u32(field, bad);
        const auto result = rp::apply_to_chunk(chunk_addr, asset_addr, FakeChunkAndAsset::kLayout,
                                                entries.data(), entries.size(), read_mem, write_mem, st);
        assert(result == rp::ApplyStatus::Ok || result == rp::ApplyStatus::NoEntities);
        rp::put_u32(field, saved);
    }

    // No retry is evicted even when all possible cells request a first step.
    rp::DeferTracker dt;
    for (uint32_t i = 0; i < rp::kMaxCells; ++i) assert(dt.try_defer(i));
    for (uint32_t i = 0; i <= rp::kMaxCells; ++i) assert(!dt.try_defer(i));
    dt.clear_cell(12);
    assert(dt.try_defer(12));
    dt.reset();
    assert(dt.size() == 0u);

    // Phase-1 fault atomicity: if reading entry #2 faults, entry #1's bit MUST NOT be written to SceneChunk!
    fake.build(12, {g_oak}, {{0, 10.0, 20.0, 30.0}, {0, 40.0, 20.0, 30.0}}, /*alloc_bits=*/true);
    fake.set_destroyed_meta(0u, 3u);
    int reads = 0;
    int writes = 0;
    auto faulting_read = [&](void* dst, uintptr_t src, size_t n) noexcept {
        ++reads;
        if (src == reinterpret_cast<uintptr_t>(fake.asset_blob.data() + 0x100 + 16 + rp::kSpawnEntrySize))
            return false;
        std::memcpy(dst, reinterpret_cast<const void*>(src), n);
        return true;
    };
    auto counting_write = [&](uintptr_t dst, const void* src, size_t n) noexcept {
        ++writes;
        std::memcpy(reinterpret_cast<void*>(dst), src, n);
        return true;
    };
    assert(rp::apply_to_chunk(reinterpret_cast<uintptr_t>(fake.chunk.data()),
                              reinterpret_cast<uintptr_t>(fake.asset_blob.data()), FakeChunkAndAsset::kLayout,
                              entries.data(), entries.size(), faulting_read, counting_write, st) ==
           rp::ApplyStatus::Faulted);
    assert(reads > 1);
    assert(writes == 0);
    assert(!fake.bit(0) && !fake.bit(1));
    assert(fake.destroyed_set() == 0u && fake.destroyed_ver() == 3u);

    // Out-of-range template index in asset spawn entry is skipped safely (no crash, no bit set).
    fake.build(12, {g_oak}, {{99 /* invalid tpl_idx */, 10.0, 20.0, 30.0}}, /*alloc_bits=*/true);
    const std::vector<rp::Entry> one = {make_test_entry(12, 0, 10, 10.0, 20.0, 30.0)};
    assert(rp::apply_to_chunk(reinterpret_cast<uintptr_t>(fake.chunk.data()),
                              reinterpret_cast<uintptr_t>(fake.asset_blob.data()), FakeChunkAndAsset::kLayout,
                              one.data(), one.size(), read_mem, write_mem, st) == rp::ApplyStatus::Ok);
    assert(st.bits_set == 0u && st.mismatches_skipped == 1u && !fake.bit(0));
    ++g_passed;
}

}  // namespace

int main() {
    test_entity_bits_and_fixed_point();
    test_serialization_and_damaged_files();
    test_store_limit_and_forest_scale();
    test_world_lifecycle_and_damaged_disk_file();
    test_release_box_and_undo_redo();
    test_apply_to_chunk_happy_idempotent_and_shifted_index();
    test_first_load_defer_and_fault_atomicity();
    std::printf("removed_props_test: %d groups passed\n", g_passed);
    return 0;
}
