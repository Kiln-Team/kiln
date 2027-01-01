// SPDX-License-Identifier: MIT
// gate: binder assets (reads the content keys of the game's archive header, docs/re/texture-shapes.md)
// What the game itself ships (kiln#536). A mod may bring bytes the game already has: its own flat normal map, say. Kiln then
// has a mod's name for that content, from a loader's journal, a cook or a blob it serves, but the texture is the game's, and
// the limit never leaves it out. Only a start that is over the limit asks.
#pragma once

#include "stream_shapes.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>

namespace ka::limit {

class Originals {
public:
    // installed: the game's .kfc, into which a loader may have written mods. kept: the loader's copy of it from before. Read at
    // the first question only.
    Originals(std::filesystem::path kept, std::filesystem::path installed) : kept_(std::move(kept)), installed_(std::move(installed)) {}

    // A file that cannot be read answers yes: a texture is left out only when it is sure the game does not ship it.
    bool has(const shapes::Hash& content) {
        load();
        return !ok_ || std::binary_search(keys_.begin(), keys_.end(), content);
    }
    bool failed() const { return read_ && !ok_; }
    bool from_copy() const { return copy_; }

private:
    // kiln-game-value: kept: the KFC4 header (tools/kfc/kfc/archive.py). Every reference is an offset from its own place and a
    // count: at +10 the build tag, at +48 the content keys; a key is a content hash as a descriptor holds it, {u32 size, u32 hash[3]}.
    static constexpr uint64_t kTag = 0x10, kKeys = 0x48;
    struct File {
        std::ifstream in;
        uint64_t size = 0;
        char head[kKeys + 8]{};
        explicit File(const std::filesystem::path& path) : in(path, std::ios::binary | std::ios::ate) {
            if (!in) return;
            const auto end = static_cast<std::streamoff>(in.tellg());
            in.seekg(0);
            if (end > 0 && in.read(head, sizeof head) && !std::memcmp(head, "KFC4", 4)) size = static_cast<uint64_t>(end);
        }
        // `count` things of `each` bytes the header's reference at `at` names. false: outside the file, or none.
        bool refers(uint64_t at, size_t each, uint64_t& first, uint32_t& count) const {
            if (!size) return false;
            uint32_t offset = 0;
            std::memcpy(&offset, head + at, 4);
            std::memcpy(&count, head + at + 4, 4);
            first = at + offset;
            return count && first <= size && count <= (size - first) / each;
        }
        bool read(uint64_t first, void* out, uint64_t bytes) {
            in.seekg(static_cast<std::streamoff>(first));
            return static_cast<bool>(in.read(static_cast<char*>(out), static_cast<std::streamsize>(bytes)));
        }
        std::string tag() {
            uint64_t first = 0;
            uint32_t count = 0;
            if (!refers(kTag, 1, first, count) || count > 4096) return {};
            std::string out(count, '\0');
            return read(first, out.data(), count) ? out : std::string{};
        }
    };

    void load() {
        if (read_) return;
        read_ = true;
        File kept(kept_), installed(installed_);
        std::error_code ec;
        copy_ = std::filesystem::exists(kept_, ec);
        // A copy from before a game update knows the old game: then the installed file answers (kiln_manage::doctor::backup_stale
        // goes by the same tag). It also has what a loader wrote, and that stays too.
        if (copy_ && kept.size && installed.size && kept.tag() != installed.tag()) copy_ = false;
        File& file = copy_ ? kept : installed;
        uint64_t first = 0;
        uint32_t count = 0;
        if (!file.refers(kKeys, sizeof(shapes::Hash), first, count)) return;
        keys_.resize(count);
        if (!file.read(first, keys_.data(), count * uint64_t{sizeof(shapes::Hash)})) return;
        std::sort(keys_.begin(), keys_.end());
        ok_ = true;
    }

    std::filesystem::path kept_, installed_;
    std::vector<shapes::Hash> keys_;
    bool read_ = false, ok_ = false, copy_ = false;
};

// Whether somebody added this content, so that it is not one the game ships. installed(): the installed game has it (1 yes,
// 0 no, -1 unknown). named: Kiln knows a mod for these bytes. Content of the installed game without such a name counts as the
// game's: a loader that keeps no journal may have written it, but nothing says so.
template <class Installed>
bool added_content(const shapes::Hash& content, bool named, Installed installed, Originals& originals) {
    if (installed() == 0) return true;
    return named && !originals.has(content);
}

}  // namespace ka::limit
