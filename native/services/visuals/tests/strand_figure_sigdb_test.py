#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Preview figure strand slots (visuals.strands_figure) on every measured client binary.

python3 -I native/services/visuals/tests/strand_figure_sigdb_test.py [--bin-dir <dir>]

Checks, per client (26430625..27410447):
  - client 26430625: visuals.strands_figure is OFF with exact missing feature symbols
    {ui/BarberAppearancePrefixRet, ui/CharSelAppearancePrefixRet}, while @preview/Update.finished
    itself still resolves preview/figure.locals == 0xe8 and preview/figure.count == 0xf0
  - clients 27054636..27410447: visuals.strands_figure and its neighbor features (visuals.strands,
    visuals.body_preview, visuals.preview_parts, visuals.body_places_blend,
    visuals.creature_model_loading) resolve ON
  - @preview/Update.finished captures preview/figure.locals == 0xe8 (232),
    preview/figure.count == 0xf0 (240), and preview/figure.pose == 0xf8 (248) immediately
    preceding @preview/Update.figure_submit
  - inline qualification matches measured constants on 27054636..27410447 and omits 26430625
  - mutating opcode bytes of @preview/Update.finished (before @preview/Update.figure_submit) turns
    ONLY visuals.strands_figure OFF, leaving visuals.strands, visuals.body_preview,
    visuals.preview_parts, visuals.body_places_blend, and visuals.creature_model_loading ON
  - mutating the locals or count displacement changes the captured constant away from the
    qualified value without turning any neighbor feature OFF.

