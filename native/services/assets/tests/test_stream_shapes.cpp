// SPDX-License-Identifier: MIT
// The real adapter with a 128-entry game map and a row writer that stamps each row.
#include "../stream_shapes.h"

#include <cassert>
#include <cstdio>

using namespace ka::shapes;

template <class T>
T get(const uint8_t* p) {
    T out;
    std::memcpy(&out, p, sizeof out);
    return out;
}
template <class T>
void put(uint8_t* p, T v) { std::memcpy(p, &v, sizeof v); }

struct Renderer {
    std::array<uint8_t, 0x78> header{};
    std::array<uint8_t, 32> bits{};
    std::array<Shape, 256> keys{};
    std::array<uint8_t, 256> values{};
    std::vector<uint8_t> rows = std::vector<uint8_t>(kBytes + sizeof(Page), 0xcc);
    Renderer() {
        put(header.data() + 0x10, rows.data());
        put(header.data() + 0x28, bits.data());
    }
    uint16_t load(Shape key, bool wide = true) {
        std::array<uint8_t, 0x108> texture;
        texture.fill(0x5a);
        put(texture.data() + 8, key);
        auto game = [&](uint8_t* table) -> uint8_t {
            auto count = get<uint32_t>(table + 0x74);
            auto* base = get<uint8_t*>(table + 0x10);
            auto* mask = get<uint8_t*>(table + 0x28);
            size_t at = key.width & 255;
            while (mask[at / 8] & (1 << (at % 8))) {
                if (keys[at] == key) return values[at];
                at = (at + 1) & 255;
            }
            assert(count < 128);  // stock misses beyond this point read through null
            keys[at] = key;
            mask[at / 8] |= 1 << (at % 8);
            put(base + count * 176, key);
            put(table + 0x74, count + 1);
            return values[at] = static_cast<uint8_t>(count);
        };
        const auto old = insert(header.data(), texture.data(), wide, game);
        const auto row = get<uint16_t>(texture.data() + 14);
        assert(old == row % 128);
        assert(get<Shape>(texture.data() + 8) == key && texture[16] == 0x5a && texture[0xd6] == 0x5a);
        assert(get<Shape>(rows.data() + row * 176) == key);
        assert(get<uint8_t*>(header.data() + 16) == rows.data());
        return row;
    }
};

void pages() {
    Renderer game, other;
    const auto shape = [](unsigned i) { return Shape{static_cast<uint16_t>(1 + i), 64, 7, 0x91}; };
    for (unsigned i = 0; i < 16384; ++i) {
        // The choice is always the exact requested shape, including the 129th and 257th.
        assert(game.load(shape(i)) == i);
    }
    for (unsigned i = 0; i < 16384; ++i) assert(get<Shape>(game.rows.data() + i * 176) == shape(i));
    assert(other.load(shape(1), false) == 0);
    assert(other.load(shape(1), false) == 0);
    assert(other.load(shape(2), false) == 1);

    Renderer repeated;
    for (unsigned i = 0; i < 128; ++i) {
        assert(repeated.load(shape(i)) == i);
        if (i != 127) assert(repeated.load(shape(i)) == i);
    }
    // First request on a fresh page can itself be a repeat. The old renderer rows are immutable.
    assert(repeated.load(shape(37)) == 128);
    assert(repeated.load(shape(37)) == 128);
    assert(get<Shape>(repeated.rows.data() + 37 * 176) == shape(37));
}

void census() {
    Census c;
    auto add = [&](Shape shape, uint32_t id, const char* name, uint32_t ranges = 0) {
        uint8_t descriptor[88]{};
        put(descriptor, shape);
        put(descriptor + 8, Hash{id ? 1024u : 0u, id, 42, 13});
        put(descriptor + 0x4c, ranges);
        c.note(descriptor, [&](const Hash& h, const uint8_t*) { assert(h[1] == id); return std::string(name); });
    };
    add({64, 64, 7, 0x91}, 0, "empty");
    add({64, 64, 7, 0x91}, 1, "pack1");
    add({64, 64, 7, 0x91}, 2, "pack2");
    add({64, 64, 7, 0x8f}, 3, "pack2");
    add({32, 64, 7, 0x91}, 4, "pack1");
    add({64, 32, 7, 0x91}, 5, "pack1");
    add({64, 32, 7, 0x91}, 6, "");  // also stock
    add({1024, 1024, 11, 0x91}, 7, "");
    add({1024, 1024, 12, 0x91}, 8, "pack1");
    add({512, 512, 10, 0x91}, 8, "same hash");
    add({512, 512, 10, 0x91}, 9, "no tail", 10);
    assert(c.textures == 9 && c.owners.size() == 6);
    assert(c.line(false) == "streamed texture shapes: 6/128 (game limit unchanged), game or unknown 2, pack1 +3, pack2 +1, 9/16383 texture hashes");
    for (uint32_t i = 0; i < 123; ++i) add({static_cast<uint16_t>(100 + i), 32, 1, 0x91}, 10 + i, "pack3");
    assert(!c.saturated());
    assert(c.line(true).find("129/16384 (game limit 128)") != std::string::npos);
    assert(c.line(true).find("[partial]") == std::string::npos);
    assert(c.line(false).find("pack3 +123") != std::string::npos);

    // Saturation boundary: 16,382 and 16,383 stay unsaturated; 16,384 and 16,385 mark partial and warn usable cap.
    Census cap;
    auto push = [&](uint32_t id, uint16_t w) {
        uint8_t descriptor[88]{};
        put(descriptor, Shape{w, 32, 7, 0x91});
        put(descriptor + 8, Hash{1024u, id, id ^ 0x5a5au, 13u});
        put(descriptor + 0x4c, uint32_t{0});
        cap.note(descriptor, [](const Hash&, const uint8_t*) { return std::string(); });
    };
    for (uint32_t i = 1; i <= 16382; ++i) push(i, 64);
    assert(cap.textures == 16382 && !cap.saturated());
    assert(cap.line(true) == "streamed texture shapes: 1/16384 (game limit 128), game or unknown 1, 16382/16383 texture hashes");
    push(16383, 64);
    assert(cap.textures == 16383 && !cap.saturated());
    assert(cap.line(true) == "streamed texture shapes: 1/16384 (game limit 128), game or unknown 1, 16383/16383 texture hashes");
    push(16384, 64);
    assert(cap.textures == 16384 && cap.saturated());
    assert(cap.line(true) ==
           "streamed texture shapes: 1/16384 (game limit 128) [partial], game or unknown 1, at least 16,384 texture hashes of 16,383 usable");
    assert(cap.line(false) ==
           "streamed texture shapes: 1/128 (game limit unchanged) [partial], game or unknown 1, at least 16,384 texture hashes of 16,383 usable");
    // Extra hashes past 16,384 are skipped safely and never add shapes past the saturated stop.
    push(16385, 128);
    assert(cap.textures == 16384 && cap.saturated() && cap.owners.size() == 1);
    assert(cap.line(true).find("[partial]") != std::string::npos);
    assert(cap.line(true).find("at least 16,384 texture hashes of 16,383 usable") != std::string::npos);
}

int main() {
    pages();
    census();
    std::puts("PASS assets.stream_shapes: exact rows through 16384, repeats and renderer lifetime, hash and mod counts");
}
