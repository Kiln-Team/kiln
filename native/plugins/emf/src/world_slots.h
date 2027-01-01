// SPDX-License-Identifier: MIT
// EMF mods' data of one world never turns up in another world that takes the same save slot.
//
// EMF names a world's files by its slot alone: <game>\emf\config\<mod>\<slot>.txt and <slot>.players.txt, and the kept
// world settings <configDir>\emf\world_settings\<slot>.txt. A Manager looks after one of these two roots. It keeps a
// record beside the files (worlds.txt: <slot>=<world GUID>) and runs on LOADED, before any mod or the host reads them:
//   1. The recorded GUID: nothing to do (no wait, no folder scan, no write).
//   2. No GUID recorded yet, a world that has been saved before: the files are its own, as before. Remember it.
//   3. Another GUID, or a brand-new world (`fresh`): the files are put aside as <slot>.<old GUID>.txt ("unknown" when
//      nobody knows whose they are), and files put aside earlier for this GUID come back. A journal (worlds.move) lets
//      the next load finish a move that was cut short.
//   4. No GUID, an unreadable record, a write that does not finish, a name that is taken, a rename that fails: one
//      warning, and everything stays (or is put back) as it was. A player's file is never deleted or overwritten.
//
// The GUID and the revision at LOADED are this world's own and final (read in client 27410447 and server 27410843): the
// game's load job takes the slot of the world being started, reads GUID and revision from its file, or makes a new GUID
// with revision 0 when there is no file, and only then reports success. Every world file is written with revision + 1, so
// revision 0 means that the game itself found no file.
//
// Portable C++20, so the host tests run it on Linux.
#pragma once

#ifdef _WIN32
#include <io.h>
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

inline constexpr size_t kMaxRecordBytes = 64 * 1024;
inline constexpr size_t kMaxMoveBytes = 512 * 1024;

