// SPDX-License-Identifier: MIT
// gate: binder assets (the renderer's streamed texture cache, checked by assets.stream_room)
// Room for more streamed textures (kiln#536). The game makes its cache for 16,384 places, place zero kept free, and ends the
// start at one texture too many. All tables of the cache come from one number in the settings its constructor gets. So when a
// start needs more, that number says 20,480 for the length of the one call. No table, list or resource is changed afterwards.
// Nothing here writes, hooks or logs while the textures fit the game's own room. See docs/re/texture-shapes.md.
// Pure: the game's memory and functions come in as callbacks. Host test tests/test_stream_room.cpp; stream_room.cpp is the glue.
#pragma once

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <unordered_set>

#include "stream_shapes.h"

namespace ka::texture_room {

// kiln-game-value: sigdb assets/stream_room.places. Two sizes only. The larger one leaves the images behind it enough for
// everybody who takes some later, and is a whole number of pages of shape rows.
constexpr uint32_t kStock = shapes::kTextures, kLarge = 20480;
static_assert(kLarge % shapes::kPage == 0);
// The pool behind the cache names its elements, two for each place, by the low 16 bits of a handle and needs a power of two.
constexpr uint32_t kLargePool = std::bit_ceil(kLarge);
static_assert(kLargePool * 2 == 0x10000);
// Textures a start may still get after the count: with fewer places free than this, the larger size.
constexpr uint32_t kSpare = 256;

// ---- the count ----
// The eight resource types the game's boot list is made from, and where each keeps its streamed textures.
// kiln-game-value: sigdb assets/StreamList.type_* and assets/stream_list.*, compared before the first use.
struct Walk {
    const char* name;  // of the sigdb entries
    uint32_t type;
    bool inline_;       // the textures themselves stand at these places, no array
    uint8_t at;         // of the texture inside an entry of an array
    uint8_t count;
    std::array<uint16_t, 4> places;
};
constexpr uint32_t kEntry = 0x60;       // kiln-game-value: sigdb assets/stream_list.entry
constexpr uint32_t kDescriptor = 0x58;  // kiln-game-value: sigdb assets/stream_list.cards_b less assets/stream_list.cards_a
constexpr size_t kHash = 8;             // kiln-game-value: sigdb assets/StreamRegister reads the content at descriptor+8
// kiln-game-value: sigdb assets/StreamList.type_* and assets/stream_list.*
constexpr std::array<Walk, 8> kWalks{{
    {"blending", 0xbea8708a, false, 0, 1, {0x20}},
    {"cards", 0x0f2c8a96, true, 0, 4, {0x10, 0x68, 0xc0, 0x118}},
    {"decal", 0x519eff77, false, 0, 1, {0x1c}},
    {"scatter", 0xad4d5bf7, false, 0, 3, {0x1c, 0x48, 0x74}},
    {"gi", 0x33ce35ab, false, 0, 1, {0x1c}},
    {"material", 0xaee1894b, false, 8, 1, {0x10}},
    {"terrain", 0xebdb76f1, false, 0, 3, {0x1c, 0x48, 0x74}},
    {"mixed", 0xdbfc162c, false, 0, 4, {0x20, 0x4c, 0x78, 0xa4}},
}};
constexpr uint64_t kMostKeys = 1u << 20;

using shapes::Hash;
struct HashOf {
    size_t operator()(const Hash& h) const { return (size_t{h[1]} << 32) ^ (size_t{h[2]} << 16) ^ h[3] ^ h[0]; }
};

// Every content hash the boot list will hold, once. doubt: something could not be read, so there may be more.
class Count {
public:
    uint32_t textures() const { return static_cast<uint32_t>(seen_.size()); }
    bool doubt() const { return doubt_; }
    void unsure() { doubt_ = true; }

