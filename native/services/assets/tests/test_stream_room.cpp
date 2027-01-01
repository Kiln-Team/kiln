// SPDX-License-Identifier: MIT
// stream_room.h over a model of the game's texture cache: its tables, its one range of images, its map and its pool, made as
// client 27410447 makes them. No game file, no graphics card.
#include "../stream_room.h"

#include <cassert>
#include <cstdio>
#include <map>
#include <memory>
#include <stdexcept>
#include <vector>

using namespace ka::texture_room;

template <class T>
void put(uint8_t* p, T v) { std::memcpy(p, &v, sizeof v); }
template <class T>
T get(const uint8_t* p) {
    T v;
    std::memcpy(&v, p, sizeof v);
    return v;
}

// ---- the count ----
struct Resources {
    struct One {
        std::vector<uint8_t> bytes;
        bool readable = true;
    };
    std::map<uint32_t, std::vector<One>> of;
    std::map<uint32_t, std::vector<uint8_t>> keys;
    uint32_t broken_type = 0;
    uint32_t asked = 0;

    static void descriptor(uint8_t* at, uint32_t id) { put(at + 8, Hash{id ? 1000 + id : 0, id, 7, 9}); }
    // A resource with one array of these textures in its given place, the others empty.
    One array(const Walk& w, const std::vector<uint32_t>& ids, size_t which = 0) {
        One r;
        r.bytes.resize(0x200 + ids.size() * kEntry);
        put<int32_t>(r.bytes.data() + w.places[which], static_cast<int32_t>(0x200 - w.places[which]));
        put<uint32_t>(r.bytes.data() + w.places[which] + 4, static_cast<uint32_t>(ids.size()));
        for (size_t i = 0; i < ids.size(); ++i) descriptor(r.bytes.data() + 0x200 + i * kEntry + w.at, ids[i]);
        return r;
    }
    Count run() {
        keys.clear();
        for (auto& [type, all] : of) {
            auto& k = keys[type];
            k.resize(all.size() * 32);
            for (size_t i = 0; i < all.size(); ++i) put(k.data() + i * 32, type), put(k.data() + i * 32 + 4, static_cast<uint32_t>(i));
        }
        return count(
            [&](uint32_t type, const uint8_t** k, uint64_t* n) {
                ++asked;
                *k = keys[type].data();
                *n = of[type].size();
                return type != broken_type;
            },
            [&](const uint8_t* key, const uint8_t** bytes, uint64_t* size) {
                const One& r = of[get<uint32_t>(key)][get<uint32_t>(key + 4)];
                *bytes = r.bytes.data();
                *size = r.bytes.size();
                return r.readable;
            });
    }
};

void counting() {
    Resources r;
    assert(r.run().textures() == 0 && !r.run().doubt());
    // Every type and every array of it is seen, whoever brought the resource. The same content twice is one texture, an empty one is none.
    uint32_t id = 1, want = 0;
    for (const Walk& w : kWalks) {
        if (w.inline_) {
            Resources::One four;
            four.bytes.resize(0x118 + kDescriptor);
            for (int i = 0; i < 4; ++i) Resources::descriptor(four.bytes.data() + w.places[i], id++);
            r.of[w.type].push_back(four);
            want += 4;
            continue;
        }
        for (size_t i = 0; i < w.count; ++i) {
            r.of[w.type].push_back(r.array(w, {id, id + 1, 1, 0}, i));
            id += 2;
            want += 2;
        }
    }
    r.asked = 0;
    Count c = r.run();
    assert(r.asked == 8 && c.textures() == want && want == 4 + 2 * 14 && !c.doubt());

    // Whatever can't be read makes the count unsure, and never reads outside the resource.
    const Walk& w = kWalks[0];
    const auto broken = [&](auto change) {
        Resources::One bad = r.array(w, {5000, 5001});
        change(bad);
        // Of its own size exactly, so that the sanitizer sees one byte too far.
        bad.bytes = std::vector<uint8_t>(bad.bytes.begin(), bad.bytes.end());
        Resources one;
        one.of[w.type].push_back(bad);
        return one.run();
    };
    assert(!broken([](auto&) {}).doubt());
    assert(broken([](auto& b) { b.readable = false; }).doubt());
    assert(broken([](auto& b) { b.bytes.pop_back(); }).doubt());
    assert(broken([](auto& b) { b.bytes.resize(0x24); }).doubt());
    assert(broken([](auto& b) { b.bytes.clear(); }).doubt());
    assert(broken([&](auto& b) { put<uint32_t>(b.bytes.data() + w.places[0] + 4, 3u); }).doubt());
    assert(broken([&](auto& b) { put<uint32_t>(b.bytes.data() + w.places[0] + 4, 0xffffffffu); }).doubt());
    assert(broken([&](auto& b) { put<int32_t>(b.bytes.data() + w.places[0], -0x21); }).doubt());
    assert(broken([&](auto& b) { put<int32_t>(b.bytes.data() + w.places[0], 0x7fffffff); }).doubt());
    assert(broken([&](auto& b) { put<int32_t>(b.bytes.data() + w.places[0], 0); }).doubt());
    assert(!broken([&](auto& b) { put<uint64_t>(b.bytes.data() + w.places[0], 0); }).doubt());
    Resources cards;
    cards.of[kWalks[1].type].push_back({std::vector<uint8_t>(0x118 + kDescriptor - 1)});
    assert(cards.run().doubt());
    r.broken_type = kWalks[7].type;
    c = r.run();
    assert(c.doubt() && c.textures() == want - 8);  // the rest still counts

    // The decision.
    assert(places_for(0, false) == kStock && places_for(14169, false) == kStock && places_for(16127, false) == kStock);
    assert(places_for(16128, false) == kLarge && places_for(16383, false) == kLarge && places_for(16384, false) == kLarge);
    assert(places_for(20480, false) == kLarge && places_for(40000, false) == kLarge && places_for(0, true) == kLarge);
}

