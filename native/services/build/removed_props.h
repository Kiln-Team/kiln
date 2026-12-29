// SPDX-License-Identifier: MIT
// gate: binder worldState (kiln.build: mod-removed baked world props stay gone across 30-minute SceneChunk resets)
// Pure, host-testable core for Kiln's per-world removed-props store and SceneChunkLoadStep verification/bit-setting
// logic (docs/re/build.md §21). Free of Windows and game headers so Linux ASan+UBSan host tests compile it directly.
//
// Engine facts verified across all 11 pinned builds (26430253..27410843 / 26430625..27410447):
//   - Baked scene entity IDs have bit 31 set:
//       [31]    = 1 (baked placement)
//       [30:20] = 11-bit cell id (0..2047)
//       [19:18] = 2-bit chunk load generation (changes on reload; never stored)
//       [17:0]  = 18-bit placement index in keen::SceneEntityChunkResource.entities (0..262143)
//   - keen::SceneEntityChunkResource:
//       +0x00: BlobArray<TemplateReference> templates ({i32 rel_off, u32 count}; 16-byte GUIDs)
//       +0x18: BlobArray<SceneEntityChunkSpawnEntry> entities ({i32 rel_off, u32 count}; 20-byte entries)
//   - keen::SceneEntityChunkSpawnEntry (20 bytes, align 2):
//       +0x00: u16 templateIndex
//       +0x02/+0x04, +0x06/+0x08, +0x0a/+0x0c: signed i32 x/y/z in 1/65536 m (shifted << 16 into 32.32 fixed-point)
//   - SceneChunkLoadStep (build/SceneChunkLoadStep) checks destroyed_bits[cursor] before spawning each placement.
//     A changed index, template GUID or fixed-point position at that slot skips the entry. Two identical
//     placements at the same slot across map versions are indistinguishable.
#pragma once

#include <algorithm>
#include <array>
#include <bitset>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <set>
#include <tuple>
#include <string>
#include <string_view>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace kb::removed_props {

// ---- baked scene entity ID bit layout (S:0x6cc3be / S:0x672400) ----
// kiln-game-value: sigdb @build/SceneChunkLoadStep.fields (cell mask 0x7ff, 2-bit generation, 18-bit placement index, bit 31 baked tag)
inline constexpr uint32_t kSceneEntityBit = 0x80000000u;
inline constexpr uint32_t kCellShift = 20u;
// kiln-game-value: sigdb @build/SceneChunkLoadStep.fields (11-bit scene cell id 0..2047)
inline constexpr uint32_t kCellMask = 0x7FFu;
inline constexpr uint32_t kMaxCells = 2048u;
// kiln-game-value: sigdb @build/SceneChunkLoadStep.fields (18-bit placement index 0..262143)
inline constexpr uint32_t kIndexMask = 0x3FFFFu;
inline constexpr uint32_t kMaxIndices = 262144u;

// ---- SceneEntityChunkResource / SceneEntityChunkSpawnEntry geometry ----
// kiln-game-value: sigdb @build/SceneChunkLoadStep.fields (shl r9, 4 -> 16-byte GUID; lea rsi,[r8+r8*4] + [rdi+rsi*4] -> 20-byte SpawnEntry; templates BlobArray at +0x00/+0x04)
inline constexpr size_t kSpawnEntrySize = 20u;
// kiln-game-value: sigdb @build/SceneChunkLoadStep.fields (shl r9, 4 -> 16-byte TemplateReference GUID)
inline constexpr size_t kTemplateGuidSize = 16u;
// kiln-game-value: sigdb @build/SceneChunkLoadStep.fields (BlobArray<TemplateReference> count immediately follows rel_off at +0x00)
inline constexpr int64_t kAssetTemplatesOffset = 0;
// kiln-game-value: sigdb @build/SceneChunkLoadStep.fields (BlobArray<TemplateReference> count at +0x04, matching entities +0x18/+0x1c)
inline constexpr int64_t kAssetTemplatesCountOffset = 4;

// ---- Kiln file format and limits ("KRP1" v2) ----
// kiln-game-value: not a game value: Kiln's own versioned binary file format KRP1
inline constexpr uint8_t kMagic[4] = {'K', 'R', 'P', '1'};
inline constexpr uint32_t kFormatVersion = 2u;
// KRP1 header includes the canonical GUID text, covered by the same checksum as the records.
inline constexpr size_t kWorldSize = 36u;
inline constexpr size_t kHeaderSize = 24u + kWorldSize;
// kiln-game-value: not a game value: KRP1 fixed on-disk record size (u16 cell + u16 pad + u32 index + 16B guid + 3*i32 pos)
inline constexpr size_t kDiskEntrySize = 36u;
// kiln-game-value: not a game value: KRP1 trailing CRC-32 checksum size
inline constexpr size_t kTrailerSize = 4u;
// Room for large forest-clearing builds (~4.5 MiB on disk at cap) while keeping files and RAM strictly bounded.
inline constexpr uint32_t kMaxRemovedProps = 131072u;
// SceneChunkLoadStep shifts these positions into 32.32 exactly. KilnVec3 uses doubles.
inline constexpr double kFixedScale = 65536.0;

