// SPDX-License-Identifier: MIT
// gate: binder assets (the renderer's tables of materials, checked by assets.material_room)
// Room for more materials alive at once. The game makes a table for 4,096 PBR and one for 128 grid materials, and a model whose
// material finds no place is not drawn. Every table, list and buffer of them comes from the numbers in the settings the material
// system's constructor gets. So when a start needs more, these say 8,192 and 1,024 for the length of the one call. No code is patched.
// Nothing here writes, hooks or logs while the materials fit the game's own room. See docs/re/vfx.md 5.1.
// Pure: the game's memory and functions come in as callbacks. Host test tests/test_material_room.cpp; material_room.cpp is the glue.
#pragma once

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>

#include "stream_room.h"

namespace ka::material_room {
using texture_room::Walk;

// Kinds, as the first byte of a material names them and as the settings do.
constexpr uint8_t kPbr = 1, kGrid = 6;  // kiln-game-value: sigdb assets/material_room.pbr and .grid
// kiln-game-value: sigdb assets/material_room.pbr_places and .other_places
constexpr uint32_t kStockPbr = 4096, kStockOther = 128;
constexpr uint32_t kLargePbr = 8192, kLargeGrid = 1024;
// Materials a start may still get after the count: with fewer places free than this, the larger number.
constexpr uint32_t kSparePbr = 256, kSpareGrid = 32;
// kiln-game-value: sigdb assets/MaterialKinds, the kinds in the order of the settings and how many of each
constexpr std::array<std::pair<uint8_t, uint32_t>, 6> kStock{
    {{kPbr, kStockPbr}, {5, kStockOther}, {kGrid, kStockOther}, {7, kStockOther}, {9, kStockOther}, {10, kStockOther}}};
// A record for every material asked for, those that wait for a place included: the six numbers together, rounded up to a power of two. A
// handle has 16 bits for it. A full map of them would end the game, so there have to be more than materials anybody can ask for at once.
constexpr uint32_t kRecords = std::bit_ceil(kLargePbr + kLargeGrid + 4 * kStockOther);
static_assert(kRecords == 16384 && kRecords <= 0x10000);

// Every material there is, by kind, in the walk that counts the streamed textures. No more of them can be alive than there are.
class Needs {
public:
    uint32_t pbr = 0, grid = 0;
    bool doubt = false;  // something could not be read, so there may be more
    void unsure() { doubt = true; }
    void resource(const Walk& w, const uint8_t* data, uint64_t size) {
        if (w.type != kMaterial) return;
        if (!data || !size) return unsure();
        // kiln-game-value: sigdb assets/MaterialPlaceTake.place, which reads the kind as the first byte
        if (data[0] == kPbr) ++pbr;
        else if (data[0] == kGrid) ++grid;
    }

private:
    static constexpr uint32_t kMaterial = 0xaee1894b;  // kiln-game-value: sigdb assets/StreamList.type_material
};

// Too large costs 2 MiB, too small a model that isn't drawn. So every doubt goes to the larger number.
struct Want {
    uint32_t pbr = kStockPbr, grid = kStockOther;
    bool more() const { return pbr != kStockPbr || grid != kStockOther; }
};
constexpr Want want(const Needs& n) {
    Want w;
    if (n.doubt || n.pbr > kStockPbr - kSparePbr) w.pbr = kLargePbr;
    if (n.doubt || n.grid > kStockOther - kSpareGrid) w.grid = kLargeGrid;
    return w;
}

// kiln-game-value: sigdb assets/material_room.kinds_at, .count_at and .places_at. An entry is 0x18 bytes, its kind the first.
constexpr size_t kKindsAt = 0x28, kCountAt = 0x30, kPlacesAt = 0x10, kEntry = 0x18;

// The constructor with the larger numbers. game(allocator, settings): the game's own. why: it stayed as it was. A full renderer heap is no
// reason to stay: none of its allocations (cfc06 to cff39 in client 27410447) asks to be refused, so the general heap gives the rest.
template <class Make>
void* make(void* allocator, void* settings, const Want& w, Make game, const char** why) {
    uint8_t* kinds = nullptr;
    uint64_t count = 0;
    if (settings) {
        std::memcpy(&kinds, static_cast<uint8_t*>(settings) + kKindsAt, sizeof kinds);
        std::memcpy(&count, static_cast<uint8_t*>(settings) + kCountAt, sizeof count);
    }
    const auto places = [&](size_t i) { return kinds + i * kEntry + kPlacesAt; };
    bool known = kinds && count == kStock.size();
    for (size_t i = 0; known && i < kStock.size(); ++i) {
        uint32_t n;
        std::memcpy(&n, places(i), sizeof n);
        known = kinds[i * kEntry] == kStock[i].first && n == kStock[i].second;
    }
    *why = known ? nullptr : "the game asks for other numbers than expected";
    if (!known) return game(allocator, settings);

    // The entries are a local of the one caller, read only in this call.
    const auto put = [&](const Want& numbers) {
        for (size_t i = 0; i < kStock.size(); ++i) {
            const uint32_t n = kStock[i].first == kPbr ? numbers.pbr : kStock[i].first == kGrid ? numbers.grid : kStock[i].second;
            std::memcpy(places(i), &n, sizeof n);
        }
    };
    put(w);
    void* system = game(allocator, settings);
    put({});
    return system;
}

using shapes::number;
inline std::string counted(const Needs& n) {
    return "materials: " + number(n.pbr) + " PBR and " + number(n.grid) + " grid materials" + (n.doubt ? " or more (not all could be counted)" : "") +
           " for the game's " + number(kStockPbr) + " and " + number(kStockOther);
}
inline std::string made_line(const Want& w, const char* why) {
    if (why) return std::string("materials: the game's room stays, ") + why;
    std::string s;
    if (w.pbr != kStockPbr) s = number(w.pbr) + " PBR materials at once instead of the game's " + number(kStockPbr);
    if (w.grid != kStockOther) s += (s.empty() ? "" : " and ") + number(w.grid) + " grid materials instead of " + number(kStockOther);
    return "materials: room for " + s;
}
}  // namespace ka::material_room
