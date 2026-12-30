#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Counts the poses of every animation graph the game ships (anicook/posestack.py). They all run in the game's own room, so a graph that
does not fit, or cannot be counted, means the count is wrong. Reads the game, writes nothing.

    python3 tools/animcook/tests/game_posestack_check.py enshrouded_server.kfc [--top N]

The types are the bundled ones. Exit 1 when a graph does not fit or cannot be counted.
"""
import argparse
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path[:0] = [str(HERE.parent), str(HERE.parent.parent / "kfc")]

from anicook import playergraph as PG, posestack as PS  # noqa: E402
from kfc.archive import Kfc, ResourceKey  # noqa: E402
from kfc.blob import Decoder  # noqa: E402
from kfc.refl import TypeDb  # noqa: E402


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("kfc")
    ap.add_argument("--top", type=int, default=5)
    args = ap.parse_args()
    types = TypeDb.load(HERE.parent / "types" / "anim-types.json")
    graph, skeleton = types.get(PG.GRAPH_TYPE), types.get("keen::ModelHierarchyResource")
    kfc, dec = Kfc(args.kfc), Decoder(types, max_array=PG.MAX_ARRAY)
    rows, wrong = [], []
    for key in kfc.resources_of_type(graph["hash"]):
        value = dec.decode(graph, kfc.read(key))
        sk = ResourceKey(value["hierarchy"], skeleton["hash"], 0)
        if not kfc.has(sk):
            wrong.append(f"{key.guid}: the game has no skeleton {value['hierarchy']}")
            continue
        try:
            rows.append((PS.measure(value, dec.decode(skeleton, kfc.read(sk))["jointCount"]), key.guid))
        except PS.Unknown as e:
            wrong.append(f"{key.guid}: not counted, {e}")
    rows.sort(key=lambda r: -r[0]["need_bytes"])
    wrong += [f"{guid}: " + PS.format_refusal("", "", m) for m, guid in rows if m["need_bytes"] > PS.ROOM_BYTES]
    for m, guid in rows[:args.top]:
        print(f"{guid}: {m['need_bytes']} of {PS.ROOM_BYTES} bytes, {m['peak_depth']} poses, {m['joints']} joints")
    for line in wrong:
        print("FAIL " + line)
    print(f"{len(rows)} graphs counted, {len(wrong)} wrong")
    return 1 if wrong or not rows else 0


if __name__ == "__main__":
    sys.exit(main())
