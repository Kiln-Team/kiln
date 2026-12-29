#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Read-only sigdb qualification of build.water_reset_keep across the pinned binaries.

kiln.build's Before-hook on build/WaterSceneReset and Before/After hooks on build/WaterReloadChunk spare water inside
Kiln's kept 16 m chunks outside Flame Altar bases across the game's 30-minute SceneChunk reset and static-water reload
(water_reset.h; docs/re/world.md "The 30-minute SceneChunk reset"). This checks, per exe across all 11 pinned builds:
the feature needs exactly what water_reset.cpp uses, WaterSceneReset / WaterReloadChunk / WaterReloadBoxLimit /
WaterSaveRecord match cleanly, every offset and per-8m-chunk limit resolves to the known value (including the +0x12f0
base-box offset on 26430253/26430625 vs +0x1330 on 2705xxxx..2741xxxx), each hooked function has exactly one direct
caller in .text, and the two newest build records carry the feature, symbols and constants.

  python3 -I water_reset_sigdb_test.py BINARIES_DIR   (client-<build>/enshrouded.exe, server-<build>/enshrouded_server.exe)
  python3 -I water_reset_sigdb_test.py CLIENT_EXE SERVER_EXE
"""
import hashlib
import json
from pathlib import Path
import re
import struct
import sys
import unittest

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[4]
sys.path.insert(0, str(ROOT / "tools/sigport"))
from peimg import Image
from sides import compose
from sigdb_check import HOLE, Resolver

RESET = "build/WaterSceneReset"
RELOAD = "build/WaterReloadChunk"
RELOAD_LIM = "build/WaterReloadBoxLimit"
SAVE_REC = "build/WaterSaveRecord"
FEATURE = "build.water_reset_keep"

NEEDS = {
    "symbols": {
        RESET,
        "@build/WaterSceneReset.fields",
        RELOAD,
        "@build/WaterReloadChunk.fields",
        RELOAD_LIM,
        SAVE_REC,
        "@build/WaterSaveRecord.origin",
    },
    "constants": {
        "build/water.sim_world",
        "build/water.sim_chunks_z",
        "build/water.sim_origin",
        "build/water.sim_origin_z",
        "build/water.base_boxes",
        "build/water.base_boxes_count",
        "build/water.reset_box_limit",
        "build/water.reload_box_limit",
    },
}

COMMON_FIELDS = {
    "build/water.sim_world": 0x40,
    "build/water.sim_chunks_z": 0x78,
    "build/water.sim_origin": 0x84,
    "build/water.sim_origin_z": 0x8C,
    "build/water.reset_box_limit": 255,
    "build/water.reload_box_limit": 32,
}
OLD_BUILDS = {26430253, 26430625}  # base_boxes at +0x12f0 / +0x12f8 (before failed-wake set was added)
KNOWN_RESET = {
    26430253: 0x8E4750,
    27054986: 0x8F42C0,
    27094742: 0x8F4850,
    27235125: 0x8F46E0,
    27410843: 0x8F48C0,
    26430625: 0x115E8C0,
    27054636: 0x118BE80,
    27063612: 0x118C960,
    27093864: 0x118BEE0,
    27234833: 0x118C410,
    27410447: 0x118C660,
}
KNOWN_RELOAD = {
    26430253: 0x8BE4F0,
    27054986: 0x8CC9C0,
    27094742: 0x8CCF50,
    27235125: 0x8CCDE0,
    27410843: 0x8CCFC0,
    26430625: 0x1138880,
    27054636: 0x11647A0,
    27063612: 0x1165280,
    27093864: 0x1164800,
    27234833: 0x1164D30,
    27410447: 0x1164F80,
}
RECORDS = {27410447, 27410843}


def _wild(pattern):
    return HOLE.sub(
        lambda m: "??" if m.group(2) == "d8" else ("?? ??" if m.group(2) == "d16" else "?? ?? ?? ??"), pattern
    )


def _build_of(side, path):
    m = re.fullmatch(rf"{side}-(\d+)", path.parent.name)
    if m:
        return int(m.group(1))
    rec = ROOT / f"sigdb/builds/{side}/{hashlib.sha256(path.read_bytes()).hexdigest()}.json"
    return json.loads(rec.read_text())["steam_build"] if rec.is_file() else None


def _direct_callers(image, target_rva):
    text, size = image.sections[".text"]
    code = bytes(image.img[text:text + size])
    hits = []
    for m in re.finditer(rb"\xe8(....)", code, re.S):
        at = text + m.start()
        if at + 5 + struct.unpack("<i", m.group(1))[0] == target_rva:
            hits.append(at)
    return hits


class WaterResetSigdbTest(unittest.TestCase):
    def test_all_targets(self):
        self.assertTrue(TARGETS, "no target binaries supplied")
        for side, path in TARGETS:
            with self.subTest(side=side, exe=str(path)):
                image = Image(path)
                build = _build_of(side, path)
                tag = f"{side} {build or path.parent.name}"
                doc = {name: d for name, d, _ in compose(side)}["build.json"]
                for kind, names in NEEDS.items():
                    self.assertEqual(set(doc["features"][FEATURE][kind]), names, f"{tag}: {FEATURE} {kind}")

                # Check pattern uniqueness on WaterSceneReset (1 of its 2 strategies matches once), WaterReloadChunk, SaveRecord.
                reset_counts = [len(image.find(_wild(s["pattern"]))) for s in doc["symbols"][RESET]["find"]]
                self.assertEqual(sum(reset_counts), 1, f"{tag}: {RESET} counts={reset_counts}")
                reload_counts = [len(image.find(_wild(s["pattern"]))) for s in doc["symbols"][RELOAD]["find"]]
                self.assertEqual(reload_counts, [1], f"{tag}: {RELOAD}")
                save_counts = [len(image.find(_wild(s["pattern"]))) for s in doc["symbols"][SAVE_REC]["find"]]
                self.assertEqual(save_counts, [1], f"{tag}: {SAVE_REC}")

                symbols, fields, features = Resolver(image, doc).run()
                self.assertIs(features.get(FEATURE), True, f"{tag}: feature {FEATURE} off")

                expected_boxes = 0x12F0 if build in OLD_BUILDS else 0x1330
                expected = dict(COMMON_FIELDS)
                expected["build/water.base_boxes"] = expected_boxes
                expected["build/water.base_boxes_count"] = expected_boxes + 8
                for key, val in expected.items():
                    self.assertTrue(fields[key]["ok"], f"{tag}: {key} failed: {fields[key]}")
                    self.assertEqual(fields[key]["value"], val, f"{tag}: {key} drifted")

                reset_rva = symbols[RESET]["rva"]
                reload_rva = symbols[RELOAD]["rva"]
                lim_rva = symbols[RELOAD_LIM]["rva"]
                if build in KNOWN_RESET:
                    self.assertEqual(reset_rva, KNOWN_RESET[build], f"{tag}: {RESET} RVA")
                if build in KNOWN_RELOAD:
                    self.assertEqual(reload_rva, KNOWN_RELOAD[build], f"{tag}: {RELOAD} RVA")

                # Each hooked entry has exactly one direct caller (WaterSceneResetDispatch and WaterReloadStaticScenes).
                self.assertEqual(len(_direct_callers(image, reset_rva)), 1, f"{tag}: {RESET} direct callers")
                self.assertEqual(len(_direct_callers(image, reload_rva)), 1, f"{tag}: {RELOAD} direct callers")

                # WaterReloadChunk loads chunk_id from [rbp + 0x6a8] (= stack1 at entry_rsp + 0x30).
                self.assertIn(b"\x44\x8b\xa5\xa8\x06\x00\x00", bytes(image.img[reload_rva:reload_rva + 0x60]),
                              f"{tag}: {RELOAD} stack1 chunk_id load")

                rec_path = ROOT / f"sigdb/builds/{side}/{hashlib.sha256(path.read_bytes()).hexdigest()}.json"
                if rec_path.is_file() and build in RECORDS:
                    rec = json.loads(rec_path.read_text())
                    self.assertIs(rec["features"][FEATURE], True, f"{tag}: record {FEATURE}")
                    self.assertEqual(int(rec["symbols"][RESET], 16), reset_rva, f"{tag}: record {RESET}")
                    self.assertEqual(int(rec["symbols"][RELOAD], 16), reload_rva, f"{tag}: record {RELOAD}")
                    self.assertEqual(int(rec["symbols"][RELOAD_LIM], 16), lim_rva, f"{tag}: record {RELOAD_LIM}")
                    for key, val in expected.items():
                        self.assertEqual(int(rec["constants"][key], 16), val, f"{tag}: record {key}")
                print(f"{side:6s} {build} water reset keep OK: reset={reset_rva:#x} reload={reload_rva:#x} boxes={expected_boxes:#x}")


def _discover(argv):
    if len(argv) == 2 and Path(argv[1]).is_dir():
        found = []
        for d in sorted(Path(argv[1]).iterdir()):
            if d.name.startswith("client-") and (d / "enshrouded.exe").is_file():
                found.append(("client", d / "enshrouded.exe"))
            elif d.name.startswith("server-") and (d / "enshrouded_server.exe").is_file():
                found.append(("server", d / "enshrouded_server.exe"))
        return found
    if len(argv) == 3:
        return [("client", Path(argv[1])), ("server", Path(argv[2]))]
    raise SystemExit("usage: water_reset_sigdb_test.py CLIENT_EXE SERVER_EXE  OR  BINARIES_DIR")


if __name__ == "__main__":
    TARGETS = _discover(sys.argv)
    unittest.main(argv=sys.argv[:1])
