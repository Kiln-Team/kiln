#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The build menu's Last Used and Favorites orders (ui.material_orders, kiln#538) in every client kept. Runs no game code.

    python3 -I native/services/worldtables/tests/material_orders_sigdb_test.py [--require-all]

On each build, from the executable's own bytes:
  1. the feature resolves, and nothing but the two functions calls the insert, each at the place Kiln tells them apart by;
  2. the client world's constructor gives its six lists 64 places each and no allocator;
  3. Kiln's hook changes the lists of these two callers only: a build on which one of the captures is lost has the feature off.
"""
import argparse
import copy
import importlib.util
import re
import struct
import sys
from pathlib import Path

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[4]
sys.path.insert(0, str(ROOT / "tools" / "sigport"))
from peimg import Image  # noqa: E402
from sides import merged  # noqa: E402
from sigdb_check import Resolver  # noqa: E402

_spec = importlib.util.spec_from_file_location("material_pool_room_sigdb_test", Path(__file__).with_name("material_pool_room_sigdb_test.py"))
builds = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(builds)

FEATURE = "ui.material_orders"
# The insert's place in the builds read by hand (docs/re/building.md, "Last Used and Favorites").
INSERT = {26404966: 0x40D050, 26430625: 0x40D130, 27054636: 0x4122E0, 27063612: 0x4122E0, 27093864: 0x412410, 27234833: 0x412570,
          27410447: 0x412570}
# The save's names of the two halves, in every client that has them.
SAVED = (b"itemLastUsageOrders\0", b"itemFavoritesOrders\0")


def six_lists(image: Image) -> list[int]:
    """The offsets at which one constructor makes six lists of 64 ids in a row, 0x128 apart: `mov qword [reg+list+0x10], 0x40`."""
    found: dict[int, list[int]] = {}
    for m in re.finditer(rb"\x48\xc7[\x80-\x87](....)\x40\x00\x00\x00", image.text, re.S):
        found.setdefault(struct.unpack("<i", m.group(1))[0], []).append(image.text_va + m.start())
    return sorted(d - 0x10 for d in found if all(any(abs(a - b) < 0x800 for a in found[d] for b in found.get(d + 0x128 * i, [])) for i in range(6)))


def check_one(build: int, exe: Path, doc: dict) -> int:
    image = Image(exe)
    feature = doc["features"][FEATURE]
    own = {"format": 1, "side": "client", "constants": {}, "features": {FEATURE: feature},
           "symbols": {n: doc["symbols"][n] for n in feature["symbols"] if n in doc["symbols"]}}
    symbols, _, features = Resolver(image, own).run()
    assert features.get(FEATURE), f"{build}: {FEATURE} does not resolve: {[n for n in feature['symbols'] if not symbols.get(n, {}).get('ok')]}"
    at = {n: symbols[n]["rva"] for n in feature["symbols"] if not n.startswith("@")}
    insert = at["ui/MaterialOrderInsert"]
    if build in INSERT:
        assert insert == INSERT[build], f"{build}: insert at {insert:#x}"
    used, favorite = at["ui/MaterialUsedInsertReturn"], at["ui/MaterialFavoriteInsertReturn"]
    callers = sorted(rva + 5 for rva in builds.direct_callers(image, insert))
    assert callers == sorted((used, favorite)), f"{build}: the insert returns to {[hex(c) for c in callers]}"
    assert at["ui/MaterialOrderUse"] < used < at["ui/MaterialOrderUse"] + 178
    assert at["ui/MaterialFavoriteToggle"] < favorite < at["ui/MaterialFavoriteToggle"] + 174
    assert not builds.va64_refs(image, insert), f"{build}: the insert's address is stored somewhere"
    for name in SAVED:
        assert name in image.img, f"{build}: {name} is gone"
    lists = six_lists(image)
    assert len(lists) == 1, f"{build}: six lists of 64 at {[hex(x) for x in lists]}"

    lost = 0
    for name, definition in own["symbols"].items():
        if not definition.get("find"):
            continue
        changed = copy.deepcopy(own)
        changed["symbols"][name]["find"] = [{"pattern": "DE AD BE EF 11 22 33 44 55 66 77 88"}]
        assert not Resolver(image, changed).run()[2].get(FEATURE), f"{build}: {name} lost, and the feature is still on"
        lost += 1
    print(f"PASS client-{build}: insert={insert:#x} last used={used:#x} favorite={favorite:#x} lists={[hex(x) for x in lists]} lost={lost}", flush=True)
    return 1


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--require-all", action="store_true", help="fail when one of the clients read by hand is missing")
    args = ap.parse_args()
    client = merged(ROOT / "sigdb/symbols/client.json")
    assert FEATURE not in merged(ROOT / "sigdb/symbols/server.json")["features"], "a dedicated server has no build menu"
    done, missing = 0, []
    for build, sha, _, _ in builds.CLIENTS:
        exe = builds.find_exe("client", build, sha)
        if exe:
            done += check_one(build, exe, client)
        else:
            missing.append(build)
    if args.require_all and set(missing) & set(INSERT):
        print(f"FAIL missing: {missing}", file=sys.stderr)
        return 1
    assert done, "no client executable found"
    print(f"material orders sigdb: {done} clients (missing: {missing})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
