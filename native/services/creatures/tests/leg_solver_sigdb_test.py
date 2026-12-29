#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Read the seven client images as data. Independently pin the leg planner's two observations."""
import argparse
import copy
import hashlib
import json
from pathlib import Path
import struct
import sys

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
from foot_lead_sigdb_test import Image, merged, Resolver, ROOT, START, OFFSETS, subset  # noqa: E402

FEATURE = "creatures.leg_solver"
POSE = {27410447: 0x935c61, 27234833: 0x935b91, 27093864: 0x9357a1, 27063612: 0x9356a1,
        27054636: 0x935731, 26430625: 0x92f101, 26404966: 0x92f021}
FIELDS = {**{k: v for k, v in OFFSETS.items() if k != "anim/foot.cosine"},
          "anim/legs.body": 0x3d8, "anim/legs.chains": 0x440, "anim/legs.hash": 0xcc, "anim/legs.stride": 0xd0,
          "anim/legs.weight": 0x50, "anim/legs.numbers": 0x1c0, "anim/legs.graph": 0x560, "anim/legs.rig": 0x588,
          "anim/legs.mixed": 0x630, "anim/instance.entity": 0xfb0, "anim/instance.updates": 0x420,
          "anim/instance.two_pass": 0x508, "anim/instance.pose": 0x5e0, "anim/stack.depth": 0x30,
          "anim/stack.joints": 0x38, "anim/stack.frame": 0x28, "anim/stack.buffer": 0x18,
          "anim/hierarchy.count": 0x30, "anim/hierarchy.parents": 0x18, "anim/node.stamp": 4,
          "anim/instance.nodes": 0x4b0, "anim/instance.states": 16, "anim/graph.nodes": 0x9c,
          "anim/graph.node_count": 0xa0, "anim/nodeval.state": 12, "anim/nodeval.def": 8, "anim/node.type": 4,
          "anim/map.cap": 16, "anim/map.values": 64, "anim/map.count": 0x54}


def verify(path, record, doc):
    build = record["steam_build"]
    assert hashlib.sha256(path.read_bytes()).hexdigest() == record["sha256"], path
    img = Image(path)
    syms, constants, features = Resolver(img, doc).run()
    assert features[FEATURE], (build, {k: v for k, v in syms.items() if not v["ok"]},
                               {k: v for k, v in constants.items() if not v["ok"]})
    for name, value in FIELDS.items():
        assert constants[name]["value"] == value, (build, name)
    pose = syms["anim/GraphPoseReady"]["rva"]
    assert pose == POSE[build]
    assert 0 < constants["world.storage"]["value"] <= 0x4000000
    if build == max(START):
        assert record["features"][FEATURE] and record["symbols"]["anim/GraphPoseReady"] == hex(pose)
    assert syms["anim/FootResult"]["rva"] == START[build] + 0x3f4
    assert syms["anim/FootRay"]["rva"] == START[build] + 0x4c0
    b = img.img
    assert b[pose] == 0xe8
    assert struct.unpack_from("<I", b, pose - 53)[0] == 0x640
    assert struct.unpack_from("<I", b, pose - 32)[0] == 0x5e0
    slots = pose + 5 + struct.unpack_from("<i", b, pose + 1)[0]
    assert slots == syms["anim/ExportJoints"]["rva"]
    # A missing commit point must disable the feature, even with the original foot tap intact.
    damaged = copy.copy(img)
    damaged.img = b[:pose] + b"\0" + b[pose + 1:]
    assert not Resolver(damaged, doc).run()[2][FEATURE]
    print(f"PASS client {build}: pose {pose:#x}, slots {slots:#x}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binaries", type=Path, required=True)
    parser.add_argument("--cache", type=Path, default=Path.home() / ".local/state/kiln/exe-cache")
    parser.add_argument("--require-all", action="store_true")
    args = parser.parse_args()
    doc = subset(merged(ROOT / "sigdb/symbols/client.json"), FEATURE)
    records = {r["steam_build"]: r for p in (ROOT / "sigdb/builds/client").glob("*.json") if (r := json.loads(p.read_text()))}
    assert records.keys() == START.keys(), "update pinned client evidence"
    for build in sorted(START, reverse=True):
        rec = records[build]
        exe = args.binaries / f"client-{build}/enshrouded.exe"
        if not exe.is_file():
            exe = args.cache / (rec["sha256"] + ".exe")
        if not exe.is_file() and not args.require_all and build != max(START):
            print(f"SKIP client {build}: executable absent")
            continue
        verify(exe, rec, doc)