inline constexpr bool is_scene_entity(uint32_t entity) noexcept { return (entity & kSceneEntityBit) != 0u; }
inline constexpr uint32_t scene_cell(uint32_t entity) noexcept { return (entity >> kCellShift) & kCellMask; }
inline constexpr uint32_t scene_index(uint32_t entity) noexcept { return entity & kIndexMask; }
inline constexpr uint32_t make_scene_entity(uint32_t cell, uint32_t gen, uint32_t index) noexcept {
    return kSceneEntityBit | ((cell & kCellMask) << kCellShift) | ((gen & 3u) << 18u) | (index & kIndexMask);
}

inline bool pos_to_fixed(double metres, int32_t& out) noexcept {
    if (!std::isfinite(metres)) return false;
    const double scaled = metres * kFixedScale;
    constexpr double kMinI = static_cast<double>(std::numeric_limits<int32_t>::min());
    constexpr double kMaxI = static_cast<double>(std::numeric_limits<int32_t>::max());
    if (!std::isfinite(scaled) || scaled < kMinI || scaled > kMaxI) return false;
    const long long r = std::llround(scaled);
    if (r < std::numeric_limits<int32_t>::min() || r > std::numeric_limits<int32_t>::max()) return false;
    out = static_cast<int32_t>(r);
    return true;
}

inline double fixed_to_m(int32_t fixed) noexcept { return static_cast<double>(fixed) / kFixedScale; }

inline bool pos_matches(const int32_t a[3], const int32_t b[3]) noexcept {
    return a[0] == b[0] && a[1] == b[1] && a[2] == b[2];
}

struct Entry {
    uint32_t cell = 0;
    uint32_t index = 0;
    std::array<uint8_t, 16> template_guid{};
    int32_t pos_fixed[3]{0, 0, 0};

    bool valid() const noexcept { return cell < kMaxCells && index < kMaxIndices; }
    bool operator==(const Entry& o) const noexcept {
        return cell == o.cell && index == o.index && template_guid == o.template_guid &&
               pos_fixed[0] == o.pos_fixed[0] && pos_fixed[1] == o.pos_fixed[1] && pos_fixed[2] == o.pos_fixed[2];
    }
};

inline bool make_entry(uint32_t entity, const uint8_t guid[16], const double pos_m[3], Entry& out) noexcept {
    if (!is_scene_entity(entity) || !guid || !pos_m) return false;
    out.cell = scene_cell(entity);
    out.index = scene_index(entity);
    std::memcpy(out.template_guid.data(), guid, 16);
    for (int k = 0; k < 3; ++k)
        if (!pos_to_fixed(pos_m[k], out.pos_fixed[k])) return false;
    return out.valid();
}

// ---- IEEE 802.3 CRC-32 ----
inline constexpr std::array<uint32_t, 256> make_crc32_table() noexcept {
    std::array<uint32_t, 256> t{};
    for (uint32_t i = 0; i < 256; ++i) {
        uint32_t c = i;
        for (int b = 0; b < 8; ++b) c = (c & 1u) ? (0xEDB88320u ^ (c >> 1u)) : (c >> 1u);
        t[i] = c;
    }
    return t;
}

inline uint32_t crc32(const uint8_t* data, size_t len) noexcept {
    static constexpr auto kTable = make_crc32_table();
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) c = kTable[(c ^ data[i]) & 0xFFu] ^ (c >> 8u);
    return c ^ 0xFFFFFFFFu;
}

inline void put_u16(uint8_t* p, uint16_t v) noexcept {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8u) & 0xFFu);
}
inline void put_u32(uint8_t* p, uint32_t v) noexcept {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8u) & 0xFFu);
    p[2] = static_cast<uint8_t>((v >> 16u) & 0xFFu);
    p[3] = static_cast<uint8_t>((v >> 24u) & 0xFFu);
}
inline uint16_t get_u16(const uint8_t* p) noexcept {
    return static_cast<uint16_t>(static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8u));
}
inline uint32_t get_u32(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8u) | (static_cast<uint32_t>(p[2]) << 16u) |
           (static_cast<uint32_t>(p[3]) << 24u);
}
inline int32_t get_i32(const uint8_t* p) noexcept { return static_cast<int32_t>(get_u32(p)); }

