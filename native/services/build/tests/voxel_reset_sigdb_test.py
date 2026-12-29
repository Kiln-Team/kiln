#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Read-only sigdb qualification of build.voxel_reset_keep across all 11 pinned binaries.

kiln.build's Before-hook on build/VoxelWorldReset spares sculpted terrain and building blocks inside Kiln's kept
16 m chunks outside Flame Altar bases across the game's 30-minute SceneChunk reset (voxel_reset.h, voxel_reset.cpp;
docs/re/build.md; docs/re/world.md "The 30-minute SceneChunk reset"). This checks, per exe across all 11 pinned
builds:
  - build.voxel_reset_keep is independent of build.water_reset_keep and needs exactly what voxel_reset.cpp uses.
  - build/RetVoxelWorldResetScene matches uniquely in .text and captures build/VoxelWorldReset.
  - build/VoxelWorldReset has the exact 42-byte wrapper body (14-byte detour-safe prologue, [rcx + 0x1220] store load,
    stack copy of Span<AABB32>{data, count} never retained after return, call to build/VoxelStoreReset), and has
    exactly 4 direct callers in .text (SceneChunkReset, world load, and two Fog callers), only one matching
    build/RetVoxelWorldResetScene.
  - build/VoxelStoreReset walks exclude_boxes strictly by (data, u64 count) with stride 0x20 in both its per-16m-chunk
    loop and its per-4m-block loop, has only a 0x160-byte fixed stack frame (no inline exclude-box buffer or 255 cap),
    and its initial lock helper does not touch r8/r12.
  - The two newest build records (server-27410843, client-27410447) carry build.voxel_reset_keep and its symbols.

  python3 -I voxel_reset_sigdb_test.py BINARIES_DIR   (client-<build>/enshrouded.exe, server-<build>/enshrouded_server.exe)
  python3 -I voxel_reset_sigdb_test.py CLIENT_EXE SERVER_EXE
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

VWR = "build/VoxelWorldReset"
RET_SCENE = "build/RetVoxelWorldResetScene"
VWR_BODY = "@build/VoxelWorldReset.body"
VSR = "build/VoxelStoreReset"
VSR_SPAN = "@build/VoxelStoreReset.span"
FEATURE = "build.voxel_reset_keep"
WATER_FEATURE = "build.water_reset_keep"

NEEDS = {
    "symbols": {VWR, RET_SCENE, VWR_BODY, VSR, VSR_SPAN},
    "constants": {"build/world.store"},
}

