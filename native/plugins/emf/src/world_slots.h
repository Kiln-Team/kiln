// SPDX-License-Identifier: MIT
// Per-slot world isolation for EMF mod data and persisted EMF world settings.
//
// EMF stores per-world data by slot number alone:
//   - <game>\emf\config\<mod>\<slot>.txt
//   - <game>\emf\config\<mod>\<slot>.players.txt
//   - <configDir>\emf\world_settings\<slot>.txt
//
// When a world is deleted (or a server's save is wiped) and a new world takes the same slot, those files
// would otherwise be read by the new world. This header keeps one small record file (emf\config\emf\worlds.txt:
// <slot>=<world GUID>) and, before any mod or the host reads the slot's files on LOADED:
//   1. Same GUID as recorded: no-op (no directory scan, no renames, no writes).
//   2. No GUID recorded yet (and not NEW_WORLD): adopt existing files as today and record the GUID.
//   3. Different GUID (or NEW_WORLD): flush pending writers, put aside the old world's exact slot files as
//      <slot>.<old GUID>.txt / <slot>.<old GUID>.players.txt, and restore any <slot>.<new GUID>.* files back to
//      <slot>.*. A journal (emf\config\emf\worlds.move) makes interrupted moves recoverable on the next load.
//   4. No GUID without NEW_WORLD, unreadable/corrupt record, failed flush, colliding destination, or failed
//      rename: warn once, roll back any partial renames, and leave everything untouched. Never deletes a player file.
//
// Portable C++20 (no game or EmfApi types) so host unit tests run directly under ASan/UBSan/TSan on Linux, and
// kept in one place so any future upstream EMF convention is easy to adopt.
#pragma once

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace kemf::world_slots {

inline constexpr char kNewWorldMarker[] = "new";
inline constexpr size_t kMaxRecordBytes = 64 * 1024;
inline constexpr size_t kMaxMoveBytes = 512 * 1024;

struct Paths {
    std::filesystem::path emf_config;      // <game>/emf/config (immediate mod subfolders)
    std::filesystem::path world_settings;  // <configDir>/emf/world_settings
    std::filesystem::path record;          // <game>/emf/config/emf/worlds.txt
    std::filesystem::path move_journal;    // <game>/emf/config/emf/worlds.move
};

struct Hooks {
    // Called only when files must be recovered or moved. Return true iff all waiting writers are on disk.
    std::function<bool(std::string& why)> flush_writers;
    std::function<bool(const std::filesystem::path& path, std::string_view text)> write_atomic;
    // Must refuse without overwriting if `to` already exists.
    std::function<bool(const std::filesystem::path& from, const std::filesystem::path& to)> rename_no_replace;
    std::function<bool(const std::filesystem::path& path)> remove_file;
    std::function<void(bool warn, const std::string& msg)> log;
};

struct LoadOutcome {
    bool awaiting_new_guid = false;  // true when NEW_WORLD had no GUID yet; remember at first WRITTEN
    bool recovered_journal = false;
    bool changed = false;            // record or files changed
    bool failed = false;             // refused / warned due to error or unclear state
    size_t stashed = 0;
    size_t restored = 0;
    std::string stash_tag;
};

inline bool is_zero_guid(const uint8_t guid[16]) {
    if (!guid) return true;
    for (int i = 0; i < 16; ++i)
        if (guid[i] != 0) return false;
    return true;
}

inline std::string format_slot(uint16_t slot) {
    char b[8];
    std::snprintf(b, sizeof b, "%04x", static_cast<unsigned>(slot));
    return b;
}

// Windows GUID byte order (matches kiln.saves guid_text and .NET Guid(byte[])).
inline std::string format_guid(const uint8_t g[16]) {
    char b[40];
    std::snprintf(b, sizeof b, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
                  g[3], g[2], g[1], g[0], g[5], g[4], g[7], g[6], g[8], g[9], g[10], g[11], g[12], g[13], g[14], g[15]);
    return b;
}

inline bool is_hex(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

inline std::string lower_ascii(std::string_view s) {
    std::string out(s);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return out;
}

inline std::string_view trim_ascii(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.remove_suffix(1);
    return s;
}

inline bool valid_guid(std::string_view s) {
    if (s.size() != 36) return false;
    bool nonzero = false;
    for (size_t i = 0; i < 36; ++i) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (s[i] != '-') return false;
        } else {
            if (!is_hex(s[i])) return false;
            if (s[i] != '0') nonzero = true;
        }
    }
    return nonzero;
}

inline bool valid_slot_key(std::string_view s, uint16_t* out) {
    if (s.size() != 4) return false;
    uint32_t v = 0;
    for (char c : s) {
        int d = -1;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
        if (d < 0) return false;
        v = (v << 4) | static_cast<uint32_t>(d);
    }
    if (v == 0 || v > 0xFFFFu) return false;
    if (out) *out = static_cast<uint16_t>(v);
    return true;
}

inline bool valid_record_value(std::string_view s) {
    return s == kNewWorldMarker || valid_guid(s);
}

inline bool valid_stash_tag(std::string_view s) {
    if (valid_guid(s)) return true;
    if (s == "unknown") return true;
    if (s.rfind("unknown-", 0) == 0 && s.size() > 8 && s.size() <= 16) {
        for (size_t i = 8; i < s.size(); ++i)
            if (s[i] < '0' || s[i] > '9') return false;
        return true;
    }
    return false;
}

