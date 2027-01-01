// SPDX-License-Identifier: MIT
#pragma once
#include <filesystem>
#include <cstdint>
namespace kiln::saves {
// Asked after the game's load reports success. A world that has no file yet is new, and it already has its identity:
// the game gives it a GUID and leaves the revision at 0, while every write stores revision + 1. That identity and no
// directory entry at the path are both needed, because unknown is never new: an unknown slot, an unreadable identity
// or header, a dangling link, or an existing Steam Cloud world without its local copy (revision 1 or more).
// The save folder itself may be missing: the game makes it with the first save, so a fresh server's first world loads
// without one. Then a folder above it has to be there. A missing drive, a broken link or a file in the way is unknown.
inline bool new_world_file(const std::filesystem::path& path, bool header_read, bool identity_read, uint32_t revision,
                           bool has_guid) {
    namespace fs = std::filesystem;
    if (header_read || path.empty() || !identity_read || revision != 0 || !has_guid) return false;
    const auto absent = [](const fs::path& p) {
        std::error_code ec;
        return fs::symlink_status(p, ec).type() == fs::file_type::not_found;
    };
    if (!absent(path)) return false;
    for (fs::path dir = path.parent_path();; dir = dir.parent_path()) {
        std::error_code ec;
        if (fs::is_directory(dir, ec)) return true;
        if (!absent(dir) || dir == dir.parent_path()) return false;
    }
}
// Asked at the same moment, on a game client. An adventure is a hosted world the game never saves: its server instance
// keeps no save slot (GameServerInstance's slot-set byte is 0, docs/re/saves.md) and the Save2System holds no identity
// at all: no GUID, revision or slot. Unknown is never an adventure: a byte or an identity that can't be read leaves the
// world unknown. A dedicated server has none.
inline bool adventure_world(bool client, bool slot_set_read, uint8_t slot_set, bool identity_read, bool has_guid,
                            uint32_t revision, uint16_t slot) {
    return client && slot_set_read && slot_set == 0 && identity_read && !has_guid && revision == 0 && slot == 0;
}
}
