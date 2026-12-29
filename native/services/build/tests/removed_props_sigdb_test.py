#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Read-only sigdb qualification of build.prop_reset_keep across all 11 pinned binaries.

kiln.build's Before-hook on build/SceneChunkLoadStep keeps natural trees and baked world props removed by mods with
default flags gone across the game's 30-minute SceneChunk reset (removed_props.h, removed_props.cpp; docs/re/build.md
§21). This checks, per exe across all 11 pinned builds:
  - build.prop_reset_keep is independent of build.voxel_reset_keep and build.water_reset_keep (disjoint symbols) and
    declares exactly what removed_props.cpp uses.
  - build/SceneChunkLoadStep matches uniquely in .text, resolves to its known RVA on all 11 pinned builds, has a clean
    15-byte detour-safe prologue, and has exactly 1 direct caller in .text (the server-storage chunk loader).
  - That single caller resets the chunk's load cursor (+0x8c) to 0 on transition to state 1 and returns unfinished on false.
  - @build/SceneChunkLoadStep.fields resolves and captures all 8 SceneChunk and SceneEntityChunkResource offsets
    (cell=0x30, destroyed_bits=0x38, destroyed_bits_count=0x40, destroyed_set=0x50, destroyed_ver=0x54, cursor=0x8c,
    entities=0x18, entities_count=0x1c), verifies the *budget == 0 early exit after bitset allocation, the 20-byte
    SceneEntityChunkSpawnEntry layout, and the 16-byte TemplateReference GUID array at asset +0x00.
  - The two newest build records (server-27410843, client-27410447) carry build.prop_reset_keep, its symbols, and all
    8 constants.

  python3 -I removed_props_sigdb_test.py BINARIES_DIR   (client-<build>/enshrouded.exe, server-<build>/enshrouded_server.exe)
  python3 -I removed_props_sigdb_test.py CLIENT_EXE SERVER_EXE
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

STEP = "build/SceneChunkLoadStep"
FIELDS = "@build/SceneChunkLoadStep.fields"
FEATURE = "build.prop_reset_keep"
OTHER_FEATURES = ("build.voxel_reset_keep", "build.water_reset_keep")

EXPECTED_CONSTS = {
    "build/scene_chunk.cell": 0x30,
    "build/scene_chunk.destroyed_bits": 0x38,
    "build/scene_chunk.destroyed_bits_count": 0x40,
    "build/scene_chunk.destroyed_set": 0x50,
    "build/scene_chunk.destroyed_ver": 0x54,
    "build/scene_chunk.cursor": 0x8C,
    "build/scene_asset.entities": 0x18,
    "build/scene_asset.entities_count": 0x1C,
}

NEEDS = {
    "symbols": {STEP, FIELDS},
    "constants": set(EXPECTED_CONSTS.keys()),
}