inline std::string path_to_u8(const std::filesystem::path& p) {
    const std::u8string u = p.u8string();
    std::string out;
    out.reserve(u.size());
    for (char8_t c : u) out.push_back(static_cast<char>(c));
    return out;
}

inline std::filesystem::path path_from_u8(std::string_view s) {
    std::u8string u;
    u.reserve(s.size());
    for (char c : s) u.push_back(static_cast<char8_t>(c));
    return std::filesystem::path(u);
}

inline bool is_reparse_or_symlink(const std::filesystem::path& p) {
#ifdef _WIN32
    const DWORD attr = GetFileAttributesW(p.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
#else
    std::error_code ec;
    const auto st = std::filesystem::symlink_status(p, ec);
    return !ec && std::filesystem::is_symlink(st);
#endif
}

enum class PathKind { Missing, Regular, Directory, Unclear };

inline PathKind inspect_path(const std::filesystem::path& p) {
    if (p.empty()) return PathKind::Missing;
    if (is_reparse_or_symlink(p)) return PathKind::Unclear;
    std::error_code ec;
    const auto st = std::filesystem::symlink_status(p, ec);
    if (ec == std::errc::no_such_file_or_directory || st.type() == std::filesystem::file_type::not_found)
        return PathKind::Missing;
    if (ec) return PathKind::Unclear;
    if (std::filesystem::is_regular_file(st)) return PathKind::Regular;
    if (std::filesystem::is_directory(st)) return PathKind::Directory;
    return PathKind::Unclear;
}

inline bool default_write_atomic(const std::filesystem::path& path, std::string_view text) {
    if (path.empty() || is_reparse_or_symlink(path)) return false;
    const auto dir = path.parent_path();
    if (!dir.empty()) {
        if (is_reparse_or_symlink(dir)) return false;
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        if (ec) return false;
    }
    std::filesystem::path tmp = path;
    tmp += ".tmp";
    if (is_reparse_or_symlink(tmp)) return false;
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f.write(text.data(), static_cast<std::streamsize>(text.size()));
        f.flush();
        if (!f) return false;
    }
#ifdef _WIN32
    if (MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0) return true;
    DeleteFileW(tmp.c_str());
    return false;
#else
    std::error_code ec;
    std::filesystem::rename(tmp, path, ec);
    if (!ec) return true;
    std::filesystem::remove(tmp, ec);
    return false;
#endif
}

inline bool default_rename_no_replace(const std::filesystem::path& from, const std::filesystem::path& to) {
    if (from.empty() || to.empty() || is_reparse_or_symlink(from) || is_reparse_or_symlink(to)) return false;
#ifdef _WIN32
    if (GetFileAttributesW(to.c_str()) != INVALID_FILE_ATTRIBUTES) return false;
    return MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_WRITE_THROUGH) != 0;
#else
    std::error_code ec;
    if (std::filesystem::exists(std::filesystem::symlink_status(to, ec))) return false;
#if defined(__linux__) && defined(SYS_renameat2)
    constexpr unsigned int kNoReplace = 1u;  // RENAME_NOREPLACE
    return ::syscall(SYS_renameat2, AT_FDCWD, from.c_str(), AT_FDCWD, to.c_str(), kNoReplace) == 0;
#else
    std::filesystem::rename(from, to, ec);
    return !ec;
#endif
#endif
}

inline bool default_remove_file(const std::filesystem::path& path) {
    if (path.empty() || is_reparse_or_symlink(path)) return false;
    std::error_code ec;
    std::filesystem::remove(path, ec);
    return !ec;
}

inline bool read_bounded(const std::filesystem::path& path, size_t max_bytes, std::string& out, std::string& err) {
    out.clear();
    const PathKind kind = inspect_path(path);
    if (kind != PathKind::Regular) {
        err = kind == PathKind::Missing ? "file is missing" : "path is not a regular file";
        return false;
    }
    std::error_code ec;
    const auto sz = std::filesystem::file_size(path, ec);
    if (ec || sz > max_bytes) {
        err = ec ? "could not read file size" : "file is larger than expected";
        return false;
    }
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        err = "could not open file";
        return false;
    }
    out.resize(static_cast<size_t>(sz));
    if (sz > 0) {
        f.read(out.data(), static_cast<std::streamsize>(sz));
        if (!f || static_cast<size_t>(f.gcount()) != static_cast<size_t>(sz)) {
            out.clear();
            err = "could not read complete file";
            return false;
        }
    }
    if (out.size() >= 3 && out.compare(0, 3, "\xEF\xBB\xBF") == 0) out.erase(0, 3);
    return true;
}

enum class ReadRecordStatus { Missing, Ok, Invalid };

