#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The building menu's shape pages (ui.shape_menu, kiln#541) in every client kept. Runs no game code.

    python3 -I native/services/worldtables/tests/shape_menu_sigdb_test.py [--require-all]

On each build, from the executable's own bytes:
  1. the feature resolves, and only the menu's drawer calls the fill: eight calls in one place;
  2. the list the fill reads is keen::ItemRegistryResource.blueprints, by the game's own reflection, and ids are 4 bytes;
  3. the drawer's six pages have 16 places and no allocator, the eight calls fill exactly these six, and its end sets exactly
     these six to no places;
  4. the eight calls ask for the same material pools and size tags on every build: walls and roofs by the same three sizes;
  5. the mouse wheel counts a page's rows in a signed byte, which is why Kiln lists 127 a page;
  6. a roof shape in the hand takes a wall shape's way: both are drawn and placed by the same code, which reads the roof material the
     player has at hand in place of the wall material;
  7. a build on which one of the patterns is lost has the feature off.
"""
import argparse
import copy
import importlib.util
import re
import struct
import sys
import uuid
from pathlib import Path

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[4]
sys.path.insert(0, str(ROOT / "tools" / "sigport"))
sys.path.insert(0, str(ROOT / "tools" / "kfc"))
from kfc.pe import PeImage  # noqa: E402
from kfc.refl import TypeDb  # noqa: E402
from peimg import Image  # noqa: E402
from sides import merged  # noqa: E402
from sigdb_check import Resolver  # noqa: E402

_spec = importlib.util.spec_from_file_location("material_pool_room_sigdb_test", Path(__file__).with_name("material_pool_room_sigdb_test.py"))
builds = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(builds)

FEATURE = "ui.shape_menu"
# The fill's place in the builds read by hand (docs/re/building.md, "The shape menu").
FILL = {26430625: 0xD142F0, 27410447: 0xD2C7F0}
WALL, ROOF, TERRAIN = "81b28452-7dd2-4c55-bdf1-e1b807026e2e", "362935bc-2730-43eb-9b5c-3dca9071125f", "256c43ba-dd20-4369-b3bf-f49c671a59ec"
SINGLE, TWO, FOUR, GROUND = ("9106f01c-48a2-4cb5-9509-77e94668f456", "8e92d645-6a00-45d1-9d7c-8dbcd1ea5c4c",
                             "9a3c676c-008e-4aa4-acde-af2a9a986b75", "98ee23e9-c001-4b0f-b97b-23feab653d30")
# (page, material pool, size tag) of the eight calls, in order.
CALLS = [(0, WALL, SINGLE), (0, ROOF, SINGLE), (0, TERRAIN, SINGLE), (1, WALL, TWO), (2, WALL, FOUR), (3, ROOF, TWO), (4, ROOF, FOUR),
         (5, TERRAIN, GROUND)]
PAGE, PLACES, ROW = 0x4B0, 16, 72


def disps(code: bytes, opcode: bytes) -> list[int]:
    """The disp32 of each `opcode [rbp+disp32]` in the code."""
    return [struct.unpack("<i", m.group(1))[0] for m in re.finditer(re.escape(opcode) + rb"(....)", code, re.S)]


def guid_at(image: Image, rva: int) -> str:
    return str(uuid.UUID(bytes_le=bytes(image.img[rva:rva + 16])))


def check_pages(build: int, image: Image, at: dict[str, int], callers: list[int]) -> list[int]:
    code = bytes(image.img[at["ui/ShapeMenuPages"]:at["ui/ShapeMenuPages"] + 0x180])
    first, stored = disps(code, b"\x48\x8d\x85"), disps(code, b"\x48\x89\x85")
    pages = [p for p in stored if p + 0x28 in first]
    assert len(pages) == 6 and len(set(pages)) == 6, f"{build}: pages at {[hex(p) for p in pages]}"
    zero, places = disps(code, b"\x4c\x89\xa5"), disps(code, b"\x4c\x89\x85")  # r12 = 0, r8 = 16
    for p in pages:
        assert p + 8 in zero and p + 0x10 in places, f"{build}: page {p:#x}: count or places"
        assert p + 0x20 in zero, f"{build}: page {p:#x} has an allocator"
    assert 0x28 + PLACES * ROW <= PAGE and all((a - b) % PAGE == 0 for a in pages for b in pages)

    order, asked = [], []
    for c in callers:
        before = bytes(image.img[c - 46:c])
        page = re.search(rb"\x48\x8d\x8d(....)", before, re.S)
        tag, pool = re.search(rb"\x0f\x10\x05(....)", before, re.S), re.search(rb"\x0f\x10\x0d(....)", before, re.S)
        assert page and tag and pool, f"{build}: the call at {c:#x} does not read"
        p = struct.unpack("<i", page.group(1))[0]
        assert p in pages, f"{build}: the call at {c:#x} fills {p:#x}"
        if p not in order:
            order.append(p)
        rip = [guid_at(image, c - 46 + m.end() + struct.unpack("<i", m.group(1))[0]) for m in (pool, tag)]
        asked.append((order.index(p), *rip))
    assert asked == CALLS, f"{build}: the menu asks for {asked}"

    close = bytes(image.img[at["ui/ShapeMenuClose"]:at["ui/ShapeMenuClose"] + 0xC0])
    closed = [struct.unpack("<i", m.group(1))[0] for m in re.finditer(rb"\x48\x8d\x8d(....)\xe8", close, re.S)]
    assert sorted(closed[:6]) == sorted(pages), f"{build}: the end closes {[hex(p) for p in closed]}"
    return order


def check_roof(build: int, image: Image) -> None:
    text = bytes(image.text)
    # A shape in the hand, by the kind of its material pool (3 wall, 4 roof): one jump table, and both kinds go to the same place.
    jumps = [struct.unpack("<I", m.group(1))[0] for m in re.finditer(rb"\x0f\xb6\xd8\x80\xfb\x07\x0f\x87....\x41\x8b\x8c\x9c(....)\x49\x03\xcc\xff\xe1", text, re.S)]
    assert len(jumps) == 1, f"{build}: the kinds of a shape in the hand branch at {len(jumps)} places"
    kinds = struct.unpack("<8I", bytes(image.img[jumps[0]:jumps[0] + 32]))
    assert kinds[3] == kinds[4], f"{build}: a roof shape goes elsewhere than a wall shape: {[hex(k) for k in kinds]}"
    # The material at hand: the client world's block has the wall's at +0xcc and the roof's at +0xd0.
    assert re.search(rb"\x3c\x04\xbb\xd0\x00\x00\x00\xb9\xcc\x00\x00\x00\x0f\x45\xd9", text), f"{build}: the material of a shape in the hand does not read"
    # What is drawn: slots 0x12 (wall) and 0x13 (roof) in one comparison.
    assert len(re.findall(rb"\x2c\x12\x3c\x01\x76", text)) >= 2, f"{build}: walls and roofs are drawn apart"


def check_one(build: int, exe: Path, doc: dict) -> int:
    image = Image(exe)
    feature = doc["features"][FEATURE]
    own = {"format": 1, "side": "client", "constants": {}, "features": {FEATURE: feature},
           "symbols": {n: doc["symbols"][n] for n in feature["symbols"] if n in doc["symbols"]}}
    symbols, _, features = Resolver(image, own).run()
    assert features.get(FEATURE), f"{build}: {FEATURE} does not resolve: {[n for n in feature['symbols'] if not symbols.get(n, {}).get('ok')]}"
    at = {n: symbols[n]["rva"] for n in feature["symbols"] if not n.startswith("@")}
    fill = at["ui/ShapePageFill"]
    if build in FILL:
        assert fill == FILL[build], f"{build}: fill at {fill:#x}"
    callers = sorted(builds.direct_callers(image, fill))
    assert len(callers) == 8 and callers[-1] - callers[0] < 0x200, f"{build}: the fill is called at {[hex(c) for c in callers]}"
    assert at["ui/ShapeMenuPages"] < callers[0] and callers[-1] < at["ui/ShapeMenuClose"] < at["ui/ShapeMenuPages"] + 0x3000
    assert not builds.va64_refs(image, fill), f"{build}: the fill's address is stored somewhere"
    pages = check_pages(build, image, at, callers)

    read = at["ui/ShapeListRead"]
    readers = sorted(builds.direct_callers(image, read))
    assert len(readers) == 2 and at["ui/ShapeListReadReturn"] - 5 in readers, f"{build}: the list is read at {[hex(r) for r in readers]}"
    m = re.search(rb"\x48\x63\x42(.)\x48\x83\xc2(.)", bytes(image.img[read:read + 64]), re.S)
    types = TypeDb.from_exe(exe, cache=False)
    registry = types.get("keen::ItemRegistryResource")
    field = {f["name"]: f for f in types.all_fields(registry)}["blueprints"]
    assert m and m.group(1) == m.group(2) and m.group(1)[0] == field["offset"], f"{build}: the menu reads +{m.group(1)[0]:#x}, blueprints is at {field}"

    wheel = re.compile(rb"\x43\x0f\xbe\x14\xcb\x45\x0f\xbe\xc2\x41\x03\xd0\x03\xc2\x99\x41\xf7\xf8\x48\x0f\xbe\xc2\x4b\x89\x04\xcb", re.S)
    drawer = bytes(image.img[callers[-1]:at["ui/ShapeMenuClose"]])
    assert len(wheel.findall(drawer)) == 1, f"{build}: the wheel's step does not read"

    check_roof(build, image)

    lost = 0
    for name, definition in own["symbols"].items():
        if not definition.get("find"):
            continue
        changed = copy.deepcopy(own)
        changed["symbols"][name]["find"] = [{"pattern": "DE AD BE EF 11 22 33 44 55 66 77 88"}]
        assert not Resolver(image, changed).run()[2].get(FEATURE), f"{build}: {name} lost, and the feature is still on"
        lost += 1
    print(f"PASS client-{build}: fill={fill:#x} list read={read:#x} +{field['offset']:#x} resize={at['ui/ShapePageResize']:#x} "
          f"pages={[hex(p) for p in pages]} lost={lost}", flush=True)
    return 1


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--require-all", action="store_true", help="fail when one of the kept clients is missing")
    args = ap.parse_args()
    client = merged(ROOT / "sigdb/symbols/client.json")
    assert FEATURE not in merged(ROOT / "sigdb/symbols/server.json")["features"], "a dedicated server has no building menu"
    done, missing = 0, []
    for build, sha, _, _ in builds.CLIENTS:
        exe = builds.find_exe("client", build, sha)
        if exe:
            done += check_one(build, exe, client)
        else:
            missing.append(build)
    if args.require_all and missing:
        print(f"FAIL missing: {missing}", file=sys.stderr)
        return 1
    assert done, "no client executable found"
    print(f"shape menu sigdb: {done} clients (missing: {missing})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
