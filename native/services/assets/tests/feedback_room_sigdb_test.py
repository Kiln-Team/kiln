#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The places that hold how many texture feedback lists there are, and the sweep for anybody else who reads one.
Read archived PE images as data. No client process or game installation.

    feedback_room_sigdb_test.py [--sweep <built test_feedback_room>] [--require-all]"""
import argparse
import json
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[4]
sys.dont_write_bytecode = True
sys.path[:0] = [str(ROOT / "tools/sigport"), str(Path(__file__).resolve().parent)]
from sigdb_check import Resolver  # noqa: E402
from material_room_sigdb_test import image_of, spoiled  # noqa: E402

DOC = json.loads((ROOT / "sigdb/symbols/client.d/feedback-room.json").read_text())
ROOM = "assets.feedback_room"
# In the order of feedback_room.h: map, counters, three for reading back, five readers, the maker, the free places.
NAMES = [f"assets/Feedback{n}" for n in
         ("Map", "Counters", "ReadBuffer", "ReadPart", "ReadLoop", "Drop", "ReleaseAll", "Index", "Update", "Release", "Make", "Free")]
SITES = {
    26404966: (0xb4e78, 0xb4fdb, 0xc02de, 0xc0309, 0xc03a0, 0xb776d, 0xbdadc, 0xb8269, 0xbc773, 0xb7682, 0xba25e, 0xb50c5),
    26430625: (0xb4f48, 0xb50ab, 0xc03ae, 0xc03d9, 0xc0470, 0xb783d, 0xbdbac, 0xb8339, 0xbc843, 0xb7752, 0xba32e, 0xb5195),
    27054636: (0xb6718, 0xb687b, 0xc1b7e, 0xc1ba9, 0xc1c40, 0xb900d, 0xbf37c, 0xb9b09, 0xbe013, 0xb8f22, 0xbbafe, 0xb6965),
    27063612: (0xb6718, 0xb687b, 0xc1b7e, 0xc1ba9, 0xc1c40, 0xb900d, 0xbf37c, 0xb9b09, 0xbe013, 0xb8f22, 0xbbafe, 0xb6965),
    27093864: (0xb6608, 0xb676b, 0xc1a6e, 0xc1a99, 0xc1b30, 0xb8efd, 0xbf26c, 0xb99f9, 0xbdf03, 0xb8e12, 0xbb9ee, 0xb6855),
    27234833: (0xb6608, 0xb676b, 0xc1a95, 0xc1abf, 0xc1b4f, 0xb8efd, 0xbf26c, 0xb99f9, 0xbdf03, 0xb8e12, 0xbb9ee, 0xb6855),
    27410447: (0xb6608, 0xb676b, 0xc1a95, 0xc1abf, 0xc1b4f, 0xb8efd, 0xbf26c, 0xb99f9, 0xbdf03, 0xb8e12, 0xbb9ee, 0xb6855),
}


def sweep(program, image, code, sites):
    with tempfile.TemporaryDirectory() as tmp:
        text = Path(tmp, "text")
        text.write_bytes(code)
        ran = subprocess.run([program, "sweep", str(text), hex(image.text_va), *map(hex, sites)], stdout=subprocess.PIPE, text=True)
    assert ran.returncode in (0, 1), ran.returncode
    return ran.returncode == 0, ran.stdout.split()[::2]


def check_sweep(program, image, sites, thorough):
    """The production sweep finds the five readers and the one maker of the signatures, and nobody else. It sees one more of each."""
    code = bytes(image.text)
    same, found = sweep(program, image, code, sites)
    assert same and found == ["reader"] * 5 + ["maker"], found
    if not thorough:
        return
    hole = code.index(b"\xcc" * 15)
    room = code.rindex(b"\xc3", 0, hole)  # somewhere between two functions: the copy only has to lie in the code
    for site, before, after, expected in ((sites[5], 0x10, 0x50, ["reader"] * 6 + ["maker"]), (sites[10], 0x40, 0x40, ["reader"] * 5 + ["maker"] * 2)):
        copy = code[site - image.text_va - before:site - image.text_va + after]
        same, found = sweep(program, image, code[:room] + copy + code[room + len(copy):], sites)
        assert not same and found == expected, found
    for site, at in ((sites[5], 1), (sites[10], 3)):  # and one fewer
        i = site - image.text_va + at
        same, found = sweep(program, image, code[:i] + bytes([code[i] ^ 0x10]) + code[i + 1:], sites)
        assert not same, found


def check_owner():
    """The changes belong to an owner whose number leaves feedback_room.cpp only for kiln.hooks. What happens to everybody else's when they
    are retired: native/core/tests/hooks_v2_test.cpp, mode lists."""
    native = ROOT / "native"
    named = [p for p in native.rglob("*") if p.suffix in (".cpp", ".h", ".hpp") and "kiln.assets.feedback" in p.read_text(errors="replace")]
    assert sorted(p.name for p in named) == ["feedback_room.cpp", "hooks_v2_test.cpp"], named
    source = (native / "services/assets/feedback_room.cpp").read_text()
    assert source.count("owner_create(") == 1 and "owner_revoke" not in source and "target.owner" not in source


def check(image, build, program):
    symbols, constants, features = Resolver(image, DOC).run()
    assert features == {ROOM: True}, ({k: v for k, v in symbols.items() if not v["ok"]}, {k: v for k, v in constants.items() if not v["ok"]})
    sites = tuple(symbols[n]["rva"] for n in NAMES)
    assert sites == SITES[build["steam_build"]], [hex(s) for s in sites]
    assert {k: constants[k]["value"] for k in DOC["features"][ROOM]["constants"]} == build["constants"]
    newest = build["steam_build"] == max(SITES)
    if program:
        check_sweep(program, image, sites, newest)
    if newest:
        for at in spoiled(image, symbols, DOC):
            assert Resolver(image, DOC).run()[2] == {ROOM: False}, at


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--require-all", action="store_true")
    parser.add_argument("--sweep")
    args = parser.parse_args()
    builds = DOC["features"][ROOM]["qualification"]["builds"]
    assert set(SITES) == {b["steam_build"] for b in builds}
    check_owner()
    for build in builds:
        image = image_of(build, args.require_all)
        if not image:
            print("SKIP feedback room, no archived client", build["steam_build"])
            continue
        check(image, build, args.sweep)
        print("PASS feedback room, client", build["steam_build"], "with the sweep of its code" if args.sweep else "")