inline ReadRecordStatus read_record(const std::filesystem::path& path, std::map<uint16_t, std::string>& out, std::string& err) {
    out.clear();
    const PathKind kind = inspect_path(path);
    if (kind == PathKind::Missing) return ReadRecordStatus::Missing;
    if (kind != PathKind::Regular) {
        err = "worlds record is not a regular file";
        return ReadRecordStatus::Invalid;
    }
    std::string text;
    if (!read_bounded(path, kMaxRecordBytes, text, err)) return ReadRecordStatus::Invalid;
    size_t i = 0;
    size_t line_no = 0;
    while (i < text.size()) {
        ++line_no;
        size_t j = text.find('\n', i);
        if (j == std::string::npos) j = text.size();
        const std::string_view line = trim_ascii(std::string_view(text).substr(i, j - i));
        i = j + 1;
        if (line.empty() || line[0] == ';' || line[0] == '#') continue;
        const size_t eq = line.find('=');
        if (eq == std::string_view::npos) {
            err = "malformed line " + std::to_string(line_no) + " in worlds record";
            out.clear();
            return ReadRecordStatus::Invalid;
        }
        uint16_t slot = 0;
        const std::string_view key = trim_ascii(line.substr(0, eq));
        const std::string val = lower_ascii(trim_ascii(line.substr(eq + 1)));
        if (!valid_slot_key(key, &slot) || !valid_record_value(val)) {
            err = "invalid slot or world GUID at line " + std::to_string(line_no) + " in worlds record";
            out.clear();
            return ReadRecordStatus::Invalid;
        }
        const auto [it, inserted] = out.emplace(slot, val);
        if (!inserted && it->second != val) {
            err = "conflicting entries for slot " + format_slot(slot) + " in worlds record";
            out.clear();
            return ReadRecordStatus::Invalid;
        }
    }
    return ReadRecordStatus::Ok;
}

inline std::string serialize_record(const std::map<uint16_t, std::string>& records) {
    std::string text = "; Kiln EMF world data per slot (slot=world GUID)\n";
    for (const auto& [slot, id] : records) {
        text += format_slot(slot);
        text += '=';
        text += id;
        text += '\n';
    }
    return text;
}

struct MovePair {
    std::filesystem::path from;
    std::filesystem::path to;
};

struct MoveJournal {
    uint16_t slot = 0;
    std::string from_id;    // "" if previously unknown, "new", or GUID
    std::string stash_tag;  // GUID or "unknown[-N]" (empty only when stash is empty)
    std::string to_id;      // GUID or "new"
    std::vector<MovePair> stash;
    std::vector<MovePair> restore;
};

inline bool safe_journal_path(const std::string& u8) {
    return !u8.empty() && u8.find('\n') == std::string::npos && u8.find('\r') == std::string::npos &&
           u8.find('\0') == std::string::npos;
}

inline bool serialize_journal(const MoveJournal& j, std::string& out) {
    out.clear();
    if (!j.slot || !valid_record_value(j.to_id)) return false;
    if (!j.from_id.empty() && !valid_record_value(j.from_id)) return false;
    if (!j.stash.empty() && !valid_stash_tag(j.stash_tag)) return false;
    out += "kiln-emf-move 1\n";
    out += "slot " + format_slot(j.slot) + "\n";
    out += "from " + (j.from_id.empty() ? std::string("-") : j.from_id) + "\n";
    out += "tag " + (j.stash_tag.empty() ? std::string("-") : j.stash_tag) + "\n";
    out += "to " + j.to_id + "\n";
    for (const auto& p : j.stash) {
        const std::string a = path_to_u8(p.from), b = path_to_u8(p.to);
        if (!safe_journal_path(a) || !safe_journal_path(b)) return false;
        out += "stash_from " + a + "\n";
        out += "stash_to " + b + "\n";
    }
    for (const auto& p : j.restore) {
        const std::string a = path_to_u8(p.from), b = path_to_u8(p.to);
        if (!safe_journal_path(a) || !safe_journal_path(b)) return false;
        out += "restore_from " + a + "\n";
        out += "restore_to " + b + "\n";
    }
    out += "end\n";
    return true;
}

