# SPDX-License-Identifier: MIT
"""Bone sets that follow the body, can be adjusted per character or swing on springs (cook/rig.py, docs/kiln/modding/springs.md), without game
files: the block's fields and every refusal, the KRG1 block, the turn of a spring's frame, the resting model and the companion, their routes,
one mesh for looks that differ in materials, the companion's drawing bounds, and that a set without the fields cooks as it did.

    python3 -m unittest discover -s tools/modelcook/tests -p test_rig.py
"""
import json
import math
import random
import re
import struct
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
TOOLS = HERE.parent.parent
sys.path[:0] = [str(HERE), str(HERE.parent), str(TOOLS / "kfc"), str(TOOLS / "kfc" / "tests"), str(TOOLS / "animcook")]

import fakegame  # noqa: E402
import make_bone_rig as MAKE  # noqa: E402
import test_boneset as TB  # noqa: E402
import test_compiled_models as CM  # noqa: E402
import test_strands as TS  # noqa: E402
from anicook.graphgen import derive  # noqa: E402
from cook import boneset as BS, cache as CA, chains as CH, gltf as G, recipe, rig as RI, skin as SK, steps, strands as ST, worn as W  # noqa: E402
from kfc.blob import Decoder  # noqa: E402
from kfc.util import guid_bytes, guid_text  # noqa: E402

MOD, PLAYER, HIERARCHY = TS.MOD, TS.PLAYER, TS.HIERARCHY
NAMES = ["stiffness", "damping", "linear", "vertical", "angular", "gravityScale", "wind", "drag", "tilt", "maxTilt", "squash", "maxSquash",
         "minX", "minY", "minZ", "maxX", "maxY", "maxZ"]


def f32(v):
    return struct.unpack("<f", struct.pack("<f", v))[0]


def names_end(data):
    own, = struct.unpack_from("<H", data, 8)
    at, = struct.unpack_from("<I", data, 48 + 48 * own - 4)
    return data.index(b"\0", at) + 1


def decode_krg1(data):
    """The KRG1 of a .kbones, read with the design's table and nothing of the cook's; None without one."""
    own, = struct.unpack_from("<H", data, 8)
    at = names_end(data)
    if data[at:at + 4] == b"KST1":
        at += 12 + struct.unpack_from("<I", data, at + 8)[0]
    if at == len(data):
        return None
    tag, version, solver, size = struct.unpack_from("<4sHHI", data, at)
    assert (tag, version, solver, at + 12 + size) == (b"KRG1", 1, 1, len(data)), (tag, version, solver, size)
    at += 12
    bodies, zero, flags, routes, zero2 = struct.unpack_from("<HHIII", data, at)
    assert zero == zero2 == 0 and flags in (0, 1, 2, 3)
    at += 16
    follows, flags = flags & 2, flags & 1
    out = {"flags": list(data[at:at + own]), "own": flags == 1, "follows": None, "bind": None, "female_rest": None, "bodies": [], "routes": []}
    assert not any(data[at + own:at + own + -own % 4])
    at += own + -own % 4

    def pose():
        nonlocal at
        rows = [struct.unpack_from("<7f", data, at + 28 * i) for i in range(own)]
        at += 28 * own
        return [(r[4:], r[:4]) for r in rows]
    if flags:
        out["bind"] = pose()
        if bodies == 2:
            out["female_rest"] = pose()
    for _ in range(bodies):
        n, zero = struct.unpack_from("<HH", data, at)
        assert zero == 0
        at += 4
        springs = []
        for _ in range(n):
            joint, count, bits = struct.unpack_from("<HHI", data, at)
            assert count == 22 and bits in (0, 1)
            values = struct.unpack_from("<22f", data, at + 8)
            at += 8 + 88
            springs.append({"joint": joint, "scales": bits == 1, **dict(zip(NAMES, values)), "frame": values[18:]})
        out["bodies"].append(springs)
    for _ in range(routes):
        out["routes"].append((guid_text(data[at:at + 16]), guid_text(data[at + 16:at + 32])))
        at += 32
    if follows:
        n, = struct.unpack_from("<H", data, at)
        out["follows"] = data[at + 2:at + 2 + n].decode("ascii")
        assert 0 < n and not any(data[at + 2 + n:]) and len(data) - (at + 2 + n) < 4
        at = len(data)
    assert at == len(data) and not size % 4
    return out


def turned(q, v):
    return tuple(sum(row[c] * v[c] for c in range(3)) for row in SK._trs((0, 0, 0), q, (1, 1, 1))[:3])


