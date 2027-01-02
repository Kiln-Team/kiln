// SPDX-License-Identifier: MIT
// The count of stream_room.h, with that of material_room.h and feedback_room.h in it, over a real archive, with the lookups the client does (27410447: list 10a9dc0, key 10a9170 with the walk
// 10a69f0, data 10a8c60), and how long it takes. count_archive.py runs it: <index .kfc> <unpacked resources>.
#include "../../feedback_room.h"
#include "../../material_room.h"
#include "../../stream_room.h"

#include <chrono>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <vector>

using namespace ka::texture_room;
using Bytes = std::vector<uint8_t>;

Bytes file(const char* path) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    Bytes b(static_cast<size_t>(f.tellg()));
    f.seekg(0);
    f.read(reinterpret_cast<char*>(b.data()), static_cast<std::streamsize>(b.size()));
    return b;
}
template <class T>
struct Table {
    const T* at;
    uint32_t n;
};
struct Bucket {
    uint32_t first, count;
};
struct Key {
    uint32_t guid0, guid[3], type, part;
    uint64_t pad;
};
struct Value {
    uint32_t offset, size;
};
struct Bundle {
    uint32_t layout, first, count;
};

struct Archive {
    const Bytes& index;
    const Bytes& stream;
    template <class T>
    Table<T> table(size_t at) const {
        const auto* p = reinterpret_cast<const uint32_t*>(index.data() + at);
        return {reinterpret_cast<const T*>(index.data() + at + p[0]), p[1]};
    }
    Table<Bucket> buckets = table<Bucket>(0x58);
    Table<Key> keys = table<Key>(0x60);
    Table<Value> values = table<Value>(0x68);
    Table<Bucket> type_buckets = table<Bucket>(0x70);
    Table<uint32_t> types = table<uint32_t>(0x78);
    Table<Bundle> bundles = table<Bundle>(0x80);
    std::vector<Key> in_order;  // the client keeps this list at S+48

    Archive(const Bytes& i, const Bytes& s) : index(i), stream(s) {
        const auto order = table<uint32_t>(0x38);
        for (uint32_t k = 0; k < order.n; ++k) in_order.push_back(keys.at[order.at[k]]);
    }
    [[gnu::noinline]] bool list(uint32_t type, const uint8_t** out, uint64_t* n) const {
        *out = nullptr, *n = 0;
        const Bucket& b = type_buckets.at[(type_buckets.n - 1) & type];
        for (uint32_t i = b.first; i < b.first + b.count; ++i)
            if (types.at[i] == type) {
                *out = reinterpret_cast<const uint8_t*>(&in_order[bundles.at[i].first]);
                *n = bundles.at[i].count;
            }
        return true;
    }
    [[gnu::noinline]] uint32_t handle(const uint8_t* key) const {
        Key k;
        std::memcpy(&k, key, sizeof k);
        uint32_t h = k.guid0;
        for (uint32_t word : {k.type, k.part})
            for (int b = 0; b < 32; b += 8) h = (h ^ (word >> b & 0xff)) * 0x01000193;
        const Bucket& b = buckets.at[(buckets.n - 1) & h];
        for (uint32_t i = b.first; i < b.first + b.count; ++i)
            if (!std::memcmp(&keys.at[i], &k, 24)) return i + 1;
        return 0;
    }
    [[gnu::noinline]] bool data(uint32_t handle, const uint8_t** out, uint64_t* n) const {
        const Value& v = values.at[handle - 1];
        *out = stream.data() + v.offset;
        *n = v.size & 0xffffff;
        return true;
    }
};

int main(int argc, char** argv) {
    if (argc != 3) return 2;
    const Bytes index = file(argv[1]), stream = file(argv[2]);
    const Archive a(index, stream);
    uint64_t asked = 0;
    for (const Walk& w : kWalks) {
        const uint8_t* keys;
        uint64_t n;
        a.list(w.type, &keys, &n);
        asked += n;
        std::printf("%-9s %6llu resources\n", w.name, static_cast<unsigned long long>(n));
    }
    for (int run = 0; run < 6; ++run) {
        // Everything out of the processor's caches first, as at a start.
        Bytes other(run % 2 ? 0 : size_t{256} << 20, 1);
        ka::material_room::Needs materials;
        ka::feedback_room::Lists lists;
        const auto t0 = std::chrono::steady_clock::now();
        const Count c = count([&](uint32_t type, const uint8_t** k, uint64_t* n) { return a.list(type, k, n); },
                              [&](const uint8_t* key, const uint8_t** bytes, uint64_t* size) {
                                  const uint32_t h = a.handle(key);
                                  return h && a.data(h, bytes, size);
                              },
                              materials, lists);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        std::printf("%u textures%s, %llu resources asked, %.2f ms%s\n", c.textures(), c.doubt() ? " AND A DOUBT" : "", static_cast<unsigned long long>(asked), ms,
                    other.empty() ? "" : " (cold)");
        if (!run)
            std::printf("%u PBR and %u grid materials%s, %u different feedback lists%s\n", materials.pbr, materials.grid, materials.doubt ? " AND A DOUBT" : "",
                        lists.different(), lists.doubt() ? " AND A DOUBT" : "");
        if (c.doubt() || places_for(c.textures(), c.doubt()) != kStock || ka::material_room::want(materials).more() ||
            ka::feedback_room::more(lists.different(), lists.doubt(), false))
            return std::puts("FAIL: the game alone must fit its own room"), 1;
        if (lists.different() != ka::feedback_room::kGameLists) return std::puts("FAIL: kGameLists in feedback_room.h names another number of lists"), 1;
    }
    std::puts("PASS stream, material and feedback room: the game's own archive, counted whole and without a doubt");
}
