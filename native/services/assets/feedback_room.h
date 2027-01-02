// SPDX-License-Identifier: MIT
// gate: binder assets (the renderer's texture feedback lists, checked by assets.feedback_room)
// Room for more texture feedback lists alive at once. Every material, ground, decal and distant tree near the player names the images it
// shows in such lists, and a shader says over them how sharp those images have to be. The game has places for 4,095. Without one a material
// stays blurry, and a ground, building material or decal is missing. The number is in the settings of the streamed texture cache and, as
// constants, in 18 places of the cache's own code. They are changed together and once, before the cache is made, and stay until the game
// ends: a list's handle says its place in 12 bits before and in 14 after, so a handle in use must never meet the other reading.
// Nothing here writes, hooks or logs while the lists the mods add fit the game's own room. See docs/re/vfx.md 5.2.
// Pure: the game's memory and functions come in as callbacks. Host test tests/test_feedback_room.cpp; feedback_room.cpp is the glue.
#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_set>
#include <vector>

#include "services/kiln_limits_util.hpp"
#include "stream_room.h"

namespace ka::feedback_room {
using kiln::limits_util::PatchGroup;
using kiln::limits_util::PatchSite;
using kiln::limits_util::PatchStatus;
using kiln::limits_util::PatchTarget;
using texture_room::Walk;

constexpr uint32_t kStock = 4096;   // kiln-game-value: sigdb assets/feedback_room.places, place zero kept free
constexpr uint32_t kLarge = 16384;  // the client goes through all of them in every frame: 0.08 ms, measured by tests/gpu/readback_loop.py

// ---- the count ----
// Different lists of the game alone, client 27410447 (kfc 1326332; tests/archive/count_archive.py prints them). It is more than there are
// places, and it works because never everything is near the player at once. So the lists can't be counted against the places, only what
// the mods add against what the game left free so far, which nobody has measured.
constexpr uint32_t kGameLists = 4507;  // kiln-game-value: kept: counted in the game's archive
// So many different lists mods may add before the room grows. A guess on the safe side: 16,384 places cost 1 to 3 MiB of memory, one too few
// costs a blurry or a missing thing. So it is a small part, a sixteenth, of what the game has, and every doubt counts as more.
constexpr uint32_t kModLists = 256;

// Where a resource keeps its lists: right behind the array of images they number, in every type that has arrays. A list is
// {offset, count} of image numbers; a material's entry has a number of its own before it.
constexpr size_t kListsBehind = 8;  // kiln-game-value: sigdb assets/feedback_room.block_lists less assets/stream_list.decal
constexpr size_t kDecalImages = texture_room::kWalks[2].places[0], kMaterialImages = texture_room::kWalks[5].places[0];
constexpr uint32_t kBlockEntry = 8, kMaterialEntry = 0xc;  // kiln-game-value: sigdb assets/FeedbackListsOfBlock and assets/feedback_room.material_entry
constexpr uint32_t kMostImages = 8;  // kiln-game-value: sigdb assets/feedback_room.images, one more ends the game

// Every different list there is, in the walk that counts the streamed textures. Two are the same when they name the same images in the
// same order, whoever brings them: then the game gives them one place.
class Lists {
public:
    uint32_t different() const { return static_cast<uint32_t>(seen_.size()); }
    bool doubt() const { return doubt_; }
    void unsure() { doubt_ = true; }