class Fields(unittest.TestCase):
    def parse(self, **block):
        return RI.parse(block, "boneSets.elf")

    def test_defaults_are_the_tables(self):
        spring, = self.parse(springs=[{"bone": "ear"}]).springs
        self.assertEqual(spring.values, (16, 0.85, 1, 1, 1, 0, 0, 0, 0, 10, 0, 0.05, -0.02, -0.02, -0.02, 0.02, 0.02, 0.02))
        self.assertEqual((spring.bone, spring.scale_with_bone_size, RI.SETTINGS_FLOATS), ("ear", False, 22))
        self.assertEqual(self.parse(springs=[{"bone": "ear", "inertia": 2}]).springs[0].get("inertia"), (2, 2, 2))
        self.assertEqual(self.parse(springs=[{"bone": "ear", "inertia": {"angular": 0.5}}]).springs[0].get("inertia"), (1, 1, 0.5))

    def test_the_table_is_the_same_everywhere(self):
        """The cook's names, order, ranges and defaults are the blocks' (C#), the native reader's (its own names, no defaults), both schemas' and the guide's."""
        repo = TOOLS.parent
        table = [(name, n, lo, hi, default) for name, n, lo, hi, default in RI.SETTINGS]
        rows = re.findall(r'^\s+new\("(\w+)", (\d), (\S+), (\S+), (\S+)\),$', (repo / "managed/services/Kiln.Blocks/Items/BoneRig.cs").read_text(encoding="utf-8"), re.M)
        self.assertEqual([(name, int(n), *map(float, numbers)) for name, n, *numbers in rows], table)
        fields = re.search(r"#define KST_SPRING_FIELDS.*?(?=\n\n)", (repo / "native/services/visuals/strand_file_core.h").read_text(encoding="utf-8"), re.S)[0]
        rows = re.findall(r"(SCALAR|VEC3)\((\w+), (\S+)f, (\S+)f\)", fields)
        native = {"omega": "stiffness", "gravity": "gravityScale"}
        self.assertEqual([(native.get(name) or re.sub(r"_(.)", lambda m: m[1].upper(), name), 3 if kind == "VEC3" else 1, float(lo), float(hi)) for kind, name, lo, hi in rows],
                         [row[:4] for row in table])
        for schema in ("kiln-blocks", "cook"):
            properties = json.loads((repo / f"schema/{schema}.schema.json").read_text(encoding="utf-8"))["$defs"]["spring"]["properties"]
            self.assertEqual(list(properties), list(RI.SPRING_FIELDS), schema)
            for name, n, lo, hi, default in table:
                p = properties[name]
                of = [p["anyOf"][0], *p["anyOf"][1]["properties"].values()] if "anyOf" in p else [p["items"] if n == 3 else p]
                self.assertEqual({(o["minimum"], o["maximum"]) for o in of}, {(lo, hi)}, f"{schema}: {name}")
                self.assertEqual(p["default"], [default] * 3 if n == 3 and "anyOf" not in p else default, f"{schema}: {name}")
        guide = (repo / "docs/kiln/modding/springs.md").read_text(encoding="utf-8")
        for name, _, lo, hi, default in table:
            self.assertRegex(guide, rf"\n\| `{name}` \| (each )?{lo:g} to {hi:g}\b[^|]*\| {default:g} \|")

    def test_every_number_stops_at_its_range(self):
        for name, n, lo, hi, _ in RI.SETTINGS:
            for value, ok in ((lo, True), (hi, True), (lo - 0.01, False), (hi + 0.01, False), (float("nan"), False), (True, False), ("1", False)):
                with self.subTest(name=name, value=value):
                    given = value if n == 1 or name == "inertia" else [value, lo if name == "minOffset" else hi, lo]
                    spring = {"bone": "ear", "drag": 1, name: given}  # wind above 0 needs a drag
                    if ok:
                        self.parse(springs=[spring])
                    else:
                        with self.assertRaisesRegex(RI.RigError, rf"^boneSets\.elf\.springs\[0\]\.{name}"):
                            self.parse(springs=[spring])

    def test_refusals_name_the_field(self):
        for block, path in (
                ({"followProportions": 1}, "followProportions"), ({"adjustable": "yes"}, "adjustable"), ({"bones": ["ear"]}, "bones"),
                ({"bones": {"ear": {"springs": 1}}}, r"bones\.ear\.springs"), ({"bones": {"ear": {"adjustable": 0}}}, r"bones\.ear\.adjustable"),
                ({"springs": {"bone": "ear"}}, "springs"), ({"springs": [{}]}, r"springs\[0\]\.bone"), ({"springs": [{"bone": ""}]}, r"springs\[0\]\.bone"),
                ({"springs": [{"bone": "ear"}, {"bone": "ear"}]}, r"springs\[1\]\.bone"),
                ({"springs": [{"bone": "ear", "omega": 1}]}, r"springs\[0\]\.omega"), ({"springs": [{"bone": "ear", "gravity": 1}]}, r"springs\[0\]\.gravity\b"),
                ({"springs": [{"bone": "ear", "inertia": [1, 1, 1]}]}, r"springs\[0\]\.inertia"), ({"springs": [{"bone": "ear", "inertia": {"x": 1}}]}, r"springs\[0\]\.inertia\.x"),
                ({"springs": [{"bone": "ear", "minOffset": 0}]}, r"springs\[0\]\.minOffset"), ({"springs": [{"bone": "ear", "maxOffset": [0, 0]}]}, r"springs\[0\]\.maxOffset"),
                ({"springs": [{"bone": "ear", "maxOffset": [0, 2, 0]}]}, r"springs\[0\]\.maxOffset\[1\]"),
                ({"springs": [{"bone": "ear", "scaleWithBoneSize": 1}]}, r"springs\[0\]\.scaleWithBoneSize"),
                ({"female": {"springs": [{"bone": "ear", "stiffness": 0}]}}, r"female\.springs\[0\]\.stiffness"),
                ({"springs": [{"bone": "ear", "wind": 0.5}]}, r"springs\[0\]\.wind"), ({"springs": [{"bone": "ear", "wind": 0.5, "drag": 0}]}, r"springs\[0\]\.wind"),
                ({"female": {"springs": [{"bone": "ear", "wind": 1}]}}, r"female\.springs\[0\]\.wind"),
                *(({"springs": [{"bone": "ear"}], "followSprings": other}, "followSprings") for other in (1, "", "body-bones", "a:b:c", ":b", "a:", "A:b", "a:b c")),
                ({"followSprings": "a:b"}, "followSprings"), ({"adjustable": True, "springs": [], "female": {"springs": []}, "followSprings": "a:b"}, "followSprings")):
            with self.subTest(block=block), self.assertRaisesRegex(RI.RigError, rf"^boneSets\.elf\.{path}: "):
                self.parse(**block)

    def test_wind_takes_hold_through_drag(self):
        with self.assertRaisesRegex(RI.RigError, r"springs\[0\]\.wind: wind takes hold through drag: give drag a number above 0$"):
            self.parse(springs=[{"bone": "ear", "wind": 0.5}])
        self.assertEqual(self.parse(springs=[{"bone": "ear", "wind": 0.5, "drag": 0.1}]).springs[0].get("wind"), 0.5)
        self.assertEqual(self.parse(springs=[{"bone": "ear", "wind": 0}]).springs[0].get("wind"), 0)

    def test_what_counts_as_using_it(self):
        for block, used in (({}, False), ({"followProportions": False, "adjustable": False, "springs": [], "bones": {"ear": {"adjustable": False}}}, False),
                            ({"female": {"springs": []}}, False), ({"followProportions": True}, True), ({"adjustable": True}, True),
                            ({"bones": {"ear": {"adjustable": True}}}, True), ({"springs": [{"bone": "ear"}]}, True), ({"female": {"springs": [{"bone": "ear"}]}}, True)):
            with self.subTest(block=block):
                self.assertEqual(self.parse(**block).used, used)

    def test_following_another_set(self):
        springs = [{"bone": "ear"}]
        for block in ({"springs": springs}, {"female": {"springs": springs}}):
            self.assertEqual(self.parse(**block, followSprings="refined-bodies:body-bones").follow_springs, "refined-bodies:body-bones")
        self.assertIsNone(self.parse(springs=springs, followSprings=None).follow_springs)
        with self.assertRaisesRegex(RI.RigError, 'is no bone set\'s full name: write "<mod id>:<set>"$'):
            self.parse(springs=springs, followSprings="body-bones")
        with self.assertRaisesRegex(RI.RigError, 'only for bone sets with springs: add springs or remove "followSprings"$'):
            self.parse(followSprings="a:b")

    def test_the_name_of_a_followed_set_is_the_same_everywhere(self):
        """The cook's pattern is both schemas', and a mod's id in it the manifest's."""
        schema = lambda name: json.loads((TOOLS.parent / f"schema/{name}.schema.json").read_text(encoding="utf-8"))
        blocks = schema("kiln-blocks")["$defs"]
        step = next(s for s in schema("cook")["$defs"]["modelStep"]["allOf"] if "followSprings" in s["then"].get("properties", {}))["then"]
        self.assertEqual({p["properties"]["followSprings"]["pattern"] for p in (blocks["boneSetBlock"], step)}, {f"^{RI.FULL_NAME.pattern}$"})
        self.assertEqual(f"^{RI.FULL_NAME.pattern}$", schema("kiln.mod")["$defs"]["id"]["pattern"][:-1] + ":" + blocks["name"]["pattern"][1:])

    def test_exceptions_win_over_the_set(self):
        r = self.parse(followProportions=True, bones={"horn": {"followProportions": False}, "ear": {"adjustable": True}})
        self.assertEqual(r.flags(["ear", "horn", "tip"]), (3, 0, 1))