inline bool parse_journal(const std::filesystem::path& path, MoveJournal& out, std::string& err) {
    out = {};
    std::string text;
    if (!read_bounded(path, kMaxMoveBytes, text, err)) return false;
    size_t i = 0;
    bool saw_header = false, saw_slot = false, saw_from = false, saw_tag = false, saw_to = false, saw_end = false;
    bool expect_stash_to = false, expect_restore_to = false;
    std::filesystem::path pending_from;
    std::set<std::string> stash_froms, stash_tos, restore_froms, restore_tos;
    while (i < text.size()) {
        size_t j = text.find('\n', i);
        if (j == std::string::npos) j = text.size();
        std::string_view line = std::string_view(text).substr(i, j - i);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        i = j + 1;
        if (!saw_header) {
            if (line != "kiln-emf-move 1") {
                err = "unrecognized move journal header";
                return false;
            }
            saw_header = true;
            continue;
        }
        if (saw_end) {
            if (!line.empty()) {
                err = "trailing data after move journal end";
                return false;
            }
            continue;
        }
        if (line == "end") {
            if (expect_stash_to || expect_restore_to) {
                err = "truncated pair in move journal";
                return false;
            }
            saw_end = true;
            continue;
        }
        const size_t sp = line.find(' ');
        if (sp == std::string_view::npos) {
            err = "malformed line in move journal";
            return false;
        }
        const std::string_view key = line.substr(0, sp);
        const std::string_view val = line.substr(sp + 1);
        if (expect_stash_to) {
            if (key != "stash_to" || val.empty()) return err = "expected stash_to in move journal", false;
            const std::string from_u8 = path_to_u8(pending_from);
            const std::string to_u8(val);
            if (from_u8 == to_u8 || !stash_froms.insert(from_u8).second || !stash_tos.insert(to_u8).second)
                return err = "duplicate or degenerate stash pair in move journal", false;
            out.stash.push_back({std::move(pending_from), path_from_u8(val)});
            expect_stash_to = false;
        } else if (expect_restore_to) {
            if (key != "restore_to" || val.empty()) return err = "expected restore_to in move journal", false;
            const std::string from_u8 = path_to_u8(pending_from);
            const std::string to_u8(val);
            if (from_u8 == to_u8 || !restore_froms.insert(from_u8).second || !restore_tos.insert(to_u8).second)
                return err = "duplicate or degenerate restore pair in move journal", false;
            out.restore.push_back({std::move(pending_from), path_from_u8(val)});
            expect_restore_to = false;
        } else if (key == "slot") {
            if (saw_slot || !valid_slot_key(val, &out.slot)) return err = "invalid slot in move journal", false;
            saw_slot = true;
        } else if (key == "from") {
            if (saw_from) return err = "duplicate from in move journal", false;
            const std::string v = lower_ascii(val);
            if (v != "-" && !valid_record_value(v)) return err = "invalid from in move journal", false;
            out.from_id = v == "-" ? std::string() : v;
            saw_from = true;
        } else if (key == "tag") {
            if (saw_tag) return err = "duplicate tag in move journal", false;
            const std::string v = lower_ascii(val);
            if (v != "-" && !valid_stash_tag(v)) return err = "invalid tag in move journal", false;
            out.stash_tag = v == "-" ? std::string() : v;
            saw_tag = true;
        } else if (key == "to") {
            if (saw_to) return err = "duplicate to in move journal", false;
            const std::string v = lower_ascii(val);
            if (!valid_record_value(v)) return err = "invalid to in move journal", false;
            out.to_id = v;
            saw_to = true;
        } else if (key == "stash_from") {
            if (val.empty()) return err = "empty stash_from in move journal", false;
            pending_from = path_from_u8(val);
            expect_stash_to = true;
        } else if (key == "restore_from") {
            if (val.empty()) return err = "empty restore_from in move journal", false;
            pending_from = path_from_u8(val);
            expect_restore_to = true;
        } else {
            return err = "unknown key in move journal", false;
        }
    }
    if (!saw_header || !saw_slot || !saw_from || !saw_tag || !saw_to || !saw_end) {
        err = "incomplete move journal";
        return false;
    }
    if (!out.stash.empty() && out.stash_tag.empty()) {
        err = "missing stash tag in move journal";
        return false;
    }
    return true;
}

class Manager {
public:
    Manager(Paths paths, Hooks hooks = {}) : paths_(std::move(paths)), hooks_(std::move(hooks)) {}

    // Call on KILN_SAVE_EVENT_LOADED, before persisted_settings_after_load and before fire_saves(true, slot).
    LoadOutcome on_load(uint16_t slot, bool has_guid_flag, const uint8_t guid[16], bool new_world) {
        LoadOutcome out;
        if (!slot || paths_.record.empty()) return out;

        // 1. Recover any half-done move from a prior crash before touching anything else.
        const RecoverStatus rec_st = recover_if_needed(out);
        if (rec_st == RecoverStatus::Failed) {
            out.failed = true;
            return out;
        }
        if (rec_st == RecoverStatus::Recovered) out.recovered_journal = true;

        // 2. Read the current slot->GUID table.
        std::map<uint16_t, std::string> records;
        std::string err;
        const ReadRecordStatus r = read_record(paths_.record, records, err);
        if (r == ReadRecordStatus::Invalid) {
            warn("EMF world data for slot 0x" + format_slot(slot) + ": cannot read " + path_to_u8(paths_.record) +
                 " (" + err + "); leaving files as they are");
            out.failed = true;
            return out;
        }

        const bool has_guid = has_guid_flag && !is_zero_guid(guid);
        const std::string new_id = has_guid ? format_guid(guid) : std::string(kNewWorldMarker);
        const auto it = records.find(slot);
        const bool have_old = it != records.end();
        const std::string old_id = have_old ? it->second : std::string();

        // 3. No GUID and not NEW_WORLD: unclear case, change nothing, warn once.
        if (!has_guid && !new_world) {
            warn("EMF world data for slot 0x" + format_slot(slot) +
                 ": world load had no world GUID; leaving per-world files as they are");
            out.failed = true;
            return out;
        }

        // 4. Normal fast path: GUID matches the remembered world for this slot.
        if (has_guid && have_old && old_id == new_id) {
            return out;
        }

        // 5. First run after update on an existing world (not NEW_WORLD, no record yet):
        //    keep the existing files in place and remember this world's GUID.
        if (has_guid && !have_old && !new_world) {
            records[slot] = new_id;
            if (!write_atomic(paths_.record, serialize_record(records))) {
                warn("EMF world data for slot 0x" + format_slot(slot) + ": cannot write " + path_to_u8(paths_.record) +
                     "; leaving files as they are");
                out.failed = true;
                return out;
            }
            out.changed = true;
            return out;
        }

        // 5b. A prior NEW_WORLD load did not finish recording its GUID (e.g. crash before first WRITTEN),
        //     and now an existing world loads in that slot. If no stashed files exist for `new_id`, adopt
        //     the slot's files as belonging to that newly saved world rather than stashing them as unknown.
        if (has_guid && have_old && old_id == kNewWorldMarker && !new_world) {
            bool has_restore = false;
            if (!has_stashed_files_for(slot, new_id, has_restore, err)) {
                warn("EMF world data for slot 0x" + format_slot(slot) + ": " + err + "; leaving files as they are");
                out.failed = true;
                return out;
            }
            if (!has_restore) {
                records[slot] = new_id;
                if (!write_atomic(paths_.record, serialize_record(records))) {
                    warn("EMF world data for slot 0x" + format_slot(slot) + ": cannot write " + path_to_u8(paths_.record) +
                         "; leaving files as they are");
                    out.failed = true;
                    return out;
                }
                out.changed = true;
                return out;
            }
        }

        // 6. World switch or brand-new world in this slot: flush writers BEFORE inspecting or renaming files.
        if (hooks_.flush_writers) {
            std::string why;
            if (!hooks_.flush_writers(why)) {
                warn("EMF world data for slot 0x" + format_slot(slot) + ": waiting writes did not finish (" +
                     (why.empty() ? "timed out or failed" : why) + "); leaving files as they are");
                out.failed = true;
                return out;
            }
        }

        // 7. Build and validate the exact rename plan (O(#mod dirs), no deep scans, no unknown files).
        MoveJournal plan;
        plan.slot = slot;
        plan.from_id = old_id;
        plan.to_id = new_id;
        if (!build_plan(slot, old_id, new_id, plan, err)) {
            warn("EMF world data for slot 0x" + format_slot(slot) + ": " + err + "; leaving files as they are");
            out.failed = true;
            return out;
        }

        // 8. Execute the journaled move (or just update worlds.txt if no files exist to move).
        if (!execute_plan(plan, records, err)) {
            warn("EMF world data for slot 0x" + format_slot(slot) + ": " + err);
            out.failed = true;
            return out;
        }

        out.changed = true;
        out.stashed = plan.stash.size();
        out.restored = plan.restore.size();
        out.stash_tag = plan.stash_tag;
        out.awaiting_new_guid = !has_guid && new_world;

        if (out.stashed > 0 || out.restored > 0) {
            std::string msg = "EMF world data for slot 0x" + format_slot(slot) + ": ";
            if (out.stashed > 0) {
                msg += "put aside " + std::to_string(out.stashed) + " file(s) as " + format_slot(slot) + "." +
                       out.stash_tag + ".*";
            }
            if (out.restored > 0) {
                if (out.stashed > 0) msg += " and ";
                msg += "restored " + std::to_string(out.restored) + " file(s) for " + new_id;
            }
            info(msg);
        }
        return out;
    }