    void resource(const Walk& w, const uint8_t* data, uint64_t size) {
        if (!data) return unsure();
        for (uint8_t i = 0; i < w.count; ++i) {
            const uint64_t field = w.places[i];
            if (w.inline_) {
                if (field + kDescriptor > size) unsure();
                else texture(data + field);
                continue;
            }
            if (field + 8 > size) {
                unsure();
                continue;
            }
            int32_t offset;
            uint32_t n;
            std::memcpy(&offset, data + field, sizeof offset);
            std::memcpy(&n, data + field + 4, sizeof n);
            if (!n) continue;
            const int64_t start = static_cast<int64_t>(field) + offset;
            if (!offset || start < 0 || static_cast<uint64_t>(start) > size || n > (size - static_cast<uint64_t>(start)) / kEntry) {
                unsure();
                continue;
            }
            for (uint32_t e = 0; e < n; ++e) texture(data + start + uint64_t{e} * kEntry + w.at);
        }
    }

private:
    void texture(const uint8_t* descriptor) {
        Hash h;
        std::memcpy(h.data(), descriptor + kHash, sizeof h);
        if (h[0]) seen_.insert(h);  // the game skips an empty one
    }
    std::unordered_set<Hash, HashOf> seen_;
    bool doubt_ = false;
};

// As the game goes through them, before it does. list(type, &keys, &n): the 32-byte keys of a type; data(key, &bytes, &size).
// more: others who count something in the same resources (material_room.h), each told of every one and of every doubt.
template <class List, class Data, class... More>
Count count(List list, Data data, More&... more) {
    Count c;
    const auto unsure = [&] { c.unsure(), (more.unsure(), ...); };
    for (const Walk& w : kWalks) {
        const uint8_t* keys = nullptr;
        uint64_t n = 0;
        if (!list(w.type, &keys, &n) || n > kMostKeys || (n && !keys)) {
            unsure();
            continue;
        }
        for (uint64_t i = 0; i < n; ++i) {
            const uint8_t* bytes = nullptr;
            uint64_t size = 0;
            if (data(keys + i * 32, &bytes, &size)) c.resource(w, bytes, size), (more.resource(w, bytes, size), ...);
            else unsure();
        }
    }
    return c;
}

// Too large costs 5 MiB. Too small ends the start. So every doubt goes to the larger size.
constexpr uint32_t places_for(uint32_t textures, bool doubt) {
    return doubt || textures > kStock - 1 - kSpare ? kLarge : kStock;
}

// ---- what has to be free first ----
// Everybody takes image places out of one list of free stretches. The cache wants all of its own in one. What the game and Kiln
// take after it: the pair of 1,024, three texture loaders of 512 (Kiln's effect textures may ask twice), the UI and Kiln's first
// 128 overlay pictures. 1,024 more stay for whoever comes later.
constexpr uint32_t kUiImages = 8192;  // kiln-game-value: sigdb assets/stream_room.ui_images
constexpr uint32_t kOthers = 1024 + 3 * 512 + kUiImages + 128 + 1024;
constexpr uint32_t kMostImages = 32768;

struct FreeList {  // kiln-game-value: sigdb assets/stream_room.images and .free_*
    size_t images = 0, head = 0, next = 0, range = 0;
};
// The longest free stretch, 0 when the list doesn't read like one. read(address, out, bytes) -> bool never faults.
template <class Read>
uint32_t longest_stretch(uintptr_t device, const FreeList& at, Read read) {
    uintptr_t node = 0;
    if (!device || !read(device + at.images + at.head, &node, sizeof node)) return 0;
    uint32_t longest = 0;
    for (uint32_t i = 0; node; ++i) {
        uint32_t stretch[2];  // first, count
        uintptr_t next = 0;
        // No more stretches than images: more means a list that runs in a circle.
        if (i == kMostImages || !read(node + at.range, stretch, sizeof stretch) || !read(node + at.next, &next, sizeof next)) return 0;
        if (stretch[0] > kMostImages || stretch[1] > kMostImages - stretch[0]) return 0;
        if (stretch[1] > longest) longest = stretch[1];
        node = next;
    }
    return longest;
}

// The larger cache takes about 5.1 MiB more out of the renderer's own heap. A full one would not end the game (what it can't give
// comes from the general heap), but then the 5 MiB would be missing elsewhere. An unreadable heap is no reason to stay small.
constexpr uint64_t kHeapNeed = 32ull << 20;  // the larger cache as a whole is about 16 MiB, and as much again for what follows it
constexpr std::string_view kHeapName = "Game_Render";  // kiln-game-value: kept: read in client 27410447, ui/scene_memory.h
struct Heap {
    bool known = false;
    uint64_t used = 0, capacity = 0;
};
constexpr bool heap_has_room(const Heap& h) { return !h.known || (h.used <= h.capacity && h.capacity - h.used >= kHeapNeed); }

// ---- the three calls ----
// Host: the game's functions behind Kiln's hooks, and what the guard looks at.
//   void* make(void* allocator, void* settings)            the cache's constructor
//   void* pool(void* allocator, uint32_t n)                its pool's constructor
//   uint64_t take(void* device, uint8_t kind, uint32_t n)  {first image, count}; 0: no stretch is long enough
//   uint32_t free_images(uintptr_t device)                 longest_stretch()
//   Heap heap(void* allocator)
//   bool& inside()                                         this thread is in the larger constructor
struct Layout {  // kiln-game-value: sigdb assets/stream_room.places_at, .map, .map_limit
    size_t places_at = 0x50, map = 0xf88, map_limit = 0x50;
};
struct Made {
    uint32_t places = kStock;   // what this cache really holds, place zero included: the one live number
    const char* why = nullptr;  // it stayed small
    Heap heap;
};

template <class Host>
class Cache {
public:
    Cache(Host& host, const Layout& at) : host_(host), at_(at) {}