class Fixtures(unittest.TestCase):
    """fixtures/bone-rig holds what the cook writes: a change of the layout shows here, in the managed reader's test and in the native one's."""

    @classmethod
    def setUpClass(cls):
        cls.sets = MAKE.sets()

    def test_the_cook_still_writes_them(self):
        self.assertEqual(sorted(self.sets), sorted(p.name for p in MAKE.FOLDER.glob("*.kbones")))
        for name, s in self.sets.items():
            self.assertEqual((MAKE.FOLDER / name).read_bytes(), s.file(), f"{name}: when this is meant, run tools/modelcook/tests/make_bone_rig.py and tell the readers' tests")

    def test_shapes(self):
        k = decode_krg1((MAKE.FOLDER / "shapes.kbones").read_bytes())
        # ear_L, tip_L, ear_R, tip_R, horn: all follow but the horn, all can be adjusted but tip_R
        self.assertEqual((k["flags"], k["bodies"], len(k["routes"])), ([3, 3, 3, 1, 2], [[], []], 6))
        self.assertEqual([guid_bytes(a) for a, _ in k["routes"]], sorted(guid_bytes(a) for a, _ in k["routes"]))
        self.assertNotEqual(k["bind"][0], k["female_rest"][0])  # the female ears sit lower: without strands a rest may move bones too
        self.assertLess(math.dist(k["bind"][1][0], k["female_rest"][1][0]), 1e-6)

    def test_ears(self):
        k = decode_krg1((MAKE.FOLDER / "ears.kbones").read_bytes())
        male, female = k["bodies"]
        self.assertEqual([s["joint"] for s in male], [102, 103, 104])  # ascending, whatever the block's order
        self.assertEqual(([s["joint"] for s in female], female[0]["linear"], k["bind"]), ([106], 0.5, k["female_rest"]))
        ear = male[0]
        self.assertEqual([ear[n] for n in NAMES], [18, 0.75, 1, 0.5, 0.25, -0.5, 0.125, 1.5, 2, 12, 0.25, 0.125,
                                                   -0.015625, -0.03125, 0, 0.0625, 0.0078125, 0.25])  # x mirrored: the lowest and the highest change places
        self.assertTrue(ear["scales"] and not male[1]["scales"])
        self.assertEqual(ear["frame"], tuple(map(f32, MAKE.quat_of_head())))

    def test_slots(self):
        k = decode_krg1((MAKE.FOLDER / "slots.kbones").read_bytes())
        self.assertEqual((k["flags"], len(k["bind"]), len(k["female_rest"])), ([3] * 6, 6, 6))
        self.assertEqual([[s["joint"] for s in body] for body in k["bodies"]], [[102, 103, 104, 105, 106]] * 2)  # hers are the set's
        sources = [derive(MAKE.MOD, "model", name) for name in MAKE.SLOT_FILES]
        self.assertEqual(sorted(k["routes"]), sorted((s, ST.companion_guid(MAKE.MOD, s, "slots")) for s in sources))

    def test_addon(self):
        k = decode_krg1((MAKE.FOLDER / "addon.kbones").read_bytes())
        self.assertEqual((k["follows"], k["flags"], [[s["joint"] for s in b] for b in k["bodies"]], len(k["routes"])), (MAKE.FOLLOWED, [0] * 5, [[102, 104]], 1))
        self.assertEqual({decode_krg1((MAKE.FOLDER / f"{n}.kbones").read_bytes())["follows"] for n in ("shapes", "ears", "tail", "slots")}, {None})

    def test_tail(self):
        data = (MAKE.FOLDER / "tail.kbones").read_bytes()
        at = names_end(data)
        self.assertEqual(data[at:at + 4], b"KST1")
        k = decode_krg1(data)
        self.assertEqual((k["own"], k["routes"], k["flags"], [s["joint"] for s in k["bodies"][0]]), (False, [], [1, 0, 0, 0], [105]))


