// SPDX-License-Identifier: MIT
// gate: binder assets (renderer map and row layout checked by assets.stream_shapes)
// Streamed material textures (kiln#524). The game builds this cache in one serial pass before
// the menu. Only the rows, never the hash map, are read after that. See docs/re/texture-shapes.md.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

namespace ka::shapes {

// kiln-game-value: sigdb assets/shape.stride and assets/shape.page, assets/shape.slots. Checked before the first edit.
// kTextures is the game's own number of places for textures, place zero included. How many a start has is stream_places() (assets.h).
constexpr uint32_t kPage = 128, kTextures = 16384, kStride = 0xb0;
// kiln-game-value: sigdb assets/shape.header and the three field captures. Checked by expand().
constexpr size_t kHeader = 0x78, kRows = 0x10, kBits = 0x28, kCount = 0x74;
// kiln-game-value: sigdb assets/stream.ranges. The compare in the caller of the shape cache.
constexpr size_t kRanges = 0x4c;
// The rows of one start, a row for every place. Kiln's own Page stands right behind them.
constexpr uint32_t row_bytes(uint32_t rows) { return rows * kStride; }
constexpr uint8_t kWideIndex = 14;  // two unused bytes between the six shape bytes and the content reference

struct Shape {
    uint16_t width, height;
    uint8_t levels, format;
    bool operator==(const Shape&) const = default;
};
// kiln-game-value: sigdb assets/StreamShapeAdd reads two words and two bytes.
static_assert(sizeof(Shape) == 6);

struct ShapeHash {
    size_t operator()(const Shape& s) const {
        return (size_t{s.width} << 32) | (size_t{s.height} << 16) | (size_t{s.levels} << 8) | s.format;
    }
};

// The one place the limit on streamed textures comes from (kiln#536): slot zero of the renderer's table is taken.
// places: that table's size. At run time it is read from the renderer's own map (stream_limit.h table_of).
constexpr uint32_t usable_textures(uint32_t places = kTextures) { return places - 1; }

inline std::string number(uint64_t n) {  // 16,383
    std::string s = std::to_string(n);
    for (int at = static_cast<int>(s.size()) - 3; at > 0; at -= 3) s.insert(static_cast<size_t>(at), ",");
    return s;
}

// How many rows the game allocates for its next renderer. take(): the game's own number back in its code. put(rows): this one in.
struct Rows {
    bool wide = false;  // the nine readers and the allocation are changed; else the game's 128
    uint32_t count = kTextures;
};
template <class Take, class Put>
bool resize(Rows& r, uint32_t rows, Take take, Put put) {
    if (!r.wide || rows % kPage || !rows || rows > 0x10000) return false;
    if (rows == r.count) return true;
    if (!take()) return false;  // the code still has the old number
    if (put(rows)) return r.count = rows, true;
    if (!put(r.count)) r.wide = false;  // the game allocates its own 128 now, so let it count as it does
    return false;
}

// Exact shape only. No replacement of pixels, formats or mip tails. Never move existing rows.
// Each new page costs at least 128 different streamed *textures* (the outer table inserts each
// content hash just once). Thus even if a shape recurs on a later page we cannot run out of rows.
struct Page {
    uint32_t first;
    uint16_t index(uint8_t local) const { return static_cast<uint16_t>(first + local); }
    void prepare(uint32_t& count, void* occupied) {
        if (count == kPage) {
            first += kPage;
            std::memset(occupied, 0, 2 * kPage / 8);
            count = 0;
        }
    }
};

// View the game's fields by byte copy. The row allocation ends in a private Page for this
// renderer. Never swap the live row pointer: the original gets a short-lived view of this page.
// Its only writes to the header are to the count. The pointed-to bitset, keys, values and rows
// belong to the game. The original initializes even the empty (tail-only) row on insertion.
template <class Add>
uint8_t insert(uint8_t* table, uint8_t* texture, const Rows& all, Add add) {
    uint8_t local;
    uint16_t index;
    if (all.wide) {
        const uint32_t end = row_bytes(all.count);
        uint8_t* rows;
        void* occupied;
        uint32_t count;
        std::memcpy(&rows, table + kRows, sizeof rows);
        std::memcpy(&occupied, table + kBits, sizeof occupied);
        std::memcpy(&count, table + kCount, sizeof count);
        Page page{};
        if (count) std::memcpy(&page, rows + end, sizeof page);
        page.prepare(count, occupied);
        std::memcpy(rows + end, &page, sizeof page);
        alignas(8) uint8_t view[kHeader];
        std::memcpy(view, table, sizeof view);
        uint8_t* base = rows + page.first * kStride;
        std::memcpy(view + kRows, &base, sizeof base);
        std::memcpy(view + kCount, &count, sizeof count);
        local = add(view);
        index = page.index(local);
        std::memcpy(table + kCount, view + kCount, sizeof count);
    } else {
        index = local = add(table);
    }
    // Keep the original byte at +d5 valid as well. Even if installation stops part way
    // and a reader cannot be rolled back, both readers see the same stock index.
    std::memcpy(texture + kWideIndex, &index, sizeof index);
    return local;
}

// The sorted list before the game's first insert. Filter exactly as the two nested tables do:
// first registration of a nonempty ContentHash wins, then only textures with a tail get a row.
// Count a shape shared with stock once for stock, and one shared by mods once for its first mod.
using Hash = std::array<uint32_t, 4>;
struct Census {
    uint32_t places;  // the texture table's size: nothing is counted past it
    std::vector<Hash> hashes;
    std::unordered_map<Shape, std::string, ShapeHash> owners;
    std::map<std::string, uint32_t> added;  // textures by the mod that named them first
    uint32_t textures = 0;

