// SPDX-License-Identifier: MIT
// material_room.h over a model of the game's material system, made from its settings as client 27410447 makes it (cf8e0). No game file.
#include "../material_room.h"

#include <cassert>
#include <cstdio>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <vector>

using namespace ka::material_room;
namespace tr = ka::texture_room;

template <class T>
void put(uint8_t* p, T v) { std::memcpy(p, &v, sizeof v); }
template <class T>
T get(const uint8_t* p) {
    T v;
    std::memcpy(&v, p, sizeof v);
    return v;
}

// ---- the count ----
// One walk over materials of these kinds and one texture each. broken: of this material nothing can be read.
struct Counted {
    tr::Count textures;
    Needs materials;
};
Counted count(const std::vector<uint8_t>& kinds, size_t broken = SIZE_MAX, uint32_t no_list = 0) {
    const Walk& material = tr::kWalks[5];
    assert(std::string_view(material.name) == "material");
    std::vector<uint8_t> keys(kinds.size() * 32), bytes(0x200);
    for (size_t i = 0; i < kinds.size(); ++i) put(keys.data() + i * 32, static_cast<uint32_t>(i));
    Counted c;
    c.textures = tr::count(
        [&](uint32_t type, const uint8_t** k, uint64_t* n) {
            *k = keys.data();
            *n = type == material.type ? kinds.size() : 0;
            return type != no_list;
        },
        [&](const uint8_t* key, const uint8_t** b, uint64_t* size) {
            const auto i = get<uint32_t>(key);
            bytes[0] = kinds[i];
            put<int32_t>(bytes.data() + material.places[0], 0x40);
            put<uint32_t>(bytes.data() + material.places[0] + 4, 1);
            put(bytes.data() + material.places[0] + 0x40 + material.at + tr::kHash, tr::Hash{i + 1, 2, 3, 4});
            *b = bytes.data();
            *size = bytes.size();
            return i != broken;
        },
        c.materials);
    return c;
}

void counting() {
    std::vector<uint8_t> kinds(300, kPbr);
    kinds.insert(kinds.end(), {kGrid, kGrid, 9, 10, 0, 2});
    Counted c = count(kinds);
    assert(c.textures.textures() == 306 && !c.textures.doubt() && c.materials.pbr == 300 && c.materials.grid == 2 && !c.materials.doubt);
    assert(!want(c.materials).more());
    // One that can't be read, or a list that can't be asked for: both counts are in doubt, whatever type it was.
    c = count(kinds, 7);
    assert(c.textures.doubt() && c.materials.doubt && c.materials.pbr == 299);
    for (const Walk& w : tr::kWalks) {
        c = count(kinds, SIZE_MAX, w.type);
        assert(c.textures.doubt() && c.materials.doubt);
    }
    // Only materials are counted, and an empty one is a doubt.
    Needs n;
    const uint8_t pbr = kPbr;
    n.resource(tr::kWalks[0], &pbr, 1);
    assert(!n.pbr && !n.doubt);
    n.resource(tr::kWalks[5], &pbr, 0);
    assert(!n.pbr && n.doubt);
}

Needs needs(uint32_t pbr, uint32_t grid, bool doubt = false) {
    Needs n;
    n.pbr = pbr, n.grid = grid, n.doubt = doubt;
    return n;
}

void decision() {
    const auto is = [](const Needs& n, uint32_t pbr, uint32_t grid) {
        const Want w = want(n);
        return w.pbr == pbr && w.grid == grid && w.more() == (pbr != 4096 || grid != 128);
    };
    assert(is(needs(3471, 0), 4096, 128));  // the clean game
    assert(is(needs(3840, 96), 4096, 128) && is(needs(3841, 96), 8192, 128) && is(needs(3840, 97), 4096, 1024) && is(needs(9000, 2000), 8192, 1024));
    assert(is(needs(0, 0, true), 8192, 1024));
    assert(counted(needs(4012, 3)) == "materials: 4,012 PBR and 3 grid materials for the game's 4,096 and 128");
    assert(counted(needs(1, 0, true)).find(" or more (not all could be counted)") != std::string::npos);
    assert(made_line({8192, 1024}, nullptr) == "materials: room for 8,192 PBR materials at once instead of the game's 4,096 and 1,024 grid materials instead of 128");
    assert(made_line({4096, 1024}, nullptr) == "materials: room for 1,024 grid materials instead of 128");
    assert(made_line({8192, 128}, "a hook is missing") == "materials: the game's room stays, a hook is missing");
}

// ---- the game's material system ----
struct System {
    struct Table {
        uint32_t blocks = 0;          // of its buffer
        std::vector<uint32_t> free;   // places, the last one is taken first
    };
    std::map<uint8_t, Table> tables;
    uint64_t records = 0;  // and the places of the map from ids to them
    std::map<uint32_t, uint32_t> place;  // of each material asked for, 0 while it waits

