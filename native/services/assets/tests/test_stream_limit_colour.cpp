// SPDX-License-Identifier: MIT
// kiln#536. The colour a texture is on the whole: the last block of its mip tail, per streamed format.
#include "../stream_limit_colour.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "bc7enc/bc7enc.h"

using namespace ka::limit;

#define CHECK(x) \
    do { if (!(x)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); std::exit(1); } } while (0)

bool near(const uint8_t* got, int r, int g, int b) {
    return std::abs(got[0] - r) <= 6 && std::abs(got[1] - g) <= 6 && std::abs(got[2] - b) <= 6;
}

int main() {
    rgbcx::init();
    bc7enc_compress_block_init();
    bc7enc_compress_block_params params;
    bc7enc_compress_block_params_init(&params);
    uint8_t solid[16 * 4];
    for (int i = 0; i < 16; ++i) {
        solid[i * 4] = 40, solid[i * 4 + 1] = 200, solid[i * 4 + 2] = 120, solid[i * 4 + 3] = 255;
    }
    for (const uint8_t format : {kBc1, kBc1Srgb, kBc4, kBc5, kBc7, kBc7Srgb}) {
        std::vector<uint8_t> tail(3 * block_bytes(format), 0x5a);  // larger levels before it
        uint8_t* last = tail.data() + tail.size() - block_bytes(format);
        if (format == kBc1 || format == kBc1Srgb) rgbcx::encode_bc1(10, last, solid, false, false);
        else if (format == kBc4) rgbcx::encode_bc4(last, solid, 4);
        else if (format == kBc5) rgbcx::encode_bc5(last, solid, 0, 1, 4);
        else bc7enc_compress_block(last, solid, &params);
        uint8_t got[4]{};
        CHECK(last_pixel(format, tail.data(), tail.size(), got));
        if (format == kBc4) CHECK(near(got, 40, 40, 40));
        else if (format == kBc5) CHECK(near(got, 40, 200, 255));
        else CHECK(near(got, 40, 200, 120));
        CHECK(!last_pixel(format, tail.data(), block_bytes(format) - 1, got));
    }
    uint8_t any[32]{}, got[4];
    CHECK(!last_pixel(143, any, sizeof any, got));  // BC6H is not read
    CHECK(!last_pixel(kBc1, nullptr, 0, got));
    std::puts("PASS assets.stream_limit colour: the last level of every format but HDR");
}