KNOWN_STEP = {
    26430253: 0x66DD00,
    27054986: 0x671940,
    27094742: 0x671AE0,
    27235125: 0x671970,
    27410843: 0x6719D0,
    26430625: 0x9D1E10,
    27054636: 0x9D8580,
    27063612: 0x9D84F0,
    27093864: 0x9D8830,
    27234833: 0x9D8AA0,
    27410447: 0x9D8B70,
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
    for m in re.finditer(rb"(?=\xe8(....))", code, re.S):
        at = text + m.start()
        if at + 5 + struct.unpack("<i", m.group(1))[0] == target_rva:
            hits.append(at)
    return hits


class RemovedPropsSigdbTest(unittest.TestCase):
    def test_all_targets(self):
        self.assertTrue(TARGETS, "no target binaries supplied")
        for side, path in TARGETS:
            with self.subTest(side=side, exe=str(path)):
                image = Image(path)
                build = _build_of(side, path)
                tag = f"{side} {build or path.parent.name}"
                doc = {name: d for name, d, _ in compose(side)}["build.json"]

                # Feature is independent of voxel/water reset features and declares exact needs.
                self.assertIn(FEATURE, doc["features"], f"{tag}: missing feature {FEATURE}")
                for kind, names in NEEDS.items():
                    self.assertEqual(set(doc["features"][FEATURE][kind]), names, f"{tag}: {FEATURE} {kind}")
                for other in OTHER_FEATURES:
                    self.assertIn(other, doc["features"], f"{tag}: missing feature {other}")
                    self.assertTrue(
                        set(doc["features"][FEATURE]["symbols"]).isdisjoint(doc["features"][other]["symbols"]),
                        f"{tag}: {FEATURE} and {other} should not share failure-coupled symbols",
                    )

                # SceneChunkLoadStep matches uniquely across .text.
                step_counts = [len(image.find(_wild(s["pattern"]))) for s in doc["symbols"][STEP]["find"]]
                self.assertEqual(step_counts, [1], f"{tag}: {STEP} counts={step_counts}")

                symbols, fields, features = Resolver(image, doc).run()
                self.assertIs(features.get(FEATURE), True, f"{tag}: feature {FEATURE} off")
                self.assertTrue(symbols[STEP]["ok"], f"{tag}: {STEP} failed")
                self.assertTrue(symbols[FIELDS]["ok"], f"{tag}: {FIELDS} failed")

                step_rva = symbols[STEP]["rva"]
                if build in KNOWN_STEP:
                    self.assertEqual(step_rva, KNOWN_STEP[build], f"{tag}: {STEP} RVA")

                for cname, expected in EXPECTED_CONSTS.items():
                    self.assertTrue(fields[cname]["ok"], f"{tag}: {cname} failed")
                    self.assertEqual(fields[cname]["value"], expected, f"{tag}: {cname} drifted")

                # Clean 15-byte detour-safe prologue saving r9/r8/rcx to shadow space.
                step_bytes = bytes(image.img[step_rva:step_rva + 15])
                self.assertEqual(
                    step_bytes,
                    bytes.fromhex("4C 89 4C 24 20 4C 89 44 24 18 48 89 4C 24 08"),
                    f"{tag}: {STEP} 15-byte prologue drifted",
                )

                # Exactly 1 direct caller in .text (the server-storage SceneChunk loader).
                callers = _direct_callers(image, step_rva)
                self.assertEqual(len(callers), 1, f"{tag}: {STEP} direct callers={list(map(hex, callers))}")
                caller_rva = callers[0]

                # On entering state 1 it stores r14d (zero) to [rbx + 0x8c]. Check the store itself.
                caller_window = bytes(image.img[max(0, caller_rva - 0x200):caller_rva])
                self.assertIn(bytes.fromhex("C6 03 01 FE 43 02 48 8B 4D C0 44 89 B3 8C 00 00 00"),
                              caller_window, f"{tag}: caller missing state 1 cursor reset")

                # Follow both branches. A zero budget must reach xor al,al in the step epilogue.
                window = bytes(image.img[step_rva:step_rva + 768])
                branch = window.index(bytes.fromhex("85 C0 0F 84"))
                target = step_rva + branch + 8 + struct.unpack_from("<i", window, branch + 4)[0]
                self.assertEqual(image.img[target:target + 8], bytes.fromhex("32 C0 44 0F 28 8C 24 20"),
                                 f"{tag}: zero budget no longer returns false")
                # A false result skips completion, drops the temporary asset reference and returns false.
                self.assertEqual(image.img[caller_rva + 5:caller_rva + 8], bytes.fromhex("84 C0 74"))
                retry = caller_rva + 9 + struct.unpack_from("<b", image.img, caller_rva + 8)[0]
                self.assertEqual(image.img[retry:retry + 16],
                                 bytes.fromhex("48 85 FF 0F 84 A1 00 00 00 41 8B D7 48 8B CF E8"),
                                 f"{tag}: caller no longer releases on false")
                self.assertEqual(image.img[retry + 20:retry + 23], bytes.fromhex("32 C0 E9"),
                                 f"{tag}: caller no longer returns unfinished")

                rec_path = ROOT / f"sigdb/builds/{side}/{hashlib.sha256(path.read_bytes()).hexdigest()}.json"
                if rec_path.is_file() and build in RECORDS:
                    rec = json.loads(rec_path.read_text())
                    self.assertIs(rec["features"][FEATURE], True, f"{tag}: record {FEATURE}")
                    self.assertEqual(int(rec["symbols"][STEP], 16), step_rva, f"{tag}: record {STEP}")
                    for cname, expected in EXPECTED_CONSTS.items():
                        self.assertEqual(int(rec["constants"][cname], 16), expected, f"{tag}: record {cname}")

                print(f"{side:6s} {build} prop reset keep OK: step={step_rva:#x} (1 caller at {caller_rva:#x})")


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
    raise SystemExit("usage: removed_props_sigdb_test.py CLIENT_EXE SERVER_EXE  OR  BINARIES_DIR")


if __name__ == "__main__":
    TARGETS = _discover(sys.argv)
    unittest.main(argv=sys.argv[:1])