// ---- the game's cache ----
struct Device {
    struct Node {
        uintptr_t prev = 0, next = 0;
        uint32_t first, count;
    };
    static constexpr FreeList kAt{0x8d0, 0x50, 8, 0x10};
    std::vector<uint8_t> memory = std::vector<uint8_t>(0xa00);
    std::vector<std::unique_ptr<Node>> nodes;
    std::vector<std::pair<uint32_t, uint32_t>> taken;
    uint32_t refuse_from = UINT32_MAX;  // a device that changed its mind after the guard looked

    explicit Device(std::vector<std::pair<uint32_t, uint32_t>> free = {{8, 32760}}) {
        for (auto [first, n] : free) nodes.push_back(std::make_unique<Node>(Node{0, 0, first, n}));
        link();
    }
    uintptr_t self() const { return reinterpret_cast<uintptr_t>(memory.data()); }
    void link() {
        put<uintptr_t>(memory.data() + kAt.images + kAt.head, nodes.empty() ? 0 : reinterpret_cast<uintptr_t>(nodes[0].get()));
        for (size_t i = 0; i < nodes.size(); ++i) nodes[i]->next = i + 1 < nodes.size() ? reinterpret_cast<uintptr_t>(nodes[i + 1].get()) : 0;
    }
    uint64_t take(uint32_t n) {  // 8c3410: the smallest stretch that holds it
        Node* best = nullptr;
        for (auto& node : nodes)
            if (n < refuse_from && node->count >= n && (!best || node->count < best->count)) best = node.get();
        if (!best) return 0;
        const uint32_t first = best->first;
        best->first += n;
        best->count -= n;
        taken.push_back({first, n});
        return uint64_t{n} << 32 | first;
    }
};

struct Renderer {
    std::vector<uint8_t> cache = std::vector<uint8_t>(0x1418);
    uint32_t places = 0, records = 0;
    uint64_t buckets = 0, elements = 0;
    uint32_t first = 0, images = 0;
    std::vector<uint32_t> users;  // of an image place

    // b4670 and bc020: a new texture gets the next place, or the start ends.
    void add(Device& d) {
        uint8_t* count = cache.data() + 0xf88 + 0x54;
        const uint32_t place = get<uint32_t>(count);
        if (place >= get<uint32_t>(cache.data() + 0xf88 + 0x50)) throw std::runtime_error("too many streamed textures");
        put(count, place + 1);
        assert(place < records && place < buckets / 2 && place <= 0xffff);
        // Its image goes into the range, and into nobody else's.
        const uint32_t image = first + place;
        assert(place < images);
        for (auto [start, n] : d.taken) assert((start == first && n == images) || image < start || image >= start + n);
    }
};

struct Game {
    Device* device;
    Renderer* renderer;
    Cache<Game>* hooked = nullptr;  // the calls inside the constructor go through Kiln's hooks
    Heap fill;
    bool in = false;
    std::vector<uint32_t> asked_range, asked_pool;
    uint32_t seen = 0;

