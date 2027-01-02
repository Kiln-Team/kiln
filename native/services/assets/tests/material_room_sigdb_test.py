#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The renderer's tables of materials. Read archived PE images as data. No client process or game installation."""
import argparse
import json
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[4]
sys.dont_write_bytecode = True
sys.path[:0] = [str(ROOT / "tools/sigport"), str(Path(__file__).resolve().parent)]
from sigdb_check import HOLE, Image, Resolver  # noqa: E402
from stream_room_sigdb_test import callers, spoil  # noqa: E402

DOC = json.loads((ROOT / "sigdb/symbols/client.d/material-room.json").read_text())
ROOM = "assets.material_room"
# The constructor, and where its caller names the six kinds.
SITES = {
    26404966: (0xce380, 0x1035ad),
    26430625: (0xce450, 0x10367d),
    27054636: (0xcf9a0, 0x104e9d),
    27063612: (0xcf9a0, 0x104e9d),
    27093864: (0xcf890, 0x104d8d),
    27234833: (0xcf8e0, 0x104ddd),
    27410447: (0xcf8e0, 0x104ddd),
}


def image_of(build, required):
    path = Path.home() / f".local/state/kiln/exe-cache/{build['exe_sha256']}.exe"
    if not path.is_file():
        path = Path(f"/mnt/Dongus/kiln-wave/sfi/out/binaries/client-{build['steam_build']}/enshrouded.exe")
    return Image(path) if path.is_file() or required else None


def spoiled(image, symbols, doc):
    """The image once for every pattern of doc, each time with the first fixed byte of that pattern's site changed."""
    good = image.img, image.text
    for name, symbol in symbols.items():
        for i, find in enumerate(doc["symbols"].get(name, {}).get("find", ())):
            rx = re.compile(b"".join(b"." * {"d8": 1, "d32": 4, "rel32": 4}[h[2]] if (h := HOLE.fullmatch(t)) else b"." if t == "??" else
                                     re.escape(bytes.fromhex(t)) for t in find["pattern"].split()), re.S)
            lo, hi = image.text_va, image.text_va + len(image.text)
            if "scope" in find:
                lo = symbols[find["scope"]["symbol"]]["rva"]
                hi = lo + find["scope"]["size"]
            hit = rx.search(image.img, lo, hi)
            if not hit and len(doc["symbols"][name]["find"]) > 1:
                continue  # one of several ways to write it, and another client's
            spoil(image, hit.start())
            yield name, i
            image.img, image.text = good


def check(image, build):
    symbols, constants, features = Resolver(image, DOC).run()
    assert features == {ROOM: True}, ({k: v for k, v in symbols.items() if not v["ok"]}, {k: v for k, v in constants.items() if not v["ok"]})
    create, kinds = symbols["assets/MaterialTableCreate"]["rva"], symbols["assets/MaterialKinds"]["rva"]
    assert (create, kinds) == SITES[build["steam_build"]], (hex(create), hex(kinds))
    assert {k: constants[k]["value"] for k in DOC["features"][ROOM]["constants"]} == build["constants"]
    # Kiln changes the numbers for one call of one caller. A second caller would get them too.
    assert callers(image, create) == [kinds + 0x115]
    if build["steam_build"] == max(SITES):
        for at in spoiled(image, symbols, DOC):
            assert Resolver(image, DOC).run()[2] == {ROOM: False}, at


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--require-all", action="store_true")
    args = parser.parse_args()
    builds = DOC["features"][ROOM]["qualification"]["builds"]
    assert set(SITES) == {b["steam_build"] for b in builds}
    for build in builds:
        image = image_of(build, args.require_all)
        if not image:
            print("SKIP material room, no archived client", build["steam_build"])
            continue
        check(image, build)
        print("PASS material room, client", build["steam_build"])