    explicit System(const uint8_t* settings) {
        const auto* kinds = get<const uint8_t*>(settings + 0x28);
        uint64_t sum = 0;
        for (uint64_t i = 0; i < get<uint64_t>(settings + 0x30); ++i) {
            const uint8_t* e = kinds + i * 0x18;
            const auto n = get<uint32_t>(e + 0x10);
            sum += n;
            Table& t = tables[e[0]];
            t.blocks = n + 1;
            for (uint32_t p = n; p; --p) t.free.push_back(p);
        }
        records = std::bit_ceil(sum);  // cfb59
    }
    bool add(uint32_t id, uint8_t kind) {  // false: its model is not drawn
        if (place.size() == records) throw std::runtime_error("the map from ids to records is full");  // d0a06
        uint32_t& p = place[id];
        Table& t = tables.at(kind);
        if (t.free.empty()) return false;
        p = t.free.back();
        t.free.pop_back();
        assert(p && p < t.blocks);  // its block lies in the buffer
        return true;
    }
};

struct Start {
    std::vector<uint8_t> settings = std::vector<uint8_t>(0x38, 0xee), kinds = std::vector<uint8_t>(6 * 0x18, 0xee);
    std::unique_ptr<System> system;
    const char* why = nullptr;
    bool room = true;
    uint32_t calls = 0;
    void* seen = nullptr;

    Start() {
        size_t i = 0;
        for (auto [kind, n] : kStock) {
            kinds[i * 0x18] = kind;
            put(kinds.data() + i * 0x18 + 0x10, n);
            ++i;
        }
        put(settings.data() + 0x28, kinds.data());
        put<uint64_t>(settings.data() + 0x30, 6);
    }
    void run(const Want& w) {
        const auto before = kinds, settings_before = settings;
        int allocator = 0;
        void* made = make(
            &allocator, settings.data(), w,
            [&](void* a, void* s) -> void* {
                assert(a == &allocator);
                ++calls;
                system = std::make_unique<System>(static_cast<const uint8_t*>(s));
                return system.get();
            },
            [&](void* a) { return seen = a, room; }, &why);
        // Whatever happened, the caller finds its own numbers again.
        assert(made == system.get() && calls == 1 && kinds == before && settings == settings_before);
    }
};

void tables() {
    {  // The game's own, for the model: 4,096 draw, the next one doesn't, and the map ends it at 8,192.
        Start s;
        s.room = false;
        s.run({8192, 1024});
        assert(std::string_view(s.why) == "the renderer's memory is nearly full" && s.system->records == 8192);
        for (uint32_t i = 0; i < 4096; ++i) assert(s.system->add(i, kPbr));
        for (uint32_t i = 4096; i < 8192; ++i) assert(!s.system->add(i, kPbr));
        bool ended = false;
        try {
            s.system->add(8192, kPbr);
        } catch (const std::runtime_error&) {
            ended = true;
        }
        assert(ended);
    }
    for (const Want w : {Want{8192, 1024}, Want{8192, 128}, Want{4096, 1024}}) {
        Start s;
        s.run(w);
        assert(!s.why && s.seen);
        uint32_t id = 0;
        std::set<uint32_t> places;
        for (uint32_t i = 0; i < w.pbr; ++i) {
            assert(s.system->add(id, kPbr));
            assert(places.insert(s.system->place[id++]).second);
        }
        assert(!s.system->add(id++, kPbr) && *places.rbegin() == w.pbr);
        for (uint32_t i = 0; i < w.grid; ++i) assert(s.system->add(id++, kGrid));
        assert(!s.system->add(id++, kGrid));
        for (uint8_t other : {5, 7, 9, 10}) {
            for (uint32_t i = 0; i < 128; ++i) assert(s.system->add(id++, other));
            assert(!s.system->add(id++, other));
        }
        assert(s.system->records == (w.pbr == 8192 ? kRecords : 8192u) && s.system->records >= w.pbr + w.grid + 512);
    }
    // Anything else than these six: the constructor runs as if Kiln weren't there.
    const auto stays = [](auto change) {
        Start s;
        change(s);
        s.run({8192, 1024});
        assert(std::string_view(s.why) == "the game asks for other numbers than expected" && !s.seen);
    };
    for (size_t i = 0; i < 6; ++i) {
        stays([i](Start& s) { s.kinds[i * 0x18] = 3; });
        stays([i](Start& s) { put<uint32_t>(s.kinds.data() + i * 0x18 + 0x10, 5000); });
    }
    stays([](Start& s) { put<uint64_t>(s.settings.data() + 0x30, 5); });
    const char* why = nullptr;
    assert(!make(nullptr, nullptr, {8192, 1024}, [](void*, void* s) { return s; }, [](void*) { return true; }, &why) && why);
}

int main() {
    counting();
    decision();
    tables();
    std::puts("PASS assets.material_room: one count for textures and materials, the decision, and the tables with every number");
}
