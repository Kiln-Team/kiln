# SPDX-License-Identifier: MIT
"""docs/kiln/modding/springs.md: every example of the page, made into the mod it stands for, cooks and says what the page says of it. Without game files; the
models are made up, with the bones the page names.

    python3 -m unittest discover -s tools/modelcook/tests -p test_springs_guide.py

With KILN_TEST_MODELS set to a built kiln, both cooks make the same files and `kiln lint` finds no fault with the mod as cooked."""
import json
import os
import re
import subprocess
import unittest
from unittest import mock

import test_rig as TR  # sets the paths
import fakegame  # noqa: E402
import test_compiled_models as CM  # noqa: E402
import test_strands as TS  # noqa: E402
from cook import recipe, steps, strands as ST  # noqa: E402
from kfc import modjson  # noqa: E402

DOCS = TR.TOOLS.parent / "docs/kiln/modding"
EARS = [("ear_L", "j17_Head", (0.08, 1.72, 0.0)), ("ear_R", "j17_Head", (-0.08, 1.72, 0.0))]
HORN = ("horn", "j17_Head", (0.0, 1.80, 0.05))
POUCH = ("pouch", "j1_Pelvis", (0.15, 1.0, 0.05))


def fences(page, kinds="jsonc?"):
    """The page's JSON: a block of `jsonc` shows some fields of an object, with comments."""
    text = (DOCS / page).read_text(encoding="utf-8")
    return [modjson.loads("{" + body + "}" if kind == "jsonc" else body) for kind, body in re.findall(rf"^```({kinds})\n(.*?)^```", text, re.S | re.M)]