    // Call on the first KILN_SAVE_EVENT_WRITTEN with HAS_GUID after a NEW_WORLD load that had no GUID yet.
    bool on_written_new_world(uint16_t slot, const uint8_t guid[16]) {
        if (!slot || is_zero_guid(guid) || paths_.record.empty()) return false;
        if (inspect_path(paths_.move_journal) != PathKind::Missing) return false;
        std::map<uint16_t, std::string> records;
        std::string err;
        const ReadRecordStatus r = read_record(paths_.record, records, err);
        if (r != ReadRecordStatus::Ok) {
            if (r == ReadRecordStatus::Invalid) {
                warn("EMF world data for slot 0x" + format_slot(slot) + ": cannot read " + path_to_u8(paths_.record) +
                     " to record new world GUID (" + err + ")");
            }
            return false;
        }
        const auto it = records.find(slot);
        if (it == records.end() || it->second != kNewWorldMarker) return false;
        const std::string id = format_guid(guid);
        it->second = id;
        if (!write_atomic(paths_.record, serialize_record(records))) {
            warn("EMF world data for slot 0x" + format_slot(slot) + ": cannot write " + path_to_u8(paths_.record) +
                 " to record new world GUID " + id);
            return false;
        }
        info("EMF world data for slot 0x" + format_slot(slot) + ": remembered new world " + id);
        return true;
    }

private:
    enum class RecoverStatus { None, Recovered, Failed };

    bool write_atomic(const std::filesystem::path& p, std::string_view text) const {
        return hooks_.write_atomic ? hooks_.write_atomic(p, text) : default_write_atomic(p, text);
    }
    bool rename_no_replace(const std::filesystem::path& a, const std::filesystem::path& b) const {
        return hooks_.rename_no_replace ? hooks_.rename_no_replace(a, b) : default_rename_no_replace(a, b);
    }
    bool remove_file(const std::filesystem::path& p) const {
        return hooks_.remove_file ? hooks_.remove_file(p) : default_remove_file(p);
    }
    void info(const std::string& msg) const {
        if (hooks_.log) hooks_.log(false, msg);
    }
    void warn(const std::string& msg) const {
        if (hooks_.log) hooks_.log(true, msg);
    }

