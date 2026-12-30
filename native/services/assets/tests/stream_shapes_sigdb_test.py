#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""kiln#524. Read archived PE images as data. No client process or game installation."""
import argparse
import json
from pathlib import Path
import re
import struct
import sys

ROOT = Path(__file__).resolve().parents[4]
sys.dont_write_bytecode = True
sys.path.insert(0, str(ROOT / "tools/sigport"))
from sigdb_check import Image, Resolver  # noqa: E402

DOC = json.loads((ROOT / "sigdb/symbols/client.d/stream-shapes.json").read_text())
EXPAND = "assets.stream_shapes"
COUNT = "assets.stream_shape_count"
SITES = {  # Add and sorted list, respectively. docs/re/texture-shapes.md.
    26404966: (0x18b4a0, 0xbf957),
    26430625: (0x18b570, 0xbfa27),
    27054636: (0x18d920, 0xc11f7),
    27063612: (0x18d920, 0xc11f7),
    27093864: (0x18d830, 0xc10e7),
    27234833: (0x18d880, 0xc10e7),
    27410447: (0x18d880, 0xc10e7),
}
READS = dict(Current=0x1005, Queue=0x1218, Level=0x14d2, Pending=0x1632, Next=0x17ea,
             Lower=0x18b7, Upper=0x1965, Request=0x2140, Retry=0x21ea)


def check(image, build):
    add, loop = SITES[build["steam_build"]]
    symbols, constants, features = Resolver(image, DOC).run()
    assert features == {EXPAND: True, COUNT: True}, (features, symbols, constants)
    assert symbols["assets/StreamShapeAdd"]["rva"] == add
    assert symbols["assets/StreamTextureList"]["rva"] == loop
    assert symbols["assets/ShapeRowAllocation"]["rva"] == add + 0x900
    assert image.img[add + 0x900:add + 0x905] == bytes.fromhex("ba 00 58 00 00")
    assert image.img[add + 0x7c:add + 0x7f] == bytes.fromhex("0f b6 06")
    assert image.img[add + 0x1fa8] == 0xe8
    assert struct.unpack_from("<i", image.img, add + 0x1fa9)[0] == -0x1fad
    assert constants["assets/stream.ranges"]["value"] == 0x4c
    assert {k: constants[k]["value"] for k in DOC["features"][EXPAND]["constants"]} == build["constants"]
    expected = set()
    for name, offset in READS.items():
        at = symbols["assets/ShapeRead" + name]["rva"]
        assert at == add + offset, name
        expected.add(at if image.img[at] == 15 else at + 1)
    # Independent scan for byte loads from record+d5 used to index a 176-byte row.
    reads = {image.text_va + m.start() for m in re.finditer(rb"\x0f\xb6(?:\x83|\x84.)\xd5\0\0\0", image.text, re.S)
             if b"\xb0\0\0\0" in image.text[m.start():m.start() + 48]}
    assert reads == expected, (reads, expected)
    if build["steam_build"] == max(SITES):
        # Spoil one fixed byte of one reader in memory. No partial expansion.
        at = add + READS["Retry"]
        image.img = image.img[:at] + b"\x90" + image.img[at + 1:]
        image.text = image.img[image.text_va:image.text_va + len(image.text)]
        assert Resolver(image, DOC).run()[2] == {EXPAND: False, COUNT: True}


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--require-all", action="store_true")
    args = parser.parse_args()
    builds = DOC["features"][EXPAND]["qualification"]["builds"]
    assert set(SITES) == {b["steam_build"] for b in builds}
    for build in builds:
        steam, sha = build["steam_build"], build["exe_sha256"]
        assert json.loads((ROOT / f"sigdb/builds/client/{sha}.json").read_text())["steam_build"] == steam
        path = Path.home() / f".local/state/kiln/exe-cache/{sha}.exe"
        if not path.is_file():
            path = Path(f"/mnt/Dongus/kiln-wave/sfi/out/binaries/client-{steam}/enshrouded.exe")
        if not path.is_file() and not args.require_all:
            print("SKIP stream shapes, no archived client", steam)
            continue
        check(Image(path), build)
        print("PASS stream shapes, client", steam)