    void resource(const Walk& w, const uint8_t* data, uint64_t size) {
        if (!data) return unsure();
        if (w.inline_) return cluster(w, data, size);
        for (uint8_t i = 0; i < w.count; ++i) block(w, data, size, w.places[i]);
    }

private:
    struct Key {  // of one list, built image by image
        uint64_t h = 0xcbf29ce484222325, n = 0;
        void image(const uint8_t* descriptor) {
            uint64_t half[2];
            std::memcpy(half, descriptor + texture_room::kHash, sizeof half);
            for (uint64_t v : half) h = std::rotl((h ^ v) * 0x9e3779b97f4a7c15, 29);
            ++n;
        }
        uint64_t value() const { return (h ^ n) * 0x9e3779b97f4a7c15; }
    };
    static bool array(const uint8_t* data, uint64_t size, uint64_t field, uint32_t entry, uint64_t* start, uint32_t* n) {
        int32_t offset;
        if (field > size || size - field < 8) return false;
        std::memcpy(&offset, data + field, sizeof offset);
        std::memcpy(n, data + field + 4, sizeof *n);
        *start = field + static_cast<int64_t>(offset);
        return !*n || (offset && *start <= size && *n <= (size - *start) / entry);
    }
    void block(const Walk& w, const uint8_t* data, uint64_t size, uint64_t field) {
        uint64_t images = 0, lists = 0;
        uint32_t image_count = 0, list_count = 0;
        const uint32_t entry = w.at ? kMaterialEntry : kBlockEntry;  // a material, whose images too start with a number of their own
        if (!array(data, size, field, texture_room::kEntry, &images, &image_count) ||
            !array(data, size, field + kListsBehind, entry, &lists, &list_count))
            return unsure();
        for (uint32_t i = 0; i < list_count; ++i) {
            uint64_t at = 0;
            uint32_t n = 0;
            if (!array(data, size, lists + uint64_t{i} * entry + (entry - kBlockEntry), sizeof(uint32_t), &at, &n) || n > kMostImages) {
                unsure();
                continue;
            }
            Key key;
            for (uint32_t k = 0; k < n; ++k) {
                uint32_t image;
                std::memcpy(&image, data + at + k * sizeof image, sizeof image);
                if (image >= image_count) {
                    unsure();
                    break;
                }
                key.image(data + images + uint64_t{image} * texture_room::kEntry + w.at);
            }
            seen_.insert(key.value());
        }
    }
    // A distant tree takes two: its first image alone, and with it all the others it has.
    void cluster(const Walk& w, const uint8_t* data, uint64_t size) {
        Key key;
        for (uint8_t i = 0; i < w.count; ++i) {
            if (uint64_t{w.places[i]} + texture_room::kDescriptor > size) return unsure();
            const uint8_t* image = data + w.places[i];
            uint32_t bytes;
            std::memcpy(&bytes, image + texture_room::kHash, sizeof bytes);
            if (!i || bytes) key.image(image);
            if (!i) seen_.insert(key.value());
        }
        seen_.insert(key.value());
    }
    std::unordered_set<uint64_t> seen_;
    bool doubt_ = false;
};

constexpr bool more(uint32_t different, bool doubt, bool more_materials) { return doubt || more_materials || different > kGameLists + kModLists; }

// ---- the numbers ----
// A list's handle: its place in the low bits, above it how often the place was given out. Both halves in one u32.
constexpr uint32_t place_bits(uint32_t places) { return static_cast<uint32_t>(std::countr_zero(places)); }
constexpr uint32_t place_mask(uint32_t places) { return places - 1; }
constexpr uint32_t times_mask(uint32_t places) { return (0xffffffffu >> place_bits(places)) & ~1u; }  // even: the lowest bit says "in use"
constexpr uint32_t kCounters = 64;  // kiln-game-value: sigdb assets/feedback_room.card_bytes, for so many lists: 16 levels of 4 bytes a list

enum class Part : uint8_t { Places, CardBytes, Free, PlaceMask, PlaceBits, TimesMask, TimesBits };
constexpr uint32_t value(Part part, uint32_t places) {
    switch (part) {
    case Part::Places: return places;
    case Part::CardBytes: return places * kCounters;
    case Part::Free:  // place zero stays free
    case Part::PlaceMask: return place_mask(places);
    case Part::TimesMask: return times_mask(places);
    case Part::PlaceBits:
    case Part::TimesBits: break;
    }
    return place_bits(places);
}
struct Number {
    const char* symbol;  // the instruction
    uint8_t at;          // of the number, from the instruction's first byte
    Part part;
    constexpr bool byte() const { return part == Part::PlaceBits || part == Part::TimesBits; }
    PatchSite site(uintptr_t instruction) const {
        const uint32_t from = value(part, kStock), to = value(part, kLarge);
        return byte() ? PatchSite::u8(symbol, instruction + at, static_cast<uint8_t>(from), static_cast<uint8_t>(to))
                      : PatchSite::u32(symbol, instruction + at, from, to);
    }
};
// What holds the lists first, then what reads a handle, then what makes one, and last the list of free places that lets more in. Should a
// change stop halfway for good, lists are blurry at worst. FeedbackRelease is the last reader: it alone doesn't ask whether the place a handle
// names exists, and only FeedbackDrop and FeedbackReleaseAll call it. With those two changed and the maker not, neither finds a list.
// kiln-game-value: sigdb assets/Feedback*, each with the number its pattern reads there
constexpr std::array<Number, 18> kNumbers{{
    {"assets/FeedbackMap", 2, Part::Places},
    {"assets/FeedbackCounters", 4, Part::CardBytes},
    {"assets/FeedbackReadBuffer", 1, Part::Places},
    {"assets/FeedbackReadPart", 4, Part::Places},
    {"assets/FeedbackReadLoop", 3, Part::Places},
    {"assets/FeedbackDrop", 1, Part::PlaceMask},
    {"assets/FeedbackDrop", 59, Part::TimesBits},
    {"assets/FeedbackReleaseAll", 1, Part::PlaceMask},
    {"assets/FeedbackReleaseAll", 59, Part::TimesBits},
    {"assets/FeedbackIndex", 1, Part::PlaceMask},
    {"assets/FeedbackIndex", 53, Part::TimesBits},
    {"assets/FeedbackUpdate", 1, Part::PlaceMask},
    {"assets/FeedbackUpdate", 59, Part::TimesBits},
    {"assets/FeedbackRelease", 2, Part::PlaceMask},
    {"assets/FeedbackRelease", 12, Part::TimesBits},
    {"assets/FeedbackMake", 3, Part::TimesMask},
    {"assets/FeedbackMake", 46, Part::PlaceBits},
    {"assets/FeedbackFree", 1, Part::Free},
}};
static_assert(std::has_single_bit(kStock) && std::has_single_bit(kLarge) && times_mask(kStock) == 0xffffe && times_mask(kLarge) == 0x3fffe);
using Addresses = std::array<uintptr_t, kNumbers.size()>;  // of the instructions, in the order of kNumbers
using Sites = std::array<PatchSite, kNumbers.size()>;
inline Sites sites(const Addresses& at) {
    Sites s;
    for (size_t i = 0; i < s.size(); ++i) s[i] = kNumbers[i].site(at[i]);
    return s;
}

// ---- who else reads a handle ----
// The signatures find the five readers and the one maker that are known. This looks for all there are: a handle's place is cut out with
// 0xfff, its other half with a shift by 12, and a record of 0x38 bytes is looked up with it. A sixth reader, or a second maker, in a new
// game would go on reading 12 bits, so then the room must stay as it is.
struct Picture {
    std::vector<uintptr_t> readers, makers;  // where the mask's number stands
    bool operator==(const Picture&) const = default;
};
// How the compiler writes those steps is the same on seven clients: feedback_room_sigdb_test.py runs this over the code of each.
inline Picture sweep(const uint8_t* text, size_t size, uintptr_t base) {
    // kiln-game-value: not a game value: the compiler's factor for it
    constexpr uint8_t kPer38[] = {0x25, 0x49, 0x92, 0x24, 0x49, 0x92, 0x24, 0x49};  // a distance in bytes, divided by 0x38
    // kiln-game-value: not a game value: how far around the mask the other steps are looked for
    constexpr size_t kBefore = 0x30, kAfter = 0x60, kNear = 0x40;
    const auto shift12 = [&](size_t i, uint8_t low, uint8_t high) { return text[i] == 0xc1 && text[i + 1] >= low && text[i + 1] <= high && text[i + 2] == 12; };
    const auto any = [&](size_t from, size_t to, size_t length, auto&& here) {
        for (size_t i = from; i + length <= std::min(to, size); ++i)
            if (here(i)) return true;
        return false;
    };
    Picture p;
    for (size_t i = 2; i + 4 <= size; ++i) {
        if (text[i + 1] != 0x0f && text[i + 1] != 0xff) continue;
        uint32_t number;
        std::memcpy(&number, text + i, sizeof number);
        if (number != place_mask(kStock) && number != times_mask(kStock)) continue;
        const bool and_long = text[i - 2] == 0x81 && text[i - 1] >= 0xe0 && text[i - 1] <= 0xe7, and_eax = text[i - 1] == 0x25;
        if (number == times_mask(kStock)) {
            if (and_long && any(i + 4, i + 4 + kNear, 3, [&](size_t k) { return shift12(k, 0xe0, 0xe7); }) &&
                any(i < kNear ? 0 : i - kNear, i, sizeof kPer38, [&](size_t k) { return !std::memcmp(text + k, kPer38, sizeof kPer38); }))
                p.makers.push_back(base + i);
        } else if (and_long || and_eax) {
            const size_t from = i < kBefore ? 0 : i - kBefore, to = i + 4 + kAfter;
            if (any(from, to, 3, [&](size_t k) { return shift12(k, 0xe8, 0xef) || shift12(k, 0xf8, 0xff); }) &&
                any(from, to, 3, [&](size_t k) { return text[k] == 0x6b && text[k + 2] == 0x38; }))
                p.readers.push_back(base + i);
        }
    }
    return p;
}
// The same picture from the signatures.
inline Picture known(const Addresses& at) {
    Picture p;
    for (size_t i = 0; i < kNumbers.size(); ++i) {
        if (kNumbers[i].part == Part::PlaceMask) p.readers.push_back(at[i] + kNumbers[i].at);
        if (kNumbers[i].part == Part::TimesMask) p.makers.push_back(at[i] + kNumbers[i].at);
    }
    std::sort(p.readers.begin(), p.readers.end());
    return p;
}

// ---- the one moment ----
// The cache's constructor with the larger number: no cache yet, so no handle and nobody in the code that reads one. All 18 or none, and the
// setting with them. game(): the constructor, or whoever else changes its settings. why: it stayed as it was.
constexpr size_t kPlacesAt = 0x60;  // kiln-game-value: sigdb assets/feedback_room.places_at
class Room {
public:
    template <class Game>
    void* make(PatchTarget& target, const Addresses& at, void* settings, Game game, const char** why) {
        uint32_t asked = 0;
        uint8_t* field = settings ? static_cast<uint8_t*>(settings) + kPlacesAt : nullptr;
        if (field) std::memcpy(&asked, field, sizeof asked);
        *why = asked != kStock ? "the game asks for another number than expected" : raised_ ? nullptr : raise(target, at);
        if (*why) return game();
        raised_ = true;
        // The settings are a local of the one caller, read only in this call.
        std::memcpy(field, &kLarge, sizeof kLarge);
        void* cache = game();
        std::memcpy(field, &asked, sizeof asked);
        return cache;
    }

private:
    // Each number is written once as it is and given back, the way the change goes. So whoever refuses one does it before any says 14 bits.
    static const char* rehearse(PatchTarget& target, const Sites& s) {
        for (const PatchSite& site : s) {
            std::array<uint8_t, 4> live{};
            if (!target.read_bytes(site.address, live.data(), site.width) || std::memcmp(live.data(), site.original.data(), site.width))
                return "the game's code reads otherwise";
        }
        for (const PatchSite& site : s) {
            KilnHandle handle = 0;
            if (!target.apply_patch(site.address, site.original.data(), site.width, &handle) || !target.revert_patch(handle)) return "a change was refused";
        }
        return nullptr;
    }
    static const char* raise(PatchTarget& target, const Addresses& at) {
        const Sites s = sites(at);
        if (const char* why = rehearse(target, s)) return why;
        std::array<KilnHandle, kNumbers.size()> handles{};
        switch (PatchGroup::apply(target, s.data(), s.size(), handles.data(), false).status) {
        case PatchStatus::Installed: return nullptr;
        case PatchStatus::ReadFailed:
        case PatchStatus::ForeignOrDiffers: return "the game's code reads otherwise";
        case PatchStatus::RollbackFailed: {
            // While the last number lets more lists in, the others before it do too, and there has to be memory for them.
            uint32_t most = 0;
            if (target.read_bytes(s.back().address, &most, sizeof most) && most == value(Part::Free, kLarge)) return nullptr;
            return "a change failed and could not be taken back";
        }
        default: return "a change was refused";
        }
    }
    bool raised_ = false;  // the code says 14 bits from now on, and so must every cache
};

using shapes::number;
inline std::string counted(const Lists& l) {
    return "texture feedback lists: " + number(l.different()) + (l.doubt() ? " or more (not all could be counted)" : "") + " different ones in this start, the game alone has " +
           number(kGameLists);
}
inline std::string made_line(const char* why) {
    return why ? std::string("texture feedback lists: the game's ") + number(kStock - 1) + " stay, " + why
               : "texture feedback lists: room for " + number(kLarge - 1) + " at once instead of the game's " + number(kStock - 1);
}
}  // namespace ka::feedback_room
