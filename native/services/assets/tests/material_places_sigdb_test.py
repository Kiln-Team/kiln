#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The game's room for materials on the archived clients. Reads PE images as data. No client process or game installation."""
import argparse
import json
from pathlib import Path
import struct
import sys

ROOT = Path(__file__).resolve().parents[4]
sys.dont_write_bytecode = True
sys.path.insert(0, str(ROOT / "tools/sigport"))
from sigdb_check import Image, Resolver  # noqa: E402

DOC = json.loads((ROOT / "sigdb/symbols/client.d/material-places.json").read_text())
FEATURE = "assets.material_places"
SITES = {  # MaterialPlaceTake, FeedbackListTake (docs/re/vfx.md 5.1)
    26404966: (0xd13c0, 0xb55f0),
    26430625: (0xd1490, 0xb56c0),
    27054636: (0xd29e0, 0xb6e90),
    27063612: (0xd29e0, 0xb6e90),
    27093864: (0xd28d0, 0xb6d80),
    27234833: (0xd2920, 0xb6d80),
    27410447: (0xd2920, 0xb6d80),
}
VALUES = {
    "assets/material.textures": 0x130, "assets/material.tables": 0x148, "assets/material.places": 0x168, "assets/material.free": 0x170,
    "assets/material.state": 6, "assets/material.guid": 8, "assets/material.place": 0x30, "assets/material.type": 0x34,
    "assets/material.lists": 0x78, "assets/material.list_count": 0x80, "assets/material.indexes": 0x20,
    "assets/material.array_count": 8, "assets/material.array_capacity": 0x10, "assets/feedback.lists": 0x418, "assets/feedback.free": 0x420,
    "assets/feedback.pool": 0x1030, "assets/feedback.peak": 0x60,
}


def check(image, build):
    take, feedback = SITES[build]
    symbols, constants, features = Resolver(image, DOC).run()
    assert features == {FEATURE: True}, (features, symbols, constants)
    assert symbols["assets/MaterialPlaceTake"]["rva"] == take
    assert symbols["assets/FeedbackListTake"]["rva"] == feedback
    assert {k: v["value"] for k, v in constants.items()} == VALUES
    calls = {take: [], feedback: []}  # every direct call in the program
    text, base = image.text, image.text_va
    at = text.find(b"\xe8")
    while at >= 0 and at + 5 <= len(text):
        target = base + at + 5 + struct.unpack_from("<i", text, at + 1)[0]
        if target in calls:
            calls[target].append(base + at)
        at = text.find(b"\xe8", at + 1)
    assert len(calls[take]) == 2, calls  # a new material, and the ones that wait
    lists = [c for c in calls[feedback] if take < c < take + 1024]
    assert len(calls[feedback]) == 4 and len(lists) == 1, calls  # the other three: distant trees twice, then ground, building materials and decals
    # Every refusal jumps to the one store of state 4.
    place = image.img.index(bytes.fromhex("88 53 34 48 8b 91 70 01 00 00 48 85 d2 0f 84"), take, take + 1024)
    refused = image.img.index(bytes.fromhex("c6 06 04 e9"), take, take + 1024)
    assert place + 19 + struct.unpack_from("<i", image.img, place + 15)[0] == refused
    if build == max(SITES):
        for spoiled in (place, refused, lists[0] + 9, feedback + 0x13):  # one fixed byte each: the whole feature is off
            whole, code = image.img, image.text
            image.img = whole[:spoiled] + b"\x90" + whole[spoiled + 1:]
            image.text = image.img[image.text_va:image.text_va + len(code)]
            assert Resolver(image, DOC).run()[2] == {FEATURE: False}, hex(spoiled)
            image.img, image.text = whole, code


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--require-all", action="store_true")
    args = parser.parse_args()
    records = {json.loads(p.read_text()).get("steam_build"): p.stem for p in (ROOT / "sigdb/builds/client").glob("*.json")}
    for steam in SITES:
        path = Path.home() / f".local/state/kiln/exe-cache/{records[steam]}.exe"
        if not path.is_file():
            path = Path(f"/mnt/Dongus/kiln-wave/sfi/out/binaries/client-{steam}/enshrouded.exe")
        if not path.is_file() and not args.require_all:
            print("SKIP material places, no archived client", steam)
            continue
        check(Image(path), steam)
        print("PASS material places, client", steam)