    Game(Device* d, Renderer* r) : device(d), renderer(r) {}
    bool& inside() { return in; }
    Heap heap(void*) { return fill; }
    uint32_t free_images(uintptr_t d) {
        return longest_stretch(d, Device::kAt, [](uintptr_t at, void* out, size_t n) { return std::memcpy(out, reinterpret_cast<void*>(at), n), true; });
    }
    uint64_t take(void*, uint8_t kind, uint32_t n) {
        assert(!kind);
        asked_range.push_back(n);
        return device->take(n);
    }
    void* pool(void*, uint32_t n) {  // 1870ed: twice as many elements, one chunk, a mask for the number
        asked_pool.push_back(n);
        renderer->elements = uint64_t{n} * 2;
        assert(std::has_single_bit(renderer->elements) && renderer->elements <= 0x10000);
        return &renderer->elements;
    }
    void* make(void* allocator, void* settings) {  // b5ee0, every read of settings+0x50
        const auto* s = static_cast<const uint8_t*>(settings);
        const auto n = [&] { return get<uint32_t>(s + 0x50); };
        Renderer& r = *renderer;
        seen = n();
        device->take(1024);
        r.buckets = std::bit_ceil(n()) * 2ull;
        put(r.cache.data() + 0xf88 + 0x50, n());
        r.records = n();
        const uint64_t range = hooked->take(get<void*>(s), 0, n());
        r.first = static_cast<uint32_t>(range);
        r.images = static_cast<uint32_t>(range >> 32);
        hooked->pool(allocator, n());
        r.places = n();
        put<uint32_t>(r.cache.data() + 0xf88 + 0x54, 1);  // place zero
        return r.cache.data();
    }
};

struct Start {
    Device device;
    Renderer renderer;
    Game game{&device, &renderer};
    Cache<Game> cache{game, Layout{}};
    std::vector<uint8_t> settings = std::vector<uint8_t>(0x68, 0xee);
    Made made;

    explicit Start(Device d = Device{}) : device(std::move(d)) {
        game.hooked = &cache;
        put(settings.data(), device.memory.data());
        put<uint32_t>(settings.data() + 0x50, kStock);
    }
    void run() {
        const auto before = settings;
        void* made_at = cache.make(nullptr, settings.data(), &made);
        assert(made_at == renderer.cache.data() && settings == before && !game.in);
    }
    void fill(uint32_t textures) {
        for (uint32_t i = 0; i < textures; ++i) renderer.add(device);
        bool ended = false;
        try {
            renderer.add(device);
        } catch (const std::runtime_error&) {
            ended = true;
        }
        assert(ended);
    }
};

void cache() {
    {
        Start s;
        s.run();
        assert(s.made.places == kLarge && !s.made.why && s.game.seen == kLarge && s.renderer.places == kLarge && s.renderer.elements == 0x10000);
        assert(s.renderer.first == 1032 && s.renderer.images == kLarge && s.renderer.buckets == 65536);
        // The ones behind it: two loaders, a third for effects asked twice, the UI, and Kiln's overlay pictures.
        for (uint32_t n : {512u, 512u, kUiImages, 512u, 128u}) assert(s.device.take(n));
        s.fill(20479);
        assert(made_line(s.made) == "streamed textures: room for 20,479 instead of the game's 16,383");
        // Outside the constructor both hooks let everything through, the large number too.
        assert(s.cache.take(nullptr, 0, 512) >> 32 == 512 && s.game.asked_range.back() == 512);
        const auto asked = s.game.asked_range.size();
        assert(!s.cache.take(nullptr, 0, kLarge) && s.game.asked_range.size() == asked + 1);
        s.cache.pool(nullptr, 64);
        assert(s.game.asked_pool.back() == 64);
    }
    const auto stays = [](Start& s, const char* why) {
        s.run();
        assert(s.made.places == kStock && std::string_view(s.made.why) == why);
        assert(s.game.seen == kStock && s.renderer.elements == 0x8000 && s.renderer.buckets == 32768);
        assert(s.game.asked_range == std::vector<uint32_t>{kStock} && s.game.asked_pool == std::vector<uint32_t>{kStock});
    };
    {  // one image too few in one stretch, however many there are in all
        Start s{Device{{{8, kLarge + kOthers - 1}, {32760, 8}}}};
        stays(s, "too few image places are free in one stretch");
        s.fill(16383);
        Start fits{Device{{{8, 5}, {20, kLarge + kOthers}}}};
        fits.run();
        assert(fits.made.places == kLarge && fits.renderer.first == 20 + 1024);
    }
    // What the renderer's heap can't give comes out of the general one (8c305e). Staying small would end the start that needs more.
    for (uint64_t used : {uint64_t{0}, uint64_t{419} << 20, uint64_t{450} << 20}) {
        Start s;
        s.game.fill = {true, used, 450ull << 20};
        s.run();
        assert(s.made.places == kLarge && !s.made.why);
        s.fill(20479);
        assert(made_line(s.made) == "streamed textures: room for 20,479 instead of the game's 16,383 (renderer memory before it: " +
                                        std::to_string(used >> 20) + " of 450 MiB)");
    }
    {
        Start s;
        put<uint32_t>(s.settings.data() + 0x50, 8192);
        s.run();
        assert(s.made.places == kStock && s.made.why && s.game.seen == 8192);
    }
    {  // The range is refused all the same: the game's own number again, and the map ends the start before a texture leaves the range.
        Start s;
        s.device.refuse_from = kLarge;
        s.run();
        assert(s.made.places == kStock && s.made.why && s.game.asked_range == (std::vector<uint32_t>{kLarge, kStock}));
        assert(s.renderer.first == 1032 && s.renderer.images == kStock && get<uint32_t>(s.renderer.cache.data() + 0xf88 + 0x50) == kStock);
        s.device.refuse_from = UINT32_MAX;
        for (uint32_t n : {512u, 512u, kUiImages}) assert(s.device.take(n));
        s.fill(16383);
        // The next one is asked from the start again.
        Renderer second;
        s.game.renderer = &second;
        s.device = Device{};
        put(s.settings.data(), s.device.memory.data());
        void* at = s.cache.make(nullptr, s.settings.data(), &s.made);
        assert(at == second.cache.data() && s.made.places == kLarge && !s.made.why);
    }
}