    RecoverStatus recover_if_needed(LoadOutcome& out) {
        if (paths_.move_journal.empty()) return RecoverStatus::None;
        const PathKind jkind = inspect_path(paths_.move_journal);
        if (jkind == PathKind::Missing) return RecoverStatus::None;
        if (jkind != PathKind::Regular) {
            warn("EMF world data: move journal " + path_to_u8(paths_.move_journal) +
                 " is not a regular file; leaving files as they are");
            return RecoverStatus::Failed;
        }
        MoveJournal j;
        std::string err;
        if (!parse_journal(paths_.move_journal, j, err)) {
            warn("EMF world data: unreadable move journal " + path_to_u8(paths_.move_journal) + " (" + err +
                 "); leaving files as they are");
            return RecoverStatus::Failed;
        }
        if (hooks_.flush_writers) {
            std::string why;
            if (!hooks_.flush_writers(why)) {
                warn("EMF world data: cannot recover interrupted move for slot 0x" + format_slot(j.slot) +
                     ": waiting writes did not finish (" + (why.empty() ? "timed out or failed" : why) + ")");
                return RecoverStatus::Failed;
            }
        }
        std::map<uint16_t, std::string> records;
        const ReadRecordStatus r = read_record(paths_.record, records, err);
        if (r == ReadRecordStatus::Invalid) {
            warn("EMF world data: cannot recover interrupted move for slot 0x" + format_slot(j.slot) +
                 ": cannot read worlds record (" + err + ")");
            return RecoverStatus::Failed;
        }
        const auto rec_it = records.find(j.slot);
        const bool already_committed = rec_it != records.end() && rec_it->second == j.to_id;

        std::map<std::string, PathKind> stash_from_kind, stash_to_kind;
        for (const auto& sp : j.stash) {
            const PathKind fk = inspect_path(sp.from);
            const PathKind tk = inspect_path(sp.to);
            if (fk == PathKind::Unclear || fk == PathKind::Directory || tk == PathKind::Unclear || tk == PathKind::Directory) {
                warn("EMF world data: cannot recover interrupted move for slot 0x" + format_slot(j.slot) +
                     ": unexpected file state for " + path_to_u8(sp.from));
                return RecoverStatus::Failed;
            }
            stash_from_kind[path_to_u8(sp.from)] = fk;
            stash_to_kind[path_to_u8(sp.from)] = tk;
        }

        std::map<std::string, PathKind> restore_from_kind, restore_to_kind;
        for (const auto& rp : j.restore) {
            const PathKind fk = inspect_path(rp.from);
            const PathKind tk = inspect_path(rp.to);
            if (fk == PathKind::Unclear || fk == PathKind::Directory || tk == PathKind::Unclear || tk == PathKind::Directory) {
                warn("EMF world data: cannot recover interrupted move for slot 0x" + format_slot(j.slot) +
                     ": unexpected file state for " + path_to_u8(rp.from));
                return RecoverStatus::Failed;
            }
            restore_from_kind[path_to_u8(rp.to)] = fk;
            restore_to_kind[path_to_u8(rp.to)] = tk;
        }

        // Validate every planned stash and restore state before performing any rename.
        for (const auto& sp : j.stash) {
            const std::string key = path_to_u8(sp.from);
            const PathKind fk = stash_from_kind[key];
            const PathKind tk = stash_to_kind[key];
            if (tk == PathKind::Regular) {
                if (fk == PathKind::Regular) {
                    const auto rit = restore_from_kind.find(key);
                    const bool restored_here = rit != restore_from_kind.end() && rit->second == PathKind::Missing;
                    if (!already_committed && !restored_here) {
                        warn("EMF world data: cannot recover interrupted move for slot 0x" + format_slot(j.slot) +
                             ": both " + path_to_u8(sp.from) + " and " + path_to_u8(sp.to) + " exist");
                        return RecoverStatus::Failed;
                    }
                }
            } else if (fk != PathKind::Regular) {
                warn("EMF world data: cannot recover interrupted move for slot 0x" + format_slot(j.slot) +
                     ": missing source " + path_to_u8(sp.from));
                return RecoverStatus::Failed;
            }
        }
        for (const auto& rp : j.restore) {
            const std::string key = path_to_u8(rp.to);
            const PathKind fk = restore_from_kind[key];
            const PathKind tk = restore_to_kind[key];
            const auto sit = stash_to_kind.find(key);
            const bool pending_stash = sit != stash_to_kind.end() && sit->second == PathKind::Missing;
            if (fk == PathKind::Missing && tk == PathKind::Regular) {
                if (pending_stash) {
                    warn("EMF world data: cannot recover interrupted move for slot 0x" + format_slot(j.slot) +
                         ": unclear restore state for " + path_to_u8(rp.from));
                    return RecoverStatus::Failed;
                }
            } else if (fk == PathKind::Regular && tk == PathKind::Missing) {
                if (pending_stash) {
                    warn("EMF world data: cannot recover interrupted move for slot 0x" + format_slot(j.slot) +
                         ": unclear restore state for " + path_to_u8(rp.from));
                    return RecoverStatus::Failed;
                }
            } else if (fk == PathKind::Regular && tk == PathKind::Regular && pending_stash) {
                // Phase 1 will move rp.to out of the way first, then Phase 2 will restore rp.from -> rp.to.
            } else {
                warn("EMF world data: cannot recover interrupted move for slot 0x" + format_slot(j.slot) +
                     ": unclear restore state for " + path_to_u8(rp.from));
                return RecoverStatus::Failed;
            }
        }

        // Phase 1: finish any remaining stash renames.
        for (const auto& sp : j.stash) {
            if (stash_to_kind[path_to_u8(sp.from)] == PathKind::Regular) continue;
            if (!rename_no_replace(sp.from, sp.to)) {
                warn("EMF world data: cannot recover interrupted move for slot 0x" + format_slot(j.slot) +
                     ": rename failed for " + path_to_u8(sp.from) + " -> " + path_to_u8(sp.to));
                return RecoverStatus::Failed;
            }
        }

        // Phase 2: finish any remaining restore renames.
        for (const auto& rp : j.restore) {
            if (restore_from_kind[path_to_u8(rp.to)] == PathKind::Missing) continue;
            if (!rename_no_replace(rp.from, rp.to)) {
                warn("EMF world data: cannot recover interrupted move for slot 0x" + format_slot(j.slot) +
                     ": restore rename failed for " + path_to_u8(rp.from) + " -> " + path_to_u8(rp.to));
                return RecoverStatus::Failed;
            }
        }

        // Phase 3: commit worlds.txt if not already committed.
        if (!already_committed) {
            records[j.slot] = j.to_id;
            if (!write_atomic(paths_.record, serialize_record(records))) {
                warn("EMF world data: cannot recover interrupted move for slot 0x" + format_slot(j.slot) +
                     ": could not update " + path_to_u8(paths_.record));
                return RecoverStatus::Failed;
            }
        }

        // Phase 4: remove the completed journal.
        if (!remove_file(paths_.move_journal)) {
            warn("EMF world data: finished interrupted move for slot 0x" + format_slot(j.slot) +
                 ", but could not remove " + path_to_u8(paths_.move_journal));
            return RecoverStatus::Failed;
        }
        out.changed = true;
        info("EMF world data for slot 0x" + format_slot(j.slot) + ": finished interrupted move (" +
             std::to_string(j.stash.size()) + " put aside, " + std::to_string(j.restore.size()) + " restored)");
        return RecoverStatus::Recovered;
    }

