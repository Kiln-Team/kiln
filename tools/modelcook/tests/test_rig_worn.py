# SPDX-License-Identifier: MIT
"""One bone set worn by several body slots at once (docs/kiln/modding/springs.md), without game files: a chest, a waist, a crotch and upper legs,
each with a male and a female file and coarser levels. Every file has the whole armature and weighs only the bones near its slot, his and her
file not the same ones, and one slot weighs none. The set has a female rest and springs.

    python3 -m unittest discover -s tools/modelcook/tests -p test_rig_worn.py

With KILN_TEST_MODELS set to a built kiln, both cooks make the same files. With KILN_TEST_KEEP set to a folder, the cooked set is left there."""
import json
import math
import os
import shutil
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

HERE = Path(__file__).resolve().parent
TOOLS = HERE.parent.parent
sys.path[:0] = [str(HERE), str(HERE.parent), str(TOOLS / "kfc"), str(TOOLS / "kfc" / "tests"), str(TOOLS / "animcook")]

import fakegame  # noqa: E402
import test_boneset as TB  # noqa: E402
import test_compiled_models as CM  # noqa: E402
import test_rig as TR  # noqa: E402
import test_strands as TS  # noqa: E402
from anicook.graphgen import derive  # noqa: E402
from cook import recipe, steps, strands as ST  # noqa: E402
from kfc.blob import Decoder  # noqa: E402

MOD, PLAYER, HIERARCHY = TS.MOD, TS.PLAYER, TS.HIERARCHY

# (bone, its parent, its place in the glTF file's axes): pads on the chest, pouches and a tail on the pelvis
BONES = [("pad_L", "j15_Chest", (0.08, 1.45, 0.10)), ("pad_R", "j15_Chest", (-0.08, 1.45, 0.10)), ("pouch_L", "j1_Pelvis", (0.12, 1.00, 0.05)),
         ("pouch_R", "j1_Pelvis", (-0.12, 1.00, 0.05)), ("tail", "j1_Pelvis", (0.0, 0.95, -0.12)), ("tail_tip", "tail", (0.0, 0.80, -0.20))]
HERS = [(n, p, (x * 0.9, y - 0.04, z + 0.01)) for n, p, (x, y, z) in BONES]
# slot: the bones each file weighs. The upper legs weigh none of the set's.
SLOTS = {
    "Chest": (["j15_Chest", "pad_L", "pad_R"], ["j15_Chest", "pad_L"]),
    "Waist": (["j1_Pelvis", "pouch_L"], ["j1_Pelvis", "pouch_R", "pad_R"]),
    "Crotch": (["j1_Pelvis", "tail"], ["j1_Pelvis", "tail_tip", "tail"]),
    "UpperLegs": (["j1_Pelvis", "j2"], ["j2", "j1_Pelvis"]),
}
SPRING = {"stiffness": 20, "damping": 0.6, "tilt": 2, "minOffset": [-0.01, -0.02, 0], "maxOffset": [0.01, 0.01, 0.02]}
SET = {"model": "models/chest.glb", "followProportions": True, "adjustable": True, "female": {"rest": "models/rest_f.glb"},
       "springs": [{"bone": b, **SPRING} for b in ("tail", "pad_L", "pad_R", "pouch_L", "pouch_R")]}


