# SPDX-License-Identifier: MIT
"""Kiln's own hair/strand solver support in modelcook (cook/strands.py, cook/boneset.py, cook/recipe.py).

Covers: presets & flat 32-float resolution, spec_bytes/spec_hash, 2-bone and 153-bone sets, dependent strands
(carrier-first valid + out-of-order refusal), four look variants, override of a game model by GUID, body part in an
own place, rest-vs-companion vertex agreement under LBS (at rest and under rigid anchor motion), shape keys, indices
> 101, zero chain records, server vs client manifest & .kbones parity, model cache invalidation, compiled vs Python
byte parity (when KILN_TEST_MODELS is set), and every refusal with its sentence.

    python3 -m unittest discover -s tools/modelcook/tests -p test_strands.py
"""
import hashlib
import json
import math
import struct
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
TOOLS = HERE.parent.parent
sys.path[:0] = [str(HERE), str(HERE.parent), str(TOOLS / "kfc"), str(TOOLS / "kfc" / "tests"), str(TOOLS / "animcook")]

import fakegame  # noqa: E402
import test_boneset as TB  # noqa: E402
import test_compiled_models as CM  # noqa: E402
from anicook.graphgen import derive  # noqa: E402
from cook import bodybones as B, boneset as BS, cache as CA, chains as CH, gltf as G, recipe, skin as SK, steps, strands as ST  # noqa: E402
from kfc import mesh as kmesh  # noqa: E402
from kfc.blob import Decoder  # noqa: E402
from kfc.util import guid_bytes, guid_text  # noqa: E402
from test_cloth_model import write_gltf  # noqa: E402

PLAYER = steps.PLAYER_SKELETON
HIERARCHY = "keen::ModelHierarchyResource"
MOD = "strand-mod"


def _decode_kst1(kbones):
    """Minimal independent decoder for KBN1 + KST1 to cross-check encoded .kbones bytes in tests."""
    magic, ver, game_j, own, flags, skel, cloth, number = struct.unpack_from("<4sHHHH16s16sI", kbones, 0)
    assert magic == b"KBN1" and ver == 1 and game_j == 102
    table_end = 48 + 48 * own
    names_end = table_end
    parents, bone_flags, names = [], [], []
    for i in range(own):
        p, bf, *rest, noff = struct.unpack_from("<HH4f3f3fI", kbones, 48 + 48 * i)
        nul = kbones.index(b"\0", noff)
        names.append(kbones[noff:nul].decode("utf-8"))
        parents.append(p)
        bone_flags.append(bf)
        names_end = max(names_end, nul + 1)
    assert names_end < len(kbones), "expected KST1 block after names"
    tag, ext_ver, solver_ver, payload_len = struct.unpack_from("<4sHHI", kbones, names_end)
    assert tag == b"KST1" and ext_ver == 1 and solver_ver == 1
    assert names_end + 12 + payload_len == len(kbones)
    pos = names_end + 12
    sc, cc, rc, rsv, sflags = struct.unpack_from("<HHHHI", kbones, pos)
    assert rsv == 0 and sflags == 0
    pos += 12
    strands = []
    for _ in range(sc):
        rj, tj, cmask, bshapes, nfloats, skind, sidx, srsv, ox, oy, oz = struct.unpack_from("<HHIHHBBH3f", kbones, pos)
        assert srsv == 0
        pos += 28
        vals = struct.unpack_from(f"<{nfloats}f", kbones, pos)
        pos += 4 * nfloats
        strands.append({
            "root": rj, "tip": tj, "mask": cmask, "body_shapes": bshapes,
            "support_kind": skind, "support_index": sidx, "outward": (ox, oy, oz),
            "settings": vals,
        })
    colliders = []
    for _ in range(cc):
        ja, jb, ax, ay, az, bx, by, bz, rad = struct.unpack_from("<HH3f3ff", kbones, pos)
        pos += 32
        colliders.append({"ja": ja, "jb": jb, "a": (ax, ay, az), "b": (bx, by, bz), "radius": rad})
    routes = []
    for _ in range(rc):
        src = guid_text(kbones[pos:pos + 16])
        comp = guid_text(kbones[pos + 16:pos + 32])
        pos += 32
        routes.append((src, comp))
    assert pos == len(kbones)
    return {
        "flags": flags, "bone_flags": bone_flags, "skeleton": guid_text(skel), "number": number,
        "own": own, "parents": parents, "names": names, "strands": strands, "colliders": colliders, "routes": routes,
    }


def _strand_gltf(path, own, weigh, *, morphs=False, multi_weight=False):
    """Write a player+own glTF rigged to `weigh`, optionally with blended multi-bone weights and a shape key."""
    bones = [(B.name(j), None if j == 0 else B.name(TB.PARENTS[j]), TB.mirrored(TB.PLACES[j], TB.TURNS[j])) for j in range(102)]
    bones += [(n, p, t if isinstance(t, dict) else {"translation": list(t)}) for n, p, t in own]
    nodes = [{"name": "Armature", "children": []}]
    at = {}
    for name, _, trs in bones:
        at[name] = len(nodes)
        nodes.append({"name": name, "children": [], **{k: list(v) for k, v in trs.items()}})
    for name, parent, _ in bones:
        nodes[0 if parent is None else at[parent]]["children"].append(at[name])
    world = G.world_matrices(nodes)
    skin = [at[n] for n, _, _ in bones]
    pos, idx, joints, weights = [], [], [], []
    for wi, name in enumerate(weigh):
        w = world[at[name]]
        base = len(pos)
        s0 = skin.index(at[name])
        s1 = skin.index(at[weigh[wi - 1]]) if multi_weight and wi > 0 else 0
        for dx, dy in ((-0.015, -0.015), (0.015, -0.015), (-0.015, 0.015), (0.015, 0.015)):
            pos.append((w[0][3] + dx, w[1][3] + dy, w[2][3]))
            if multi_weight and wi > 0:
                joints.append((s0, s1, 0, 0))
                weights.append((0.65, 0.35, 0.0, 0.0))
            else:
                joints.append((s0, 0, 0, 0))
                weights.append((1.0, 0.0, 0.0, 0.0))
        idx += [base, base + 1, base + 2, base + 2, base + 1, base + 3]
    nodes[0]["children"].append(len(nodes))
    nodes.append({"name": "hair_mesh", "mesh": 0, "skin": 0})
    prim = {"positions": pos, "indices": idx, "joints": joints, "weights": weights}
    if morphs:
        prim["morphs"] = {"Jaw01": [(0.0, 0.01, 0.005) for _ in pos]}
    Path(path).parent.mkdir(parents=True, exist_ok=True)
    write_gltf(path, [[prim]], nodes, skins=[{"joints": skin, "ibm": [CH.inv_rigid(world[n]) for n in skin]}])
    return Path(path)