class Cooked(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.dir = Path(cls.tmp.name)
        cls.types = fakegame.types()
        extra = [(PLAYER, HIERARCHY, TB.player_value())]
        cls.k = fakegame.build(cls.dir / "client", "client", cls.types, extra=extra)
        cls.k_server = fakegame.build(cls.dir / "server", "server", cls.types, extra=extra)
        cls.player = steps.player_target(cls.k, cls.types)
        cls.n = 0

    @classmethod
    def tearDownClass(cls):
        cls.k.close()
        cls.k_server.close()
        cls.tmp.cleanup()

    make_mod = TS.StrandCookTests.make_mod

    OWN = [("ear", "j17_Head", {"translation": [0.05, 0.08, 0.0], "rotation": list(TB.quat((1, 2, 0), 40))}), ("tip", "ear", (0.0, 0.06, 0.0)),
           ("horn", "j17_Head", (0.0, 0.1, 0.03))]
    WORLD = [("ear", "j17_Head", (0.08, 1.72, 0.0)), ("tip", "ear", (0.10, 1.80, 0.0)), ("horn", "j17_Head", (0.0, 1.80, 0.05))]
    WEIGH = ["j17_Head", "ear", "tip", "horn"]

    def cook(self, mod, sets, looks=None, k=None, **kw):
        looks = looks or {"elf": {"look": {"model": "models/elf.glb", "bones": "elf", "materials": {"*": fakegame.MATERIAL}}}}
        (mod / "blocks/elf.json").write_text(json.dumps({"boneSets": sets, "hair": looks}))
        cook_path = mod / "assets/cook.json"
        cook_path.write_text(json.dumps({"format": 1, "tool": "modelcook", "mod": MOD, "out": "cooked", "steps": []}))
        rep = recipe.run(cook_path, k or self.k, self.types, update_manifest=k is None, **kw)
        self.assertTrue(rep["ok"], rep)
        return rep

    def cooked(self, mod):
        """The files of the cook but its own report, which names the block file's hash."""
        return {p.name: p.read_bytes() for p in sorted((mod / "assets/cooked").iterdir()) if p.is_file() and "cook-report" not in p.name}

    def elf(self, name="elf", **kw):
        mod = self.make_mod(name)
        TS._strand_gltf(mod / "models/elf.glb", [], self.WEIGH, world_pos_own=self.WORLD, multi_weight=True, **kw)
        return mod

    def pair(self, mod, model="elf", key="elf"):
        source = derive(MOD, "model", f"models/{model}")
        companion = ST.companion_guid(MOD, source, key)
        return source, companion, ST.companion_stem(f"models_{model}", companion)

    def model(self, mod, stem):
        raw = (mod / f"assets/cooked/{stem}.bin").read_bytes()
        return Decoder(self.types, max_array=1 << 26).decode(self.types.get("keen::RenderModel")["hash"], raw)

    def test_a_set_without_strands_is_worn_like_one_with(self):
        mod = self.elf(morphs=True)
        rep = self.cook(mod, {"elf": {"model": "models/elf.glb", "followProportions": True, "adjustable": True, "bones": {"horn": {"followProportions": False}},
                                      "springs": [{"bone": "ear", "tilt": 1}]}})
        source, companion, stem = self.pair(mod)
        files = self.cooked(mod)
        k = decode_krg1(files["elf.kbones"])
        self.assertEqual((k["flags"], k["routes"], [s["joint"] for s in k["bodies"][0]]), ([3, 3, 2], [(source, companion)], [102]))
        rest, comp = json.loads(files["models_elf.model.json"]), json.loads(files[f"{stem}.model.json"])
        self.assertEqual((rest["skeleton"], max(rest["joints"]) < 102), (PLAYER, True))
        self.assertEqual((comp["skeleton"], set(comp["joints"]) >= {102, 103, 104}, comp["strandCompanion"]), (derive(MOD, "bone-set", "elf"), True, True))
        for side, peer in ((rest, {"companion": companion}), (comp, {"source": source})):
            said = dict(side["boneSet"])
            self.assertEqual({k: said.pop(k) for k in peer}, peer)
            self.assertEqual({x: said[x] for x in ("name", "swingsOnly", "hasRig")}, {"name": f"{MOD}:elf", "swingsOnly": False, "hasRig": True})
            self.assertNotIn("hasStrands", said)
        said = next(s for s in rep["steps"] if s.get("op") == "boneSet")
        self.assertEqual((said["followProportions"], said["adjustable"], said["springs"], said["routes"]), (["ear", "tip"], ["ear", "tip", "horn"], ["ear"], 1))
        self.assertNotIn("strands", said)
        self.assertEqual(said["warnings"], [])
        skeleton = Decoder(self.types, max_array=1 << 26).decode(self.types.get(HIERARCHY)["hash"], files["elf.skeleton"])
        for delta in (None, SK._trs((0.15, -0.05, 0.2), TB.quat((0.3, 1.0, -0.2), 42.0), (1.0, 1.0, 1.0))):
            _, a, _ = TS._lbs_vertices(self.types, files["models_elf.bin"], files["models_elf.blob"], TB.player_value(), delta)
            _, b, _ = TS._lbs_vertices(self.types, files[f"{stem}.bin"], files[f"{stem}.blob"], skeleton, delta)
            self.assertLess(max(map(math.dist, a, b)), 1e-4)

        # a dedicated server writes the same set and the same entries
        manifest = (mod / "assets/assets.json").read_text()
        srv = self.cook(mod, {"elf": {"model": "models/elf.glb", "followProportions": True, "adjustable": True, "bones": {"horn": {"followProportions": False}},
                                      "springs": [{"bone": "ear", "tilt": 1}]}}, k=self.k_server)
        self.assertEqual((srv["manifest"]["missing"], srv["manifest"]["mismatched"]), ([], []))
        self.assertEqual(((mod / "assets/cooked/elf.kbones").read_bytes(), (mod / "assets/assets.json").read_text()), (files["elf.kbones"], manifest))

    def test_a_set_that_uses_none_of_it_cooks_to_the_same_bytes(self):
        """The fields that say nothing leave every file as it is without them, and the file ends where it did."""
        nothing = {"followProportions": False, "adjustable": False, "springs": [], "bones": {"ear": {"followProportions": False, "adjustable": False}}}
        strands = {"strands": [{"rootJoint": "ear", "tipJoint": "tip"}]}
        swing = {"swing": [{"rootJoint": "ear", "tipJoint": "tip", "particleMassKg": 0.1}]}
        for label, fields in (("plain", {}), ("strands", strands), ("swing", swing)):
            with self.subTest(label):
                mod = self.elf(f"same_{label}")
                files = []
                for more in ({}, {} if label == "swing" else nothing):
                    self.cook(mod, {"elf": {"model": "models/elf.glb", **fields, **more}}, **({} if label != "swing" else {"cache": False}))
                    files.append(self.cooked(mod))
                self.assertEqual(files[0], files[1])
                self.assertIsNone(decode_krg1(files[0]["elf.kbones"]))
                side = json.loads(files[0]["models_elf.model.json"])
                self.assertEqual(sorted(side["boneSet"]), {"plain": ["hash", "name", "notSwinging", "number", "swingsOnly"], "swing": ["hash", "name", "notSwinging", "number", "swingsOnly"],
                                                           "strands": ["companion", "hasStrands", "hash", "name", "number", "swingsOnly"]}[label])

    def test_strands_and_springs_in_one_set(self):
        mod = self.elf("both")
        self.cook(mod, {"elf": {"model": "models/elf.glb", "strands": [{"rootJoint": "ear", "tipJoint": "tip"}], "springs": [{"bone": "horn"}],
                                "female": {"springs": []}}})
        source, companion, stem = self.pair(mod)
        data = (mod / "assets/cooked/elf.kbones").read_bytes()
        at = names_end(data)
        size = 12 + struct.unpack_from("<I", data, at + 8)[0]
        kst1 = TS._decode_kst1(data[:at + size])
        self.assertEqual((kst1["routes"], len(kst1["bodies"])), ([(source, companion)], 2))
        k = decode_krg1(data)
        self.assertEqual((k["own"], k["routes"], [[s["joint"] for s in b] for b in k["bodies"]]), (False, [], [[104], []]))
        said = json.loads((mod / f"assets/cooked/{stem}.model.json").read_text())["boneSet"]
        self.assertTrue(said["hasStrands"] and said["hasRig"])
        # the strands' own block is the one the set has without springs
        self.cook(mod, {"elf": {"model": "models/elf.glb", "strands": [{"rootJoint": "ear", "tipJoint": "tip"}], "female": {"strands": [{"rootJoint": "ear", "tipJoint": "tip"}]}}})
        self.assertEqual((mod / "assets/cooked/elf.kbones").read_bytes(), data[:at + size])

    def test_springs_that_follow_another_mods_set(self):
        """The name is in the file, behind all that is there without it, and in the report; a set can't name itself."""
        mod = self.elf("addon")
        for label, fields in (("springs", {}), ("strands", {"strands": [{"rootJoint": "ear", "tipJoint": "tip"}]})):
            with self.subTest(label):
                elf = {"model": "models/elf.glb", "springs": [{"bone": "horn"}], **fields}
                self.cook(mod, {"elf": elf})
                without = (mod / "assets/cooked/elf.kbones").read_bytes()
                rep = self.cook(mod, {"elf": {**elf, "followSprings": "refined-bodies:body-bones"}})
                data = (mod / "assets/cooked/elf.kbones").read_bytes()
                self.assertEqual(decode_krg1(data)["follows"], "refined-bodies:body-bones")
                head = without.rindex(b"KRG1") + 8  # its length and its flags are the two words that say more
                flags = head + 4 + 4
                self.assertEqual((data[:head], data[head + 4:flags], data[flags + 4:len(without)]), (without[:head], without[head + 4:flags], without[flags + 4:]))
                self.assertEqual(len(data) - len(without), 2 + 25 + 1)
                self.assertEqual(next(s for s in rep["steps"] if s.get("op") == "boneSet")["followSprings"], "refined-bodies:body-bones")
        with self.assertRaisesRegex(BS.BoneSetError, r'^f\.followSprings: "[^"]+:f" is this set itself'):
            BS.read(mod / "models/elf.glb", self.player, MOD, "f", where="f", rig={"springs": [{"bone": "horn"}], "followSprings": f"{MOD}:f"})

    def test_spring_frame_turns_the_anchors_axes_upright(self):
        """Whatever axes the anchor has, the frame's turn takes a direction in them to the character's: checked against the glTF file's own matrices."""
        path = self.dir / "frames.glb"
        TS._strand_gltf(path, self.OWN, ["ear"])
        s = BS.read(path, self.player, MOD, "f", where="f", rig={"springs": [{"bone": b} for b in ("ear", "tip", "horn")]})
        bones = BS.read_bones(path)
        world = G.world_matrices(bones.doc["nodes"])
        for joint, spring, frame in s.rig_springs[0]:
            node = bones.own[joint - 102]
            anchor = world[bones.above[node]]
            for up in ((1.0, 0.0, 0.0), (0.0, 1.0, 0.0), (0.3, -0.5, 0.8)):  # the character's left, up, and any, as the glTF file has them
                beside = [sum(anchor[r][c] * up[r] for r in range(3)) for c in range(3)]  # the same in the anchor's axes
                got = turned(frame, (-beside[0], beside[1], beside[2]))
                for a, b in zip(got, (-up[0], up[1], up[2])):
                    self.assertAlmostEqual(a, b, places=5, msg=f"{spring.bone} {up}")
            self.assertAlmostEqual(math.hypot(*frame), 1, places=6)
        self.assertGreater(max(math.hypot(*frame[:3]) for _, _, frame in s.rig_springs[0]), 0.1)  # not every anchor stands upright already

    def test_female_body(self):
        mod = self.elf("female")
        TS._rest_pose_gltf(mod / "models/rest_f.glb", world_pos_own=[(n, p, (x, y - 0.03, z)) for n, p, (x, y, z) in self.WORLD])
        looks = {"elf": {"look": {"model": "models/elf.glb", "female": "models/elf_f.glb", "bones": "elf", "materials": {"*": fakegame.MATERIAL}}}}
        TS._strand_gltf(mod / "models/elf_f.glb", [], self.WEIGH, world_pos_own=self.WORLD)
        rep = self.cook(mod, {"elf": {"model": "models/elf.glb", "adjustable": True, "female": {"rest": "models/rest_f.glb", "springs": [{"bone": "ear"}]}}}, looks)
        files = self.cooked(mod)
        k = decode_krg1(files["elf.kbones"])
        self.assertEqual(([len(b) for b in k["bodies"]], len(k["routes"])), ([0, 1], 2))
        self.assertAlmostEqual(math.dist(k["bind"][0][0], k["female_rest"][0][0]), 0.03, places=5)
        self.assertEqual(json.loads(files["models_elf_f.model.json"])["boneSet"]["body"], "female")
        said = next(s for s in rep["steps"] if s.get("op") == "boneSet")
        self.assertEqual((said["bodies"], said["springs"], said["female"]), (2, [], {"springs": ["ear"]}))
        # the resting model has the ears where the female body has them
        male, female = (TS._lbs_vertices(self.types, files[f"models_{n}.bin"], files[f"models_{n}.blob"], TB.player_value())[1] for n in ("elf", "elf_f"))
        self.assertAlmostEqual(max(q[1] for q in male) - max(q[1] for q in female), 0.03, places=4)

    def test_looks_that_differ_in_materials_share_the_companions_mesh(self):
        mod = self.elf("tones")
        tones = {f"tone_{i}": {"look": {"model": "models/elf.glb", "bones": "elf", "materials": {"*": m}}}
                 for i, m in enumerate((fakegame.MATERIAL, "tan", "rose"))}
        (mod / "blocks/skin.json").write_text(json.dumps({"materials": {"tan": {"kind": "cutout"}, "rose": {"kind": "cutout"}}}))
        self.cook(mod, {"elf": {"model": "models/elf.glb", "adjustable": True}}, tones)
        k = decode_krg1((mod / "assets/cooked/elf.kbones").read_bytes())
        self.assertEqual(len(k["routes"]), 3)
        entries = [e for f in ("assets/assets.json", f"assets/cooked/{W.LOOKS_FILE}") for e in json.loads((mod / f).read_text())["entries"]]
        blob = {e["guid"]: e["patch"][0]["blob"] for e in entries if e["kind"] == "resource" and e.get("patch")}
        for guids in zip(*k["routes"]):  # the three sources, the three companions
            self.assertEqual(len({blob[g] for g in guids}), 1, guids)
        self.assertEqual(len(set(blob.values())), 2)
        self.assertEqual(len([e for e in entries if e["kind"] == "blob"]), 2)
        self.assertEqual(len(list((mod / "assets/cooked").glob("*.blob"))), 2)

    def test_one_of_the_games_own_models_is_a_source(self):
        mod = self.elf("override")
        cook_path = mod / "assets/cook.json"
        cook_path.write_text(json.dumps({
            "format": 1, "tool": "modelcook", "mod": MOD, "out": "cooked", "inputs": {"van": {"guid": fakegame.BASE_MODEL, "type": "keen::RenderModel"}},
            "steps": [{"op": "boneSet", "name": "over", "model": "models/elf.glb", "springs": [{"bone": "ear"}]},
                      {"op": "model", "gltf": "../models/elf.glb", "base": "van", "guid": "@van", "mode": "override", "bones": "over", "material": fakegame.MATERIAL, "stem": "van_ears"}]}))
        rep = recipe.run(cook_path, self.k, self.types, update_manifest=True)
        self.assertTrue(rep["ok"], rep)
        companion = ST.companion_guid(MOD, fakegame.BASE_MODEL, "over")
        self.assertEqual(decode_krg1((mod / "assets/cooked/over.kbones").read_bytes())["routes"], [(fakegame.BASE_MODEL, companion)])
        modes = {e["guid"]: e["mode"] for e in json.loads((mod / "assets/assets.json").read_text())["entries"] if e["kind"] == "resource"}
        self.assertEqual((modes[fakegame.BASE_MODEL], modes[companion]), ("override", "new"))

    def test_routes_have_a_limit_and_say_so(self):
        path = self.dir / "routes.glb"
        TS._strand_gltf(path, self.OWN, ["ear"])

        def guid(i):
            return f"{i + 1:08x}-0000-4000-8000-000000000000"
        for fields, limit, says in (({"rig": {"adjustable": True}}, 16384, "a bone set is worn by at most 16384 models"),
                                    ({"rig": {"springs": [{"bone": "horn"}]}, "strands": [{"rootJoint": "ear", "tipJoint": "tip"}]}, 4096, "a bone set with strands is worn by at most 4096 models")):
            s = BS.read(path, self.player, MOD, "r", where="r", **fields)
            for i in range(limit):
                s.add_route(guid(i), guid(1 << 20 | i))
            s.add_route(guid(0), guid(1 << 20))  # one that is in already
            self.assertEqual(len(s.routes), limit)
            with self.assertRaisesRegex(BS.BoneSetError, says):
                s.add_route(guid(limit), guid(1 << 21))
            k = decode_krg1(s.file())
            self.assertEqual(len(k["routes"]), limit if "strands" not in fields else 0)

    def test_the_set_refuses_what_its_file_says_against(self):
        path = self.dir / "refuse.glb"
        TS._strand_gltf(path, self.OWN, ["ear"])
        line = [{"rootJoint": "ear", "tipJoint": "tip"}]
        swing = [{"rootJoint": "ear", "tipJoint": "tip", "particleMassKg": 0.1}]
        for kw, says in (
                ({"rig": {"springs": [{"bone": "eer"}]}}, r"^s\.springs\[0\]\.bone: 'eer' is no bone of your own in refuse.glb \(nearest: 'ear'\)"),
                ({"rig": {"springs": [{"bone": "j17_Head"}]}}, r"^s\.springs\[0\]\.bone: 'j17_Head' is a bone of the player's"),
                ({"rig": {"bones": {"wing": {"adjustable": False}}}}, r"^s\.bones\.wing: 'wing' is no bone"),
                ({"rig": {"springs": [{"bone": "tip"}]}, "strands": line}, r"^s\.springs\[0\]\.bone: 'tip' is a bone of the strand 'ear' to 'tip'"),
                ({"rig": {"springs": [{"bone": "horn"}]}, "swing": swing}, r"^s\.springs: springs cannot be used with swing"),
                ({"rig": {"followProportions": True}, "swing": swing}, r"^s\.followProportions: .* cannot be used with swing"),
                ({"rig": {"adjustable": True}, "female": {"strands": line}}, r"^s\.female\.strands: the set has no strands of its own"),
                ({"rig": {"adjustable": True}, "female": {"spring": []}}, r"^s\.female\.spring: not a field here \(known: rest, springs, strands\)"),
                ({"rig": {"adjustable": False}, "female": {"springs": []}}, r"^s\.female: female is only for bone sets with strands, followProportions, adjustable or springs")):
            with self.subTest(says), self.assertRaisesRegex(BS.BoneSetError, says):
                BS.read(path, self.player, MOD, "s", where="s", **kw)
        # a female body may have its own strands: a spring of the set on one of their bones is refused for that body
        with self.assertRaisesRegex(BS.BoneSetError, r"^s\.springs\[0\]\.bone: 'horn' is a bone of the strand"):
            BS.read(self.other(), self.player, MOD, "s", where="s", strands=[{"rootJoint": "ear", "tipJoint": "tip"}], rig={"springs": [{"bone": "horn"}]},
                    female={"strands": [{"rootJoint": "horn", "tipJoint": "horn_tip"}]})

    def other(self):
        return TS._strand_gltf(self.dir / "other.glb", [*self.OWN, ("horn_tip", "horn", (0.0, 0.05, 0.0))], ["ear"])

    def test_recipe_steps_are_checked_before_anything_is_read(self):
        for step, says in (({"springs": [{"bone": "ear", "stiffness": 300}]}, r"springs\[0\]\.stiffness: 300 is outside \[0\.5, 200\]"), ({"adjustable": True, "rest": 3}, r"\.rest: expected a glTF"),
                           ({"adjustable": True, "female": {"rest": 3}}, r"\.female\.rest: expected a glTF")):
            with self.assertRaisesRegex(recipe.RecipeError, says):
                recipe.load("cook.json", {"format": 1, "steps": [{"op": "boneSet", "name": "elf", "model": "elf.glb", **step}]}, extra_looks=False)

    def test_nothing_hangs_on_a_spring(self):
        mod = self.make_mod("bare")
        TS._strand_gltf(mod / "models/elf.glb", [], ["j17_Head", "tip"], world_pos_own=self.WORLD)
        rep = self.cook(mod, {"elf": {"model": "models/elf.glb", "springs": [{"bone": "ear"}, {"bone": "horn"}], "bones": {"horn": {"adjustable": True}}}})
        said = next(s for s in rep["steps"] if s.get("op") == "boneSet")["warnings"]
        self.assertEqual(len(said), 1, said)  # the ear carries the tip
        self.assertRegex(said[0], r"bone 'horn' \(springs, adjustable\) and the bones below it have no weight")

    def test_attach_is_refused(self):
        mod = self.elf("attach")
        looks = {"elf": {"look": {"model": "models/elf.glb", "bones": "elf", "materials": {"*": fakegame.MATERIAL}}}}
        (mod / "blocks/elf.json").write_text(json.dumps({"boneSets": {"elf": {"model": "models/elf.glb", "adjustable": True}}, "hair": looks}))
        cook_path = mod / "assets/cook.json"
        cook_path.write_text(json.dumps({"format": 1, "tool": "modelcook", "mod": MOD, "out": "cooked", "steps": [
            {"op": "model", "gltf": "../models/elf.glb", "guid": "12345678-0000-4000-8000-000000000001", "bones": "elf", "attach": "j17_Head", "material": fakegame.MATERIAL, "stem": "x"}]}))
        with self.assertRaisesRegex((recipe.RecipeError, steps.StepError), "uses bone set strand-mod:elf, so it must be skinned"):
            recipe.run(cook_path, self.k, self.types, update_manifest=False)

    def test_cached_cooks(self):
        mod = self.elf("cache")
        mc = CA.ModelCache(mod / "_cache")
        block = {"model": "models/elf.glb", "strands": [{"rootJoint": "ear", "tipJoint": "tip"}]}
        for more, hits in (({}, 0), ({}, 2), ({"adjustable": False, "springs": []}, 2), ({"springs": [{"bone": "horn"}]}, 0), ({"springs": [{"bone": "horn"}]}, 2),
                           ({"springs": [{"bone": "horn", "stiffness": 20}]}, 0), ({}, 2)):
            with self.subTest(more):
                self.cook(mod, {"elf": {**block, **more}}, cache=mc)
                self.assertEqual((mc.last_hits, mc.last_total), (hits, 2))

    # ------------------------------------------------------------------------------------------------ drawing bounds

    def test_the_companions_bounds_hold_the_springs_travel(self):
        mod = self.elf("bounds")
        limits = {"minOffset": [-0.1, -0.2, 0], "maxOffset": [0.3, 0.05, 0.25]}
        _, _, stem = self.pair(mod)
        self.cook(mod, {"elf": {"model": "models/elf.glb", "followProportions": True}})
        before, rest = self.model(mod, stem), self.model(mod, "models_elf")
        self.assertEqual(before["boundingBox"], rest["boundingBox"])  # nothing moves: the box is the vertices'
        self.cook(mod, {"elf": {"model": "models/elf.glb", "followProportions": True, "springs": [{"bone": "horn", **limits}]}})
        after = self.model(mod, stem)
        self.assertEqual(self.model(mod, "models_elf")["boundingBox"], rest["boundingBox"])  # the resting model stands still
        far = math.hypot(0.3, 0.2, 0.25)
        horn = (0.0, 1.80, 0.05)
        box = after["boundingBox"]
        self.assertAlmostEqual(box["max"]["y"], max(before["boundingBox"]["max"]["y"], horn[1] + 0.015 + far), places=3)
        self.assertAlmostEqual(box["min"]["z"], min(before["boundingBox"]["min"]["z"], horn[2] - far), places=3)
        self.assertGreater(after["wholeModelRadius"], before["wholeModelRadius"])
        for mesh in after["meshes"]:
            self.assertGreaterEqual(mesh["boundingSphere"]["radius"], math.dist(*[[box[s][a] for a in "xyz"] for s in ("min", "max")]) / 2 - 1e-5)
        side = json.loads((mod / f"assets/cooked/{stem}.model.json").read_text())
        self.assertEqual({s: {a: f32(v) for a, v in side["boundingBox"][s].items()} for s in ("min", "max")}, before["boundingBox"])  # the side file keeps the exact one
        # a step's own bounds and the springs' room: both are held
        self.cook(mod, {"elf": {"model": "models/elf.glb", "adjustable": True}})
        wide = self.model(mod, stem)["boundingBox"]
        self.assertGreater(wide["max"]["y"], 1.80 + 0.015 + 0.1)
        self.assertLess(wide["max"]["y"], 1.80 + 0.35)

    def test_nothing_a_spring_may_do_leaves_the_bounds(self):
        """Wild sets, moved to their limits by the design's own words: the box from rig.moved_box holds every vertex."""
        rnd = random.Random(5)
        for case in range(60):
            n = rnd.randint(1, 5)
            parents, bind = [], []
            target = SK.Target("g", [f"j{i}" for i in range(102)] + [f"b{i}" for i in range(n)], [SK._trs((0, 1, 0), (0, 0, 0, 1), (1, 1, 1))] * 102, "t", [None] * 102)
            for i in range(n):
                parents.append(17 if i == 0 else rnd.choice([17, 101 + i]))
                q = TB.quat([rnd.uniform(-1, 1) for _ in range(3)], rnd.uniform(0, 180))
                bind.append(SK._trs([rnd.uniform(-0.3, 0.3), 1.5 + rnd.uniform(-0.3, 0.3), rnd.uniform(-0.3, 0.3)], q, (1, 1, 1)))
            target.bind, target.parents = target.bind + bind, target.parents + parents
            springs = {102 + i: RI.parse_springs([{"bone": f"b{i}", "tilt": 90, "maxTilt": rnd.uniform(0, 90), "squash": rnd.choice([0, 1]), "maxSquash": rnd.uniform(0, 0.5),
                                                  "minOffset": [-rnd.uniform(0, 0.2) for _ in range(3)], "maxOffset": [rnd.uniform(0, 0.2) for _ in range(3)]}], "s")[0]
                       for i in range(n) if rnd.random() < 0.8}
            rest = None
            if case % 3 == 0:
                turn = SK._trs((0.05, -0.02, 0.01), TB.quat((1, 1, 0), 50), (1, 1, 1))
                rest = [CH.mul(turn, b) for b in bind]
                rest = tuple((BS._rows(CH.mul(r, CH.inv_rigid(b))), BS._rows(r)) for r, b in zip(rest, bind))
            target.room = RI.room((0,) * n, springs, rest)
            verts = [([rnd.uniform(-0.5, 0.5), 1.5 + rnd.uniform(-0.5, 0.5), rnd.uniform(-0.5, 0.5)], [102 + rnd.randrange(n)]) for _ in range(20)]
            box = RI.moved_box(target, verts) if target.room else None
            if box is None:
                self.assertFalse(any(j in springs for _, (j,) in verts for j in chain(target, j)))
                continue
            stand = target.bind[102:] if rest is None else [r for _, r in rest]
            for _ in range(20):
                moves = {}
                for j, s in springs.items():  # about the bone, in the character's axes: turn by up to maxTilt, stretch one axis, move to a limit
                    m = stand[j - 102]
                    at = [m[r][3] for r in range(3)]
                    k = rnd.uniform(-1, 1) * s.squash_limit()
                    size = [1 / math.sqrt(1 + k)] * 3
                    size[rnd.randrange(3)] = 1 + k
                    turn = SK._trs((0, 0, 0), TB.quat([rnd.uniform(-1, 1) for _ in range(3)], s.tilt_limit() * rnd.choice([1, rnd.random()])), (1, 1, 1))
                    axes = SK._trs((0, 0, 0), TB.quat([rnd.uniform(-1, 1) for _ in range(3)], rnd.uniform(0, 180)), (1, 1, 1))
                    stretch = CH.mul(CH.mul(axes, SK._trs((0, 0, 0), (0, 0, 0, 1), size)), CH.inv_rigid(axes))
                    off = [rnd.choice([a, b]) for a, b in zip(s.get("minOffset"), s.get("maxOffset"))]
                    moves[j] = CH.mul(CH.mul(SK._trs([a + b for a, b in zip(at, off)], (0, 0, 0, 1), (1, 1, 1)), CH.mul(turn, stretch)),
                                      SK._trs([-a for a in at], (0, 0, 0, 1), (1, 1, 1)))
                for q, (j,) in verts:
                    if not any(c in springs for c in chain(target, j)) and rest is None:
                        continue
                    p = list(q) if rest is None else RI._point(rest[j - 102][0], q)
                    for c in chain(target, j):
                        if c in moves:
                            p = RI._point(moves[c], p)
                    self.assertTrue(all(lo - 1e-6 <= x <= hi + 1e-6 for x, lo, hi in zip(p, *box)), (case, p, box))

    def test_a_slider_has_room(self):
        target = SK.Target("g", [f"j{i}" for i in range(102)] + ["horn"], [SK._trs((0, 1, 0), (0, 0, 0, 1), (1, 1, 1))] * 103, "t", [None] * 102 + [17])
        target.room = RI.room((RI.ADJUSTABLE,), {}, None)
        (lo, hi) = RI.moved_box(target, [((0.0, 1.2, 0.0), [102])])
        self.assertGreaterEqual(hi[1], 1.2 + 0.2 + 0.1)  # twice as long, and 0.1 m farther out
        self.assertLessEqual(lo[1], 1.0)
        self.assertIsNone(RI.moved_box(target, [((0.0, 1.2, 0.0), [17])]))
        self.assertIsNone(RI.room((RI.FOLLOWS,), {}, None))

    @unittest.skipUnless(CM.EXE, "KILN_TEST_MODELS names no compiled maker")
    def test_the_compiled_maker_makes_the_same_files(self):
        out = {}
        for label, ctx in (("py", CM.python_only), ("rust", CM.compiled_only)):
            mod = self.elf(f"cmp_{label}", morphs=True)
            with ctx():
                self.cook(mod, {"elf": {"model": "models/elf.glb", "adjustable": True, "springs": [{"bone": "ear", "tilt": 3, "squash": 0.5}]}}, cache=False)
            out[label] = self.cooked(mod)
        self.assertEqual(sorted(out["py"]), sorted(out["rust"]))
        for name in out["py"]:
            self.assertEqual(out["py"][name], out["rust"][name], name)


def chain(target, j):
    out = []
    while j is not None and j >= 102:
        out.append(j)
        j = target.parents[j]
    return out


if __name__ == "__main__":
    unittest.main()