class FourSlots(unittest.TestCase):
    setUpClass, tearDownClass, make_mod, model = TR.Cooked.setUpClass.__func__, TR.Cooked.tearDownClass.__func__, TS.StrandCookTests.make_mod, TR.Cooked.model
    setUpClass, tearDownClass = classmethod(setUpClass), classmethod(tearDownClass)
    cooked = TR.Cooked.cooked

    def mod(self, name, her_levels=True):
        """her_levels: her files have coarser levels too. A look has levels for its own model only, so hers are said by a step of cook.json."""
        mod = self.make_mod(name)
        TS._rest_pose_gltf(mod / "models/rest_f.glb", world_pos_own=HERS)
        parts, worn = {}, []
        for slot, bodies in SLOTS.items():
            stem = slot.lower()
            for file, weigh in zip((stem, f"{stem}_f"), bodies):
                for level, most in (("", 3), ("_1", 2), ("_2", 1)):
                    TS._strand_gltf(mod / f"models/{file}{level}.glb", [], weigh[-most:], world_pos_own=BONES, multi_weight=not level)
            look = {"model": f"models/{stem}.glb", "female": f"models/{stem}_f.glb", "lods": [f"models/{stem}_1.glb", f"models/{stem}_2.glb"],
                    "bones": "body", "materials": {"*": fakegame.MATERIAL}}
            parts[stem] = {"name": slot, "part": slot, "look": look}
            if her_levels:
                worn.append({"op": "worn", "model": look["female"], "lods": [f"models/{stem}_f_1.glb", f"models/{stem}_f_2.glb"], "bones": "body", "materials": look["materials"]})
        (mod / "blocks/body.json").write_text(json.dumps({"format": 1, "boneSets": {"body": SET}, "bodyParts": parts}))
        (mod / "assets/cook.json").write_text(json.dumps({"format": 1, "tool": "modelcook", "mod": MOD, "out": "cooked", "steps": worn}))
        return mod

    def cook(self, mod, **kw):
        kw.setdefault("cache", False)
        rep = recipe.run(mod / "assets/cook.json", self.k, self.types, update_manifest=True, **kw)
        self.assertTrue(rep["ok"], rep)
        return rep

    def guids(self, file):
        source = derive(MOD, "model", f"models/{file}")
        companion = ST.companion_guid(MOD, source, "body")
        return source, companion, ST.companion_stem(f"models_{file}", companion)

    def test_every_slot_has_its_route_and_both_bodies_their_rest(self):
        mod = self.mod("slots")
        rep = self.cook(mod)
        for s in rep["steps"]:
            self.assertEqual(s["warnings"], [], s)
        files = self.cooked(mod)
        skeletons = [n for n in files if n.endswith(".skeleton")]
        self.assertEqual(skeletons, ["body.skeleton"])
        skeleton = Decoder(self.types, max_array=1 << 26).decode(self.types.get(HIERARCHY)["hash"], files["body.skeleton"])
        k = TR.decode_krg1(files["body.kbones"])
        names = [n for n, *_ in BONES]
        self.assertEqual(k["flags"], [3] * 6)
        springs = [102 + i for i in range(5)]
        self.assertEqual([[s["joint"] for s in b] for b in k["bodies"]], [springs, springs])  # her springs are the set's
        self.assertAlmostEqual(math.dist(k["bind"][0][0], k["female_rest"][0][0]), math.dist(BONES[0][2], HERS[0][2]), places=5)
        self.assertEqual(sorted(k["routes"]), sorted(self.guids(f)[:2] for s in SLOTS for f in (s.lower(), f"{s.lower()}_f")))
        for slot, bodies in SLOTS.items():
            for female, weigh in enumerate(bodies):
                file = slot.lower() + ("_f" if female else "")
                source, companion, stem = self.guids(file)
                with self.subTest(file):
                    rest, comp = (json.loads(files[f"{s}.model.json"]) for s in (f"models_{file}", stem))
                    own = {102 + names.index(b) for b in weigh if b in names}
                    self.assertEqual({j for j in comp["joints"] if j >= 102}, own)  # what the file weighs is there, on its own bones
                    self.assertTrue(all(j < 102 for j in rest["joints"]))
                    self.assertEqual((rest["skeleton"], comp["skeleton"]), (PLAYER, derive(MOD, "bone-set", "body")))
                    self.assertEqual((rest["boneSet"]["companion"], comp["boneSet"]["source"]), (companion, source))
                    self.assertEqual((rest["boneSet"]["hash"], comp["boneSet"]["hash"]), (json.loads(files["models_chest.model.json"])["boneSet"]["hash"],) * 2)
                    self.assertEqual((rest["lods"], comp["lods"]), (3, 3))
                    self.assertEqual(len(self.model(mod, f"models_{file}")["lods"]), 3)
                    # standing still, the model at rest and the moving one are the same shape, on every level and for each body
                    at_rest = k["female_rest"] if female else k["bind"]
                    _, a, _ = TS._lbs_vertices(self.types, files[f"models_{file}.bin"], files[f"models_{file}.blob"], TB.player_value())
                    _, b, _ = TS._lbs_vertices(self.types, files[f"{stem}.bin"], files[f"{stem}.blob"], skeleton, None, at_rest)
                    # at rest a level can have the finer one's vertices, bones and all, and then has no second copy of them: fewer vertices, the same places
                    self.assertLessEqual(len(a), len(b))
                    for these, those in ((a, b), (b, a)):
                        self.assertLess(max(min(math.dist(p, q) for q in those) for p in these), 1e-4)
                    if len(a) == len(b):
                        self.assertLess(max(map(math.dist, a, b)), 1e-4)
                    if not own:
                        self.assertEqual(self.model(mod, stem)["boundingBox"], self.model(mod, f"models_{file}")["boundingBox"])
        # her chest is where her bones are
        his, hers = (TS._lbs_vertices(self.types, files[f"models_{f}.bin"], files[f"models_{f}.blob"], TB.player_value())[1] for f in ("chest", "chest_f"))
        self.assertGreater(max(y for _, y, _ in his) - max(y for _, y, _ in hers), 0.01)
        if keep := os.environ.get("KILN_TEST_KEEP"):
            shutil.copytree(mod, Path(keep) / "four-slots", dirs_exist_ok=True)

    def test_blocks_alone(self):
        """No cook.json steps at all: her files then have their finest level."""
        mod = self.mod("blocks", her_levels=False)
        rep = self.cook(mod)
        self.assertEqual([w for s in rep["steps"] for w in s["warnings"]], [])
        files = self.cooked(mod)
        self.assertEqual(len(TR.decode_krg1(files["body.kbones"])["routes"]), 8)
        for slot in SLOTS:
            self.assertEqual([json.loads(files[f"models_{slot.lower()}{f}.model.json"])["lods"] for f in ("", "_f")], [3, 1])
            self.assertEqual(json.loads(files[f"models_{slot.lower()}_f.model.json"])["boneSet"].get("body"), "female")

    def test_a_look_on_another_mods_set_is_refused(self):
        """Also where this mod has a set of that name, and where another look or step of the same file names it rightly."""
        material = {"*": fakegame.MATERIAL}
        step = {"op": "worn", "model": "models/chest.glb", "bones": "body", "materials": material}
        look = {"model": "models/chest.glb", "bones": "body", "materials": material}
        part = {"name": "Second", "part": "Chest"}
        foreign, own = "other-mod:body", f"{MOD}:body"
        cases = {
            "alone": ([], {"chest": dict(part, look=dict(look, bones=foreign))}, r"blocks/body\.json: bodyParts\.chest: models/chest\.glb: "),
            "second look": ([], {"chest": dict(part, look=look), "second": dict(part, look=dict(look, bones=foreign))}, r"blocks/body\.json: bodyParts\.second: "),
            "look of a worn step's file": ([step], {"chest": dict(part, look=dict(look, bones=foreign))}, r"blocks/body\.json: bodyParts\.chest: "),
            "worn step": ([dict(step, bones=foreign)], {"chest": dict(part, look=look)}, r"assets/cook\.json: models/chest\.glb: "),
            "model step": ([{"op": "model", "gltf": "../models/chest.glb", "name": "own", "material": fakegame.MATERIAL, "bones": foreign}], {}, r"step 0 \(model\) "),
        }
        for exe in ("", CM.EXE) if CM.EXE else ("",):
            for name, (steps_, parts, where) in cases.items():
                for bones in (foreign, own):
                    with self.subTest(name, bones=bones, compiled=bool(exe)), mock.patch.dict(os.environ, KILN_COOK_MODELS=exe):
                        mod = self.mod(f"set_{name}_{bones == own}_{bool(exe)}".replace(" ", "_").replace("'", ""), her_levels=False)
                        for f, doc in (("blocks/body.json", {"format": 1, "boneSets": {"body": SET}, "bodyParts": parts}),
                                       ("assets/cook.json", {"format": 1, "tool": "modelcook", "mod": MOD, "out": "cooked", "steps": steps_})):
                            (mod / f).write_text(json.dumps(doc).replace(foreign, bones))
                        if bones == own:
                            self.cook(mod)
                            continue
                        with self.assertRaisesRegex(recipe.RecipeError, where + r".*bones 'other-mod:body': a model is cooked on a bone set of its own mod, and 'other-mod' is "
                                                    r'another one: define the set under "boneSets" in this mod .* say "bones": "body"'):
                            self.cook(mod)

    @unittest.skipUnless(CM.EXE, "KILN_TEST_MODELS names no compiled maker")
    def test_both_cooks_make_the_same_files(self):
        out = {}
        for label, exe in (("python", ""), ("compiled", CM.EXE)):
            mod = self.mod(f"both_{label}")
            made = []
            bound = steps._bound

            def counted(k, t, files, target, *a, **kw):
                made.append(target)
                return bound(k, t, files, target, *a, **kw)
            with mock.patch.dict(os.environ, KILN_COOK_MODELS=exe), mock.patch.object(steps, "_bound", counted):
                rep = self.cook(mod)
            self.assertEqual([w for s in rep["steps"] for w in s["warnings"]], [])
            out[label] = self.cooked(mod), (mod / "assets/assets.json").read_bytes()
            # the compiled maker leaves her four models at rest, whose vertices move to her rest, to Python
            self.assertEqual(len(made), 16 if label == "python" else 4)
            self.assertTrue(label == "python" or all(t.rest_bake for t in made))
        self.assertEqual(sorted(out["python"][0]), sorted(out["compiled"][0]))
        for name, data in out["python"][0].items():
            self.assertEqual(data, out["compiled"][0][name], name)
        self.assertEqual(out["python"][1], out["compiled"][1])


if __name__ == "__main__":
    unittest.main()
