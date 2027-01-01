// SPDX-License-Identifier: MIT
// What a streamed texture is on the whole (stream_limit.h, kiln#536): the 1 x 1 level of a mip tail is its last block.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "bc7enc/bc7decomp.h"
#include "bc7enc/rgbcx.h"
#include "stream_limit.h"

namespace ka::limit {

inline size_t block_bytes(uint8_t format) {
    switch (format) {
        case kBc1:
        case kBc1Srgb:
        case kBc4: return 8;
        case kBc5:
        case kBc7:
        case kBc7Srgb: return 16;
        default: return 0;
    }
}

// false: a format this does not read, or no whole block.
inline bool last_pixel(uint8_t format, const uint8_t* tail, size_t bytes, uint8_t rgba[4]) {
    const size_t block = block_bytes(format);
    if (!block || !tail || bytes < block) return false;
    const uint8_t* in = tail + bytes - block;
    uint8_t pixels[16 * 4] = {};
    switch (format) {
        case kBc7:
        case kBc7Srgb: {
            bc7decomp::color_rgba decoded[16];
            if (!bc7decomp::unpack_bc7(in, decoded)) return false;
            std::memcpy(rgba, &decoded[0], 4);
            return true;
        }
        case kBc4:
            rgbcx::unpack_bc4(in, pixels, 4);
            rgba[0] = rgba[1] = rgba[2] = pixels[0];
            break;
        case kBc5:
            rgbcx::unpack_bc5(in, pixels, 0, 1, 4);
            rgba[0] = pixels[0];
            rgba[1] = pixels[1];
            rgba[2] = 255;
            break;
        default:
            rgbcx::unpack_bc1(in, pixels, true);
            std::memcpy(rgba, pixels, 3);
            break;
    }
    rgba[3] = 255;
    return true;
}
}  // namespace ka::limit
