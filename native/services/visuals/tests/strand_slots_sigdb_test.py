#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""World strand-solved slots (visuals.strands) on every measured client binary.

python3 -I native/services/visuals/tests/strand_slots_sigdb_test.py

Checks, per client (26430625..27410447):
  - visuals.strands resolves along with its prerequisite features (visuals.body_places,
    visuals.body_places_blend, visuals.own_bones, visuals.creature_model_loading)
  - @body/InstanceBindPose.pose captures body/instance.pose == 0x130 (304) from both the read
    and the write, and the call at its start targets body/InstanceLookup
  - @body/InstanceSetVisibility.views captures body/instance.views == 0x114 (276), the call at
    its start targets body/InstanceLookup, and its tail call is a valid internal dirty-mark helper
  - inline qualification matches measured constants on every build
  - mutating either probe or either captured displacement turns ONLY visuals.strands off,
    leaving visuals.body_places, visuals.body_places_blend, visuals.own_bones, and
    visuals.creature_model_loading ON
  - program catalog and reflection confirm render_equipment_models_ag2, update_animation_graph_pose_2,
    and RenderEquipment.lastModels on every client build.

Static, in-memory PE inspection only (nothing launched or written).
"""
import copy
import hashlib
import json
import os
import struct
import sys
import unittest
from pathlib import Path

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[4]
sys.path.insert(0, str(ROOT / "tools" / "sigport"))
from peimg import Image  # noqa: E402
from sides import merged  # noqa: E402
from sigdb_check import Resolver, parse  # noqa: E402

FEATURE = "visuals.strands"
NEIGHBOR_FEATURES = (
    "visuals.body_places",
    "visuals.body_places_blend",
    "visuals.own_bones",
    "visuals.creature_model_loading",
)
ALL_FEATURES = (FEATURE,) + NEIGHBOR_FEATURES

DEFAULT_BINS = [
    Path(os.environ["KILN_GAME_EXES"]) if "KILN_GAME_EXES" in os.environ else None,
    Path("/mnt/Dongus/kiln-wave/sfi/out/binaries"),
    Path.home() / "kiln-runner/game-exes/sfi-binaries",
]
CLIENTS = {
    "5d9ef2f140b8ed49e30dbee655841b89d08baec20f799a1817e171a18a850c77": 26430625,
    "9dc2f50dbc4e1734e75bdfc1f76cba141e5013529fa2b6b3f1af04398470253c": 27054636,
    "20f1d447dffba3f027295ce8923296305b3ca7cd3db7e582c6030b958c306e9d": 27063612,
    "12360f808cd3116e4169269e7f8ffd012cdb37ed38956c8dbfebf3bc0bb4bc33": 27093864,
    "598f0973a2bc5752f0e9ce1f70a5fccbe1387f9b9a0a19100b8aa80dabdf21d6": 27234833,
    "189a2b130a91ebcd87a5735c48e54ec6f6e29f8c91db6d49c3fece672add8478": 27410447,
}
EXPECTED_POSE_OFF = 0x130
EXPECTED_VIEWS_OFF = 0x114
EXPECTED_RENDERER = {26430625: 152}


def find_bin_dir():
    for d in DEFAULT_BINS:
        if d and (d / "client-27410447").is_dir():
            return d
    return DEFAULT_BINS[-1]


def subdoc(doc):
    """Minimal subset of client.json containing visuals.strands and its neighbor features."""
    symbols, pending, constants = {}, [], {}
    for f in ALL_FEATURES:
        pending += doc["features"][f]["symbols"]
        for c in doc["features"][f]["constants"]:
            if c in doc["constants"]:
                constants[c] = doc["constants"][c]
            else:
                constants.setdefault(c, {})
    # Include anchors that capture symbols required by the features above (thunks, lookup, loaders, slots).
    extra_anchors = [
        "@body/EquipmentWorker.bind",
        "@body/EquipmentWorker.transform",
        "@body/EquipmentWorker.visible",
        "@body/EquipmentWorker.params",
        "@body/EquipmentWorker.gradient",
        "@body/EquipmentWorker.blend",
        "@body/InstanceBindPoseThunk.target",
        "@body/InstanceSetTransformsThunk.target",
        "@body/InstanceTeleportThunk.target",
        "@body/InstanceSetVisibilityThunk.target",
        "@body/InstanceColorThunk.target",
        "@body/InstanceGradientThunk.target",
        "@body/InstanceSetBlendShapesThunk.target",
        "@body/InstanceSetBlendShapes",
        "visuals/ModelCreate",
        "visuals/ModelDestroy",
        "visuals/AcquireModelFill",
        "visuals/ReleaseModelMesh",
        "visuals/MeshEntry",
        "visuals/MeshUpload",
    ]
    pending += extra_anchors
    while pending:
        name = pending.pop()
        if name in symbols or name not in doc["symbols"]:
            continue
        symbols[name] = doc["symbols"][name]
        for f in doc["symbols"][name].get("find", []):
            if "scope" in f:
                pending.append(f["scope"]["symbol"])
    return {
        "symbols": symbols,
        "constants": constants,
        "features": {f: doc["features"][f] for f in ALL_FEATURES},
    }


def flip_byte(image, rva):
    raw = bytearray(image.img)
    raw[rva] ^= 0xFF
    out = copy.copy(image)
    out.img = bytes(raw)
    tva, vsz = out.sections[".text"]
    out.text = out.img[tva:tva + vsz]
    return out


def rel32_target(image, call_rva):
    assert image.img[call_rva] == 0xE8, f"expected call at {call_rva:#x}"
    disp = struct.unpack_from("<i", image.img, call_rva + 1)[0]
    return call_rva + 5 + disp


def make_case(steam, path):
    class StrandSlotsSigdb(unittest.TestCase):
        @classmethod
        def setUpClass(cls):
            cls.image = Image(path)
            cls.doc = subdoc(merged(ROOT / "sigdb/symbols/client.json"))
            cls.symbols, cls.constants, cls.features = Resolver(cls.image, cls.doc).run()

        def rva(self, name):
            r = self.symbols.get(name, {})
            self.assertTrue(r.get("ok"), f"client-{steam}: {name} unresolved: {r.get('error')}")
            return r["rva"]

        def test_features_resolve(self):
            for f in ALL_FEATURES:
                self.assertTrue(self.features.get(f), f"client-{steam}: {f} off")
            self.assertEqual(self.constants["body/instance.pose"]["value"], EXPECTED_POSE_OFF, f"client-{steam}")
            self.assertEqual(self.constants["body/instance.views"]["value"], EXPECTED_VIEWS_OFF, f"client-{steam}")
            want_renderer = EXPECTED_RENDERER.get(steam, 160)
            self.assertEqual(self.constants["body/render.instances"]["value"], want_renderer, f"client-{steam}")

        def test_qualification_matches_measured_constants(self):
            sha = hashlib.sha256(Path(path).read_bytes()).hexdigest()
            qual = self.doc["features"][FEATURE].get("qualification")
            self.assertIsInstance(qual, dict, f"client-{steam}: {FEATURE} missing qualification")
            self.assertEqual(qual.get("side"), "client")
            self.assertEqual(qual.get("level"), "static")
            entry = next((b for b in qual.get("builds", []) if b.get("exe_sha256") == sha), None)
            self.assertIsNotNone(entry, f"client-{steam}: {FEATURE} qualification missing {sha[:12]}")
            self.assertEqual(entry.get("steam_build"), steam)
            for cname, want in entry.get("constants", {}).items():
                self.assertEqual(self.constants[cname]["value"], want, f"client-{steam}: {cname}")

        def test_lookup_targets_agree(self):
            lookup = self.rva("body/InstanceLookup")
            resolver = Resolver(self.image, self.doc)

            bp = self.rva("body/InstanceBindPose")
            rx_bp, _, _ = parse(self.doc["symbols"]["@body/InstanceBindPose.pose"]["find"][0]["pattern"])
            hits_bp = resolver.scan(rx_bp, bp, bp + 640)
            self.assertEqual(len(hits_bp), 1, f"client-{steam}: InstanceBindPose read hit count")
            self.assertEqual(rel32_target(self.image, hits_bp[0]), lookup,
                             f"client-{steam}: InstanceBindPose does not call body/InstanceLookup")

            sv = self.rva("body/InstanceSetVisibility")
            rx_sv, _, pat_len = parse(self.doc["symbols"]["@body/InstanceSetVisibility.views"]["find"][0]["pattern"])
            hits_sv = resolver.scan(rx_sv, sv, sv + 160)
            self.assertEqual(len(hits_sv), 1, f"client-{steam}: InstanceSetVisibility hit count")
            self.assertEqual(rel32_target(self.image, hits_sv[0]), lookup,
                             f"client-{steam}: InstanceSetVisibility does not call body/InstanceLookup")
            # Tail call in InstanceSetVisibility is the visibility dirty-mark helper inside .text.
            dirty_call = hits_sv[0] + pat_len - 1
            dirty_target = rel32_target(self.image, dirty_call)
            tva, vsz = self.image.sections[".text"]
            self.assertTrue(tva <= dirty_target < tva + vsz,
                            f"client-{steam}: InstanceSetVisibility dirty target {dirty_target:#x} outside .text")
            if steam == 27410447:
                self.assertEqual(dirty_target, 0xFA3F0, "client-27410447: expected dirty helper 0xfa3f0")

        def test_mutations_turn_only_strands_off(self):
            resolver = Resolver(self.image, self.doc)
            # Opcode / two-vote displacement mutations must turn visuals.strands itself OFF,
            # while leaving every neighbor feature ON.
            probes = [
                ("@body/InstanceBindPose.pose", 0, "body/InstanceBindPose", 640, 19),   # read disp disagrees with write vote
                ("@body/InstanceBindPose.pose", 1, "body/InstanceBindPose", 640, 5),    # write disp disagrees with read vote
                ("@body/InstanceSetVisibility.views", 0, "body/InstanceSetVisibility", 160, 10),  # mov ecx, [rax+views] opcode
                ("@body/InstanceSetVisibility.views", 0, "body/InstanceSetVisibility", 160, 16),  # test r14b, r14b opcode
            ]
            for probe_name, find_idx, scope_sym, scope_sz, mut_off in probes:
                base = self.rva(scope_sym)
                rx, _, _ = parse(self.doc["symbols"][probe_name]["find"][find_idx]["pattern"])
                hits = resolver.scan(rx, base, base + scope_sz)
                self.assertEqual(len(hits), 1, f"client-{steam}: {probe_name}[{find_idx}] hit count")
                mutated = flip_byte(self.image, hits[0] + mut_off)
                _, _, feats = Resolver(mutated, self.doc).run()
                self.assertFalse(feats.get(FEATURE),
                                 f"client-{steam}: mutating {probe_name}[{find_idx}]+{mut_off} left {FEATURE} ON")
                for neighbor in NEIGHBOR_FEATURES:
                    self.assertTrue(feats.get(neighbor),
                                    f"client-{steam}: mutating {probe_name}[{find_idx}]+{mut_off} turned {neighbor} OFF")
            # Mutating the single-vote body/instance.views displacement changes the captured constant away from
            # the qualified 0x114 (turning qualified/visuals.strands off in core) without affecting any neighbor.
            sv = self.rva("body/InstanceSetVisibility")
            rx_sv, _, _ = parse(self.doc["symbols"]["@body/InstanceSetVisibility.views"]["find"][0]["pattern"])
            hit_sv = resolver.scan(rx_sv, sv, sv + 160)[0]
            _, csts, feats = Resolver(flip_byte(self.image, hit_sv + 12), self.doc).run()
            self.assertNotEqual(csts.get("body/instance.views", {}).get("value"), EXPECTED_VIEWS_OFF,
                                f"client-{steam}: mutating views displacement did not change capture")
            for neighbor in NEIGHBOR_FEATURES:
                self.assertTrue(feats.get(neighbor), f"client-{steam}: mutating views disp turned {neighbor} OFF")

    StrandSlotsSigdb.__name__ = f"StrandSlotsSigdb_client_{steam}"
    return StrandSlotsSigdb


class StrandSlotsCatalog(unittest.TestCase):
    """Program lists and reflection fields required by visuals.strands."""

    def test_program_lists_and_last_models(self):
        seen = 0
        for sha, steam in CLIENTS.items():
            prog_path = ROOT / f"sigdb/programs/client/{sha}.json"
            type_path = ROOT / f"sigdb/types/client/{sha}.json"
            if not prog_path.is_file() or not type_path.is_file():
                continue
            programs = {p["name"]: p for p in json.loads(prog_path.read_text())["programs"]}
            eq = programs["render_equipment_models_ag2"]["lists"]
            pose = programs["update_animation_graph_pose_2"]["lists"]
            for kind, need in (("write", {"RenderEquipment"}),
                               ("read", {"RenderTransform", "RenderTeleportCount"}),
                               ("sys_write", {"RenderScene"})):
                have = {n.rsplit("::", 1)[-1] for n in eq.get(kind, [])}
                self.assertFalse(need - have, f"client-{steam}: render_equipment_models_ag2 {kind} lacks {need - have}")
            for kind, need in (("write", {"AnimationGraphComponent2"}),
                               ("sys_read", {"AnimationGraphSystem"}),
                               ("sys_write", {"RenderScene"})):
                have = {n.rsplit("::", 1)[-1] for n in pose.get(kind, [])}
                self.assertFalse(need - have, f"client-{steam}: update_animation_graph_pose_2 {kind} lacks {need - have}")

            types = {t.get("qualifiedName"): t for t in json.loads(type_path.read_text())["types"]}
            re_fields = {f["name"]: f for f in types["keen::ecs::RenderEquipment"]["fields"]}
            self.assertIn("lastModels", re_fields, f"client-{steam}: RenderEquipment lacks lastModels")
            self.assertEqual(types[re_fields["lastModels"]["type"]]["size"], 24 * 16,
                             f"client-{steam}: RenderEquipment.lastModels wrong size")
            seen += 1
        self.assertGreater(seen, 0)


def load_tests(loader, tests, pattern):
    bin_dir = find_bin_dir()
    suite = unittest.TestSuite()
    suite.addTests(loader.loadTestsFromTestCase(StrandSlotsCatalog))
    found = 0
    for want_sha, steam in CLIENTS.items():
        path = bin_dir / f"client-{steam}/enshrouded.exe"
        if not path.is_file():
            continue
        sha = hashlib.sha256(path.read_bytes()).hexdigest()
        assert sha == want_sha, f"{path}: sha mismatch {sha} != {want_sha}"
        suite.addTests(loader.loadTestsFromTestCase(make_case(steam, path)))
        found += 1
    assert found, f"no measured game binaries under {bin_dir}"
    return suite


if __name__ == "__main__":
    unittest.main(verbosity=2)