def _lbs_vertices(types, bin_bytes, blob_bytes, hierarchy_val, delta_head=None):
    """Decode a RenderModel and evaluate linear blend skinning using `hierarchy_val`'s default pose (optionally with
    a rigid transform applied to j17_Head and every descendant below it)."""
    rm = Decoder(types, max_array=1 << 26).decode(types.get("keen::RenderModel")["hash"], bin_bytes)
    n = hierarchy_val["jointCount"]
    parents = hierarchy_val["jointParentIndices"][:n]
    dp = hierarchy_val["defaultPoseJoints"][:n]
    inv_binds = [SK._matrix43(m) for m in hierarchy_val["skinToJointMatrices"][:n]]
    world = [None] * n
    for j in range(n):
        q = dp[j]["orientation"]
        p = dp[j]["position"]
        s = dp[j]["scale"]
        local = SK._trs((p["x"], p["y"], p["z"]), (q["x"], q["y"], q["z"], q["w"]), (s["x"], s["y"], s["z"]))
        if j == 17 and delta_head is not None:
            local = CH.mul(local, delta_head)
        par = parents[j]
        world[j] = local if par == 0xFFFF else CH.mul(world[par], local)
    skin_mats = [CH.mul(world[j], inv_binds[j]) for j in range(n)]

    model = kmesh.RenderModel(guid="test", desc=rm, data=blob_bytes)
    smap = rm["skinningMap"]
    sd = rm["skinningData"]
    influences = SK.decode_stream(blob_bytes[sd["start"]:sd["start"] + sd["count"]])
    out = []
    seen = {}
    for ms in rm["meshes"]:
        if ms["vertexDataByteOffset"] in seen:
            continue
        seen[ms["vertexDataByteOffset"]] = True
        g = kmesh.decode_group(model, ms)
        for i, q in enumerate(g["positions"]):
            inf = influences[ms["skinVertexOffset"] + i]
            vx = vy = vz = 0.0
            for slot, w8 in inf:
                w = w8 / 255.0
                m = skin_mats[smap[slot]]
                vx += w * (m[0][0] * q[0] + m[0][1] * q[1] + m[0][2] * q[2] + m[0][3])
                vy += w * (m[1][0] * q[0] + m[1][1] * q[1] + m[1][2] * q[2] + m[1][3])
                vz += w * (m[2][0] * q[0] + m[2][1] * q[1] + m[2][2] * q[2] + m[2][3])
            out.append((vx, vy, vz))
    return rm, out