inline bool serialize(const std::vector<Entry>& entries, std::string_view world, std::vector<uint8_t>& out) {
    if (world.size() != kWorldSize || entries.size() > kMaxRemovedProps) return false;
    const uint32_t count = static_cast<uint32_t>(entries.size());
    const size_t body = kHeaderSize + static_cast<size_t>(count) * kDiskEntrySize;
    out.assign(body + kTrailerSize, 0u);
    std::memcpy(out.data(), kMagic, 4);
    put_u32(out.data() + 4, kFormatVersion);
    put_u32(out.data() + 8, 0u);
    put_u32(out.data() + 12, count);
    put_u32(out.data() + 16, static_cast<uint32_t>(kDiskEntrySize));
    put_u32(out.data() + 20, 0u);
    std::memcpy(out.data() + 24, world.data(), kWorldSize);
    uint8_t* p = out.data() + kHeaderSize;
    for (const Entry& e : entries) {
        put_u16(p + 0, static_cast<uint16_t>(e.cell));
        put_u16(p + 2, 0u);
        put_u32(p + 4, e.index);
        std::memcpy(p + 8, e.template_guid.data(), 16);
        put_u32(p + 24, static_cast<uint32_t>(e.pos_fixed[0]));
        put_u32(p + 28, static_cast<uint32_t>(e.pos_fixed[1]));
        put_u32(p + 32, static_cast<uint32_t>(e.pos_fixed[2]));
        p += kDiskEntrySize;
    }
    put_u32(out.data() + body, crc32(out.data(), body));
    return true;
}

inline bool deserialize(const uint8_t* data, size_t size, std::string_view world, std::vector<Entry>& out,
                        std::string* err = nullptr,
                        uint32_t max_entries = kMaxRemovedProps) {
    out.clear();
    auto fail = [&](const char* msg) {
        out.clear();
        if (err) *err = msg;
        return false;
    };
    if (!data || size < kHeaderSize + kTrailerSize) return fail("file too small");
    if (std::memcmp(data, kMagic, 4) != 0) return fail("bad magic");
    const uint32_t version = get_u32(data + 4);
    if (version != kFormatVersion) return fail("unsupported format version");
    const uint32_t flags = get_u32(data + 8);
    const uint32_t count = get_u32(data + 12);
    const uint32_t entry_size = get_u32(data + 16);
    const uint32_t reserved = get_u32(data + 20);
    if (flags != 0u || reserved != 0u) return fail("unexpected header flags");
    if (entry_size != kDiskEntrySize) return fail("unexpected entry size");
    if (count > max_entries) return fail("entry count exceeds limit");
    const uint64_t expected =
        static_cast<uint64_t>(kHeaderSize) + static_cast<uint64_t>(count) * kDiskEntrySize + kTrailerSize;
    if (static_cast<uint64_t>(size) != expected) return fail("file size mismatch");
    const size_t body = size - kTrailerSize;
    if (crc32(data, body) != get_u32(data + body)) return fail("checksum mismatch");
    if (world.size() != kWorldSize || std::memcmp(data + 24, world.data(), kWorldSize) != 0)
        return fail("wrong world");
    out.reserve(count);
    const uint8_t* p = data + kHeaderSize;
    for (uint32_t i = 0; i < count; ++i, p += kDiskEntrySize) {
        Entry e{};
        e.cell = get_u16(p + 0);
        const uint16_t pad = get_u16(p + 2);
        e.index = get_u32(p + 4);
        if (pad != 0u || !e.valid()) return fail("invalid cell or placement index");
        std::memcpy(e.template_guid.data(), p + 8, 16);
        e.pos_fixed[0] = get_i32(p + 24);
        e.pos_fixed[1] = get_i32(p + 28);
        e.pos_fixed[2] = get_i32(p + 32);
        if (!out.empty() && std::tie(e.cell, e.index) <= std::tie(out.back().cell, out.back().index))
            return fail("duplicate or unsorted placement");
        out.push_back(e);
    }
    return true;
}

// ---- Per-world store (mirrors regions.cpp's bind/close/flush lifecycle) ----
enum class RecordResult { Added, Updated, Invalid, LimitReached };

