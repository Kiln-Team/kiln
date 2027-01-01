#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Verify the template table and GUID map layout the template room replaces and the map's grow it calls, on supplied, read-only
game images (--all: every recorded build a copy is found of)."""

import argparse
import copy
import json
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

FEATURE = "gamedata.template_table_layout"
GROW = "gamedata.template_map_grow"  # the map's grow: more than 16,384 templates

NEW_PROBES = [
    "@gamedata/RegisterTemplateInfo.place",
    "@gamedata/RegisterTemplateInfo.map",
    "@gamedata/RegisterTemplateInfo.map_count",
    "@gamedata/TemplateMapInsert.limit",
    "@gamedata/TemplateMapInsert.grow",
    "@gamedata/TemplateMapGrow.no_allocator",
    "@gamedata/DestroyTemplateStorage.table",
    "@gamedata/TemplateTableSetCapacity.entry",
    "@gamedata/TemplateTableSetCapacity.inline_reset",
]

NEW_SYMBOLS = [
    "gamedata/TemplateMapInsert",
    "gamedata/TemplateMapGrow",
    "gamedata/TemplateTableSetCapacity",
]

NEW_CONSTANTS = [
    "gamedata/tinfo.place",
    "gamedata/tmap.map",
    "gamedata/tmap.slots_abs",
    "gamedata/tmap.count_abs",
    "gamedata/tmap.limit",
    "gamedata/tmap.count",
    "gamedata/tmap.slots",
    "gamedata/tarr.alloc",
    "gamedata/tarr.grow",
    "gamedata/tmpl.inline_cap",
    "gamedata/tarr.inline_buf",
]

GROW_PROBES = [
    "@gamedata/TemplateMapGrow.entry",
    "@gamedata/TemplateMapGrow.move",
    "@gamedata/TemplateMapGrow.bits_alloc",
    "@gamedata/TemplateMapCreate.half",
    "@gamedata/TemplateMapMove.swap",
]
GROW_ONLY = [*GROW_PROBES, "gamedata/TemplateMapCreate", "gamedata/TemplateMapMove", "gamedata/tmap.bits_alloc"]

# What older features read through the same patterns' scopes: they must not depend on the new ones.
OLDER_CONSTANTS = ["gamedata/tmpl.array", "gamedata/tarr.cap", "gamedata/tarr.count", "gamedata/tinfo.size"]


def layout_holds(c):
    """The rules the runtime relies on (gamedata_template_room.h, Layout::valid)."""
    assert [c[f"gamedata/tarr.{f}"] for f in ("count", "cap", "grow", "alloc", "inline_buf")] == [8, 16, 24, 32, 40], c
    assert c["gamedata/tmpl.inline_cap"] == 13000, c["gamedata/tmpl.inline_cap"]
    assert c["gamedata/tinfo.size"] == 0xA8, c["gamedata/tinfo.size"]
    assert c["gamedata/tmap.slots_abs"] == c["gamedata/tmap.map"] + c["gamedata/tmap.slots"], c
    assert c["gamedata/tmap.count_abs"] == c["gamedata/tmap.map"] + c["gamedata/tmap.count"], c
    # limit and count are one 8-byte word: the runtime writes both at once
    assert c["gamedata/tmap.count"] == c["gamedata/tmap.limit"] + 4 and c["gamedata/tmap.limit"] % 8 == 0, c
    # the GUID map sits behind the table's inline records
    table_end = c["gamedata/tmpl.array"] + c["gamedata/tarr.inline_buf"] + 13000 * c["gamedata/tinfo.size"]
    assert c["gamedata/tmap.map"] >= table_end, (hex(c["gamedata/tmap.map"]), hex(table_end))


def resolve(image, doc, feature=FEATURE):
    symbols, constants, _ = Resolver(image, doc).run()
    feature = doc["features"][feature]
    # world.storage is declared and captured by the core's file of the side, not by this one
    missing = [n for n in feature["symbols"] if not symbols.get(n, {}).get("ok")]
    missing += [n for n in feature["constants"] if n != "world.storage" and not constants.get(n, {}).get("ok")]
    return symbols, constants, missing


def check(path, side, doc):
    image = Image(path)
    symbols, constants, missing = resolve(image, doc)
    assert not missing, (path.name, missing, {n: constants.get(n, symbols.get(n)) for n in missing})
    c = {name: row["value"] for name, row in constants.items() if row.get("ok")}
    layout_holds(c)

    # A build where the two compares disagree about the inline capacity is not the known one.
    setcap = symbols["gamedata/TemplateTableSetCapacity"]["rva"]
    at = image.img.find(struct.pack("<I", 13000), setcap, setcap + 0xC8)
    assert at > 0, path.name
    changed = bytearray(image.img)
    changed[at] ^= 1
    other = copy.copy(image)
    other.img = bytes(changed)
    assert "gamedata/tmpl.inline_cap" in resolve(other, doc)[2], (path.name, "changed inline capacity was accepted")

    # Losing any new pattern takes the new feature down and leaves what older features read.
    merged = sides.merged(ROOT / f"sigdb/symbols/{side}.json")
    assert "world.storage" in merged["constants"], side
    for name in NEW_PROBES + NEW_SYMBOLS + NEW_CONSTANTS:
        users = {f for f, d in merged["features"].items() if name in d.get("symbols", []) + d.get("constants", [])}
        assert users - {GROW} == {FEATURE}, (side, name, users)
    for name in GROW_ONLY:
        users = {f for f, d in merged["features"].items() if name in d.get("symbols", []) + d.get("constants", [])}
        assert users == {GROW}, (side, name, users)
    for probe in NEW_PROBES:
        cut = copy.deepcopy(doc)
        del cut["symbols"][probe]
        cut_symbols, cut_constants, cut_missing = resolve(image, cut)
        assert cut_missing, (side, probe)
        assert cut_symbols["gamedata/RegisterTemplateInfo"]["ok"], (side, probe)
        assert all(cut_constants[k]["ok"] for k in OLDER_CONSTANTS), (side, probe)

    # The map's grow: resolved on its own, its allocator word where the map's create and destroy have it, and losing one of its
    # patterns takes only the growth past 16,384 down.
    assert not resolve(image, doc, GROW)[2], (path.name, resolve(image, doc, GROW)[2])
    assert c["gamedata/tmap.bits_alloc"] == 0x18, c["gamedata/tmap.bits_alloc"]
    for probe in GROW_PROBES:
        cut = copy.deepcopy(doc)
        del cut["symbols"][probe]
        assert resolve(image, cut, GROW)[2], (side, probe)
        assert not resolve(image, cut)[2], (side, probe)

    print(
        f"{path.parent.name}: side={side} table={c['gamedata/tmpl.array']:#x} map={c['gamedata/tmap.map']:#x} "
        f"SetCap={setcap:#x} inline_cap={c['gamedata/tmpl.inline_cap']} grow={symbols['gamedata/TemplateMapGrow']['rva']:#x}"
    )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--client", type=Path, action="append", default=[])
    parser.add_argument("--server", type=Path, action="append", default=[])
    parser.add_argument("--all", action="store_true", help="every recorded build this machine has a copy of")
    args = parser.parse_args()
    docs = {s: json.loads((ROOT / f"sigdb/symbols/{s}.d/gamedata.json").read_text()) for s in ("client", "server")}
    jobs = [(p, "client") for p in args.client] + [(p, "server") for p in args.server]
    if args.all:
        sys.path.insert(0, str(Path(__file__).resolve().parent))
        import limits_4_ids_sigdb_test as ids  # the recorded builds and where their copies are

        recorded = [("client", b, h) for b, h in ids.CLIENTS.items()] + [("server", b, h) for b, h in ids.SERVERS.items()]
        found = [(ids.find_exe(*r), r[0]) for r in recorded]
        print(f"{sum(1 for p, _ in found if p)} of {len(recorded)} recorded builds found")
        jobs += [(Path(p), side) for p, side in found if p]
    if not jobs:
        parser.error("supply at least one --client or --server image, or --all")
    with ProcessPoolExecutor(min(len(jobs), 6)) as pool:
        for done in [pool.submit(check, p, side, docs[side]) for p, side in jobs]:
            done.result()


if __name__ == "__main__":
    main()
