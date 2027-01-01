#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""kiln#536. Read archived PE images as data. No client process or game installation."""
import argparse
import json
from pathlib import Path
import re
import struct
import sys

ROOT = Path(__file__).resolve().parents[4]
sys.dont_write_bytecode = True
sys.path.insert(0, str(ROOT / "tools/sigport"))
from sigdb_check import HOLE, Image, Resolver  # noqa: E402

DOC = json.loads((ROOT / "sigdb/symbols/client.d/stream-room.json").read_text())
ROOM = "assets.stream_room"
# Cache, pool, range, free list walk, register, start of the list. docs/re/texture-shapes.md.
NAMES = ("assets/StreamCacheCreate", "assets/StreamPoolCreate", "assets/StreamRangeTake", "assets/StreamFreeWalk", "assets/StreamRegister",
         "assets/StreamListBuild")
SITES = {
    26404966: (0xb4750, 0x18bd00, 0xfc5f60, 0x8bca40, 0xb2ee0, 0xbe367),
    26430625: (0xb4820, 0x18bdd0, 0xfc6040, 0x8bcb20, 0xb2fb0, 0xbe437),
    27054636: (0xb5ff0, 0x18e180, 0xfe89f0, 0x8c2f20, 0xb4780, 0xbfc07),
    27063612: (0xb5ff0, 0x18e180, 0xfe94d0, 0x8c2e90, 0xb4780, 0xbfc07),
    27093864: (0xb5ee0, 0x18e090, 0xfe9d60, 0x8c2f90, 0xb4670, 0xbfaf7),
    27234833: (0xb5ee0, 0x18e0e0, 0xfea090, 0x8c3380, 0xb4670, 0xbfaf7),
    27410447: (0xb5ee0, 0x18e0e0, 0xfea160, 0x8c3410, 0xb4670, 0xbfaf7),
}
TYPES = dict(blending=0xbea8708a, cards=0x0f2c8a96, decal=0x519eff77, scatter=0xad4d5bf7, gi=0x33ce35ab, material=0xaee1894b, terrain=0xebdb76f1,
             mixed=0xdbfc162c)
# Every read of the number in the cache's constructor: map, records, bitset, image range, texture array, pool, two arrays.
READS = (0x439, 0x4ca, 0x53c, 0x589, 0x74c, 0x7a7, 0x7b7, 0x804)


def callers(image, target):
    return [image.text_va + m.start() for m in re.finditer(rb"[\xe8\xe9]", image.text)
            if m.start() + 5 <= len(image.text) and image.text_va + m.start() + 5 + struct.unpack_from("<i", image.text, m.start() + 1)[0] == target]


def spoil(image, at):
    image.img = image.img[:at] + bytes([image.img[at] ^ 0xff]) + image.img[at + 1:]
    image.text = image.img[image.text_va:image.text_va + len(image.text)]


def check(image, build):
    symbols, constants, features = Resolver(image, DOC).run()
    assert features == {ROOM: True}, ({k: v for k, v in symbols.items() if not v["ok"]}, {k: v for k, v in constants.items() if not v["ok"]})
    assert tuple(symbols[n]["rva"] for n in NAMES) == SITES[build["steam_build"]], [hex(symbols[n]["rva"]) for n in NAMES]
    assert {k: constants[k]["value"] for k in DOC["features"][ROOM]["constants"]} == build["constants"]
    for name, value in TYPES.items():
        assert struct.unpack_from("<I", image.img, symbols["assets/StreamList.type_" + name]["rva"])[0] == value, name
    cache = symbols["assets/StreamCacheCreate"]["rva"]
    # Kiln changes the number for one call of one caller, and the pool's only for the cache. A second caller would get it too.
    assert len(callers(image, cache)) == 1
    assert [a - cache for a in callers(image, symbols["assets/StreamPoolCreate"]["rva"])] == [0x7ab]
    body = image.img[cache:cache + 0xc00]
    reads = tuple(m.start() for m in re.finditer(rb"[\x41\x45]\x8b[\x47\x4f\x57\x5f\x67\x6f\x77\x7f]\x50", body))
    assert reads == READS, [hex(r) for r in reads]
    # The boot list gives every resource it took back through slot +7f0, and nothing ever fills that slot. So a handle taken to count costs nothing.
    slots = [m.start() for m in re.finditer(rb"\x48\x89\x86\xe8\x07\x00\x00\x48\x8d\x05....\x48\x89\x86\xf8\x07\x00\x00", image.text, re.S)]
    assert len(slots) == 1
    assert not re.search(rb"[\x48-\x4f]\x89[\x80-\xbf]\xf0\x07\x00\x00", image.text[slots[0] - 0x9000:slots[0] + 0x9000])
    if build["steam_build"] == max(SITES):
        good = image.img, image.text
        for name, symbol in symbols.items():
            for i, find in enumerate(DOC["symbols"].get(name, {}).get("find", ())):
                # The first fixed byte of the site. A probe has no address of its own, so look its pattern up.
                rx = re.compile(b"".join(b"." * {"d8": 1, "d32": 4, "rel32": 4}[h[2]] if (h := HOLE.fullmatch(t)) else b"." if t == "??" else
                                         re.escape(bytes.fromhex(t)) for t in find["pattern"].split()), re.S)
                lo, hi = image.text_va, image.text_va + len(image.text)
                if "scope" in find:
                    lo = symbols[find["scope"]["symbol"]]["rva"]
                    hi = lo + find["scope"]["size"]
                spoil(image, rx.search(image.img, lo, hi).start())
                assert Resolver(image, DOC).run()[2] == {ROOM: False}, (name, i)
                image.img, image.text = good


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--require-all", action="store_true")
    args = parser.parse_args()
    builds = DOC["features"][ROOM]["qualification"]["builds"]
    assert set(SITES) == {b["steam_build"] for b in builds}
    for build in builds:
        steam, sha = build["steam_build"], build["exe_sha256"]
        assert json.loads((ROOT / f"sigdb/builds/client/{sha}.json").read_text())["steam_build"] == steam
        path = Path.home() / f".local/state/kiln/exe-cache/{sha}.exe"
        if not path.is_file():
            path = Path(f"/mnt/Dongus/kiln-wave/sfi/out/binaries/client-{steam}/enshrouded.exe")
        if not path.is_file() and not args.require_all:
            print("SKIP stream room, no archived client", steam)
            continue
        check(Image(path), build)
        print("PASS stream room, client", steam)