    bool collect_dirs(std::vector<std::filesystem::path>& mod_dirs, std::filesystem::path& ws_dir, std::string& err) const {
        mod_dirs.clear();
        ws_dir.clear();
        if (!paths_.world_settings.empty()) {
            const PathKind wk = inspect_path(paths_.world_settings);
            if (wk == PathKind::Directory) ws_dir = paths_.world_settings;
            else if (wk != PathKind::Missing) {
                err = "world_settings path is not a regular directory";
                return false;
            }
        }
        if (!paths_.emf_config.empty()) {
            const PathKind ek = inspect_path(paths_.emf_config);
            if (ek == PathKind::Directory) {
                std::error_code ec;
                for (const auto& entry : std::filesystem::directory_iterator(paths_.emf_config, ec)) {
                    if (ec) break;
                    const auto p = entry.path();
                    if (is_reparse_or_symlink(p)) continue;
                    std::error_code sec;
                    if (!std::filesystem::is_directory(std::filesystem::symlink_status(p, sec)) || sec) continue;
                    const std::string name = lower_ascii(path_to_u8(p.filename()));
                    if (name == "emf") continue;
                    if (!ws_dir.empty()) {
                        std::error_code eqc;
                        if (std::filesystem::equivalent(p, ws_dir, eqc) && !eqc) continue;
                    }
                    mod_dirs.push_back(p);
                }
                if (ec) {
                    err = "could not list " + path_to_u8(paths_.emf_config);
                    return false;
                }
                std::sort(mod_dirs.begin(), mod_dirs.end());
            } else if (ek != PathKind::Missing) {
                err = "emf/config path is not a regular directory";
                return false;
            }
        }
        return true;
    }

    bool has_stashed_files_for(uint16_t slot, const std::string& guid_str, bool& found, std::string& err) const {
        found = false;
        std::vector<std::filesystem::path> mod_dirs;
        std::filesystem::path ws_dir;
        if (!collect_dirs(mod_dirs, ws_dir, err)) return false;
        const std::string s = format_slot(slot);
        auto probe = [&](const std::filesystem::path& dir, const char* suffix) -> bool {
            const auto p = dir / (s + "." + guid_str + suffix);
            const PathKind k = inspect_path(p);
            if (k == PathKind::Missing) return true;
            if (k != PathKind::Regular) {
                err = "archived slot file is not a regular file: " + path_to_u8(p);
                return false;
            }
            found = true;
            return true;
        };
        for (const auto& d : mod_dirs) {
            if (!probe(d, ".txt") || !probe(d, ".players.txt")) return false;
        }
        if (!ws_dir.empty() && !probe(ws_dir, ".txt")) return false;
        return true;
    }