void free_list() {
    const auto longest = [](const Device& d, auto read) { return longest_stretch(d.self(), Device::kAt, read); };
    const auto plain = [](uintptr_t at, void* out, size_t n) { return std::memcpy(out, reinterpret_cast<void*>(at), n), true; };
    assert(longest(Device{}, plain) == 32760 && longest(Device{{{8, 100}, {200, 300}, {600, 5}}}, plain) == 300 && longest(Device{{}}, plain) == 0);
    assert(longest_stretch(0, Device::kAt, plain) == 0);
    Device circle{{{8, 100}, {200, 300}}};
    circle.nodes[1]->next = reinterpret_cast<uintptr_t>(circle.nodes[0].get());
    assert(longest(circle, plain) == 0);
    assert(longest(Device{{{8, 32761}}}, plain) == 0 && longest(Device{{{40000, 1}}}, plain) == 0 && longest(Device{{{8, 0xffffffff}}}, plain) == 0);
    for (int ok = 0; ok < 5; ++ok) {  // each read failing once
        int left = ok;
        Device two{{{8, 100}, {200, 300}}};
        assert(longest(two, [&](uintptr_t at, void* out, size_t n) { return left-- > 0 && plain(at, out, n); }) == 0);
    }
}

// 187e2c: a handle of the pool is generation << 16 | element, and the element is looked up again through a mask of 2 N - 1.
void pool() {
    const auto aliases = [](uint32_t n) {
        uint32_t wrong = 0;
        for (uint32_t element = 0; element < 2 * n; ++element)
            wrong += element > 0xffff || (element & (2 * n - 1)) != element;
        return wrong;
    };
    assert(!aliases(kStock) && !aliases(kLargePool) && aliases(kLarge) && aliases(kLargePool * 2));
    // Filled, emptied and filled again: no handle is 0, none is there twice, and the last element is used.
    std::vector<uint32_t> generation(2 * kLargePool), free;
    std::unordered_set<uint32_t> live;
    uint32_t fresh = 0;
    const auto take = [&]() -> uint32_t {
        uint32_t e;
        if (!free.empty()) e = free.back(), free.pop_back();
        else if (fresh < generation.size()) e = fresh++;
        else return 0;
        generation[e] = ((generation[e] & 0xfffe) | 1) & 0xffff;
        return generation[e] << 16 | e;
    };
    for (int round = 0; round < 3; ++round) {
        live.clear();
        for (size_t i = 0; i < generation.size(); ++i) {
            const uint32_t h = take();
            assert(h && live.insert(h).second);
        }
        assert(!take());
        for (uint32_t h : live) generation[h & 0xffff] += 1, free.push_back(h & 0xffff);
    }
    assert(fresh == 0x10000);
}

void all_or_nothing() {
    struct Parts {
        int fail = -1;  // 0: the rows, 1 to 3: the hooks
        uint32_t rows_ = kStock;
        std::vector<int> in;
        bool rows(uint32_t n) { return (fail || n == kStock) && (rows_ = n, true); }
        bool hook(int i) { return fail != i + 1 && (in.push_back(i), true); }
        void unhook(int i) {
            assert(in.back() == i);
            in.pop_back();
        }
    };
    Parts all;
    assert(!raise(all) && all.rows_ == kLarge && all.in == (std::vector<int>{kPoolHook, kRangeHook, kCacheHook}));
    for (int fail = 0; fail <= kHooks; ++fail) {
        Parts p;
        p.fail = fail;
        assert(raise(p) && p.in.empty() && p.rows_ == kStock);
    }
}

int main() {
    counting();
    cache();
    free_list();
    pool();
    all_or_nothing();
    Count c;
    c.unsure();
    assert(counted(c) == "streamed textures: 0 or more (not all could be counted) in this start, the game has room for 16,383");
    std::puts("PASS assets.stream_room: the count, both sizes, a refused range, a full heap that costs nothing, and every part missing once");
}