class Guide(unittest.TestCase):
    setUpClass, tearDownClass, cooked = TR.Cooked.__dict__["setUpClass"], TR.Cooked.__dict__["tearDownClass"], TR.Cooked.cooked

    def setUp(self):
        shown = fences("springs.md")
        self.manifest, self.ears, self.follow, self.adjust, self.spring, self.addon, self.female, self.step = shown  # an example more needs a test more
        (self.set_name, self.set), = self.ears["boneSets"].items()

    def cook(self, name, files, models, recipe_=None):
        """The mod with these files, cooked by each cook there is. models: {file: (its own bones, the bones it weighs)}, no weights: an armature alone."""
        made = {}
        # hiding a part of the head reads the game's heads, which no made-up game has: only its fields are read here
        region = mock.patch.object(steps, "region", lambda k, t, spec, *a: ({}, [], {"op": "region", "name": spec.name, "ok": True, "warnings": []}))
        for exe in ("", CM.EXE) if CM.EXE else ("",):
            mod = self.dir / f"{name}-{'compiled' if exe else 'python'}"
            for f, doc in {"kiln.mod.json": self.manifest, **files}.items():
                (mod / f).parent.mkdir(parents=True, exist_ok=True)
                (mod / f).write_text(json.dumps(doc))
            for f, (own, weigh) in models.items():
                if weigh:
                    TS._strand_gltf(mod / f, [], weigh, world_pos_own=own, multi_weight=True)
                else:
                    TS._rest_pose_gltf(mod / f, world_pos_own=own)
            (mod / "assets").mkdir(exist_ok=True)
            path, given = (mod / "assets/cook.json", None) if "assets/cook.json" in files else recipe.looks_recipe(mod)
            with region, mock.patch.dict(os.environ, KILN_COOK_MODELS=exe):
                rep = recipe.run(path, self.k, self.types, update_manifest=True, given=given)
            self.assertTrue(rep["ok"], rep)
            self.assertEqual([w for s in rep["steps"] for w in s["warnings"]], [])
            made[exe] = self.cooked(mod)
            if CM.EXE:
                said = json.loads(subprocess.run([CM.EXE, "lint", "--json", str(mod)], capture_output=True, text=True, check=False).stdout)
                self.assertEqual([f"{d['file']}:{d['line']} {d['code']} {d['message']}" for d in said["diagnostics"] if d["severity"] in ("error", "warning")], [], name)
        self.assertEqual(len({json.dumps({f: b.hex() for f, b in m.items()}) for m in made.values()}), 1, "the two cooks")
        return rep, made[""], TR.decode_krg1(made[""][f"{next(n for n in made[''] if n.endswith('.kbones'))}"])

    def ears_with(self, name, of_set, own, **models):
        """The page's first mod with another set."""
        blocks = dict(self.ears, boneSets={self.set_name: dict(of_set, model=self.set["model"])})
        return self.cook(name, {"blocks/ears.json": blocks}, {self.set["model"]: (own, ["j17_Head", *(b for b, *_ in own)]), **models})

    def test_first_ears(self):
        rep, files, k = self.cook("elf-ears", {"blocks/ears.json": self.ears}, {self.set["model"]: (EARS, ["j17_Head", "ear_L", "ear_R"])})
        # "The report then has your model twice, and that is right"
        self.assertEqual([s["op"] for s in rep["steps"] if s["op"] == "model"], ["model"] * 2)
        self.assertEqual((k["flags"], len(k["routes"]), [s["joint"] for s in k["bodies"][0]]), ([3, 3], 1, [102, 103]))
        said = self.set["springs"][0]
        for spring in k["bodies"][0]:
            self.assertEqual([round(spring[n], 5) for n in ("stiffness", "damping", "tilt", "maxTilt")], [said[n] for n in ("stiffness", "damping", "tilt", "maxTilt")])
            self.assertEqual([round(spring[n], 5) for n in ("minY", "minZ", "maxY", "maxZ")], [*said["minOffset"][1:], *said["maxOffset"][1:]])

    def test_a_horn_that_does_not_follow(self):
        self.assertEqual(self.ears_with("follow", self.follow, [*EARS, HORN])[2]["flags"], [1, 1, 0])

    def test_only_these_two_adjustable(self):
        self.assertEqual(self.ears_with("adjust", self.adjust, [*EARS, HORN])[2]["flags"], [2, 2, 0])

    def test_an_add_on_that_follows(self):
        (name, of), = self.addon["boneSets"].items()
        manifest = dict(self.manifest, id="ear-rings", name="Ear Rings", dependencies={"kiln": ">=1.1.2"})
        look = {"model": of["model"], "bones": name}
        blocks = dict(self.addon, bodyParts={"rings": {"name": "Ear Rings", "part": "head", "look": look}})
        k = self.cook("ear-rings", {"kiln.mod.json": manifest, "blocks/rings.json": blocks}, {of["model"]: (EARS, ["j17_Head", "ear_L", "ear_R"])})[2]
        self.assertEqual(k["follows"], f"{self.manifest['id']}:{self.set_name}")  # the page's first mod, and its set
        self.assertEqual(of["springs"], self.set["springs"])  # "the same springs"

    def test_her_own_rest_and_springs(self):
        hers = [(n, p, (x, y - 0.02, z)) for n, p, (x, y, z) in EARS]
        k = self.ears_with("female", {**self.set, **self.female}, EARS, **{self.female["female"]["rest"]: (hers, [])})[2]
        self.assertEqual([[s["stiffness"] for s in body] for body in k["bodies"]], [[26, 26], [30, 30]])
        self.assertNotEqual(k["bind"], k["female_rest"])

    def test_one_spring(self):
        look = {"model": "models/belt.glb", "bones": "belt-bones"}
        k = self.cook("belt", {"blocks/belt.json": {"format": 1, "boneSets": {"belt-bones": {"model": "models/belt.glb", "springs": [self.spring]}},
                                                    "bodyParts": {"belt": {"name": "Belt", "part": "waist", "look": look}}}},
                      {"models/belt.glb": ([POUCH], ["j1_Pelvis", "pouch"])})[2]
        spring, = k["bodies"][0]
        self.assertEqual((spring["stiffness"], spring["damping"]), (20, 0.5))

    def test_one_of_the_games_own_models(self):
        """The two steps of strands.md "with the fields of this page in the boneSet step"."""
        own, = (f for f in fences("strands.md", "json") if any(s.get("op") == "boneSet" for s in f.get("steps", [])))
        (at, _), = ((i, s) for i, s in enumerate(own["steps"]) if s["op"] == "boneSet")
        own["steps"][at] = self.step
        model, = (s for s in own["steps"] if s["op"] == "model")
        model.update(gltf=self.step["model"].removeprefix("assets/"), bones=self.step["name"])
        own["inputs"][model["base"]]["guid"] = fakegame.BASE_MODEL
        _, _, k = self.cook("override", {"assets/cook.json": own}, {self.step["model"]: (EARS, ["j17_Head", "ear_L", "ear_R"])})
        self.assertEqual((k["flags"], k["routes"]), ([3, 3], [(fakegame.BASE_MODEL, ST.companion_guid(self.manifest["id"], fakegame.BASE_MODEL, self.step["name"]))]))


if __name__ == "__main__":
    unittest.main()