struct Paths {  // the host gives each Manager one of the two roots and leaves the other empty
    std::filesystem::path emf_config;      // <game>/emf/config (immediate mod subfolders)
    std::filesystem::path world_settings;  // <configDir>/emf/world_settings
    std::filesystem::path record;          // worlds.txt
    std::filesystem::path move_journal;    // worlds.move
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

enum class PathKind { Missing, Regular, Directory, Unclear };

// A symbolic link or a junction is Unclear. Other reparse points are not links: every file in a folder that OneDrive keeps
// in step has one, and the standard library reports it as the plain file it is.
inline PathKind inspect_path(const std::filesystem::path& p) {
    if (p.empty()) return PathKind::Missing;
    std::error_code ec;
    const auto st = std::filesystem::symlink_status(p, ec);
    if (ec == std::errc::no_such_file_or_directory || st.type() == std::filesystem::file_type::not_found)
        return PathKind::Missing;
    if (ec) return PathKind::Unclear;
    if (std::filesystem::is_regular_file(st)) return PathKind::Regular;
    if (std::filesystem::is_directory(st)) return PathKind::Directory;
    return PathKind::Unclear;
}

#ifdef _WIN32
// A virus scanner or a cloud sync can hold a file for a moment: up to a second of tries.
inline bool move_file(const std::filesystem::path& from, const std::filesystem::path& to, DWORD flags) {
    for (int tries = 1;; ++tries) {
        if (MoveFileExW(from.c_str(), to.c_str(), flags | MOVEFILE_WRITE_THROUGH) != 0) return true;
        const DWORD e = GetLastError();
        if (tries == 50 || (e != ERROR_SHARING_VIOLATION && e != ERROR_LOCK_VIOLATION && e != ERROR_ACCESS_DENIED)) return false;
        Sleep(20);
    }
}
#endif

// Whole and on the disk before it gets its name: after a power cut the record is the old one or the new one.
inline bool default_write_atomic(const std::filesystem::path& path, std::string_view text) {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::filesystem::path tmp = path;
    tmp += ".tmp";
    FILE* f = nullptr;
#ifdef _WIN32
    if (_wfopen_s(&f, tmp.c_str(), L"wb") != 0) f = nullptr;
#else
    f = std::fopen(tmp.c_str(), "wb");
#endif
    if (!f) return false;
    bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size() && std::fflush(f) == 0;
#ifdef _WIN32
    ok = ok && _commit(_fileno(f)) == 0;
    ok = std::fclose(f) == 0 && ok;
    ok = ok && move_file(tmp, path, MOVEFILE_REPLACE_EXISTING);
#else
    ok = ok && ::fsync(::fileno(f)) == 0;
    ok = std::fclose(f) == 0 && ok;
    ok = ok && std::rename(tmp.c_str(), path.c_str()) == 0;
#endif
    if (!ok) std::filesystem::remove(tmp, ec);
    return ok;
}

inline bool default_rename_no_replace(const std::filesystem::path& from, const std::filesystem::path& to) {
#ifdef _WIN32
    return move_file(from, to, 0);  // without MOVEFILE_REPLACE_EXISTING a name that is taken is refused
#else
    return ::syscall(SYS_renameat2, AT_FDCWD, from.c_str(), AT_FDCWD, to.c_str(), 1u /* RENAME_NOREPLACE */) == 0;
#endif
}

inline bool default_remove_file(const std::filesystem::path& path) {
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
        if (!valid_slot_key(key, &slot) || !valid_guid(val)) {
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
    std::string stash_tag;  // GUID or "unknown[-N]" (empty only when stash is empty)
    std::string to_id;      // GUID
    std::vector<MovePair> stash;
    std::vector<MovePair> restore;
};

inline bool safe_journal_path(const std::string& u8) {
    return !u8.empty() && u8.find('\n') == std::string::npos && u8.find('\r') == std::string::npos &&
           u8.find('\0') == std::string::npos;
}

inline bool serialize_journal(const MoveJournal& j, std::string& out) {
    out.clear();
    if (!j.slot || !valid_guid(j.to_id)) return false;
    if (!j.stash.empty() && !valid_stash_tag(j.stash_tag)) return false;
    out += "kiln-emf-move 1\n";
    out += "slot " + format_slot(j.slot) + "\n";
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
    bool saw_header = false, saw_slot = false, saw_tag = false, saw_to = false, saw_end = false;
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
        } else if (key == "tag") {
            if (saw_tag) return err = "duplicate tag in move journal", false;
            const std::string v = lower_ascii(val);
            if (v != "-" && !valid_stash_tag(v)) return err = "invalid tag in move journal", false;
            out.stash_tag = v == "-" ? std::string() : v;
            saw_tag = true;
        } else if (key == "to") {
            if (saw_to) return err = "duplicate to in move journal", false;
            const std::string v = lower_ascii(val);
            if (!valid_guid(v)) return err = "invalid to in move journal", false;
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
    if (!saw_header || !saw_slot || !saw_tag || !saw_to || !saw_end) {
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

    // `fresh`: the game found no file for this world and has just made its GUID. Says nothing without a GUID.
    LoadOutcome on_load(uint16_t slot, bool has_guid, const uint8_t guid[16], bool fresh) {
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

        // 3. An unknown world is not a new one: change nothing.
        if (!has_guid || is_zero_guid(guid)) {
            warn("EMF world data for slot 0x" + format_slot(slot) +
                 ": world load had no world GUID; leaving per-world files as they are");
            out.failed = true;
            return out;
        }
        const std::string new_id = format_guid(guid);
        const auto it = records.find(slot);
        const std::string old_id = it != records.end() ? it->second : std::string();

        // 4. The remembered world: the normal case.
        if (old_id == new_id) return out;

        // 5. Nobody remembered yet and a world with a save: the files are its own, as before.
        if (old_id.empty() && !fresh) {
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

        // 6. Another world in this slot: what still waits is the old world's, so it goes to the disk before the renames.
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

        if (out.stashed > 0 || out.restored > 0) {
            std::string msg = "EMF world data for slot 0x" + format_slot(slot) + (fresh ? ", a new world: " : ", another world: ");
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
        if (rec_it != records.end() && rec_it->second == j.to_id) {  // the record is written last: only the journal is left
            if (!remove_file(paths_.move_journal)) {
                warn("EMF world data: could not remove " + path_to_u8(paths_.move_journal) + "; leaving files as they are");
                return RecoverStatus::Failed;
            }
            return RecoverStatus::Recovered;
        }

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
                    if (!restored_here) {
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

        // Phase 3: commit worlds.txt.
        records[j.slot] = j.to_id;
        if (!write_atomic(paths_.record, serialize_record(records))) {
            warn("EMF world data: cannot recover interrupted move for slot 0x" + format_slot(j.slot) +
                 ": could not update " + path_to_u8(paths_.record));
            return RecoverStatus::Failed;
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

    // The folders that hold the slot's files. A linked folder counts like any other: the mods write through it too.
    bool collect_dirs(std::vector<std::filesystem::path>& mod_dirs, std::filesystem::path& ws_dir, std::string& err) const {
        std::error_code ec;
        if (std::filesystem::is_directory(paths_.world_settings, ec)) ws_dir = paths_.world_settings;
        if (!std::filesystem::is_directory(paths_.emf_config, ec)) return true;
        std::filesystem::directory_iterator it(paths_.emf_config, ec);
        for (; !ec && it != std::filesystem::directory_iterator(); it.increment(ec)) {
            std::error_code not_a_folder;
            if (it->is_directory(not_a_folder) && lower_ascii(path_to_u8(it->path().filename())) != "emf")  // the host's own
                mod_dirs.push_back(it->path());
        }
        if (ec) err = "could not list " + path_to_u8(paths_.emf_config);
        std::sort(mod_dirs.begin(), mod_dirs.end());
        return !ec;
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
                // Files from before the record existed, and a brand-new world: the first "unknown[-N]" that is free in
                // every folder.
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

        {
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