Static, in-memory PE inspection only (nothing launched or written).
"""
import copy
import hashlib
import os
import sys
import unittest
from pathlib import Path

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[4]
sys.path.insert(0, str(ROOT / "tools" / "sigport"))
from peimg import Image  # noqa: E402
from sides import merged  # noqa: E402
from sigdb_check import Resolver, parse  # noqa: E402

FEATURE = "visuals.strands_figure"
NEIGHBOR_FEATURES = (
    "visuals.strands",
    "visuals.body_preview",
    "visuals.preview_parts",
    "visuals.body_places_blend",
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
NO_CREATOR = 26430625
WANT_OFFSETS = {
    "preview/figure.scene": 0x20,
    "preview/figure.graph": 0xD8,
    "preview/figure.locals": 0xE8,
    "preview/figure.count": 0xF0,
    "preview/figure.pose": 0xF8,
    "body/instance.pose": 0x130,
    "body/instance.views": 0x114,
    "body/render.instances": 0xA0,
}


def find_bin_dir():
    if "--bin-dir" in sys.argv:
        at = sys.argv.index("--bin-dir")
        chosen = Path(sys.argv[at + 1])
        del sys.argv[at:at + 2]
        return chosen
    for d in DEFAULT_BINS:
        if d and (d / "client-27410447").is_dir():
            return d
    return DEFAULT_BINS[-1]


def subdoc(doc):
    """Minimal subset of client.json containing visuals.strands_figure and its neighbor features."""
    def captured_by(*names):
        return [
            name for name, symbol in doc["symbols"].items()
            if any("{%s:" % n in f.get("pattern", "") for f in symbol.get("find", []) for n in names)
        ]

    symbols, seen, constants = {}, set(), {}
    pending = []
    for f in ALL_FEATURES:
        feat = doc["features"][f]
        pending += list(feat["symbols"])
        pending += captured_by(*feat["constants"])
        for c in feat["constants"]:
            constants[c] = doc["constants"].get(c, {})
    pending += [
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
        "preview/PresetFind",
        "visuals/ModelCreate",
        "visuals/ModelDestroy",
        "visuals/AcquireModelFill",
        "visuals/ReleaseModelMesh",
        "visuals/MeshEntry",
        "visuals/MeshUpload",
    ]
    while pending:
        name = pending.pop()
        if name in seen:
            continue
        seen.add(name)
        if name not in doc["symbols"]:
            pending += captured_by(name)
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


def make_case(steam, path):
    class StrandFigureSigdb(unittest.TestCase):
        @classmethod
        def setUpClass(cls):
            cls.image = Image(path)
            cls.doc = subdoc(merged(ROOT / "sigdb/symbols/client.json"))
            cls.resolver = Resolver(cls.image, cls.doc)
            cls.symbols, cls.constants, cls.features = cls.resolver.run()

        def rva(self, name):
            r = self.symbols.get(name, {})
            self.assertTrue(r.get("ok"), f"client-{steam}: {name} unresolved: {r.get('error')}")
            return r["rva"]

        def missing(self):
            return [
                (n, r.get("error"))
                for part in (self.symbols, self.constants)
                for n, r in part.items()
                if not r.get("ok")
            ]

        def test_feature_and_offsets(self):
            if steam == NO_CREATOR:
                self.assertFalse(self.features.get(FEATURE), "client-26430625: visuals.strands_figure must be OFF")
                missing_feat_syms = {
                    n for n, _ in self.missing() if n in self.doc["features"][FEATURE]["symbols"]
                }
                self.assertEqual(
                    missing_feat_syms,
                    {"ui/BarberAppearancePrefixRet", "ui/CharSelAppearancePrefixRet"},
                    f"client-26430625: unexpected missing symbols {missing_feat_syms}",
                )
                # @preview/Update.finished itself still resolves the exact span offsets on 26430625.
                self.assertEqual(self.constants["preview/figure.locals"].get("value"), 0xE8)
                self.assertEqual(self.constants["preview/figure.count"].get("value"), 0xF0)
                return

            for f in ALL_FEATURES:
                self.assertTrue(self.features.get(f), f"client-{steam}: {f} off: {self.missing()}")
            got = {name: self.constants[name].get("value") for name in WANT_OFFSETS}
            self.assertEqual(got, WANT_OFFSETS, f"client-{steam}")

        def test_qualification_matches_measured_constants(self):
            sha = hashlib.sha256(Path(path).read_bytes()).hexdigest()
            qual = self.doc["features"][FEATURE].get("qualification")
            self.assertIsInstance(qual, dict, f"client-{steam}: {FEATURE} missing qualification")
            self.assertEqual(qual.get("side"), "client")
            self.assertEqual(qual.get("level"), "static")
            entry = next((b for b in qual.get("builds", []) if b.get("exe_sha256") == sha), None)
            if steam == NO_CREATOR:
                self.assertIsNone(entry, "client-26430625 must NOT be in visuals.strands_figure qualification")
                return
            self.assertIsNotNone(entry, f"client-{steam}: {FEATURE} qualification missing {sha[:12]}")
            self.assertEqual(entry.get("steam_build"), steam)
            for cname, want in entry.get("constants", {}).items():
                self.assertEqual(self.constants[cname]["value"], want, f"client-{steam}: {cname}")

        def test_finished_probe_immediately_precedes_figure_submit(self):
            upd = self.rva("preview/Update")
            rx_fin, _, fin_len = parse(self.doc["symbols"]["@preview/Update.finished"]["find"][0]["pattern"])
            rx_sub, _, _ = parse(self.doc["symbols"]["@preview/Update.figure_submit"]["find"][0]["pattern"])
            hits_fin = self.resolver.scan(rx_fin, upd, upd + 4815)
            hits_sub = self.resolver.scan(rx_sub, upd, upd + 4815)
            self.assertEqual(len(hits_fin), 1, f"client-{steam}: @preview/Update.finished hit count")
            self.assertEqual(len(hits_sub), 1, f"client-{steam}: @preview/Update.figure_submit hit count")
            # @preview/Update.finished ends with `41 8B 96 {preview/figure.pose:d32}` (7 bytes),
            # which is the exact start of @preview/Update.figure_submit.
            self.assertEqual(
                hits_fin[0] + fin_len - 7,
                hits_sub[0],
                f"client-{steam}: @preview/Update.finished ({hits_fin[0]:#x}+{fin_len - 7}) "
                f"does not meet @preview/Update.figure_submit ({hits_sub[0]:#x})",
            )

        def test_mutations_turn_only_strands_figure_off(self):
            if steam == NO_CREATOR:
                self.skipTest("visuals.strands_figure is off on 26430625")
            upd = self.rva("preview/Update")
            rx_fin, _, _ = parse(self.doc["symbols"]["@preview/Update.finished"]["find"][0]["pattern"])
            hits = self.resolver.scan(rx_fin, upd, upd + 4815)
            self.assertEqual(len(hits), 1)
            hit = hits[0]

            # Opcode mutations in @preview/Update.finished before the trailing `41 8B 96` (offset 29)
            # must turn ONLY visuals.strands_figure OFF while keeping every neighbor feature ON.
            # Pattern bytes:
            #   +0..+2: 49 8B 8E (mov rcx, [r14+locals])  +3..+6: locals d32
            #   +7..+9: 49 8B 86 (mov rax, [r14+count])   +10..+13: count d32
            #   +14..+18: 48 89 4C 24 ??                  +19..+23: 48 89 44 24 ??
            #   +24..+26: 48 85 C9 (test rcx, rcx)        +27..+28: 74 ??
            for mut_off in (0, 7, 14, 24):
                mutated = flip_byte(self.image, hit + mut_off)
                _, _, feats = Resolver(mutated, self.doc).run()
                self.assertFalse(
                    feats.get(FEATURE),
                    f"client-{steam}: mutating @preview/Update.finished+{mut_off} left {FEATURE} ON",
                )
                for neighbor in NEIGHBOR_FEATURES:
                    self.assertTrue(
                        feats.get(neighbor),
                        f"client-{steam}: mutating @preview/Update.finished+{mut_off} turned {neighbor} OFF",
                    )

            # Mutating the single-vote locals (+3) or count (+10) displacement changes the captured constant
            # away from the qualified 0xe8/0xf0 without turning any neighbor feature OFF.
            for cname, disp_off, want in (("preview/figure.locals", 3, 0xE8), ("preview/figure.count", 10, 0xF0)):
                _, csts, feats = Resolver(flip_byte(self.image, hit + disp_off), self.doc).run()
                self.assertNotEqual(
                    csts.get(cname, {}).get("value"),
                    want,
                    f"client-{steam}: mutating {cname} displacement did not change capture",
                )
                for neighbor in NEIGHBOR_FEATURES:
                    self.assertTrue(
                        feats.get(neighbor),
                        f"client-{steam}: mutating {cname} displacement turned {neighbor} OFF",
                    )

    StrandFigureSigdb.__name__ = StrandFigureSigdb.__qualname__ = f"StrandFigureSigdb_client_{steam}"
    return StrandFigureSigdb


def load_tests(loader, tests, pattern):
    bin_dir = find_bin_dir()
    suite = unittest.TestSuite()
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