class StrandParserTests(unittest.TestCase):
    def test_presets_resolve_to_32_floats_in_draft2_order(self):
        self.assertEqual(ST.SETTINGS_FLOATS, 32)
        for name in ("hair", "beard", "braid", "tail", "ribbon", "chain"):
            parsed = ST.parse_strands([{"rootJoint": "a0", "tipJoint": "a1", "preset": name}], "strands")
            self.assertEqual(len(parsed), 1)
            self.assertEqual(len(parsed[0].settings), 32)
            self.assertEqual(parsed[0].body_shapes, ST.ALL_BODY_SHAPES)
            self.assertTrue(parsed[0].uses_body)
            self.assertEqual(parsed[0].body_shapes_left_out, ())
            self.assertEqual(parsed[0].outward, (0.0, 0.0, -1.0) if name == "hair" else (0.0, 0.0, 0.0))
            self.assertEqual(ST.warnings(parsed), [])

    def test_body_shapes_mask_from_colliders_and_preset_left_out(self):
        from unittest import mock

        # Explicit "body" -> 0xFFFF, omitted without bodyShapesLeftOut -> 0xFFFF, "none" -> 0, own list -> 0
        s_body = ST.parse_strands([{"rootJoint": "a0", "tipJoint": "a1", "colliders": "body"}], "s")[0]
        s_omit = ST.parse_strands([{"rootJoint": "a0", "tipJoint": "a1"}], "s")[0]
        s_none = ST.parse_strands([{"rootJoint": "a0", "tipJoint": "a1", "colliders": "none"}], "s")[0]
        s_own = ST.parse_strands([{"rootJoint": "a0", "tipJoint": "a1", "colliders": [
            {"type": "sphere", "x": 0, "y": 0.1, "z": 0, "radius": 0.05, "joint": "j17"}
        ]}], "s")[0]
        self.assertEqual((s_body.body_shapes, s_body.body_shapes_left_out), (0xFFFF, ()))
        self.assertEqual((s_omit.body_shapes, s_omit.body_shapes_left_out), (0xFFFF, ()))
        self.assertEqual((s_none.body_shapes, s_none.body_shapes_left_out), (0, ()))
        self.assertEqual((s_own.body_shapes, s_own.body_shapes_left_out), (0, ()))

        # Preset with bodyShapesLeftOut: omitted colliders clears those bits; explicit "body" still writes 0xFFFF!
        patched = {**ST.PRESETS, "hair": {**ST.PRESETS["hair"], "bodyShapesLeftOut": [7, 2, 15]}}
        with mock.patch.dict(ST.PRESETS, patched, clear=True):
            omitted = ST.parse_strands([{"rootJoint": "a0", "tipJoint": "a1", "preset": "hair"}], "s")[0]
            explicit = ST.parse_strands([{"rootJoint": "a0", "tipJoint": "a1", "preset": "hair", "colliders": "body"}], "s")[0]
            self.assertEqual(omitted.body_shapes, 0xFFFF ^ (1 << 2) ^ (1 << 7) ^ (1 << 15))
            self.assertEqual(omitted.body_shapes_left_out, (2, 7, 15))
            self.assertEqual((explicit.body_shapes, explicit.body_shapes_left_out), (0xFFFF, ()))
            self.assertNotEqual(ST.spec_bytes([omitted]), ST.spec_bytes([explicit]))
            # 16 own colliders with partial preset body_shapes passes; 17 refused with 16 & 32
            spheres16 = [{"type": "sphere", "x": 0, "y": i * 0.1, "z": 0, "radius": 0.05, "joint": "j17"} for i in range(16)]
            spheres17 = [{"type": "sphere", "x": 0, "y": i * 0.1, "z": 0, "radius": 0.05, "joint": "j17"} for i in range(17)]
            self.assertEqual(len(ST.parse_strands([{"rootJoint": "a0", "tipJoint": "a1"}, {"rootJoint": "b0", "tipJoint": "b1", "colliders": spheres16}], "s")), 2)
            with self.assertRaisesRegex(ST.StrandError, r"32.*16"):
                ST.parse_strands([{"rootJoint": "a0", "tipJoint": "a1"}, {"rootJoint": "b0", "tipJoint": "b1", "colliders": spheres17}], "s")

    def test_scalar_and_curve_expansion_and_spec_bytes_canonicalization(self):
        a = ST.parse_strands([{"rootJoint": "a0", "tipJoint": "a1", "bendStiffness": 14, "cohesion": -0.0, "colliders": "body"}], "s")
        b = ST.parse_strands([{"rootJoint": "a0", "tipJoint": "a1", "preset": "hair", "bendStiffness": [14.0, 14.0, 14.0], "cohesion": 0.0}], "s")
        self.assertEqual(a[0].settings, b[0].settings)
        self.assertEqual(ST.spec_bytes(a), ST.spec_bytes(b))
        self.assertEqual(ST.spec_hash(a), ST.spec_hash(b))

        c = ST.parse_strands([{"rootJoint": "a0", "tipJoint": "a1", "colliders": "none"}], "s")
        d = ST.parse_strands([{"rootJoint": "a0", "tipJoint": "a1", "colliders": []}], "s")
        self.assertEqual(ST.spec_bytes(c), ST.spec_bytes(d))
        self.assertNotEqual(ST.spec_bytes(a), ST.spec_bytes(c))

    def test_cross_language_parity_fixture_hashes(self):
        # Exact same 5-bone, 2-strand, 2-collider, 2-route fixture as native/services/visuals/tests/cooked_bones.py
        # (parsed by native strand_file_test.cpp) and managed/tests/Kiln.Blocks.Tests/BoneStrandsTests.cs.
        parsed = ST.parse_strands([
            {"rootJoint": "lock_0", "tipJoint": "lock_2", "preset": "hair", "bendStiffness": [25, 15, 8], "cohesion": 0.3, "colliders": "body"},
            {"rootJoint": "side_0", "tipJoint": "side_1", "preset": "ribbon", "colliders": [
                {"type": "sphere", "x": 0.0, "y": 0.1, "z": 0.0, "radius": 0.08, "joint": "j17_Head"},
                {"type": "capsule", "a": {"x": 0.0, "y": 0.0, "z": 0.0, "radius": 0.11, "joint": "j15_Chest"},
                 "b": {"x": 0.0, "y": 0.25, "z": 0.02, "radius": 0.11, "joint": "j17_Head"}},
            ]},
        ], "parity.strands")
        s = BS.OwnSet(
            full="mymod:strands", number=0x23456789, guid="11223344-5566-7788-99aa-bbccddeeff00",
            names=["lock_0", "lock_1", "lock_2", "side_0", "side_1"],
            parents=[17, 102, 103, 103, 105], bind=[],
            rest=[((0.0, -0.05, 0.0), (0.0, 0.0, 0.0, 1.0))] * 5,
            chains=(), swinging=set(), warnings=[], mod="mymod", key="strands",
            strands=parsed, strand_joints=((102, 104), (105, 106)),
            strand_chains=((102, 103, 104), (105, 106)),
            strand_colliders=((17, 17, (0.0, 0.1, 0.0), (0.0, 0.1, 0.0), 0.08),
                              (15, 17, (0.0, 0.0, 0.0), (0.0, 0.25, 0.02), 0.11)),
            strand_masks=(0, 3),
            routes=[("aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee", "11111111-2222-3333-4444-555555555555"),
                    ("bbbbbbbb-cccc-dddd-eeee-ffffffffffff", "22222222-3333-4444-5555-666666666666")],
        )
        kb = s.file()
        self.assertEqual(len(kb), 787)
        self.assertEqual(hashlib.sha256(kb).hexdigest(), "759625fde52ab0958adadfa2004bd896aff246c96314e5d1a2af8d1d4a3e9c53")
        spec = ST.spec_bytes(parsed)
        self.assertEqual(len(spec), 1661)
        self.assertEqual(ST.spec_hash(parsed), "baae42cfe45d823cd2efee6d4228b5c43f7dfb346fab0f2f3c92133c5d69e94d")

    def test_preliminary_warnings(self):
        parsed = ST.parse_strands([{
            "rootJoint": "a0", "tipJoint": "a1",
            "bendStiffness": [250, 10, 5],
            "radius": 0.5,
            "colliders": [{"type": "sphere", "x": 0, "y": 1, "z": 0, "radius": 9.5, "joint": "j17_Head"}],
        }], "strands")
        warns = ST.warnings(parsed)
        self.assertEqual(len(warns), 3)
        self.assertTrue(any("bendStiffness" in w and "200" in w for w in warns))
        self.assertTrue(any("radius" in w and "0.25" in w for w in warns))
        self.assertTrue(any("colliders[0].radius" in w and "8" in w for w in warns))

    def test_parser_refusals(self):
        cases = [
            ("not a list", "oops", "expected a list of strands"),
            ("missing root", [{"tipJoint": "a1"}], "rootJoint: missing"),
            ("missing tip", [{"rootJoint": "a0"}], "tipJoint: missing"),
            ("same root and tip", [{"rootJoint": "a0", "tipJoint": "a0"}], "is the root too"),
            ("unknown preset", [{"rootJoint": "a0", "tipJoint": "a1", "preset": "velvet"}], "is not a strand preset"),
            ("internal field delay", [{"rootJoint": "a0", "tipJoint": "a1", "delay": 0.1}], "delay: not a field here"),
            ("internal field drag", [{"rootJoint": "a0", "tipJoint": "a1", "drag": 1.0}], "drag: not a field here"),
            ("internal field angular", [{"rootJoint": "a0", "tipJoint": "a1", "angular": 1.0}], "angular: not a field here"),
            ("internal field maxSlope", [{"rootJoint": "a0", "tipJoint": "a1", "maxSlope": 0.8}], "maxSlope: not a field here"),
            ("internal field lift", [{"rootJoint": "a0", "tipJoint": "a1", "lift": 0.0}], "lift: not a field here"),
            ("internal field axisResponse", [{"rootJoint": "a0", "tipJoint": "a1", "axisResponse": [1, 1, 1]}], "axisResponse: not a field here"),
            ("internal field support", [{"rootJoint": "a0", "tipJoint": "a1", "support": 0}], "support: not a field here"),
            ("internal field outward", [{"rootJoint": "a0", "tipJoint": "a1", "outward": [0, 0, 1]}], "outward: not a field here"),
            ("internal field bodyShapesLeftOut", [{"rootJoint": "a0", "tipJoint": "a1", "bodyShapesLeftOut": [0]}], "bodyShapesLeftOut: not a field here"),
            ("curve wrong length", [{"rootJoint": "a0", "tipJoint": "a1", "bendStiffness": [1, 2]}], "list of 3 numbers"),
            ("curve below min", [{"rootJoint": "a0", "tipJoint": "a1", "bendStiffness": -1}], "outside"),
            ("curve above max", [{"rootJoint": "a0", "tipJoint": "a1", "bendStiffness": 1001}], "outside"),
            ("gravityScale below -10", [{"rootJoint": "a0", "tipJoint": "a1", "gravityScale": -11}], "outside"),
            ("radius above 1", [{"rootJoint": "a0", "tipJoint": "a1", "radius": 1.5}], "outside"),
            ("cohesion as list", [{"rootJoint": "a0", "tipJoint": "a1", "cohesion": [0.1, 0.2, 0.3]}], "is not a number"),
            ("cohesion > 1", [{"rootJoint": "a0", "tipJoint": "a1", "cohesion": 1.2}], "outside"),
            ("bool value", [{"rootJoint": "a0", "tipJoint": "a1", "wind": True}], "is not a number"),
            ("bad colliders string", [{"rootJoint": "a0", "tipJoint": "a1", "colliders": "all"}], 'expected "body", "none"'),
            ("bad collider type", [{"rootJoint": "a0", "tipJoint": "a1", "colliders": [{"type": "box"}]}], '"sphere" or "capsule"'),
            ("sphere missing joint", [{"rootJoint": "a0", "tipJoint": "a1", "colliders": [{"type": "sphere", "x": 0, "y": 0, "z": 0, "radius": 0.1}]}], "joint: missing"),
            ("sphere radius 0", [{"rootJoint": "a0", "tipJoint": "a1", "colliders": [{"type": "sphere", "x": 0, "y": 0, "z": 0, "radius": 0, "joint": "j17"}]}], "outside"),
            ("sphere coord > 1000", [{"rootJoint": "a0", "tipJoint": "a1", "colliders": [{"type": "sphere", "x": 1001, "y": 0, "z": 0, "radius": 0.1, "joint": "j17"}]}], "outside"),
            ("capsule mismatched radii", [{"rootJoint": "a0", "tipJoint": "a1", "colliders": [
                {"type": "capsule", "a": {"x": 0, "y": 0, "z": 0, "radius": 0.1, "joint": "j15"}, "b": {"x": 0, "y": 0.2, "z": 0, "radius": 0.2, "joint": "j17"}}
            ]}], "same radius"),
            ("capsule degenerate same joint", [{"rootJoint": "a0", "tipJoint": "a1", "colliders": [
                {"type": "capsule", "a": {"x": 0, "y": 0.1, "z": 0, "radius": 0.1, "joint": "j17"}, "b": {"x": 0, "y": 0.1, "z": 0, "radius": 0.1, "joint": "j17"}}
            ]}], "at one point on the same joint"),
            ("duplicate pair", [{"rootJoint": "a0", "tipJoint": "a1"}, {"rootJoint": "a0", "tipJoint": "a1"}], "already declared"),
            ("too many strands", [{"rootJoint": f"r{i}", "tipJoint": f"t{i}"} for i in range(77)], "at most 76"),
            ("too many colliders", [{"rootJoint": "a0", "tipJoint": "a1", "colliders": [
                {"type": "sphere", "x": 0, "y": i * 0.1, "z": 0, "radius": 0.05, "joint": "j17"} for i in range(33)
            ]}], "at most 32"),
            ("too many own colliders with body", [
                {"rootJoint": "a0", "tipJoint": "a1", "colliders": "body"},
                {"rootJoint": "b0", "tipJoint": "b1", "colliders": [
                    {"type": "sphere", "x": 0, "y": i * 0.1, "z": 0, "radius": 0.05, "joint": "j17"} for i in range(17)
                ]},
            ], r"32.*16"),
        ]
        for label, raw, pattern in cases:
            with self.subTest(label), self.assertRaisesRegex(ST.StrandError, pattern):
                ST.parse_strands(raw, "strands")

        # Boundary passes: 16 own colliders with body, and 32 own colliders without body
        ok16 = ST.parse_strands([
            {"rootJoint": "a0", "tipJoint": "a1", "colliders": "body"},
            {"rootJoint": "b0", "tipJoint": "b1", "colliders": [
                {"type": "sphere", "x": 0, "y": i * 0.1, "z": 0, "radius": 0.05, "joint": "j17"} for i in range(16)
            ]},
        ], "strands")
        self.assertEqual(len(ok16), 2)
        ok32 = ST.parse_strands([
            {"rootJoint": "a0", "tipJoint": "a1", "colliders": [
                {"type": "sphere", "x": 0, "y": i * 0.1, "z": 0, "radius": 0.05, "joint": "j17"} for i in range(32)
            ]},
        ], "strands")
        self.assertEqual(len(ok32), 1)

        # encode_kst1 mirrors outward X into game axes and writes support_kind/support_index at bytes 12..27
        sup_block = ST.encode_kst1(
            ok16, [(102, 103), (104, 105)],
            [(17, 17, (0.0, i * 0.1, 0.0), (0.0, i * 0.1, 0.0), 0.05) for i in range(16)],
            [0, 0xffff], [],
            strand_supports=(
                ST.StrandSupport(ST.SUPPORT_BODY_SHAPE, 5, (0.25, 0.5, -0.75)),
                ST.StrandSupport(ST.SUPPORT_OWN_COLLIDER, 15, (-0.1, 0.0, 1.0)),
            ),
        )
        sk0, si0, rsv0, ox0, oy0, oz0 = struct.unpack_from("<BBH3f", sup_block, 12 + 12 + 12)
        self.assertEqual((sk0, si0, rsv0), (2, 5, 0))
        self.assertAlmostEqual(ox0, -0.25, places=5)
        self.assertAlmostEqual(oy0, 0.5, places=5)
        self.assertAlmostEqual(oz0, -0.75, places=5)


class StrandCookTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.dir = Path(cls.tmp.name)
        cls.types = fakegame.types()
        cls.k_client = fakegame.build(cls.dir / "client_game", "client", cls.types, extra=[(PLAYER, HIERARCHY, TB.player_value())])
        cls.k_server = fakegame.build(cls.dir / "server_game", "server", cls.types, extra=[(PLAYER, HIERARCHY, TB.player_value())])
        cls.player = steps.player_target(cls.k_client, cls.types)
        cls.n = 0

    @classmethod
    def tearDownClass(cls):
        cls.k_client.close()
        cls.k_server.close()
        cls.tmp.cleanup()

    def make_mod(self, name="m"):
        type(self).n += 1
        d = self.dir / f"{name}_{self.n}"
        (d / "assets").mkdir(parents=True)
        (d / "blocks").mkdir(parents=True)
        (d / "models").mkdir(parents=True)
        (d / "kiln.mod.json").write_text(json.dumps({"id": MOD, "name": MOD, "version": "1.0.0"}))
        return d

    def test_2_bones_rest_and_companion_and_lbs_agreement(self):
        mod = self.make_mod("two")
        own = [("s0", "j17_Head", (0.0, -0.04, -0.06)), ("s1", "s0", (0.0, -0.08, -0.02))]
        _strand_gltf(mod / "models/hair.glb", own, ["j17_Head", "s0", "s1"], morphs=True, multi_weight=True)
        (mod / "blocks/hair.json").write_text(json.dumps({
            "boneSets": {"two_hair": {"model": "models/hair.glb", "strands": [
                {"rootJoint": "s0", "tipJoint": "s1", "preset": "hair", "bendStiffness": [20, 12, 6], "cohesion": 0.25}
            ]}},
            "hair": {"long_two": {"look": {"model": "models/hair.glb", "bones": "two_hair", "materials": {"*": fakegame.MATERIAL}}}},
        }))
        cook_path = mod / "assets/cook.json"
        cook_path.write_text(json.dumps({"format": 1, "tool": "modelcook", "mod": MOD, "out": "cooked", "steps": []}))

        rep = recipe.run(cook_path, self.k_client, self.types, update_manifest=True)
        self.assertTrue(rep["ok"], rep)

        source_guid = derive(MOD, "model", "models/hair")
        comp_guid = ST.companion_guid(MOD, source_guid, "two_hair")
        comp_stem = ST.companion_stem("models_hair", comp_guid)

        # Verify KST1 in .kbones
        kb = _decode_kst1((mod / "assets/cooked/two_hair.kbones").read_bytes())
        self.assertEqual(kb["flags"], 0)
        self.assertEqual(kb["bone_flags"], [0, 0])
        self.assertEqual(len(kb["strands"]), 1)
        self.assertEqual((kb["strands"][0]["root"], kb["strands"][0]["tip"]), (102, 103))
        self.assertEqual(kb["strands"][0]["body_shapes"], 0xFFFF)  # body shapes default
        self.assertEqual((kb["strands"][0]["support_kind"], kb["strands"][0]["support_index"]), (0, 0))
        self.assertEqual(kb["strands"][0]["outward"], (0.0, 0.0, -1.0))  # hair preset outward
        self.assertAlmostEqual(kb["strands"][0]["settings"][0], 20.0, places=5)
        self.assertAlmostEqual(kb["strands"][0]["settings"][21], 0.25, places=5)
        self.assertEqual(kb["routes"], [(source_guid, comp_guid)])

        # Cook report includes support ("none") and bodyShapesLeftOut per strand
        bs_rep = next(st for st in rep["steps"] if st.get("op") == "boneSet" and st.get("name") == f"{MOD}:two_hair")
        self.assertEqual(bs_rep["strands"], [{"rootJoint": "s0", "tipJoint": "s1", "support": "none", "bodyShapesLeftOut": []}])

        # With a preset that leaves out body shapes [3, 11], omitted colliders writes 0xFFFF & ~bits into .kbones and cook report
        from unittest import mock
        patched = {**ST.PRESETS, "hair": {**ST.PRESETS["hair"], "bodyShapesLeftOut": [11, 3]}}
        with mock.patch.dict(ST.PRESETS, patched, clear=True):
            rep_lo = recipe.run(cook_path, self.k_client, self.types, update_manifest=True)
            self.assertTrue(rep_lo["ok"], rep_lo)
            kb_lo = _decode_kst1((mod / "assets/cooked/two_hair.kbones").read_bytes())
            self.assertEqual(kb_lo["strands"][0]["body_shapes"], 0xFFFF ^ (1 << 3) ^ (1 << 11))
            bs_lo = next(st for st in rep_lo["steps"] if st.get("op") == "boneSet" and st.get("name") == f"{MOD}:two_hair")
            self.assertEqual(bs_lo["strands"], [{"rootJoint": "s0", "tipJoint": "s1", "support": "none", "bodyShapesLeftOut": [3, 11]}])

        # Verify REST and COMPANION sidecars
        rest_side = json.loads((mod / "assets/cooked/models_hair.model.json").read_text())
        comp_side = json.loads((mod / f"assets/cooked/{comp_stem}.model.json").read_text())
        self.assertEqual(rest_side["skeleton"], PLAYER)
        self.assertTrue(all(j < 102 for j in rest_side["joints"]))
        self.assertTrue(rest_side["boneSet"]["hasStrands"])
        self.assertEqual(rest_side["boneSet"]["companion"], comp_guid)
        self.assertNotIn("strandCompanion", rest_side)
        self.assertEqual(comp_side["skeleton"], derive(MOD, "bone-set", "two_hair"))
        self.assertIn(102, comp_side["joints"])
        self.assertIn(103, comp_side["joints"])
        self.assertTrue(comp_side["strandCompanion"])
        self.assertEqual(comp_side["boneSet"]["source"], source_guid)
        self.assertEqual(rest_side["morphs"], ["Jaw01"])
        self.assertEqual(comp_side["morphs"], ["Jaw01"])

        # Decode .skeleton and verify exact LBS vertex agreement at rest AND under a rigid head rotation/translation!
        skel_val = Decoder(self.types, max_array=1 << 26).decode(
            self.types.get(HIERARCHY)["hash"], (mod / "assets/cooked/two_hair.skeleton").read_bytes()
        )
        player_val = TB.player_value()
        rest_bin = (mod / "assets/cooked/models_hair.bin").read_bytes()
        rest_blob = (mod / "assets/cooked/models_hair.blob").read_bytes()
        comp_bin = (mod / f"assets/cooked/{comp_stem}.bin").read_bytes()
        comp_blob = (mod / f"assets/cooked/{comp_stem}.blob").read_bytes()

        for label, delta in (
            ("rest", None),
            ("rigid_head_turn", SK._trs((0.15, -0.05, 0.2), TB.quat((0.3, 1.0, -0.2), 42.0), (1.0, 1.0, 1.0))),
        ):
            rm_rest, verts_rest = _lbs_vertices(self.types, rest_bin, rest_blob, player_val, delta)
            rm_comp, verts_comp = _lbs_vertices(self.types, comp_bin, comp_blob, skel_val, delta)
            self.assertIsNone(rm_rest["chain"], "REST model must have no chain records")
            self.assertIsNone(rm_comp["chain"], "COMPANION model must have no chain records")
            self.assertEqual(len(verts_rest), len(verts_comp))
            worst = max(math.dist(a, b) for a, b in zip(verts_rest, verts_comp))
            self.assertLess(worst, 1e-4, f"{label}: rest vs companion LBS vertices differed by {worst}")

    def test_153_bones_single_strand(self):
        mod = self.make_mod("max153")
        own = [("s0", "j17_Head", (0.0, -0.01, 0.0))] + [(f"s{i}", f"s{i - 1}", (0.0, -0.01, 0.0)) for i in range(1, 153)]
        weigh = [f"s{i}" for i in range(153)]
        _strand_gltf(mod / "models/long.glb", own, weigh)
        cook_path = mod / "assets/cook.json"
        cook_path.write_text(json.dumps({
            "format": 1, "tool": "modelcook", "mod": MOD, "out": "cooked",
            "steps": [
                {"op": "boneSet", "name": "long153", "model": "models/long.glb", "strands": [{"rootJoint": "s0", "tipJoint": "s152", "preset": "braid"}]},
                {"op": "worn", "model": "models/long.glb", "bones": "long153", "materials": {"*": fakegame.MATERIAL}},
            ],
        }))
        rep = recipe.run(cook_path, self.k_client, self.types, update_manifest=True)
        self.assertTrue(rep["ok"], rep)
        kb = _decode_kst1((mod / "assets/cooked/long153.kbones").read_bytes())
        self.assertEqual(kb["own"], 153)
        self.assertEqual((kb["strands"][0]["root"], kb["strands"][0]["tip"]), (102, 254))
        self.assertEqual(kb["strands"][0]["outward"], (0.0, 0.0, 0.0))  # braid preset has no outward override
        comp_guid = kb["routes"][0][1]
        comp_stem = ST.companion_stem("models_long", comp_guid)
        comp_side = json.loads((mod / f"assets/cooked/{comp_stem}.model.json").read_text())
        self.assertIn(254, comp_side["joints"])
        self.assertEqual(len(comp_side["joints"]), 153)

    def test_dependent_strands_valid_and_out_of_order_refusal(self):
        mod = self.make_mod("dep")
        own = [
            ("c0", "j17_Head", (0.0, -0.04, 0.0)),
            ("c1", "c0", (0.0, -0.05, 0.0)),
            ("c2", "c1", (0.0, -0.05, 0.0)),
            ("d0", "c1", (0.04, -0.02, 0.0)),
            ("d1", "d0", (0.04, -0.04, 0.0)),
            ("br", "c2", (-0.03, -0.02, 0.0)),  # static own bone on carrier strand
            ("i0", "br", (-0.03, -0.03, 0.0)),
            ("i1", "i0", (-0.03, -0.04, 0.0)),
        ]
        path = _strand_gltf(mod / "models/dep.glb", own, ["c0", "c1", "c2", "d0", "d1", "i0", "i1"])

        # Valid order: carrier first, then direct and indirect dependants
        s = BS.read(path, self.player, MOD, "dep_ok", where="blocks/x.json: boneSets.dep_ok", strands=[
            {"rootJoint": "c0", "tipJoint": "c2", "preset": "hair"},
            {"rootJoint": "d0", "tipJoint": "d1", "preset": "ribbon"},
            {"rootJoint": "i0", "tipJoint": "i1", "preset": "ribbon"},
        ])
        self.assertEqual(len(s.strands), 3)
        kb = _decode_kst1(s.file())
        self.assertEqual([(st["root"], st["tip"]) for st in kb["strands"]], [(102, 104), (105, 106), (108, 109)])

        # Invalid order: direct dependant before carrier names BOTH strands
        with self.assertRaisesRegex(BS.BoneSetError, r"'d0' to 'd1'.*hangs on bone 'c1' of strand 1 \('c0' to 'c2'\)"):
            BS.read(path, self.player, MOD, "dep_bad", where="blocks/x.json: boneSets.dep_bad", strands=[
                {"rootJoint": "d0", "tipJoint": "d1"},
                {"rootJoint": "c0", "tipJoint": "c2"},
            ])

        # Invalid order: indirect dependant (via static bone 'br') before carrier names BOTH strands
        with self.assertRaisesRegex(BS.BoneSetError, r"'i0' to 'i1'.*hangs on bone 'c2' of strand 1 \('c0' to 'c2'\)"):
            BS.read(path, self.player, MOD, "dep_bad2", where="blocks/x.json: boneSets.dep_bad2", strands=[
                {"rootJoint": "i0", "tipJoint": "i1"},
                {"rootJoint": "c0", "tipJoint": "c2"},
            ])

    def test_four_variants_and_body_part_in_own_place(self):
        mod = self.make_mod("variants")
        own = [("h0", "j17_Head", (0.0, -0.05, 0.0)), ("h1", "h0", (0.0, -0.06, 0.0)), ("h2", "h1", (0.0, -0.06, 0.0))]
        for fname in ("hair_m.glb", "hair_f.glb", "hair_hat.glb", "hair_hood.glb"):
            _strand_gltf(mod / "models" / fname, own, ["j17_Head", "h0", "h1", "h2"])
        tail_own = [("t0", "j1_Pelvis", (0.0, 0.0, -0.06)), ("t1", "t0", (0.0, -0.04, -0.08))]
        _strand_gltf(mod / "models/fox_tail.glb", tail_own, ["j1_Pelvis", "t0", "t1"])

        (mod / "blocks/looks.json").write_text(json.dumps({
            "boneSets": {
                "long_hair": {"model": "models/hair_m.glb", "strands": [{"rootJoint": "h0", "tipJoint": "h2", "preset": "hair"}]},
                "fox_tail": {"model": "models/fox_tail.glb", "strands": [{"rootJoint": "t0", "tipJoint": "t1", "preset": "tail"}]},
            },
            "hair": {"flowing": {"look": {
                "model": "models/hair_m.glb",
                "female": "models/hair_f.glb",
                "variants": {"hat": "models/hair_hat.glb", "hood": "models/hair_hood.glb"},
                "bones": "long_hair",
                "materials": {"*": fakegame.MATERIAL},
            }}},
            "bodyParts": {"bushy_tail": {"place": "tail", "look": {
                "model": "models/fox_tail.glb",
                "bones": "fox_tail",
                "materials": {"*": fakegame.MATERIAL},
            }}},
        }))
        cook_path = mod / "assets/cook.json"
        cook_path.write_text(json.dumps({"format": 1, "tool": "modelcook", "mod": MOD, "out": "cooked", "steps": []}))

        rep = recipe.run(cook_path, self.k_client, self.types, update_manifest=True)
        self.assertTrue(rep["ok"], rep)

        kb_hair = _decode_kst1((mod / "assets/cooked/long_hair.kbones").read_bytes())
        expected_sources = {derive(MOD, "model", f"models/{n}") for n in ("hair_m", "hair_f", "hair_hat", "hair_hood")}
        self.assertEqual(len(kb_hair["routes"]), 4)
        self.assertEqual({s for s, _ in kb_hair["routes"]}, expected_sources)
        # Routes sorted by source GUID bytes ascending
        self.assertEqual([guid_bytes(s) for s, _ in kb_hair["routes"]], sorted(guid_bytes(s) for s, _ in kb_hair["routes"]))

        kb_tail = _decode_kst1((mod / "assets/cooked/fox_tail.kbones").read_bytes())
        self.assertEqual(len(kb_tail["routes"]), 1)
        self.assertEqual(kb_tail["routes"][0][0], derive(MOD, "model", "models/fox_tail"))

        # Server cook writes identical assets.json and .kbones
        manifest_client = (mod / "assets/assets.json").read_text()
        kb_hair_client = (mod / "assets/cooked/long_hair.kbones").read_bytes()
        rep_srv = recipe.run(cook_path, self.k_server, self.types, update_manifest=False)
        self.assertTrue(rep_srv["ok"], rep_srv)
        self.assertEqual(rep_srv["manifest"]["missing"], [])
        self.assertEqual(rep_srv["manifest"]["mismatched"], [])
        self.assertEqual((mod / "assets/cooked/long_hair.kbones").read_bytes(), kb_hair_client)
        self.assertEqual((mod / "assets/assets.json").read_text(), manifest_client)

    def test_override_game_model_by_guid(self):
        mod = self.make_mod("override")
        own = [("b0", "j17_Head", (0.0, -0.05, 0.0)), ("b1", "b0", (0.0, -0.05, 0.0))]
        _strand_gltf(mod / "models/over.glb", own, ["j17_Head", "b0", "b1"])
        cook_path = mod / "assets/cook.json"
        cook_path.write_text(json.dumps({
            "format": 1, "tool": "modelcook", "mod": MOD, "out": "cooked",
            "inputs": {"van": {"guid": fakegame.MODEL, "type": "keen::RenderModel"}},
            "steps": [
                {"op": "boneSet", "name": "over_set", "model": "models/over.glb", "strands": [{"rootJoint": "b0", "tipJoint": "b1", "preset": "beard"}]},
                {"op": "model", "gltf": "models/over.glb", "base": "van", "guid": "@van", "mode": "override",
                 "bones": "over_set", "material": fakegame.MATERIAL, "stem": "van_beard"},
            ],
        }))
        rep = recipe.run(cook_path, self.k_client, self.types, update_manifest=True)
        self.assertTrue(rep["ok"], rep)

        comp_guid = ST.companion_guid(MOD, fakegame.MODEL, "over_set")
        kb = _decode_kst1((mod / "assets/cooked/over_set.kbones").read_bytes())
        self.assertEqual(kb["routes"], [(fakegame.MODEL, comp_guid)])

        man = json.loads((mod / "assets/assets.json").read_text())["entries"]
        res_by_guid = {e["guid"]: e for e in man if e["kind"] == "resource"}
        self.assertEqual(res_by_guid[fakegame.MODEL]["mode"], "override")
        self.assertEqual(res_by_guid[comp_guid]["mode"], "new")

    def test_cache_hits_and_invalidates_on_strand_change(self):
        mod = self.make_mod("cache")
        own = [("s0", "j17_Head", (0.0, -0.05, 0.0)), ("s1", "s0", (0.0, -0.05, 0.0))]
        _strand_gltf(mod / "models/h.glb", own, ["j17_Head", "s0", "s1"])
        cook_path = mod / "assets/cook.json"

        def write_recipe(stiff):
            cook_path.write_text(json.dumps({
                "format": 1, "tool": "modelcook", "mod": MOD, "out": "cooked",
                "steps": [
                    {"op": "boneSet", "name": "cset", "model": "models/h.glb", "strands": [{"rootJoint": "s0", "tipJoint": "s1", "bendStiffness": stiff}]},
                    {"op": "worn", "model": "models/h.glb", "bones": "cset", "materials": {"*": fakegame.MATERIAL}},
                ],
            }))

        cache_dir = mod / "_cache"
        mc = CA.ModelCache(cache_dir)
        write_recipe(15)
        self.assertTrue(recipe.run(cook_path, self.k_client, self.types, update_manifest=True, cache=mc)["ok"])
        self.assertEqual((mc.last_hits, mc.last_total), (0, 2))
        self.assertTrue(recipe.run(cook_path, self.k_client, self.types, update_manifest=True, cache=mc)["ok"])
        self.assertEqual((mc.last_hits, mc.last_total), (2, 2))

        # Changing strand stiffness changes .kbones hash -> invalidates both REST and COMPANION sidecars!
        write_recipe(25)
        self.assertTrue(recipe.run(cook_path, self.k_client, self.types, update_manifest=True, cache=mc)["ok"])
        self.assertEqual((mc.last_hits, mc.last_total), (0, 2))

    def test_cook_refusals(self):
        mod = self.make_mod("refuse")
        own = [
            ("a0", "j17_Head", (0.0, -0.05, 0.0)), ("a1", "a0", (0.0, -0.05, 0.0)), ("a2", "a1", (0.0, -0.05, 0.0)),
            ("b0", "j17_Head", (0.05, -0.05, 0.0)), ("b1", "b0", (0.05, -0.05, 0.0)),
        ]
        path = _strand_gltf(mod / "models/ok.glb", own, ["j17_Head", "a0", "a1", "a2", "b0", "b1"])

        # swing + strands together
        with self.assertRaisesRegex(BS.BoneSetError, "swing and strands cannot both be set"):
            BS.read(path, self.player, MOD, "both", swing=[TB.CHAIN], strands=[{"rootJoint": "a0", "tipJoint": "a2"}], where="s")
        # player bone as root
        with self.assertRaisesRegex(BS.BoneSetError, "bone of the player's"):
            BS.read(path, self.player, MOD, "p", strands=[{"rootJoint": "j17_Head", "tipJoint": "a1"}], where="s")
        # unknown own bone
        with self.assertRaisesRegex(BS.BoneSetError, "is no bone of your own"):
            BS.read(path, self.player, MOD, "u", strands=[{"rootJoint": "a0", "tipJoint": "nope"}], where="s")
        # tip not below root (sibling branch)
        with self.assertRaisesRegex(BS.BoneSetError, "does not hang below"):
            BS.read(path, self.player, MOD, "sib", strands=[{"rootJoint": "a0", "tipJoint": "b1"}], where="s")
        # shared bone across two strands
        with self.assertRaisesRegex(BS.BoneSetError, "cannot share a bone"):
            BS.read(path, self.player, MOD, "sh", strands=[
                {"rootJoint": "a0", "tipJoint": "a2"},
                {"rootJoint": "a1", "tipJoint": "a2"},
            ], where="s")
        # unknown collider joint
        with self.assertRaisesRegex(BS.BoneSetError, "is no bone of the set"):
            BS.read(path, self.player, MOD, "col", strands=[
                {"rootJoint": "a0", "tipJoint": "a2", "colliders": [{"type": "sphere", "x": 0, "y": 0, "z": 0, "radius": 0.1, "joint": "no_such_joint"}]}
            ], where="s")
        # zero-length link
        zero_path = _strand_gltf(mod / "models/zero.glb", [("z0", "j17_Head", (0.0, -0.05, 0.0)), ("z1", "z0", (0.0, 0.0, 0.0))], ["z0", "z1"])
        with self.assertRaisesRegex(BS.BoneSetError, "sit at the same place"):
            BS.read(zero_path, self.player, MOD, "zero", strands=[{"rootJoint": "z0", "tipJoint": "z1"}], where="s")

        # missing weight on a strand bone
        _strand_gltf(mod / "models/unweighted.glb", own, ["j17_Head", "a0", "a1"])  # a2 has no weight!
        cook_path = mod / "assets/cook.json"
        cook_path.write_text(json.dumps({
            "format": 1, "tool": "modelcook", "mod": MOD, "out": "cooked",
            "steps": [
                {"op": "boneSet", "name": "s1", "model": "models/ok.glb", "strands": [{"rootJoint": "a0", "tipJoint": "a2"}]},
                {"op": "worn", "model": "models/unweighted.glb", "bones": "s1", "materials": {"*": fakegame.MATERIAL}},
            ],
        }))
        with self.assertRaisesRegex(steps.StepError, r"strand a0\.\.a2.*has bone\(s\) with no weight \(a2\)"):
            recipe.run(cook_path, self.k_client, self.types)

        # attach on a strand bone set refused
        cook_path.write_text(json.dumps({
            "format": 1, "tool": "modelcook", "mod": MOD, "out": "cooked",
            "steps": [
                {"op": "boneSet", "name": "s2", "model": "models/ok.glb", "strands": [{"rootJoint": "a0", "tipJoint": "a2"}]},
                {"op": "worn", "model": "models/ok.glb", "bones": "s2", "attach": "Head", "materials": {"*": fakegame.MATERIAL}},
            ],
        }))
        with self.assertRaisesRegex(steps.StepError, "skinned to the set's bones rather than attached rigidly"):
            recipe.run(cook_path, self.k_client, self.types)

        # recipe trying to set internal support, outward or bodyShapesLeftOut is refused as an unknown field
        for bad_key, bad_val in (("support", 0), ("outward", [0, 0, -1]), ("bodyShapesLeftOut", [0])):
            cook_path.write_text(json.dumps({
                "format": 1, "tool": "modelcook", "mod": MOD, "out": "cooked",
                "steps": [
                    {"op": "boneSet", "name": "s3", "model": "models/ok.glb", "strands": [{"rootJoint": "a0", "tipJoint": "a2", bad_key: bad_val}]},
                ],
            }))
            with self.subTest(bad_key), self.assertRaisesRegex(recipe.RecipeError, f"{bad_key}: not a field here"):
                recipe.load(cook_path)

        # recipe.load refuses swing + strands and bad strands directly (for python_readers_agree)
        cook_path.write_text(json.dumps({
            "format": 1, "tool": "modelcook", "mod": MOD, "out": "cooked",
            "steps": [{"op": "boneSet", "name": "bad", "model": "models/ok.glb", "swing": [TB.CHAIN], "strands": [{"rootJoint": "a0", "tipJoint": "a2"}]}],
        }))
        with self.assertRaisesRegex(recipe.RecipeError, "swing and strands cannot both be set"):
            recipe.load(cook_path)

    @unittest.skipUnless(CM.EXE, "set KILN_TEST_MODELS to kiln")
    def test_compiled_and_python_agree_byte_for_byte(self):
        own = [("s0", "j17_Head", (0.0, -0.04, -0.06)), ("s1", "s0", (0.0, -0.08, -0.02)), ("s2", "s1", (0.0, -0.07, 0.01))]
        out_by_mode = {}
        for label, ctx in (("py", CM.python_only), ("rust", CM.compiled_only)):
            mod = self.make_mod(f"cmp_{label}")
            _strand_gltf(mod / "models/hair.glb", own, ["j17_Head", "s0", "s1", "s2"], morphs=True, multi_weight=True)
            cook_path = mod / "assets/cook.json"
            cook_path.write_text(json.dumps({
                "format": 1, "tool": "modelcook", "mod": MOD, "out": "cooked",
                "steps": [
                    {"op": "boneSet", "name": "cmp_set", "model": "models/hair.glb", "strands": [
                        {"rootJoint": "s0", "tipJoint": "s2", "preset": "hair", "bendStiffness": [18, 12, 6]}
                    ]},
                    {"op": "worn", "model": "models/hair.glb", "bones": "cmp_set", "materials": {"*": fakegame.MATERIAL}},
                ],
            }))
            with ctx():
                rep = recipe.run(cook_path, self.k_client, self.types, update_manifest=True, cache=False)
            self.assertTrue(rep["ok"], rep)
            cooked = mod / "assets/cooked"
            out_by_mode[label] = {
                p.name: p.read_bytes()
                for p in sorted(cooked.iterdir())
                if p.suffix in (".bin", ".blob", ".kbones", ".skeleton") or p.name.endswith(".model.json")
            }
        self.assertEqual(set(out_by_mode["py"]), set(out_by_mode["rust"]))
        for name in out_by_mode["py"]:
            self.assertEqual(out_by_mode["py"][name], out_by_mode["rust"][name], f"mismatch in {name}")


if __name__ == "__main__":
    unittest.main()