    bool build_plan(uint16_t slot, const std::string& old_id, const std::string& new_id, MoveJournal& plan,
                    std::string& err) const {
        std::vector<std::filesystem::path> mod_dirs;
        std::filesystem::path ws_dir;
        if (!collect_dirs(mod_dirs, ws_dir, err)) return false;

        const std::string s = format_slot(slot);
        struct ActiveFile {
            std::filesystem::path dir;
            std::string suffix;  // ".txt" or ".players.txt"
            std::filesystem::path path;
        };
        std::vector<ActiveFile> active;
        auto probe_active = [&](const std::filesystem::path& dir, const char* suffix) -> bool {
            const auto p = dir / (s + suffix);
            const PathKind k = inspect_path(p);
            if (k == PathKind::Missing) return true;
            if (k != PathKind::Regular) {
                err = "slot file is not a regular file: " + path_to_u8(p);
                return false;
            }
            active.push_back({dir, suffix, p});
            return true;
        };
        for (const auto& d : mod_dirs) {
            if (!probe_active(d, ".txt") || !probe_active(d, ".players.txt")) return false;
        }
        if (!ws_dir.empty() && !probe_active(ws_dir, ".txt")) return false;

        if (!active.empty()) {
            if (valid_guid(old_id)) {
                plan.stash_tag = old_id;
                for (const auto& a : active) {
                    const auto dst = a.dir / (s + "." + plan.stash_tag + a.suffix);
                    const PathKind dk = inspect_path(dst);
                    if (dk != PathKind::Missing) {
                        err = "destination already exists: " + path_to_u8(dst);
                        return false;
                    }
                    plan.stash.push_back({a.path, dst});
                }
            } else {
                // Unknown or unsaved previous occupant (e.g. pre-update files met a NEW_WORLD load):
                // pick the first free unknown[-N] tag across all affected folders so nothing is ever overwritten.
                bool picked = false;
                for (int n = 1; n <= 1000; ++n) {
                    const std::string cand = n == 1 ? std::string("unknown") : ("unknown-" + std::to_string(n));
                    bool conflict = false;
                    for (const auto& a : active) {
                        const auto dst = a.dir / (s + "." + cand + a.suffix);
                        if (inspect_path(dst) != PathKind::Missing) {
                            conflict = true;
                            break;
                        }
                    }
                    if (!conflict) {
                        plan.stash_tag = cand;
                        picked = true;
                        break;
                    }
                }
                if (!picked) {
                    err = "could not pick a free archive name for slot " + s;
                    return false;
                }
                for (const auto& a : active) {
                    plan.stash.push_back({a.path, a.dir / (s + "." + plan.stash_tag + a.suffix)});
                }
            }
        }

        if (valid_guid(new_id)) {
            auto probe_restore = [&](const std::filesystem::path& dir, const char* suffix) -> bool {
                const auto src = dir / (s + "." + new_id + suffix);
                const PathKind k = inspect_path(src);
                if (k == PathKind::Missing) return true;
                if (k != PathKind::Regular) {
                    err = "archived slot file is not a regular file: " + path_to_u8(src);
                    return false;
                }
                plan.restore.push_back({src, dir / (s + suffix)});
                return true;
            };
            for (const auto& d : mod_dirs) {
                if (!probe_restore(d, ".txt") || !probe_restore(d, ".players.txt")) return false;
            }
            if (!ws_dir.empty() && !probe_restore(ws_dir, ".txt")) return false;
        }
        return true;
    }

    bool rollback(const MoveJournal& plan, size_t done_stash, size_t done_restore) const {
        bool all_ok = true;
        for (size_t i = done_restore; i-- > 0;) {
            if (!rename_no_replace(plan.restore[i].to, plan.restore[i].from)) all_ok = false;
        }
        for (size_t i = done_stash; i-- > 0;) {
            if (!rename_no_replace(plan.stash[i].to, plan.stash[i].from)) all_ok = false;
        }
        return all_ok;
    }

    bool execute_plan(const MoveJournal& plan, std::map<uint16_t, std::string>& records, std::string& err) const {
        if (plan.stash.empty() && plan.restore.empty()) {
            records[plan.slot] = plan.to_id;
            if (!write_atomic(paths_.record, serialize_record(records))) {
                err = "cannot write " + path_to_u8(paths_.record) + "; leaving files as they are";
                return false;
            }
            return true;
        }

        std::string jtext;
        if (!serialize_journal(plan, jtext) || !write_atomic(paths_.move_journal, jtext)) {
            err = "cannot write move journal " + path_to_u8(paths_.move_journal) + "; leaving files as they are";
            return false;
        }

        size_t done_stash = 0;
        for (const auto& sp : plan.stash) {
            if (!rename_no_replace(sp.from, sp.to)) {
                const bool undone = rollback(plan, done_stash, 0);
                if (undone) remove_file(paths_.move_journal);
                err = "could not rename " + path_to_u8(sp.from) + " -> " + path_to_u8(sp.to) +
                      (undone ? "; rolled back, files left as they were"
                              : "; rollback incomplete, move journal kept for next load");
                return false;
            }
            ++done_stash;
        }

        size_t done_restore = 0;
        for (const auto& rp : plan.restore) {
            if (!rename_no_replace(rp.from, rp.to)) {
                const bool undone = rollback(plan, done_stash, done_restore);
                if (undone) remove_file(paths_.move_journal);
                err = "could not restore " + path_to_u8(rp.from) + " -> " + path_to_u8(rp.to) +
                      (undone ? "; rolled back, files left as they were"
                              : "; rollback incomplete, move journal kept for next load");
                return false;
            }
            ++done_restore;
        }

        records[plan.slot] = plan.to_id;
        if (!write_atomic(paths_.record, serialize_record(records))) {
            const bool undone = rollback(plan, done_stash, done_restore);
            if (undone) remove_file(paths_.move_journal);
            err = "cannot write " + path_to_u8(paths_.record) +
                  (undone ? "; rolled back, files left as they were"
                          : "; rollback incomplete, move journal kept for next load");
            return false;
        }

        if (!remove_file(paths_.move_journal)) {
            warn("EMF world data for slot 0x" + format_slot(plan.slot) + ": move succeeded, but could not remove " +
                 path_to_u8(paths_.move_journal) + " (will clean up on next load)");
        }
        return true;
    }

    Paths paths_;
    Hooks hooks_;
};

}  // namespace kemf::world_slots
