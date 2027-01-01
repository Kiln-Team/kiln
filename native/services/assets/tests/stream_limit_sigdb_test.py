#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""kiln#536. Read archived PE images as data. No client process or game installation.

Beyond the signatures, the facts the repair rests on (docs/re/texture-shapes.md): the boot loop is the registration's only
caller, a lookup of a hash that is not in the map is fatal, a registration over the table is the fatal message of the issue,
the map's find compares its count with the threshold, and releasing a place a second time does nothing.
"""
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

FEATURE = "assets.stream_limit"
DOCS = [json.loads((ROOT / f"sigdb/symbols/client.d/{name}.json").read_text()) for name in ("stream-shapes", "stream-limit")]
DOC = {section: {k: v for d in DOCS for k, v in d.get(section, {}).items()} for section in ("symbols", "constants", "features")}
LIMIT = DOCS[1]
CAPTURE = re.compile(r"\{[^}]+:d32\}")


def match(image, name):
    """The one place the anchor's pattern matches."""
    pattern = LIMIT["symbols"][f"@assets/StreamLimit.{name}"]["find"][0]["pattern"]
    hits = image.find(CAPTURE.sub("?? ?? ?? ??", pattern), limit=2)
    assert len(hits) == 1, (name, hits)
    return hits[0], CAPTURE.sub("?? ?? ?? ??", pattern).split()


def rel32(image, at):
    return at + 4 + struct.unpack_from("<i", image.img, at)[0]


def calls(image, name):
    """The targets of the calls the anchor holds, in order."""
    at, tokens = match(image, name)
    return [rel32(image, at + i + 1) for i, t in enumerate(tokens) if t == "E8" and tokens[i + 1:i + 5] == ["??"] * 4]


def message(image, branch):
    """The text the code at `branch` loads first: lea rdx, [rip+x]."""
    assert image.img[branch:branch + 3] == bytes.fromhex("48 8d 15"), hex(branch)
    at = rel32(image, branch + 3)
    return image.img[at:image.img.index(b"\0", at)]


def check(image, build):
    symbols, constants, features = Resolver(image, DOC).run()
    assert features[FEATURE] is True, (features, symbols)
    assert {k: constants[k]["value"] for k in LIMIT["features"][FEATURE]["constants"]} == build["constants"]

    # The registration starts 0x17 bytes before the anchor, and the boot loop is its only caller.
    register = match(image, "register")[0] - 0x17
    assert calls(image, "loop") == [register]
    callers = [image.text_va + m.start() for m in re.finditer(rb"(?=\xe8....)", image.text, re.S)
               if rel32(image, image.text_va + m.start() + 1) == register]
    assert callers == [match(image, "loop")[0] + CAPTURE.sub("?? ?? ?? ??", LIMIT["symbols"]["@assets/StreamLimit.loop"]["find"][0]["pattern"]).split().index("E8")], callers

    at, tokens = match(image, "register")
    full = next(i for i in range(len(tokens) - 1) if tokens[i:i + 2] == ["0F", "83"])  # slot >= capacity
    assert message(image, rel32(image, at + full + 2)) == b"too many streamed textures"
    lookup, tokens = match(image, "lookup")
    missing = [rel32(image, lookup + i + 2) for i in range(len(tokens) - 1) if tokens[i:i + 2] == ["0F", "84"]]
    assert len(set(missing)) == 1 and message(image, missing[0]) == b"corrupted streamed texture parameters", missing

    # find(map, hash): an empty bucket is no bucket once count (+54) has reached the threshold (+50).
    find = calls(image, "register")[0]
    assert b"\x8b\x4e\x50\x39\x4e\x54" in image.img[find:find + 0x120]

    # The teardown's two releases each test for nothing to do first.
    _, null_image, release, _ = calls(image, "teardown")
    assert image.img[release:release + 14] == bytes.fromhex("40 53 48 83 ec 20 48 8b da 48 8b 12 48 85"), hex(release)
    assert image.img[release + 14:release + 18] == bytes.fromhex("d2 74 0c e8")  # null: nothing to destroy
    assert image.img[release + 22:release + 34] == bytes.fromhex("48 c7 03 00 00 00 00 48 83 c4 20 5b")  # then nulled
    assert image.img[null_image:null_image + 3] == bytes.fromhex("48 8b 81")  # writes one descriptor slot, no count or free

    if build["steam_build"] == max(b["steam_build"] for b in LIMIT["features"][FEATURE]["qualification"]["builds"]):
        # Spoil one fixed byte of the lookup in memory: no writing on a build whose lookup reads the map another way.
        spoiled = lookup + 0x20
        image.img = image.img[:spoiled] + b"\x90" + image.img[spoiled + 1:]
        image.text = image.img[image.text_va:image.text_va + len(image.text)]
        assert Resolver(image, DOC).run()[2][FEATURE] is False


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--require-all", action="store_true")
    args = parser.parse_args()
    builds = LIMIT["features"][FEATURE]["qualification"]["builds"]
    assert len({b["steam_build"] for b in builds}) == 7
    for build in builds:
        steam, sha = build["steam_build"], build["exe_sha256"]
        assert json.loads((ROOT / f"sigdb/builds/client/{sha}.json").read_text())["steam_build"] == steam
        path = Path.home() / f".local/state/kiln/exe-cache/{sha}.exe"
        if not path.is_file():
            path = Path(f"/mnt/Dongus/kiln-wave/sfi/out/binaries/client-{steam}/enshrouded.exe")
        if not path.is_file():
            assert not args.require_all, f"no archived client {steam}"
            print("SKIP stream limit, no archived client", steam)
            continue
        check(Image(path), build)
        print("PASS stream limit, client", steam)
