// SPDX-License-Identifier: MIT
#pragma once
#include <filesystem>
#include <cstdint>
namespace kiln::saves {
// Asked after the game's load reports success. A world that has no file yet is new, and it already has its identity:
// the game gives it a GUID and leaves the revision at 0, while every write stores revision + 1. That identity and no
// directory entry in a known save folder are both needed, because unknown is never new: an unknown slot, an unreadable
// identity or header, a dangling link, or an existing Steam Cloud world without its local copy (revision 1 or more).
inline bool new_world_file(const std::filesystem::path& path, bool header_read, bool identity_read, uint32_t revision,
                           bool has_guid) {
    if (header_read || path.empty() || !identity_read || revision != 0 || !has_guid) return false;
    std::error_code ec;
    if (!std::filesystem::is_directory(path.parent_path(), ec) || ec) return false;
    const auto st = std::filesystem::symlink_status(path, ec);
    if (ec && ec != std::errc::no_such_file_or_directory) return false;
    return st.type() == std::filesystem::file_type::not_found;
}
}