// Serialize compare-and-replace across servers. This sibling is excluded from backups. Never wait for a writer.
class WriterLock {
public:
    explicit WriterLock(std::filesystem::path file) {
        file += ".kiln-editor-lock";
#ifdef _WIN32
        handle_ = CreateFileW(file.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
#else
        fd_ = ::open(file.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
        if (fd_ >= 0 && ::flock(fd_, LOCK_EX | LOCK_NB) != 0) {
            ::close(fd_);
            fd_ = -1;
        }
#endif
    }
    WriterLock(const WriterLock&) = delete;
    WriterLock& operator=(const WriterLock&) = delete;
#ifdef _WIN32
    ~WriterLock() { if (held()) CloseHandle(handle_); }
    bool held() const { return handle_ != INVALID_HANDLE_VALUE; }
private:
    HANDLE handle_ = INVALID_HANDLE_VALUE;
#else
    ~WriterLock() { if (held()) ::close(fd_); }
    bool held() const { return fd_ >= 0; }
private:
    int fd_ = -1;
#endif
};

class Store {
public:
    explicit Store(uint32_t max_entries = kMaxRemovedProps) noexcept : max_entries_(max_entries) {}

    void set_dir(std::filesystem::path dir) { dir_ = std::move(dir); }
    const std::filesystem::path& dir() const noexcept { return dir_; }
    const std::string& world() const noexcept { return world_; }
    const std::filesystem::path& file() const noexcept { return file_; }
    size_t total_count() const noexcept { return total_count_; }
    size_t cell_count() const noexcept { return by_cell_.size(); }
    bool dirty() const noexcept { return dirty_; }
    uint32_t max_entries() const noexcept { return max_entries_; }

    // Bind to `world_guid` ("" when unknown). Mirrors regions.cpp:
    //   - Same GUID -> no-op.
    //   - Empty GUID -> close() (flushes known world; discards unknown-world pending entries).
    //   - Unknown -> Known: loads the world's file and merges any entries recorded before GUID became known.
    //   - World A -> World B: flushes A, clears, loads B.
    void bind_world(const std::string& world_guid, std::string* warn_out = nullptr, std::string* info_out = nullptr) {
        if (warn_out) warn_out->clear();
        if (info_out) info_out->clear();
        if (world_guid == world_) return;
        if (world_guid.empty()) {
            close();
            return;
        }
        std::vector<Entry> pending;
        if (world_.empty()) {
            collect_sorted(pending);
        } else {
            (void)flush();
        }
        by_x_.clear();
        by_cell_.clear();
        total_count_ = 0;
        dirty_ = changed_ = false;
        limit_warned_ = false;
        world_ = world_guid;
        file_ = dir_.empty() ? std::filesystem::path{} : dir_ / (world_guid + ".removed-props.bin");

        size_t loaded = 0;
        std::error_code ec;
        writable_ = false;
        disk_size_ = 0;
        const bool exists = !file_.empty() && std::filesystem::exists(file_, ec);
        if (ec) {
            if (warn_out) *warn_out = "could not inspect " + path_utf8(file_);
        } else if (!exists) {
            writable_ = true;
        } else {
            std::ifstream f(file_, std::ios::binary | std::ios::ate);
            if (!f) {
                if (warn_out) *warn_out = "could not open " + path_utf8(file_);
            } else {
                const std::streamoff off = static_cast<std::streamoff>(f.tellg());
                const uint64_t max_bytes =
                    kHeaderSize + static_cast<uint64_t>(max_entries_) * kDiskEntrySize + kTrailerSize;
                if (off < 0 || static_cast<uint64_t>(off) > max_bytes) {
                    if (warn_out) *warn_out = "file size out of bounds: " + path_utf8(file_);
                } else {
                    std::vector<uint8_t> raw(static_cast<size_t>(off));
                    f.seekg(0, std::ios::beg);
                    if (!raw.empty() && !f.read(reinterpret_cast<char*>(raw.data()), static_cast<std::streamsize>(raw.size()))) {
                        if (warn_out) *warn_out = "could not read " + path_utf8(file_);
                    } else {
                        std::vector<Entry> parsed;
                        std::string why;
                        if (!deserialize(raw.data(), raw.size(), world_, parsed, &why, max_entries_)) {
                            if (warn_out) *warn_out = why + " (" + path_utf8(file_) + ")";
                        } else {
                            for (const Entry& e : parsed) record(e);
                            loaded = total_count_;
                            disk_size_ = raw.size();
                            disk_crc_ = get_u32(raw.data() + disk_size_ - kTrailerSize);
                            writable_ = true;
                        }
                    }
                }
            }
        }

        bool merged_any = false;
        for (const Entry& e : pending) {
            bool hit = false;
            const RecordResult r = record(e, &hit);
            if (r == RecordResult::Added || r == RecordResult::Updated) merged_any = true;
            if (hit && warn_out && warn_out->empty())
                *warn_out = "limit reached (" + std::to_string(max_entries_) + ") while merging pending entries";
        }
        dirty_ = changed_ = merged_any;
        if (info_out && loaded > 0) {
            *info_out = std::to_string(loaded) + " removed world prop(s) loaded for world " + world_guid + " (" +
                        path_utf8(file_) + ")";
        }
    }

    // End a world session (best-effort flush of a known world; discard unknown-world pending entries).
    bool close() {
        // Even if serialization fails (e.g. allocation failure), retire the old world unconditionally.
        bool saved = !dirty_;
        if (!world_.empty() && !file_.empty() && dirty_) {
            try { saved = flush(); } catch (...) {}
        }
        by_x_.clear();
        by_cell_.clear();
        total_count_ = 0;
        world_.clear();
        file_.clear();
        dirty_ = changed_ = false;
        limit_warned_ = false;
        return saved;
    }

    RecordResult record(const Entry& e, bool* first_limit_warning = nullptr) {
        if (first_limit_warning) *first_limit_warning = false;
        if (!e.valid()) return RecordResult::Invalid;
        auto cit = by_cell_.find(e.cell);
        if (cit != by_cell_.end()) {
            auto eit = cit->second.find(e.index);
            if (eit != cit->second.end()) {
                if (eit->second == e) return RecordResult::Updated;
                if (eit->second.pos_fixed[0] != e.pos_fixed[0]) {
                    by_x_.insert(key(e));
                    by_x_.erase(key(eit->second));
                }
                eit->second = e;
                dirty_ = changed_ = true;
                return RecordResult::Updated;
            }
        }
        if (total_count_ >= max_entries_) {
            if (!limit_warned_) {
                limit_warned_ = true;
                if (first_limit_warning) *first_limit_warning = true;
            }
            return RecordResult::LimitReached;
        }
        auto& cell = by_cell_[e.cell];
        const auto inserted = cell.emplace(e.index, e);
        try {
            by_x_.insert(key(e));
        } catch (...) {
            cell.erase(inserted.first);
            throw;
        }
        ++total_count_;
        dirty_ = changed_ = true;
        return RecordResult::Added;
    }

    bool forget(uint32_t cell, uint32_t index) {
        auto cit = by_cell_.find(cell);
        if (cit == by_cell_.end()) return false;
        auto eit = cit->second.find(index);
        if (eit == cit->second.end()) return false;
        by_x_.erase(key(eit->second));
        cit->second.erase(eit);
        if (cit->second.empty()) by_cell_.erase(cit);
        --total_count_;
        if (total_count_ < max_entries_) limit_warned_ = false;
        dirty_ = changed_ = true;
        return true;
    }

    size_t release_box(const double lo[3], const double hi[3], size_t* examined = nullptr) {
        if (examined) *examined = 0;
        if (!lo || !hi) return 0;
        for (int k = 0; k < 3; ++k)
            if (!std::isfinite(lo[k]) || !std::isfinite(hi[k]) || lo[k] >= hi[k]) return 0;
        // CellBox.End is outside. Seek to the first possible X even when the world is at the cap.
        size_t removed = 0;
        for (auto it = by_x_.lower_bound({lo[0], 0, 0}); it != by_x_.end() && std::get<0>(*it) < hi[0];) {
            if (examined) ++*examined;
            const auto [x, cell, index] = *it++;
            const auto& e = by_cell_.at(cell).at(index);
            const double y = fixed_to_m(e.pos_fixed[1]), z = fixed_to_m(e.pos_fixed[2]);
            if (y >= lo[1] && y < hi[1] && z >= lo[2] && z < hi[2] && forget(cell, index)) ++removed;
        }
        return removed;
    }

    void snapshot_cell(uint32_t cell, std::vector<Entry>& out) const {
        out.clear();
        auto cit = by_cell_.find(cell);
        if (cit == by_cell_.end()) return;
        out.reserve(cit->second.size());
        for (const auto& kv : cit->second) out.push_back(kv.second);
    }

    bool flush(std::string* err_out = nullptr, bool checkpoint = true) {
        if (!dirty_ || file_.empty()) return true;
        // Coalesce edits spanning many steps. Save and stop always checkpoint, even during a continuous edit.
        if (!checkpoint && changed_) {
            changed_ = false;
            return true;
        }
        auto fail = [&](const char* msg) {
            if (err_out) *err_out = std::string(msg) + path_utf8(file_);
            return false;
        };
        if (!writable_) return fail("preserving unreadable or incompatible file ");
        std::error_code ec;
        std::filesystem::create_directories(file_.parent_path(), ec);
        WriterLock lock(file_);
        if (!lock.held()) return fail("could not lock ");
        if (!unchanged()) return fail("file changed since load, refusing to overwrite ");
        std::vector<Entry> sorted;
        collect_sorted(sorted);
        std::vector<uint8_t> bytes;
        if (!serialize(sorted, world_, bytes)) return fail("invalid world or entry count for ");
        std::filesystem::path tmp = file_;
        tmp += ".kiln-tmp";  // skipped by kiln-manage backup/copy and save_backup.cpp
        {
            std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
            if (!f) {
                if (err_out) *err_out = "could not create temp file " + path_utf8(tmp);
                return false;
            }
            f.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
            f.close();
            if (!f) {
                if (err_out) *err_out = "could not write temp file " + path_utf8(tmp);
                std::filesystem::remove(tmp, ec);
                return false;
            }
        }
#ifdef _WIN32
        if (!MoveFileExW(tmp.c_str(), file_.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            if (err_out) *err_out = "atomic replace failed for " + path_utf8(file_);
            std::filesystem::remove(tmp, ec);
            return false;
        }
#else
        std::filesystem::rename(tmp, file_, ec);
        if (ec) {
            if (err_out) *err_out = "rename failed for " + path_utf8(file_) + ": " + ec.message();
            std::filesystem::remove(tmp, ec);
            return false;
        }
#endif
        disk_size_ = bytes.size();
        disk_crc_ = get_u32(bytes.data() + disk_size_ - kTrailerSize);
        dirty_ = changed_ = false;
        return true;
    }

private:
    // Another server may have finished writing between our load and our first lock. Each successful writer
    // replaces the whole file including its CRC. Deletion also counts as a change.
    bool unchanged() const {
        std::error_code ec;
        if (!disk_size_) return !std::filesystem::exists(file_, ec) && !ec;
        if (std::filesystem::file_size(file_, ec) != disk_size_ || ec) return false;
        std::ifstream f(file_, std::ios::binary);
        uint8_t trailer[kTrailerSize];
        f.seekg(-static_cast<std::streamoff>(kTrailerSize), std::ios::end);
        return f.read(reinterpret_cast<char*>(trailer), sizeof(trailer)) && get_u32(trailer) == disk_crc_;
    }

    static std::string path_utf8(const std::filesystem::path& p) {
        const auto u8 = p.u8string();
        return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
    }

    void collect_sorted(std::vector<Entry>& out) const {
        out.clear();
        out.reserve(total_count_);
        for (const auto& cell_kv : by_cell_)
            for (const auto& entry_kv : cell_kv.second) out.push_back(entry_kv.second);
    }

    uint32_t max_entries_ = kMaxRemovedProps;
    std::filesystem::path dir_;
    std::string world_;
    std::filesystem::path file_;
    bool writable_ = false;
    size_t disk_size_ = 0;
    uint32_t disk_crc_ = 0;
    using PositionKey = std::tuple<double, uint32_t, uint32_t>;
    static PositionKey key(const Entry& e) noexcept { return {fixed_to_m(e.pos_fixed[0]), e.cell, e.index}; }
    std::set<PositionKey> by_x_;
    std::map<uint32_t, std::map<uint32_t, Entry>> by_cell_;
    size_t total_count_ = 0;
    bool dirty_ = false;
    bool changed_ = false;
    bool limit_warned_ = false;
};

// ---- Hook logic: SceneChunkLoadStep verification & bitset application ----
struct ChunkLayout {
    int64_t cell = -1;
    int64_t destroyed_bits = -1;
    int64_t destroyed_bits_count = -1;
    int64_t destroyed_set = -1;
    int64_t destroyed_ver = -1;
    int64_t cursor = -1;
    int64_t asset_entities = -1;
    int64_t asset_entities_count = -1;

    bool valid() const noexcept {
        // kiln-game-value: sigdb @build/SceneChunkLoadStep.fields. Only the audited layout may receive writes.
        return cell == 0x30 && destroyed_bits == 0x38 && destroyed_bits_count == 0x40 &&
               destroyed_set == 0x50 && destroyed_ver == 0x54 && cursor == 0x8c &&
               asset_entities == 0x18 && asset_entities_count == 0x1c;
    }
};

enum class ApplyStatus { Ok, CursorNonZero, NoEntities, NeedsBitsetAlloc, Faulted };

struct ApplyStats {
    uint32_t bits_set = 0;
    uint32_t already_set = 0;
    uint32_t mismatches_skipped = 0;
};

// Decode one 20-byte keen::SceneEntityChunkSpawnEntry (S:0x671cbd..0x671d10 & S:0x671dfc):
//   +0x00: u16 templateIndex
//   +0x02/+0x04: x_lo / x_hi (u16 each -> signed i32 in 1/65536 m)
//   +0x06/+0x08: y_lo / y_hi
//   +0x0a/+0x0c: z_lo / z_hi
inline void decode_spawn_entry(const uint8_t raw[kSpawnEntrySize], uint16_t& tpl_idx, int32_t pos_fixed[3]) noexcept {
    tpl_idx = get_u16(raw + 0);
    pos_fixed[0] = static_cast<int32_t>(static_cast<uint32_t>(get_u16(raw + 2)) |
                                        (static_cast<uint32_t>(get_u16(raw + 4)) << 16u));
    pos_fixed[1] = static_cast<int32_t>(static_cast<uint32_t>(get_u16(raw + 6)) |
                                        (static_cast<uint32_t>(get_u16(raw + 8)) << 16u));
    pos_fixed[2] = static_cast<int32_t>(static_cast<uint32_t>(get_u16(raw + 10)) |
                                        (static_cast<uint32_t>(get_u16(raw + 12)) << 16u));
}

// Verify every candidate entry in `entries` against `sceneAsset` (index bounds, exact 16-byte template GUID, and
// exact fixed-point position) and set matching clear bits in `sceneChunk`'s destroyed bitset.
// Two-phase: all reads and verifications complete before any write touches `sceneChunk`, so a fault in `sceneAsset`
// leaves `sceneChunk` completely unmodified.
template <class ReadFn, class WriteFn>
ApplyStatus apply_to_chunk(uintptr_t chunk_addr, uintptr_t asset_addr, const ChunkLayout& layout,
                           const Entry* entries, size_t entry_count, ReadFn&& read_mem, WriteFn&& write_mem,
                           ApplyStats& stats, uint32_t* out_entities_count = nullptr) {
    stats = {};
    if (out_entities_count) *out_entities_count = 0;
    // kiln-game-value: sigdb @build/SceneChunkLoadStep.fields, sizes of SceneChunk and SceneEntityChunkResource.
    constexpr size_t chunk_size = 0xb0, header_size = 0x8c;
    if (!chunk_addr || !asset_addr || !layout.valid() || chunk_addr > UINTPTR_MAX - chunk_size ||
        asset_addr > UINTPTR_MAX - header_size) return ApplyStatus::Faulted;

    uint32_t cursor = 0;
    if (!read_mem(&cursor, chunk_addr + static_cast<uintptr_t>(layout.cursor), sizeof(cursor)))
        return ApplyStatus::Faulted;
    if (cursor != 0u) return ApplyStatus::CursorNonZero;

    uint32_t entities_count = 0;
    if (!read_mem(&entities_count, asset_addr + static_cast<uintptr_t>(layout.asset_entities_count),
                  sizeof(entities_count)))
        return ApplyStatus::Faulted;
    if (out_entities_count) *out_entities_count = entities_count;
    if (entities_count == 0u) return ApplyStatus::NoEntities;
    if (!entries || entry_count == 0u) return ApplyStatus::Ok;

    uint32_t cell = 0;
    if (!read_mem(&cell, chunk_addr + static_cast<uintptr_t>(layout.cell), sizeof(cell))) return ApplyStatus::Faulted;
    if (entities_count > kMaxIndices || entry_count > kMaxRemovedProps || cell >= kMaxCells)
        return ApplyStatus::NoEntities;
    uint64_t bits_count = 0;
    uintptr_t bits_ptr = 0;
    if (!read_mem(&bits_count, chunk_addr + static_cast<uintptr_t>(layout.destroyed_bits_count), sizeof(bits_count)) ||
        !read_mem(&bits_ptr, chunk_addr + static_cast<uintptr_t>(layout.destroyed_bits), sizeof(bits_ptr)))
        return ApplyStatus::Faulted;
    const bool allocating = bits_count != entities_count;
    const size_t words = (entities_count + 63u) / 64u;
    if (!allocating && (!bits_ptr || bits_ptr % alignof(uint64_t) || bits_ptr > UINTPTR_MAX - words * sizeof(uint64_t)))
        return ApplyStatus::Faulted;

    int32_t entities_rel = 0;
    int32_t templates_rel = 0;
    uint32_t templates_count = 0;
    if (!read_mem(&entities_rel, asset_addr + static_cast<uintptr_t>(layout.asset_entities), sizeof(entities_rel)) ||
        !read_mem(&templates_rel, asset_addr + static_cast<uintptr_t>(kAssetTemplatesOffset), sizeof(templates_rel)) ||
        !read_mem(&templates_count, asset_addr + static_cast<uintptr_t>(kAssetTemplatesCountOffset),
                  sizeof(templates_count)))
        return ApplyStatus::Faulted;

    // Both arrays belong to this root resource. Reject backward, overlapping and wrapping spans. The
    // loader passes no byte length, so the actual reads still go through the engine memory guard.
    const int64_t entities_off = layout.asset_entities + entities_rel;
    const int64_t templates_off = kAssetTemplatesOffset + templates_rel;
    const uint64_t entities_end = static_cast<uint64_t>(entities_off) + entities_count * kSpawnEntrySize;
    const uint64_t templates_end = static_cast<uint64_t>(templates_off) + templates_count * kTemplateGuidSize;
    if (entities_off < static_cast<int64_t>(header_size) || templates_off < static_cast<int64_t>(header_size) ||
        !templates_count || templates_count > UINT16_MAX + 1u || entities_end > INT32_MAX || templates_end > INT32_MAX ||
        (static_cast<uint64_t>(entities_off) < templates_end && static_cast<uint64_t>(templates_off) < entities_end) ||
        asset_addr > UINTPTR_MAX - std::max(entities_end, templates_end)) {
        stats.mismatches_skipped = static_cast<uint32_t>(entry_count);
        return ApplyStatus::Ok;
    }
    const uintptr_t entities_base = asset_addr + static_cast<uintptr_t>(entities_off);
    const uintptr_t templates_base = asset_addr + static_cast<uintptr_t>(templates_off);

    // Only touched words need a read or write. Stage the original values for rollback, including metadata.
    struct Word { uint64_t before = 0, mask = 0; };
    std::vector<Word> changes(allocating ? 0 : words);
    uint32_t newly_set = 0;
    for (size_t i = 0; i < entry_count; ++i) {
        const Entry& e = entries[i];
        if (!e.valid() || e.cell != cell || e.index >= entities_count) {
            ++stats.mismatches_skipped;
            continue;
        }
        uint8_t raw[kSpawnEntrySize]{};
        if (!read_mem(raw, entities_base + static_cast<uintptr_t>(e.index) * kSpawnEntrySize, sizeof(raw)))
            return ApplyStatus::Faulted;
        uint16_t tpl_idx = 0;
        int32_t asset_pos[3]{0, 0, 0};
        decode_spawn_entry(raw, tpl_idx, asset_pos);
        if (tpl_idx >= templates_count) {
            ++stats.mismatches_skipped;
            continue;
        }
        uint8_t asset_guid[kTemplateGuidSize]{};
        if (!read_mem(asset_guid, templates_base + static_cast<uintptr_t>(tpl_idx) * kTemplateGuidSize,
                      sizeof(asset_guid)))
            return ApplyStatus::Faulted;
        if (std::memcmp(asset_guid, e.template_guid.data(), kTemplateGuidSize) != 0 ||
            !pos_matches(asset_pos, e.pos_fixed)) {
            ++stats.mismatches_skipped;
            continue;
        }
        if (allocating) return ApplyStatus::NeedsBitsetAlloc;
        const size_t w = e.index >> 6u;
        Word& word = changes[w];
        if (!word.mask && !read_mem(&word.before, bits_ptr + w * sizeof(uint64_t), sizeof(uint64_t)))
            return ApplyStatus::Faulted;
        const uint64_t bit = uint64_t{1} << (e.index & 63u);
        if ((word.before | word.mask) & bit) {
            ++stats.already_set;
            continue;
        }
        word.mask |= bit;
        ++newly_set;
    }
    if (!newly_set) return ApplyStatus::Ok;

    struct Metadata { uint32_t count, version; };
    // kiln-game-value: sigdb @build/SceneChunkLoadStep.fields stores adjacent u32 destroyed_set and destroyed_ver.
    static_assert(sizeof(Metadata) == 8);
    const uintptr_t meta_addr = chunk_addr + static_cast<uintptr_t>(layout.destroyed_set);
    Metadata before{};
    if (!read_mem(&before, meta_addr, sizeof(before)) || before.count > entities_count - newly_set)
        return ApplyStatus::Faulted;
    const Metadata after{before.count + newly_set, before.version + 1u};
    auto restore = [&](size_t end) {
        while (end) {
            const Word& word = changes[--end];
            if (word.mask) write_mem(bits_ptr + end * sizeof(uint64_t), &word.before, sizeof(uint64_t));
        }
    };
    for (size_t w = 0; w < words; ++w) {
        if (!changes[w].mask) continue;
        const uint64_t updated = changes[w].before | changes[w].mask;
        if (!write_mem(bits_ptr + w * sizeof(uint64_t), &updated, sizeof(updated))) {
            restore(w + 1);
            return ApplyStatus::Faulted;
        }
    }
    if (!write_mem(meta_addr, &after, sizeof(after))) {
        write_mem(meta_addr, &before, sizeof(before));
        restore(words);
        return ApplyStatus::Faulted;
    }
    stats.bits_set = newly_set;
    return ApplyStatus::Ok;
}

// One bit per possible scene cell. A long load queue or changing asset count must never evict a pending retry.
class DeferTracker {
public:
    bool try_defer(uint32_t cell) noexcept {
        if (cell >= kMaxCells || pending_[cell]) return false;
        pending_[cell] = true;
        return true;
    }
    void clear_cell(uint32_t cell) noexcept { if (cell < kMaxCells) pending_[cell] = false; }
    void reset() noexcept { pending_.reset(); }
    size_t size() const noexcept { return pending_.count(); }

private:
    std::bitset<kMaxCells> pending_;
};

}  // namespace kb::removed_props
