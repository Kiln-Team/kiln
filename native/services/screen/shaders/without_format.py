#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Takes the format off a compiled shader's four-channel storage images: without_format.py FILE.spv

glslc gives HLSL's RWTexture2D<float4> the format Rgba32f. The game's picture is BGRA8, 10 bits or half floats and is only written, never read
back, so its image has no format, as in the game's own shaders. Writing one needs a capability, added here."""
import struct
import sys
from pathlib import Path

CAPABILITY, TYPE_IMAGE = 17, 25
SHADER, WRITE_WITHOUT_FORMAT = 1, 56
STORAGE, RGBA32F, UNKNOWN = 2, 1, 0


def without_format(code):
    words = list(struct.unpack(f"<{len(code) // 4}I", code))
    out, at, taken = words[:5], 5, 0
    while at < len(words):
        op, n = words[at] & 0xFFFF, words[at] >> 16
        one = words[at:at + n]
        if op == TYPE_IMAGE and one[7] == STORAGE and one[8] == RGBA32F:
            one[8] = UNKNOWN
            taken += 1
        out += one
        if op == CAPABILITY and one[1] == SHADER:
            out += [2 << 16 | CAPABILITY, WRITE_WITHOUT_FORMAT]
        at += n
    if not taken:
        raise SystemExit("no storage image of four channels in it")
    return struct.pack(f"<{len(out)}I", *out)


if __name__ == "__main__":
    path = Path(sys.argv[1])
    path.write_bytes(without_format(path.read_bytes()))
