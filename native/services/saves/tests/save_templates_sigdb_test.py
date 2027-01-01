#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""More than 8,192 different templates in one save (saves.many_templates_layout): the places in the game's save code, on read-only game images.

python3 -I native/services/saves/tests/save_templates_sigdb_test.py [--client EXE ...] [--server EXE ...]
Without arguments: every build in the folder of game programs. At least one image has to be there.
"""

import argparse
import copy
import hashlib
import json
import re
import struct
import sys
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[4]
sys.path.insert(0, str(ROOT / "tools/sigport"))

from peimg import Image  # noqa: E402
from sigdb_check import Resolver  # noqa: E402
import sides  # noqa: E402

FEATURE = "saves.many_templates_layout"
FILE = ROOT / "sigdb/symbols/server.d/save-templates.json"
BIN = Path("/mnt/Dongus/kiln-wave/sfi/out/binaries")
WINDOW = bytes.fromhex("41 03 06 3D 00 00 10 00")  # what the mid-hook replaces: add eax, [r14]; cmp eax, 100000h
GROW = bytes.fromhex("40 55 57 41 57 48 8D 6C 24 B9")  # the first instructions of GrowTemplateMap, where the other one goes
EXPECTED = {
    "tables.map": 0x28, "tables.guids": 0x8, "tables.room": 0x2000,
    "number_map.slots": 0x10, "number_map.keys_allocator": 0x20, "number_map.values_allocator": 0x38,
    "number_map.limit": 0x50, "number_map.count": 0x54,
    "families": 15, "family.first": 0x14, "family.groups": 0x16,
    "layout.groups": 0x150, "layout.groups_count": 0x158, "layout.groups_cap": 0x160, "layout.groups_grow": 0x168,
    "layout.containers": 0xA50, "layout.overflow": 0xA58,
    "group.bytes": 0x8, "group.records": 0x10, "group.count": 0x18, "group.container": 0x20,
    "group_record.number": 0x8, "group_record.size": 0xC,
    "entity_container.used": 0x10, "entity_container.slots": 0x18, "entity_container.numbers": 0x30, "entity_container.count": 0x5C,
    "entity_container.bytes": 0x100000, "entity_container.templates": 0x2000, "entity_containers.max": 16,
}
# Before the game's 15th family: one row of 16 bytes less, so everything behind the rows is that much lower.
FIRST = {"families": 14, **{n: EXPECTED[n] - 0x10 for n in EXPECTED if n.startswith("layout.")}}
FIRST_BUILDS = ("server-26430253", "client-26430625")
# What a container's own table is made with: no growth, room for 8,192. And how the game finds a template's place in it: that function's first bytes, which
# its siblings share, and the checksum of all of it. No address stands in it, so it is the same on every build.
TABLE_ROOM = bytes.fromhex("45 33 C9 41 B8 00 20 00 00 48 8B D7 E8")
TABLE_PLACE = bytes.fromhex("48 89 5C 24 08 48 89 7C 24 10 83 79 54 00 4C 8B C9 4C 8B 59 10 74 74 0F B7 1A 49 8B 79 08 69 C3 3B 9F 5D 04")
TABLE_PLACE_SIZE, TABLE_PLACE_SHA = 0xB0, "7e619a7f07b0539a9552348b919a9a355dd13b27613ddc747841cb495901bddc"


def resolve(image, doc):
    symbols, constants, _ = Resolver(image, doc).run()
    feature = doc["features"][FEATURE]
    missing = [n for n in feature["symbols"] if not symbols.get(n, {}).get("ok")]
    missing += [n for n in feature["constants"] if not constants.get(n, {}).get("ok")]
    return symbols, constants, missing


def callers(img, to):
    """Every near call of `to`, by its bytes."""
    out, at = [], img.find(b"\xE8")
    while 0 <= at < len(img) - 5:
        if at + 5 + struct.unpack_from("<i", img, at + 1)[0] == to:
            out.append(at)
        at = img.find(b"\xE8", at + 1)
    return out


def check(path, side):
    doc = json.loads(FILE.read_text())
    image = Image(path)
    symbols, constants, missing = resolve(image, doc)
    assert not missing, (path.parent.name, missing)
    c = {n.removeprefix("saves/"): row["value"] for n, row in constants.items()}
    want = EXPECTED | FIRST if c.get("families") == 14 else EXPECTED
    assert c == want, (path.parent.name, {n: (c.get(n), want.get(n)) for n in c.keys() | want.keys() if c.get(n) != want.get(n)})
    assert (want is not EXPECTED) == (path.parent.name in FIRST_BUILDS) or path.parent.parent != BIN, path.parent.name
    rva = {n.removeprefix("saves/"): row["rva"] for n, row in symbols.items() if row.get("ok") and "rva" in row}
    img = image.img

    # Only the search for a template's slot grows this map: the hook there sees nothing but a full one.
    grown_by = callers(img, rva["GrowTemplateMap"])
    assert len(grown_by) == 1 and rva["TemplateSlot"] < grown_by[0] < rva["TemplateSlot"] + 321, [hex(a) for a in grown_by]
    assert rva["TemplateNumber"] + 30 in callers(img, rva["TemplateSlot"])

    # let_grow reads in front of a full map only when that map had no allocator. The game makes just one such map, the save's, and it stands in the tables.
    makers = callers(img, rva["MakeTemplateMap"])
    plain = [a for a in makers if b"\x41\xB1\x01" not in img[a - 24:a]]  # mov r9b, 1: a map that may grow
    assert len(plain) == 1 and rva["MakeSaveTables"] < plain[0] < rva["MakeSaveTables"] + 0x200, [hex(a) for a in makers]
    assert img[plain[0] - 24:plain[0]].count(b"\x45\x33\xC9") == 1, img[plain[0] - 24:plain[0]].hex(" ")  # xor r9d, r9d

    # A container's table never holds more than the loader takes, and the game doesn't write on without a template: it reads address 0.
    assert c["entity_container.templates"] == c["tables.room"] == 0x2000 and img.count(TABLE_ROOM) >= 1
    places = [m.start() for m in re.finditer(re.escape(TABLE_PLACE), img) if hashlib.sha256(img[m.start():m.start() + TABLE_PLACE_SIZE]).hexdigest() == TABLE_PLACE_SHA]
    assert len(places) == 1, [hex(a) for a in places]
    found_by = callers(img, places[0])
    assert len(found_by) == 4, [hex(a) for a in found_by]
    for a in found_by:  # movzx r32, word ptr [rax] comes next, at most one instruction later
        assert re.match(rb"(?:[\x48-\x4F]\x8B.)?\x0F\xB7[\x00\x08\x10\x18\x28\x30\x38]", img[a + 5:a + 11], re.S), (hex(a), img[a + 5:a + 11].hex(" "))

    # Both hooks look at the code they replace before they go in (save_templates.cpp, kChoice and kGrow).
    grow = rva["GrowTemplateMap"]
    assert img[grow:grow + len(GROW)] == GROW, img[grow:grow + len(GROW)].hex(" ")
    source = (ROOT / "native/services/saves/save_templates.cpp").read_text()
    for name, code in (("kChoice", WINDOW), ("kGrow", GROW)):
        line = source.split(f"constexpr uint8_t {name}[] = {{")[1].split("}")[0]
        assert bytes(int(b, 16) for b in line.split(",")) == code, name

    # The window is eight whole bytes, two instructions, and nothing jumps into it.
    site = rva["ContainerChoice"]
    assert img[site:site + len(WINDOW)] == WINDOW, img[site:site + len(WINDOW)].hex(" ")
    import capstone

    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    assert [i.size for i in md.disasm(bytes(img[site:site + len(WINDOW)]), site)] == [3, 5]
    start = site - 52  # the top of the loop over a family's groups
    lands = [i for i in md.disasm(bytes(img[start:start + 0x160]), start)
             if i.mnemonic.startswith("j") and i.op_str.startswith("0x") and site < int(i.op_str, 16) < site + len(WINDOW)]
    assert not lands, [hex(i.address) for i in lands]
    assert rva["LayOutContainers"] < start < rva["LayOutContainers"] + 6303

    # Another build that has moved something is refused, not guessed.
    def broken(at, name):
        other, changed = copy.copy(image), bytearray(img)
        changed[at] ^= 0x04
        other.img = bytes(changed)
        gone = resolve(other, doc)[2]
        assert name in gone, (path.parent.name, name, gone)

    broken(rva["TemplateNumber"] + 29, "saves/tables.map")                  # the map elsewhere in the tables: the two readings disagree
    broken(rva["GrowTemplateMap"] + 0x1B, "@saves/GrowTemplateMap.allocator")
    broken(site - 21, "saves/group.bytes")                                  # a group's size elsewhere: the two readings disagree
    broken(site - 14, "saves/ContainerChoice")                              # another size of a container's row
    broken(site + 0x29, "@saves/ContainerChoice.group")                     # a field of a group read by another instruction
    broken(rva["ContainerTableCheck"], "saves/ContainerTableCheck")

    merged = sides.merged(ROOT / f"sigdb/symbols/{side}.json")
    for name in list(doc["symbols"]) + list(doc["constants"] if "constants" in doc else []):
        users = {f for f, d in merged["features"].items() if name in d.get("symbols", []) + d.get("constants", [])}
        assert users == {FEATURE}, (side, name, users)
    assert FEATURE in merged["features"]
    return (f"{path.parent.name}: " + " ".join(f"{n}={rva[n]:#x}" for n in (
        "TemplateNumber", "TemplateSlot", "GrowTemplateMap", "MakeSaveTables", "MakeTemplateMap", "LayOutContainers", "ContainerChoice",
        "ContainerOverflow", "AddGroup", "ContainerTableCheck")) + f", {len(c)} constants, 6 changes refused")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--client", type=Path, action="append", default=[])
    parser.add_argument("--server", type=Path, action="append", default=[])
    args = parser.parse_args()
    images = [(p, "client") for p in args.client] + [(p, "server") for p in args.server]
    if not images:
        images = [(p, "client") for p in sorted(BIN.glob("client-*/enshrouded.exe"))] + \
                 [(p, "server") for p in sorted(BIN.glob("server-*/enshrouded_server.exe"))]
    if not images:
        parser.error(f"no game program given and none in {BIN}")
    failed = 0
    with ProcessPoolExecutor(max_workers=4) as pool:
        for (path, _), job in [(i, pool.submit(check, *i)) for i in images]:
            try:
                print(job.result())
            except Exception as error:  # every build is looked at, then the run fails
                failed += 1
                print(f"FAIL {path.parent.name}: {type(error).__name__}: {error}")
    print(f"{len(images) - failed} of {len(images)} builds fit")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
