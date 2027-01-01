// SPDX-License-Identifier: MIT
// gate: binder assets (reads the content keys of the game's archive header, docs/re/texture-shapes.md)
// What the game itself ships (kiln#536). A loader that writes mods into the game's files (kiln-eml, Kiln's hosted
// ShroudForge) keeps a journal of every content a mod made, also one whose bytes the game already has: a mod's own flat
// normal map, say. Such a texture is the game's, and the limit never leaves it out.
#pragma once

#include "stream_shapes.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <utility>

namespace ka::limit {

class Originals {
public:
    // file: the game's .kfc as it was before a loader wrote it. Read at the first question only.
    explicit Originals(std::filesystem::path file) : file_(std::move(file)) {}

    // A file that cannot be read answers yes: a texture is left out only when it is sure the game does not ship it.
    bool has(const shapes::Hash& content) {
        load();
        return !ok_ || std::binary_search(keys_.begin(), keys_.end(), content);
    }
    bool failed() const { return read_ && !ok_; }

private:
    void load() {
        if (read_) return;
        read_ = true;
        std::ifstream f(file_, std::ios::binary | std::ios::ate);
        if (!f) return;
        const auto end = static_cast<std::streamoff>(f.tellg());
        // kiln-game-value: kept: the KFC4 header (tools/kfc/kfc/archive.py). At +48 the content keys, as an offset from
        // there and a count; a key is a content hash as a descriptor holds it, {u32 size, u32 hash[3]}.
        constexpr uint64_t kKeys = 0x48;
        char head[kKeys + 8];
        f.seekg(0);
        if (end < 0 || !f.read(head, sizeof head) || std::memcmp(head, "KFC4", 4)) return;
        uint32_t offset = 0, count = 0;
        std::memcpy(&offset, head + kKeys, 4);
        std::memcpy(&count, head + kKeys + 4, 4);
        const uint64_t size = static_cast<uint64_t>(end), first = kKeys + offset;
        if (!count || first > size || count > (size - first) / sizeof(shapes::Hash)) return;
        keys_.resize(count);
        f.seekg(static_cast<std::streamoff>(first));
        if (!f.read(reinterpret_cast<char*>(keys_.data()), static_cast<std::streamsize>(count * sizeof(shapes::Hash)))) return;
        std::sort(keys_.begin(), keys_.end());
        ok_ = true;
    }

    std::filesystem::path file_;
    std::vector<shapes::Hash> keys_;
    bool read_ = false, ok_ = false;
};

// Whether a mod brought this content, so that it may be left out. served: Kiln serves it, and installed() says whether
// the installed game has it too (1 yes, 0 no, -1 unknown). created: a loader's journal or a cook named it as a mod's.
template <class Installed>
bool brought(const shapes::Hash& content, bool served, Installed installed, bool created, Originals& originals) {
    if (served) return installed() == 0;
    return created && !originals.has(content);
}

}  // namespace ka::limit