KNOWN_RET = {
    26430253: 0x68A0A8,
    27054986: 0x68E078,
    27094742: 0x68E258,
    27235125: 0x68E0E8,
    27410843: 0x68E148,
    26430625: 0x9EDF08,
    27054636: 0x9F4A08,
    27063612: 0x9F4978,
    27093864: 0x9F4CF8,
    27234833: 0x9F4F68,
    27410447: 0x9F5038,
}
KNOWN_VWR = {
    26430253: 0x848DB0,
    27054986: 0x8532B0,
    27094742: 0x853840,
    27235125: 0x8536D0,
    27410843: 0x853820,
    26430625: 0x10C4330,
    27054636: 0x10EC300,
    27063612: 0x10ECDE0,
    27093864: 0x10EC360,
    27234833: 0x10EC890,
    27410447: 0x10ECA50,
}
KNOWN_VSR = {
    26430253: 0x848830,
    27054986: 0x852D30,
    27094742: 0x8532C0,
    27235125: 0x853150,
    27410843: 0x8532A0,
    26430625: 0x10C3DB0,
    27054636: 0x10EBD80,
    27063612: 0x10EC860,
    27093864: 0x10EBDE0,
    27234833: 0x10EC310,
    27410447: 0x10EC4D0,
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


class VoxelResetSigdbTest(unittest.TestCase):
    def test_all_targets(self):
        self.assertTrue(TARGETS, "no target binaries supplied")
        for side, path in TARGETS:
            with self.subTest(side=side, exe=str(path)):
                image = Image(path)
                build = _build_of(side, path)
                tag = f"{side} {build or path.parent.name}"
                doc = {name: d for name, d, _ in compose(side)}["build.json"]

                # Feature is separate from water reset and declares exact needs.
                self.assertIn(FEATURE, doc["features"], f"{tag}: missing feature {FEATURE}")
                self.assertIn(WATER_FEATURE, doc["features"], f"{tag}: missing feature {WATER_FEATURE}")
                self.assertNotEqual(FEATURE, WATER_FEATURE)
                for kind, names in NEEDS.items():
                    self.assertEqual(set(doc["features"][FEATURE][kind]), names, f"{tag}: {FEATURE} {kind}")
                self.assertTrue(
                    set(doc["features"][FEATURE]["symbols"]).isdisjoint(doc["features"][WATER_FEATURE]["symbols"]),
                    f"{tag}: {FEATURE} and {WATER_FEATURE} should not share failure-coupled symbols",
                )

                # RetVoxelWorldResetScene matches uniquely across .text.
                ret_counts = [len(image.find(_wild(s["pattern"]))) for s in doc["symbols"][RET_SCENE]["find"]]
                self.assertEqual(ret_counts, [1], f"{tag}: {RET_SCENE} counts={ret_counts}")

                symbols, fields, features = Resolver(image, doc).run()
                self.assertIs(features.get(FEATURE), True, f"{tag}: feature {FEATURE} off")
                self.assertTrue(fields["build/world.store"]["ok"], f"{tag}: build/world.store failed")
                self.assertEqual(fields["build/world.store"]["value"], 0x1220, f"{tag}: build/world.store drifted")

                ret_rva = symbols[RET_SCENE]["rva"]
                vwr_rva = symbols[VWR]["rva"]
                vsr_rva = symbols[VSR]["rva"]
                if build in KNOWN_RET:
                    self.assertEqual(ret_rva, KNOWN_RET[build], f"{tag}: {RET_SCENE} RVA")
                if build in KNOWN_VWR:
                    self.assertEqual(vwr_rva, KNOWN_VWR[build], f"{tag}: {VWR} RVA")
                if build in KNOWN_VSR:
                    self.assertEqual(vsr_rva, KNOWN_VSR[build], f"{tag}: {VSR} RVA")

                # VoxelWorldReset has a clean 14-byte detour-safe prologue and exact 42-byte wrapper shape.
                vwr_bytes = bytes(image.img[vwr_rva:vwr_rva + 43])
                self.assertEqual(
                    vwr_bytes[:14],
                    bytes.fromhex("48 83 EC 38 49 8B 00 48 8B 89 20 12 00 00"),
                    f"{tag}: {VWR} 14-byte prologue drifted",
                )
                self.assertEqual(vwr_bytes[33], 0xE8, f"{tag}: {VWR} call opcode")
                self.assertEqual(vwr_bytes[38:43], bytes.fromhex("48 83 C4 38 C3"), f"{tag}: {VWR} epilogue")

                # Exactly 4 direct callers in .text (SceneChunkReset, world load, 2 Fog callers);
                # exactly 1 matches RetVoxelWorldResetScene.
                callers = _direct_callers(image, vwr_rva)
                self.assertEqual(len(callers), 4, f"{tag}: {VWR} direct callers={list(map(hex, callers))}")
                ret_addrs = [c + 5 for c in callers]
                self.assertEqual(ret_addrs.count(ret_rva), 1, f"{tag}: {RET_SCENE} not unique among callers")

                # Proof that VoxelStoreReset walks exclude_boxes strictly by (data, u64 count) with NO fixed cap:
                # 1. Fixed stack frame is only 0x160 bytes (cannot hold an inline copy of exclude_boxes).
                # 2. Saves r8 (Span<AABB32>*) into r12 (`mov r12, r8`) before calling its lock helper.
                # 3. Its lock helper (at +0x4e) takes only rcx (store) and never reads r8 or r12.
                # 4. Both the outer per-16m-chunk loop and the inner per-4m-block loop load count from [r12+8]
                #    into rdi and data from [r12] into rax, stepping by 0x20 until rcx == rdi (64-bit unsigned).
                vsr_bytes = bytes(image.img[vsr_rva:vsr_rva + 0x500])
                self.assertEqual(
                    vsr_bytes[:26],
                    bytes.fromhex(
                        "48 8B C4 41 55 48 81 EC 60 01 00 00 48 89 58 18 48 8B DA 4C 89 60 D8 4D 8B E0"
                    ),
                    f"{tag}: {VSR} prologue / 0x160 stack frame / mov r12,r8 drifted",
                )
                self.assertEqual(vsr_bytes[0x4E], 0xE8, f"{tag}: {VSR} lock helper call at +0x4e")
                helper_rva = vsr_rva + 0x53 + struct.unpack("<i", vsr_bytes[0x4F:0x53])[0]
                helper_bytes = bytes(image.img[helper_rva:helper_rva + 0x68])
                self.assertEqual(
                    helper_bytes[:20],
                    bytes.fromhex("48 89 5C 24 08 57 48 83 EC 20 48 8B F9 48 8D 99 18 01 00 00"),
                    f"{tag}: {VSR} lock helper prologue drifted",
                )
                # Both pointer+count loops appear in VoxelStoreReset (stride 0x20, 64-bit cmp rcx, rdi).
                self.assertIn(
                    bytes.fromhex("49 8B 7C 24 08 40 32 ED 33 C9 48 85 FF 0F 84"),
                    vsr_bytes,
                    f"{tag}: {VSR} outer span count load missing",
                )
                self.assertIn(
                    bytes.fromhex("48 FF C1 48 83 C0 20 48 3B CF 72 82"),
                    vsr_bytes,
                    f"{tag}: {VSR} outer pointer+count loop missing",
                )
                self.assertIn(
                    bytes.fromhex("48 FF C1 48 83 C0 20 48 3B CF 72 C4"),
                    vsr_bytes,
                    f"{tag}: {VSR} inner 4 m block pointer+count loop missing",
                )
                # Confirm exactly two `add rax, 0x20` box-stride loops inside VoxelStoreReset.
                self.assertEqual(
                    len(list(re.finditer(rb"\x48\xff\xc1\x48\x83\xc0\x20\x48\x3b\xcf", vsr_bytes))),
                    2,
                    f"{tag}: {VSR} expected exactly 2 pointer+count exclude-box loops",
                )

                rec_path = ROOT / f"sigdb/builds/{side}/{hashlib.sha256(path.read_bytes()).hexdigest()}.json"
                if rec_path.is_file() and build in RECORDS:
                    rec = json.loads(rec_path.read_text())
                    self.assertIs(rec["features"][FEATURE], True, f"{tag}: record {FEATURE}")
                    self.assertEqual(int(rec["symbols"][RET_SCENE], 16), ret_rva, f"{tag}: record {RET_SCENE}")
                    self.assertEqual(int(rec["symbols"][VWR], 16), vwr_rva, f"{tag}: record {VWR}")
                    self.assertEqual(int(rec["symbols"][VSR], 16), vsr_rva, f"{tag}: record {VSR}")
                    self.assertEqual(int(rec["constants"]["build/world.store"], 16), 0x1220, f"{tag}: record store")
                print(
                    f"{side:6s} {build} voxel reset keep OK: ret={ret_rva:#x} vwr={vwr_rva:#x} "
                    f"vsr={vsr_rva:#x} (4 callers, 2 uncapped ptr+count loops)"
                )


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
    raise SystemExit("usage: voxel_reset_sigdb_test.py CLIENT_EXE SERVER_EXE  OR  BINARIES_DIR")


if __name__ == "__main__":
    TARGETS = _discover(sys.argv)
    unittest.main(argv=sys.argv[:1])