    void* make(void* allocator, void* settings, Made* made) {
        *made = {};
        uint8_t* field = nullptr;
        uint32_t asked = 0;
        uintptr_t device = 0;
        if (settings) {
            field = static_cast<uint8_t*>(settings) + at_.places_at;
            std::memcpy(&asked, field, sizeof asked);
            std::memcpy(&device, settings, sizeof device);  // settings+0, sigdb @assets/StreamCacheCreate.device
        }
        if (asked != kStock) made->why = "the game asks for another number than expected";
        else if (host_.free_images(device) < kLarge + kOthers) made->why = "too few image places are free in one stretch";
        else if (made->heap = host_.heap(allocator); !heap_has_room(made->heap)) made->why = "the renderer's memory is nearly full";
        if (made->why) return host_.make(allocator, settings);

        // The settings are a local of the one caller, read only in this call.
        smaller_range_ = false;
        host_.inside() = true;
        std::memcpy(field, &kLarge, sizeof kLarge);
        void* cache = host_.make(allocator, settings);
        std::memcpy(field, &asked, sizeof asked);
        host_.inside() = false;
        made->places = kLarge;
        if (smaller_range_) {
            // The tables are larger than the range of images: the map, which the game asks for every new texture, stops at the range's end.
            uint32_t limit = 0;
            uint8_t* at = static_cast<uint8_t*>(cache) + at_.map + at_.map_limit;
            if (cache) std::memcpy(&limit, at, sizeof limit);
            if (limit == kLarge) std::memcpy(at, &kStock, sizeof kStock);
            made->places = kStock;
            made->why = "the graphics device gave no range for the larger number";
        }
        return cache;
    }

    void* pool(void* allocator, uint32_t n) { return host_.pool(allocator, host_.inside() && n == kLarge ? kLargePool : n); }

    uint64_t take(void* device, uint8_t kind, uint32_t n) {
        const uint64_t range = host_.take(device, kind, n);
        // The constructor stores the answer unchecked. {0, 0} would put every texture over somebody else's images.
        if (range >> 32 || !host_.inside() || n != kLarge) return range;
        smaller_range_ = true;
        return host_.take(device, kind, kStock);
    }

private:
    Host& host_;
    Layout at_;
    bool smaller_range_ = false;
};

// Puts the parts in, all or none. Steps: rows(n) -> bool (Kiln's shape rows, before the game allocates them), hook(i) -> bool,
// unhook(i). The cache's own hook is the last one in: without it the other two let everything through as it is.
enum Hook { kPoolHook, kRangeHook, kCacheHook, kHooks };
template <class Steps>
const char* raise(Steps& s) {
    if (!s.rows(kLarge)) return "the rows for their shapes can't grow";
    for (int i = 0; i < kHooks; ++i) {
        if (s.hook(i)) continue;
        while (i--) s.unhook(i);
        s.rows(kStock);  // when this fails too, the rows are only more than needed
        return "a hook is missing";
    }
    return nullptr;
}

using shapes::number;
using shapes::usable_textures;
inline std::string counted(const Count& c) {
    return "streamed textures: " + number(c.textures()) + (c.doubt() ? " or more (not all could be counted)" : "") + " for the game's " + number(usable_textures());
}
inline std::string made_line(const Made& m) {
    std::string s = m.places == kLarge ? "streamed textures: room for " + number(usable_textures(kLarge)) + " instead of the game's " + number(usable_textures())
                                       : "streamed textures: the game's " + number(usable_textures()) + " stay, " + (m.why ? m.why : "unknown");
    if (m.heap.known) s += " (renderer memory before it: " + number(m.heap.used >> 20) + " of " + number(m.heap.capacity >> 20) + " MiB)";
    return s;
}
}  // namespace ka::texture_room
