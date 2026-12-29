#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Check the client foot tap and the original ray helper as data. No executable is run.
python3 -I native/services/creatures/tests/foot_lead_sigdb_test.py --binaries /path/to/binaries --require-all
"""
import argparse
import copy
import hashlib
import json
from pathlib import Path
import struct
import sys

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[4]
sys.path.insert(0, str(ROOT / "tools/sigport"))
from peimg import Image  # noqa: E402
from sides import merged  # noqa: E402
from sigdb_check import HOLE, Resolver  # noqa: E402

FEATURE = "creatures.foot_lead"
START = {27410447: 0x38f220, 27234833: 0x38f220, 27093864: 0x38f130, 27063612: 0x38f000,
         27054636: 0x38f000, 26430625: 0x38a7c0, 26404966: 0x38a6e0}
OFFSETS = {"anim/foot.time": 0x1b8, "anim/foot.ids": 0x318, "anim/foot.state": 0x5d2bfb0a,
           "anim/foot.enabled": 0x54, "anim/foot.cosine": 0x58, "anim/instance.kind": 0xfc4,
           "anim/instance.client_kind": 1, "anim/map.bits": 8, "anim/map.keys": 40,
           "creatures/map.cap": 16, "creatures/map.values": 64, "spawn/record.template": 40}


def subset(doc, feature=FEATURE):
    # Include the other services' captures and scopes, without scanning unrelated parts of the image.
    f = doc["features"][feature]
    names = set(f["symbols"] + f["constants"])
    while True:
        before = len(names)
        for name, row in doc["symbols"].items():
            for find in row.get("find", []):
                if name in names or any(key in names for key, _ in HOLE.findall(find["pattern"])):
                    names.add(name)
                    if "scope" in find:
                        names.add(find["scope"]["symbol"])
        if len(names) == before:
            break
    return {"features": {feature: f}, **{s: {k: v for k, v in doc[s].items() if k in names} for s in ("symbols", "constants")}}


def verify(path, record, doc):
    build = record["steam_build"]
    assert hashlib.sha256(path.read_bytes()).hexdigest() == record["sha256"], path
    img = Image(path)
    syms, constants, features = Resolver(img, doc).run()
    assert features[FEATURE], (build, {k: v for k, v in syms.items() if not v["ok"]})
    start = START[build]
    site, ray = start + 0x3f4, start + 0x4c0
    for name, value in (("anim/GenericFeetRaycast", start), ("anim/FootResult", site), ("anim/FootRay", ray)):
        assert syms[name]["rva"] == value, (build, name)
        if build == max(START):
            assert record["features"][FEATURE] and record["symbols"][name] == hex(value)
    for name, value in OFFSETS.items():
        assert constants[name]["value"] == value, (build, name)
    # The current cast uses xmm2 = -1 (no radius clamp), and the contact slot is exactly 40 bytes.
    b = img.img
    const = start + 0x2d6 + struct.unpack_from("<i", b, start + 0x2d2)[0]
    assert struct.unpack_from("<f", b, const)[0] == -1
    assert b[site:site + 7] == bytes.fromhex("48 ff c7 49 83 c4 28")
    assert b[start + 0xe7:start + 0xf2] == bytes.fromhex("89 75 e0 c7 44 24 20 03 00 00 00")
    assert b[start + 0x114:start + 0x12b] == bytes.fromhex("f3 0f 11 45 0c 49 8b ce f3 41 0f 10 44 24 04 f3 0f 11 45 10 89 45 f0")
    assert b[start + 0x434] == 0xe8
    feed = start + 0x439 + struct.unpack_from("<i", b, start + 0x435)[0]
    assert b[feed + 0x50:feed + 0x5c] == bytes.fromhex("41 80 79 25 00 74 57 41 0f b6 49 24")
    assert b[feed + 0xb1:feed + 0xbd] == bytes.fromhex("49 83 c2 28 48 83 c0 1c 48 83 c3 0c")
    for address in (site, ray):
        damaged = copy.copy(img)
        damaged.img = b[:address] + b"\x00" + b[address + 1:]
        assert not Resolver(damaged, doc).run()[2][FEATURE], (build, hex(address))
    print(f"PASS client {build}: tap {site:#x}, ray {ray:#x}, feed {feed:#x}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binaries", type=Path, required=True)
    parser.add_argument("--cache", type=Path, default=Path.home() / ".local/state/kiln/exe-cache")
    parser.add_argument("--require-all", action="store_true")
    args = parser.parse_args()
    doc = subset(merged(ROOT / "sigdb/symbols/client.json"))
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