    explicit Census(uint32_t table = kTextures) : places(table), hashes(2 * size_t{table}) {}
    bool saturated() const noexcept { return textures >= places; }

    template <class Source>
    void note(const uint8_t* descriptor, Source source) {
        Hash hash;
        std::memcpy(hash.data(), descriptor + 8, sizeof hash);
        if (!hash[0] || saturated()) return;
        size_t slot = (hash[1] ^ hash[2] ^ hash[3]) % hashes.size();
        while (hashes[slot][0]) {
            if (hashes[slot] == hash) return;
            slot = (slot + 1) % hashes.size();
        }
        hashes[slot] = hash;
        ++textures;
        const std::string mod = source(hash, descriptor);
        if (!mod.empty()) ++added[mod];
        Shape shape;
        uint32_t ranges;
        std::memcpy(&shape, descriptor, sizeof shape);
        std::memcpy(&ranges, descriptor + kRanges, sizeof ranges);
        if (shape.levels <= ranges) return;
        auto [it, fresh] = owners.try_emplace(shape);
        if (fresh || (!it->second.empty() && mod.empty())) it->second = mod;
    }

    std::string line(const Rows& rows) const {
        std::map<std::string, size_t> mods;
        size_t stock = 0;
        for (const auto& [_, name] : owners) {
            if (name.empty()) ++stock;
            else ++mods[name];
        }
        std::string out = "streamed texture shapes: " + std::to_string(owners.size()) + "/" +
                          std::to_string(rows.wide ? rows.count : kPage) + (rows.wide ? " (game limit 128)" : " (game limit unchanged)") +
                          (saturated() ? " [partial]" : "") +
                          ", game or unknown " + std::to_string(stock);
        for (const auto& [name, count] : mods) out += ", " + name + " +" + std::to_string(count);
        const uint32_t usable = usable_textures(places);
        if (saturated()) return out + ", at least " + number(places) + " texture hashes of " + number(usable) + " usable";
        return out + ", " + std::to_string(textures) + "/" + std::to_string(usable) + " texture hashes";
    }
};
}  // namespace ka::shapes
