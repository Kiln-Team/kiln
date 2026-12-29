# SPDX-License-Identifier: MIT
"""Kiln's own hair/strand solver support in modelcook (cook/strands.py, cook/boneset.py, cook/recipe.py).

Covers: all 16 final presets from strand_presets.json, PRESETS.md numeric expansion (bendStiffness index variation,
length-based delay with both clamps, float32 rounding last), every support rule just inside and just outside its
limits on both sides (before X mirror), body mask leaveOut / "body" / "none" / custom colliders, spec_bytes/spec_hash,
2-bone and 153-bone sets, dependent strands (carrier-first valid + out-of-order & colliderOrder refusals), four look
variants, override of a game model by GUID, body part in an own place, all three RECIPES.md examples cooked end-to-end,
rest-vs-companion vertex agreement under LBS, shape keys, indices > 101, zero chain records, server vs client parity,
model cache invalidation, compiled vs Python byte parity (when KILN_TEST_MODELS is set), and every refusal sentence.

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
from unittest import mock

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


def _f32(v):
    return struct.unpack("<f", struct.pack("<f", float(v)))[0]


def _decode_kst1(kbones):
    """Minimal independent decoder for KBN1 + KST1 (A2 bind + 1..2 bodies) to cross-check encoded .kbones bytes in tests."""
    magic, ver, game_j, own, flags, skel, cloth, number = struct.unpack_from("<4sHHHH16s16sI", kbones, 0)
    assert magic == b"KBN1" and ver == 1 and game_j == 102
    table_end = 48 + 48 * own
    names_end = table_end
    parents, bone_flags, names, kbn_rest = [], [], [], []
    for i in range(own):
        p, bf, rx, ry, rz, rw, px, py, pz, sx, sy, sz, noff = struct.unpack_from("<HH4f3f3fI", kbones, 48 + 48 * i)
        nul = kbones.index(b"\0", noff)
        names.append(kbones[noff:nul].decode("utf-8"))
        parents.append(p)
        bone_flags.append(bf)
        kbn_rest.append(((px, py, pz), (rx, ry, rz, rw)))
        names_end = max(names_end, nul + 1)
    assert names_end < len(kbones), "expected KST1 block after names"
    tag, ext_ver, solver_ver, payload_len = struct.unpack_from("<4sHHI", kbones, names_end)
    assert tag == b"KST1" and ext_ver == 1 and solver_ver == 1
    assert names_end + 12 + payload_len == len(kbones)
    pos = names_end + 12
    bc, rc, sflags, rsv = struct.unpack_from("<HHII", kbones, pos)
    assert bc in (1, 2) and sflags == 0 and rsv == 0
    pos += 12

    def read_pose():
        nonlocal pos
        out = []
        for _ in range(own):
            rx, ry, rz, rw, px, py, pz = struct.unpack_from("<4f3f", kbones, pos)
            pos += 28
            out.append(((px, py, pz), (rx, ry, rz, rw)))
        return out

    bind_pose = read_pose()
    bodies = []
    for bi in range(bc):
        sc, cc, brsv = struct.unpack_from("<HHI", kbones, pos)
        assert brsv == 0
        pos += 8
        rest_pose = kbn_rest if bi == 0 else read_pose()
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
        bodies.append({"rest": rest_pose, "strands": strands, "colliders": colliders})
    routes = []
    for _ in range(rc):
        src = guid_text(kbones[pos:pos + 16])
        comp = guid_text(kbones[pos + 16:pos + 32])
        pos += 32
        routes.append((src, comp))
    assert pos == len(kbones)
    return {
        "flags": flags, "bone_flags": bone_flags, "skeleton": guid_text(skel), "number": number,
        "own": own, "parents": parents, "names": names, "bind": bind_pose, "bodies": bodies,
        "strands": bodies[0]["strands"], "colliders": bodies[0]["colliders"], "routes": routes,
    }


def _build_armature_nodes(own=(), *, world_pos_own=None, extra_rot=None, player_shift=None, own_scale=None):
    """Build glTF nodes for the 102 player bones plus own bones.
    extra_rot: {own_name: (qx, qy, qz, qw)} applied on top of that own bone's local rotation.
    player_shift: {joint_idx: (dx, dy, dz)} in glTF local translation (for moved-player-bone refusal tests).
    own_scale: {own_name: (sx, sy, sz)} applied to that own bone node (for scale refusal tests).
    """
    bones = [(B.name(j), None if j == 0 else B.name(TB.PARENTS[j]), TB.mirrored(TB.PLACES[j], TB.TURNS[j])) for j in range(102)]
    nodes = [{"name": "Armature", "children": []}]
    at = {}
    for j, (name, _, trs) in enumerate(bones):
        at[name] = len(nodes)
        nd = {"name": name, "children": [], **{k: list(v) for k, v in trs.items()}}
        if player_shift and j in player_shift:
            t = list(nd.get("translation", [0.0, 0.0, 0.0]))
            dx, dy, dz = player_shift[j]
            nd["translation"] = [t[0] + dx, t[1] + dy, t[2] + dz]
        nodes.append(nd)
    for name, parent, _ in bones:
        nodes[0 if parent is None else at[parent]]["children"].append(at[name])

    def _qmul(a, b):
        ax, ay, az, aw = a
        bx, by, bz, bw = b
        return [
            aw * bx + ax * bw + ay * bz - az * by,
            aw * by - ax * bz + ay * bw + az * bx,
            aw * bz + ax * by - ay * bx + az * bw,
            aw * bw - ax * bx - ay * by - az * bz,
        ]

    if world_pos_own:
        w_so_far = G.world_matrices(nodes)
        for name, parent, (wx, wy, wz) in world_pos_own:
            p_world = w_so_far[at[parent]]
            target_world = [[1.0, 0.0, 0.0, float(wx)], [0.0, 1.0, 0.0, float(wy)], [0.0, 0.0, 1.0, float(wz)], [0.0, 0.0, 0.0, 1.0]]
            local_m = CH.mul(CH.inv_rigid(p_world), target_world)
            loc_t = [local_m[0][3], local_m[1][3], local_m[2][3]]
            loc_q = list(BS.mat_to_quat([row[:3] for row in local_m[:3]]))
            idx_n = len(nodes)
            at[name] = idx_n
            nodes.append({"name": name, "children": [], "translation": loc_t, "rotation": loc_q})
            nodes[at[parent]]["children"].append(idx_n)
            w_so_far.append(target_world)
            bones.append((name, parent, {"translation": loc_t, "rotation": loc_q}))
        # Apply pose-mode rotations and scales AFTER bind local transforms so child links swing rigidly with their parents.
        for name, _, _ in world_pos_own:
            nd = nodes[at[name]]
            if extra_rot and name in extra_rot:
                nd["rotation"] = _qmul(nd["rotation"], extra_rot[name])
            if own_scale and name in own_scale:
                nd["scale"] = list(own_scale[name])
    else:
        for name, parent, t in own:
            trs = dict(t) if isinstance(t, dict) else {"translation": list(t)}
            if extra_rot and name in extra_rot:
                base_q = trs.get("rotation", [0.0, 0.0, 0.0, 1.0])
                trs["rotation"] = _qmul(base_q, extra_rot[name])
            if own_scale and name in own_scale:
                trs["scale"] = list(own_scale[name])
            idx_n = len(nodes)
            at[name] = idx_n
            nodes.append({"name": name, "children": [], **{k: list(v) for k, v in trs.items()}})
            nodes[at[parent]]["children"].append(idx_n)
            bones.append((name, parent, trs))
    return bones, nodes, at


def _rest_pose_gltf(path, own=(), *, world_pos_own=None, extra_rot=None, player_shift=None, own_scale=None, stale_bind_skin=False):
    """Write a resting-pose glTF.
    Default (`stale_bind_skin=False`): clean armature-only export (Apply Pose as Rest Pose, no mesh/skin).
    `stale_bind_skin=True`: simulates Blender 5.3 exporting a posed armature with old bind-pose inverseBindMatrices
    that disagree with the posed node transforms (A2-rest.md 'Blender's trap')."""
    bones, nodes, at = _build_armature_nodes(own, world_pos_own=world_pos_own, extra_rot=extra_rot, player_shift=player_shift, own_scale=own_scale)
    if not stale_bind_skin:
        doc = {"asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": [0]}], "nodes": nodes}
        Path(path).parent.mkdir(parents=True, exist_ok=True)
        Path(path).write_text(json.dumps(doc))
        return Path(path)
    # Compute stale inverse bind matrices from the UN-POSED bind armature so they intentionally disagree with `nodes`!
    _, bind_nodes, bind_at = _build_armature_nodes(own, world_pos_own=world_pos_own)
    bind_world = G.world_matrices(bind_nodes)
    skin = [at[n] for n, _, _ in bones]
    stale_ibm = [CH.inv_rigid(bind_world[bind_at[n]]) for n, _, _ in bones]
    # Add a tiny skinned triangle so the file carries a real glTF skin with disagreeing IBMs (no refusal allowed!).
    s0 = skin.index(at[bones[-1][0]])
    prim = {
        "positions": [(0.0, 1.5, 0.0), (0.01, 1.5, 0.0), (0.0, 1.51, 0.0)],
        "indices": [0, 1, 2],
        "joints": [(s0, 0, 0, 0)] * 3,
        "weights": [(1.0, 0.0, 0.0, 0.0)] * 3,
    }
    nodes[0]["children"].append(len(nodes))
    nodes.append({"name": "posed_mesh", "mesh": 0, "skin": 0})
    Path(path).parent.mkdir(parents=True, exist_ok=True)
    write_gltf(path, [[prim]], nodes, skins=[{"joints": skin, "ibm": stale_ibm}])
    return Path(path)


def _strand_gltf(path, own, weigh, *, morphs=False, multi_weight=False, world_pos_own=None, tangents=False):
    """Write a player+own glTF rigged to `weigh`, optionally with blended multi-bone weights, tangents, and a shape key."""
    bones, nodes, at = _build_armature_nodes(own, world_pos_own=world_pos_own)
    world = G.world_matrices(nodes)
    skin = [at[n] for n, _, _ in bones]
    pos, nrm, tan, idx, joints, weights = [], [], [], [], [], []
    for wi, name in enumerate(weigh):
        w = world[at[name]]
        base = len(pos)
        s0 = skin.index(at[name])
        s1 = skin.index(at[weigh[wi - 1]]) if multi_weight and wi > 0 else 0
        for ci, (dx, dy) in enumerate(((-0.015, -0.015), (0.015, -0.015), (-0.015, 0.015), (0.015, 0.015))):
            pos.append((w[0][3] + dx, w[1][3] + dy, w[2][3]))
            nrm.append((0.0, 0.0, 1.0))
            tan.append((1.0, 0.0, 0.0, 1.0 if ci % 2 == 0 else -1.0))
            if multi_weight and wi > 0:
                joints.append((s0, s1, 0, 0))
                weights.append((0.65, 0.35, 0.0, 0.0))
            else:
                joints.append((s0, 0, 0, 0))
                weights.append((1.0, 0.0, 0.0, 0.0))
        idx += [base, base + 1, base + 2, base + 2, base + 1, base + 3]
    nodes[0]["children"].append(len(nodes))
    nodes.append({"name": "hair_mesh", "mesh": 0, "skin": 0})
    prim = {"positions": pos, "normals": nrm, "indices": idx, "joints": joints, "weights": weights}
    if tangents:
        prim["tangents"] = tan
    if morphs:
        prim["morphs"] = {"Jaw01": [(0.004, 0.01, 0.005) for _ in pos]}
    Path(path).parent.mkdir(parents=True, exist_ok=True)
    write_gltf(path, [[prim]], nodes, skins=[{"joints": skin, "ibm": [CH.inv_rigid(world[n]) for n in skin]}])
    return Path(path)


def _lbs_vertices(types, bin_bytes, blob_bytes, hierarchy_val, delta_head=None, own_local_override=None, morph_weight=0.0):
    """Decode a RenderModel and evaluate linear blend skinning (optionally overriding own bones' local poses from KST1,
    and optionally adding the first blend shape's delta at `morph_weight`)."""
    rm = Decoder(types, max_array=1 << 26).decode(types.get("keen::RenderModel")["hash"], bin_bytes)
    n = hierarchy_val["jointCount"]
    parents = hierarchy_val["jointParentIndices"][:n]
    dp = hierarchy_val["defaultPoseJoints"][:n]
    inv_binds = [SK._matrix43(m) for m in hierarchy_val["skinToJointMatrices"][:n]]
    world = [None] * n
    for j in range(n):
        if own_local_override is not None and j >= 102:
            pos_o, rot_o = own_local_override[j - 102]
            local = SK._trs(pos_o, rot_o, (1.0, 1.0, 1.0))
        else:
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
    normals_out = []
    seen = {}
    for ms in rm["meshes"]:
        if ms["vertexDataByteOffset"] in seen:
            continue
        seen[ms["vertexDataByteOffset"]] = True
        g = kmesh.decode_group(model, ms)
        morph_deltas = None
        if morph_weight and rm.get("blendShapes"):
            first_name = next(iter(g.get("morphs", {})), None)
            if first_name is not None:
                morph_deltas = g["morphs"][first_name]
        for i, q in enumerate(g["positions"]):
            if morph_deltas is not None:
                md = morph_deltas[i]
                q = (q[0] + morph_weight * md[0], q[1] + morph_weight * md[1], q[2] + morph_weight * md[2])
            inf = influences[ms["skinVertexOffset"] + i]
            vx = vy = vz = 0.0
            nx = ny = nz = 0.0
            n0 = g["normals"][i]
            for slot, w8 in inf:
                w = w8 / 255.0
                m = skin_mats[smap[slot]]
                vx += w * (m[0][0] * q[0] + m[0][1] * q[1] + m[0][2] * q[2] + m[0][3])
                vy += w * (m[1][0] * q[0] + m[1][1] * q[1] + m[1][2] * q[2] + m[1][3])
                vz += w * (m[2][0] * q[0] + m[2][1] * q[1] + m[2][2] * q[2] + m[2][3])
                nx += w * (m[0][0] * n0[0] + m[0][1] * n0[1] + m[0][2] * n0[2])
                ny += w * (m[1][0] * n0[0] + m[1][1] * n0[1] + m[1][2] * n0[2])
                nz += w * (m[2][0] * n0[0] + m[2][1] * n0[1] + m[2][2] * n0[2])
            out.append((vx, vy, vz))
            nl = math.hypot(nx, ny, nz) or 1.0
            normals_out.append((nx / nl, ny / nl, nz / nl))
    return rm, out, normals_out


class StrandParserTests(unittest.TestCase):
    def test_all_16_presets_resolve_cleanly_with_leaveOut_and_outward(self):
        self.assertEqual(ST.SETTINGS_FLOATS, 32)
        self.assertEqual(len(ST.PRESETS), 16)
        arm_left_out = {"frontCurl", "beard", "frontLock"}
        zero_outward = {"beard", "tail", "ribbon", "chain"}
        for name in ST.PRESETS:
            parsed = ST.parse_strands([{"rootJoint": "a0", "tipJoint": "a1", "preset": name}], "strands")
            self.assertEqual(len(parsed), 1)
            s = parsed[0]
            self.assertEqual(len(s.settings), 32)
            self.assertTrue(s.delay_from_length)
            self.assertFalse(s.bend_stiffness_explicit)
            self.assertTrue(s.uses_body)
            if name in arm_left_out:
                self.assertEqual(s.body_shapes, 0xFE1F, name)
                self.assertEqual(s.leave_out, (5, 6, 7, 8), name)
            else:
                self.assertEqual(s.body_shapes, 0xFFFF, name)
                self.assertEqual(s.leave_out, (), name)
            self.assertEqual(s.outward, (0.0, 0.0, 0.0) if name in zero_outward else (0.0, 0.0, -1.0), name)
            self.assertEqual(ST.warnings(parsed), [], name)

    def test_fixed_number_delay_and_stiffness_baking_at_three_lengths_and_four_indices(self):
        # PRESETS.md:
        #   bendStiffness factor (only when omitted): 1 + 0.08 * sin(2.4 * i)
        #   delay: clamp(0.61 * L, 0.095, 0.26) * 1.055 * (1 + 0.09 * sin(1.7 * i))
        # Fixed reference values (float32-rounded last) for hair preset [13.3, 9.4, 7.4] at i = 0..3:
        expected_bend = {
            0: (13.3, 9.4, 7.4),
            1: (14.018693, 9.9079485, 7.7998743),
            2: (12.240081, 8.650885, 6.8102703),
            3: (14.144463, 9.996838, 7.8698516),
        }
        # Three lengths: L=0.10 (lower clamp 0.095), L=0.30 (unclamped 0.183), L=0.50 (upper clamp 0.26)
        expected_delay = {
            0.10: (0.1002250, 0.10917006, 0.0979200, 0.09187392),
            0.30: (0.1930650, 0.21029603, 0.18862475, 0.17697817),
            0.50: (0.2743000, 0.29878122, 0.26799145, 0.2514444),
        }
        omitted = ST.parse_strands([{"rootJoint": f"r{i}", "tipJoint": f"t{i}", "preset": "hair"} for i in range(4)], "s")
        explicit = ST.parse_strands(
            [{"rootJoint": f"r{i}", "tipJoint": f"t{i}", "preset": "hair", "bendStiffness": [13.3, 9.4, 7.4]} for i in range(4)],
            "s",
        )
        for L, want_delays in expected_delay.items():
            for i in range(4):
                baked = ST.bake_settings(omitted[i], i, L)
                for k in range(3):
                    self.assertAlmostEqual(_f32(baked[k]), expected_bend[i][k], places=5, msg=f"omitted bend L={L} i={i} k={k}")
                self.assertAlmostEqual(_f32(baked[ST.DELAY_INDEX]), want_delays[i], places=6, msg=f"delay L={L} i={i}")

                # Explicit bendStiffness MUST NOT receive the 1 + 0.08 * sin(2.4 * i) factor, while delay still bakes from L & i
                baked_exp = ST.bake_settings(explicit[i], i, L)
                self.assertEqual((_f32(baked_exp[0]), _f32(baked_exp[1]), _f32(baked_exp[2])), (_f32(13.3), _f32(9.4), _f32(7.4)))
                self.assertAlmostEqual(_f32(baked_exp[ST.DELAY_INDEX]), want_delays[i], places=6)

    def test_support_rules_just_inside_and_just_outside_every_limit_and_both_sides(self):
        def pick(preset, root_gltf, tip_gltf, *, colliders=None):
            entry = {"rootJoint": "a0", "tipJoint": "a1", "preset": preset}
            if colliders is not None:
                entry["colliders"] = colliders
            s = ST.parse_strands([entry], "s")[0]
            return ST.choose_support(s, root_gltf, tip_gltf)

        # 1. hair, sideLock, bob, layeredHair:
        #    9 if P.z < -0.080 and D.y < -0.260; else side (10 if root.x > 0 else 11) if D.z > 0.050 and D.y < -0.170.
        for p in ("hair", "sideLock", "bob", "layeredHair"):
            # Rear 9 just inside
            sup = pick(p, (0.05, 1.65, -0.05), (0.05, 1.389, -0.081))
            self.assertEqual((sup.kind, sup.index, sup.report_value), (2, 9, "body:9 (rear)"), p)
            # Rear 9 just outside P.z == -0.080 (strict <)
            self.assertEqual(pick(p, (0.05, 1.65, -0.05), (0.05, 1.389, -0.080)).kind, 0, p)
            # Rear 9 just outside D.y == -0.260 (strict <) and just outside D.y = -0.259
            self.assertEqual(pick(p, (0.05, 0.0, -0.05), (0.05, -0.260, -0.081)).kind, 0, p)
            self.assertEqual(pick(p, (0.05, 1.65, -0.05), (0.05, 1.391, -0.081)).kind, 0, p)
            # Side 10 (root.x > 0) just inside
            sup_l = pick(p, (0.001, 1.65, 0.0), (0.05, 1.479, 0.051))
            self.assertEqual((sup_l.kind, sup_l.index, sup_l.report_value), (2, 10, "body:10 (side)"), p)
            # Side 11 (root.x < 0) just inside
            sup_r = pick(p, (-0.001, 1.65, 0.0), (-0.05, 1.479, 0.051))
            self.assertEqual((sup_r.kind, sup_r.index, sup_r.report_value), (2, 11, "body:11 (side)"), p)
            # Side 11 on exact midline (root.x == 0.0 -> not positive -> 11)
            sup_0 = pick(p, (0.0, 1.65, 0.0), (0.05, 1.479, 0.051))
            self.assertEqual((sup_0.kind, sup_0.index), (2, 11), p)
            # Side just outside D.z == 0.050 (strict >)
            self.assertEqual(pick(p, (0.05, 1.65, 0.0), (0.05, 1.479, 0.050)).kind, 0, p)
            # Side just outside D.y == -0.170 (strict <) and D.y = -0.169
            self.assertEqual(pick(p, (0.05, 0.0, 0.0), (0.05, -0.170, 0.051)).kind, 0, p)
            self.assertEqual(pick(p, (0.05, 1.65, 0.0), (0.05, 1.481, 0.051)).kind, 0, p)

        # 2. curl: 13 if D.y <= -0.330
        sup_c_exact = pick("curl", (0.0, 0.0, -0.05), (0.0, -0.330, -0.05))  # exact -0.330 inside
        self.assertEqual((sup_c_exact.kind, sup_c_exact.index, sup_c_exact.report_value), (2, 13, "body:13 (curls)"))
        sup_c = pick("curl", (0.0, 1.65, -0.05), (0.0, 1.319, -0.05))  # -0.331 just inside
        self.assertEqual((sup_c.kind, sup_c.index, sup_c.report_value), (2, 13, "body:13 (curls)"))
        self.assertEqual(pick("curl", (0.0, 1.65, -0.05), (0.0, 1.321, -0.05)).kind, 0)  # -0.329 just outside

        # 3. frontCurl, looseCurl: 12 if D.y <= -0.330 and P.z >= 0
        for p in ("frontCurl", "looseCurl"):
            sup_f_exact = pick(p, (0.05, 0.0, 0.0), (0.05, -0.330, 0.0))  # exact D.y=-0.330, P.z=0.0 inside
            self.assertEqual((sup_f_exact.kind, sup_f_exact.index, sup_f_exact.report_value), (2, 12, "body:12 (front)"), p)
            sup_f = pick(p, (0.05, 1.65, 0.0), (0.05, 1.319, 0.0))  # D.y=-0.331, P.z=0.0 just inside
            self.assertEqual((sup_f.kind, sup_f.index, sup_f.report_value), (2, 12, "body:12 (front)"), p)
            self.assertEqual(pick(p, (0.05, 1.65, 0.0), (0.05, 1.321, 0.0)).kind, 0, p)  # D.y=-0.329 just outside
            self.assertEqual(pick(p, (0.05, 1.65, 0.0), (0.05, 1.319, -0.001)).kind, 0, p)  # P.z=-0.001 just outside

        # 4. templeCurl: side (10 if root.x > 0 else 11) if abs(P.x) > 0.160
        self.assertEqual((pick("templeCurl", (0.04, 1.65, 0.0), (0.161, 1.50, 0.0)).kind,
                          pick("templeCurl", (0.04, 1.65, 0.0), (0.161, 1.50, 0.0)).index), (2, 10))
        self.assertEqual((pick("templeCurl", (-0.04, 1.65, 0.0), (-0.161, 1.50, 0.0)).kind,
                          pick("templeCurl", (-0.04, 1.65, 0.0), (-0.161, 1.50, 0.0)).index), (2, 11))
        # Midline root with |P.x| > 0.160 picks 11 (root.x not positive)
        self.assertEqual((pick("templeCurl", (0.0, 1.65, 0.0), (0.161, 1.50, 0.0)).kind,
                          pick("templeCurl", (0.0, 1.65, 0.0), (0.161, 1.50, 0.0)).index), (2, 11))
        # Exact boundary |P.x| == 0.160 outside (strict >)
        self.assertEqual(pick("templeCurl", (0.04, 1.65, 0.0), (0.160, 1.50, 0.0)).kind, 0)
        self.assertEqual(pick("templeCurl", (-0.04, 1.65, 0.0), (-0.160, 1.50, 0.0)).kind, 0)

        # 5. braid: 9 if root.y >= 1.470, P.z < -0.080 and D.y < -0.260 (no side choice)
        sup_b_exact = pick("braid", (0.0, 1.470, -0.04), (0.0, 1.209, -0.081))  # exact root.y=1.470, P.z=-0.081, D.y=-0.261 -> 9
        self.assertEqual((sup_b_exact.kind, sup_b_exact.index, sup_b_exact.report_value), (2, 9, "body:9 (rear)"))
        sup_b_high = pick("braid", (0.05, 1.66, -0.04), (0.05, 1.35, -0.10))
        self.assertEqual((sup_b_high.kind, sup_b_high.index, sup_b_high.report_value), (2, 9, "body:9 (rear)"))
        # Just outside root.y (< 1.470)
        self.assertEqual(pick("braid", (0.0, 1.469, -0.04), (0.0, 1.208, -0.081)).kind, 0)
        # Just outside P.z (== -0.080, strict <)
        self.assertEqual(pick("braid", (0.0, 1.470, -0.04), (0.0, 1.209, -0.080)).kind, 0)
        # Just outside D.y (-0.259 > -0.260)
        self.assertEqual(pick("braid", (0.0, 1.470, -0.04), (0.0, 1.211, -0.081)).kind, 0)
        self.assertEqual(pick("braid", (0.0, 1.500, -0.04), (0.0, 1.241, -0.081)).kind, 0)
        # Forward/side geometry gets NO support (braid has no side choice)
        self.assertEqual(pick("braid", (0.05, 1.65, 0.0), (0.08, 1.40, 0.08)).kind, 0)

        # 6. All other presets: never select a support even with long geometry
        for p in ("crownFront", "crownBack", "beard", "tail", "ribbon", "chain", "frontLock"):
            self.assertEqual(pick(p, (0.05, 1.65, -0.02), (0.20, 1.20, -0.15)).kind, 0, p)

        # 7. Never select a body support when colliders is "none", custom list, or when mask leaves out that shape
        self.assertEqual(pick("hair", (0.05, 1.65, -0.05), (0.05, 1.30, -0.12), colliders="none").kind, 0)
        self.assertEqual(pick("hair", (0.05, 1.65, -0.05), (0.05, 1.30, -0.12), colliders=[
            {"type": "sphere", "x": 0, "y": 1.6, "z": 0, "radius": 0.08, "joint": "j17_Head"}
        ]).kind, 0)
        patched = {**ST.PRESETS, "hair": {**ST.PRESETS["hair"], "leaveOut": [9]}}
        with mock.patch.dict(ST.PRESETS, patched, clear=True):
            # Omitted colliders leaves out 9 -> rear support 9 must NOT be selected
            self.assertEqual(pick("hair", (0.05, 1.65, -0.05), (0.05, 1.30, -0.12)).kind, 0)
            # Explicit "body" restores all bits -> rear support 9 IS selected
            sup_restored = pick("hair", (0.05, 1.65, -0.05), (0.05, 1.30, -0.12), colliders="body")
            self.assertEqual((sup_restored.kind, sup_restored.index), (2, 9))

    def test_body_shapes_mask_colliders_modes_and_16_limit(self):
        # Preset with leaveOut (beard: [5,6,7,8]): omitted -> 0xFE1F; explicit "body" -> 0xFFFF; "none" -> 0; own list -> 0
        s_omit = ST.parse_strands([{"rootJoint": "a0", "tipJoint": "a1", "preset": "beard"}], "s")[0]
        s_body = ST.parse_strands([{"rootJoint": "a0", "tipJoint": "a1", "preset": "beard", "colliders": "body"}], "s")[0]
        s_none = ST.parse_strands([{"rootJoint": "a0", "tipJoint": "a1", "preset": "beard", "colliders": "none"}], "s")[0]
        s_own = ST.parse_strands([{"rootJoint": "a0", "tipJoint": "a1", "preset": "beard", "colliders": [
            {"type": "sphere", "x": 0, "y": 0.1, "z": 0, "radius": 0.05, "joint": "j17"}
        ]}], "s")[0]
        self.assertEqual((s_omit.body_shapes, s_omit.leave_out), (0xFE1F, (5, 6, 7, 8)))
        self.assertEqual((s_body.body_shapes, s_body.leave_out), (0xFFFF, ()))
        self.assertEqual((s_none.body_shapes, s_none.leave_out), (0, ()))
        self.assertEqual((s_own.body_shapes, s_own.leave_out), (0, ()))
        self.assertNotEqual(ST.spec_bytes([s_omit]), ST.spec_bytes([s_body]))

        # 16 own colliders with beard's 0xFE1F passes; 17 refused with 32 & 16
        spheres16 = [{"type": "sphere", "x": 0, "y": i * 0.1, "z": 0, "radius": 0.05, "joint": "j17"} for i in range(16)]
        spheres17 = [{"type": "sphere", "x": 0, "y": i * 0.1, "z": 0, "radius": 0.05, "joint": "j17"} for i in range(17)]
        self.assertEqual(len(ST.parse_strands([{"rootJoint": "a0", "tipJoint": "a1", "preset": "beard"},
                                               {"rootJoint": "b0", "tipJoint": "b1", "colliders": spheres16}], "s")), 2)
        with self.assertRaisesRegex(ST.StrandError, r"32.*16"):
            ST.parse_strands([{"rootJoint": "a0", "tipJoint": "a1", "preset": "beard"},
                              {"rootJoint": "b0", "tipJoint": "b1", "colliders": spheres17}], "s")

    def test_scalar_and_curve_expansion_and_spec_bytes_canonicalization(self):
        a = ST.parse_strands([{"rootJoint": "a0", "tipJoint": "a1", "bendStiffness": 14, "cohesion": -0.0, "colliders": "body"}], "s")
        b = ST.parse_strands([{"rootJoint": "a0", "tipJoint": "a1", "preset": "hair", "bendStiffness": [14.0, 14.0, 14.0], "cohesion": [0.0, 0.0, 0.0]}], "s")
        self.assertEqual(a[0].settings, b[0].settings)
        self.assertEqual(ST.spec_bytes(a), ST.spec_bytes(b))
        self.assertEqual(ST.spec_hash(a), ST.spec_hash(b))

        # Omitted bendStiffness differs from explicit preset numbers because omitted receives 1 + 0.08 * sin(2.4 * i)
        om = ST.parse_strands([{"rootJoint": "a0", "tipJoint": "a1", "preset": "hair"}], "s")
        ex = ST.parse_strands([{"rootJoint": "a0", "tipJoint": "a1", "preset": "hair", "bendStiffness": [13.3, 9.4, 7.4]}], "s")
        self.assertNotEqual(ST.spec_bytes(om), ST.spec_bytes(ex))

        c = ST.parse_strands([{"rootJoint": "a0", "tipJoint": "a1", "colliders": "none"}], "s")
        d = ST.parse_strands([{"rootJoint": "a0", "tipJoint": "a1", "colliders": []}], "s")
        self.assertEqual(ST.spec_bytes(c), ST.spec_bytes(d))
        self.assertNotEqual(ST.spec_bytes(a), ST.spec_bytes(c))

    def test_presets_md_warning_thresholds(self):
        parsed = ST.parse_strands([{
            "rootJoint": "a0", "tipJoint": "a1",
            "bendStiffness": [1.5, 10, 5],
            "damping": [8, 0.5, 4],
            "gravityScale": [1, 3.5, 1],
            "radius": [0.006, 0.006, 0.12],
        }], "strands")
        warns = ST.warnings(parsed)
        self.assertEqual(len(warns), 4)
        self.assertTrue(any("bendStiffness" in w and "2" in w for w in warns))
        self.assertTrue(any("damping" in w and "1" in w for w in warns))
        self.assertTrue(any("gravityScale" in w and "-3" in w for w in warns))
        self.assertTrue(any("radius" in w and "0.1" in w for w in warns))

        # Exact threshold boundaries do NOT warn
        clean = ST.parse_strands([{
            "rootJoint": "a0", "tipJoint": "a1",
            "bendStiffness": 2.0, "damping": 1.0, "gravityScale": [-3.0, 0.0, 3.0], "radius": 0.1,
        }], "strands")
        self.assertEqual(ST.warnings(clean), [])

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
            ("internal field leaveOut", [{"rootJoint": "a0", "tipJoint": "a1", "leaveOut": [5]}], "leaveOut: not a field here"),
            ("curve wrong length", [{"rootJoint": "a0", "tipJoint": "a1", "bendStiffness": [1, 2]}], "list of 3 numbers"),
            ("bendStiffness below min", [{"rootJoint": "a0", "tipJoint": "a1", "bendStiffness": -1}], "outside"),
            ("bendStiffness above 32", [{"rootJoint": "a0", "tipJoint": "a1", "bendStiffness": 32.1}], "outside"),
            ("damping above 30", [{"rootJoint": "a0", "tipJoint": "a1", "damping": 30.1}], "outside"),
            ("lag above 3", [{"rootJoint": "a0", "tipJoint": "a1", "lag": 3.1}], "outside"),
            ("gravityScale below -10", [{"rootJoint": "a0", "tipJoint": "a1", "gravityScale": -11}], "outside"),
            ("radius above 0.5", [{"rootJoint": "a0", "tipJoint": "a1", "radius": 0.51}], "outside"),
            ("cohesion curve wrong len", [{"rootJoint": "a0", "tipJoint": "a1", "cohesion": [0.1, 0.2]}], "list of 3 numbers"),
            ("cohesion > 1", [{"rootJoint": "a0", "tipJoint": "a1", "cohesion": 1.2}], "outside"),
            ("bool value", [{"rootJoint": "a0", "tipJoint": "a1", "wind": True}], "is not a number"),
            ("bad colliders string", [{"rootJoint": "a0", "tipJoint": "a1", "colliders": "all"}], 'expected "body", "none"'),
            ("bad collider type", [{"rootJoint": "a0", "tipJoint": "a1", "colliders": [{"type": "box"}]}], '"sphere" or "capsule"'),
            ("sphere missing joint", [{"rootJoint": "a0", "tipJoint": "a1", "colliders": [{"type": "sphere", "x": 0, "y": 0, "z": 0, "radius": 0.1}]}], "joint: missing"),
            ("sphere radius < 0.01", [{"rootJoint": "a0", "tipJoint": "a1", "colliders": [{"type": "sphere", "x": 0, "y": 0, "z": 0, "radius": 0.005, "joint": "j17"}]}], "outside"),
            ("sphere radius > 0.50", [{"rootJoint": "a0", "tipJoint": "a1", "colliders": [{"type": "sphere", "x": 0, "y": 0, "z": 0, "radius": 0.51, "joint": "j17"}]}], "outside"),
            ("sphere coord > 100", [{"rootJoint": "a0", "tipJoint": "a1", "colliders": [{"type": "sphere", "x": 100.1, "y": 0, "z": 0, "radius": 0.1, "joint": "j17"}]}], "outside"),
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
        own_world = [
            ("s0", "j17_Head", (0.0, 1.66, -0.05)),
            ("s1", "s0", (0.0, 1.36, -0.10)),  # L = sqrt(0.30^2 + 0.05^2), P.z = -0.10 < -0.08, D.y = -0.30 < -0.26 -> rear (9)
        ]
        _strand_gltf(mod / "models/hair.glb", [], ["j17_Head", "s0", "s1"], morphs=True, multi_weight=True, world_pos_own=own_world)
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
        self.assertEqual(kb["strands"][0]["body_shapes"], 0xFFFF)
        self.assertEqual((kb["strands"][0]["support_kind"], kb["strands"][0]["support_index"]), (2, 9))
        self.assertEqual(kb["strands"][0]["outward"], (0.0, 0.0, -1.0))
        self.assertAlmostEqual(kb["strands"][0]["settings"][0], 20.0, places=5)
        self.assertAlmostEqual(kb["strands"][0]["settings"][21], 0.25, places=5)
        want_L = math.hypot(0.30, 0.05)
        self.assertAlmostEqual(kb["strands"][0]["settings"][ST.DELAY_INDEX], _f32(0.61 * want_L * 1.055), places=6)
        self.assertEqual(kb["routes"], [(source_guid, comp_guid)])

        # Cook report names the support and leaveOut per strand
        bs_rep = next(st for st in rep["steps"] if st.get("op") == "boneSet" and st.get("name") == f"{MOD}:two_hair")
        self.assertEqual(bs_rep["strands"], [
            {"rootJoint": "s0", "tipJoint": "s1", "preset": "hair", "support": "body:9 (rear)", "leaveOut": []}
        ])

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

        # Decode .skeleton and verify exact LBS vertex agreement at rest AND under rigid head motion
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
            rm_rest, verts_rest, _ = _lbs_vertices(self.types, rest_bin, rest_blob, player_val, delta)
            rm_comp, verts_comp, _ = _lbs_vertices(self.types, comp_bin, comp_blob, skel_val, delta)
            self.assertIsNone(rm_rest["chain"], "REST model must have no chain records")
            self.assertIsNone(rm_comp["chain"], "COMPANION model must have no chain records")
            self.assertEqual(len(verts_rest), len(verts_comp))
            worst = max(math.dist(a, b) for a, b in zip(verts_rest, verts_comp))
            self.assertLess(worst, 1e-4, f"{label}: rest vs companion LBS vertices differed by {worst}")

    def test_all_16_presets_from_recipe_to_file_and_both_sides_in_gltf(self):
        """Cook every preset in strand_presets.json end-to-end through recipe.run and verify baked numbers,
        leaveOut masks, and pre-mirror left (+X -> side 10) vs right (-X -> side 11) support selection."""
        mod = self.make_mod("all16")
        preset_names = list(ST.PRESETS)
        self.assertEqual(len(preset_names), 16)
        own_world = []
        weigh = ["j17_Head"]
        strands_json = []
        for i, pname in enumerate(preset_names):
            # Place each strand with geometry that triggers its preset's support rule where applicable:
            if pname in ("hair", "bob", "layeredHair", "braid"):
                r_pos, t_pos = (0.04, 1.66, -0.04), (0.04, 1.35, -0.10)  # rear 9
            elif pname == "sideLock":
                r_pos, t_pos = (0.06, 1.66, -0.01), (0.08, 1.44, 0.06)  # glTF +X -> side 10
            elif pname == "templeCurl":
                r_pos, t_pos = (-0.06, 1.66, 0.0), (-0.18, 1.46, 0.0)  # glTF -X -> side 11
            elif pname == "curl":
                r_pos, t_pos = (0.0, 1.66, -0.05), (0.0, 1.30, -0.05)  # curls 13
            elif pname in ("frontCurl", "looseCurl"):
                r_pos, t_pos = (0.06, 1.66, 0.02), (0.06, 1.30, 0.04)  # front 12
            else:
                r_pos, t_pos = (0.02 * (i % 4), 1.66, -0.03), (0.02 * (i % 4), 1.46, -0.05)  # no support
            own_world.append((f"p{i}_0", "j17_Head", r_pos))
            own_world.append((f"p{i}_1", f"p{i}_0", t_pos))
            weigh += [f"p{i}_0", f"p{i}_1"]
            strands_json.append({"rootJoint": f"p{i}_0", "tipJoint": f"p{i}_1", "preset": pname})

        _strand_gltf(mod / "models/all16.glb", [], weigh, world_pos_own=own_world)
        cook_path = mod / "assets/cook.json"
        cook_path.write_text(json.dumps({
            "format": 1, "tool": "modelcook", "mod": MOD, "out": "cooked",
            "steps": [
                {"op": "boneSet", "name": "all16", "model": "models/all16.glb", "strands": strands_json},
                {"op": "worn", "model": "models/all16.glb", "bones": "all16", "materials": {"*": fakegame.MATERIAL}},
            ],
        }))
        rep = recipe.run(cook_path, self.k_client, self.types, update_manifest=True)
        self.assertTrue(rep["ok"], rep)

        kb = _decode_kst1((mod / "assets/cooked/all16.kbones").read_bytes())
        self.assertEqual(len(kb["strands"]), 16)
        bs_rep = next(st for st in rep["steps"] if st.get("op") == "boneSet")
        want_supports = {
            "hair": (2, 9, "body:9 (rear)"),
            "bob": (2, 9, "body:9 (rear)"),
            "layeredHair": (2, 9, "body:9 (rear)"),
            "braid": (2, 9, "body:9 (rear)"),
            "sideLock": (2, 10, "body:10 (side)"),
            "templeCurl": (2, 11, "body:11 (side)"),
            "curl": (2, 13, "body:13 (curls)"),
            "frontCurl": (2, 12, "body:12 (front)"),
            "looseCurl": (2, 12, "body:12 (front)"),
        }
        for i, pname in enumerate(preset_names):
            st = kb["strands"][i]
            r_pos, t_pos = own_world[2 * i][2], own_world[2 * i + 1][2]
            L = math.dist(r_pos, t_pos)
            wk, wi, wlabel = want_supports.get(pname, (0, 0, "none"))
            self.assertEqual((st["support_kind"], st["support_index"]), (wk, wi), pname)
            self.assertEqual(bs_rep["strands"][i]["support"], wlabel, pname)
            want_mask = 0xFE1F if pname in ("frontCurl", "beard", "frontLock") else 0xFFFF
            self.assertEqual(st["body_shapes"], want_mask, pname)
            self.assertEqual(bs_rep["strands"][i]["leaveOut"], [5, 6, 7, 8] if want_mask == 0xFE1F else [], pname)
            # Check baked bendStiffness and delay match exact PRESETS.md formula
            base_bend = ST.PRESETS[pname]["bendStiffness"]
            factor = 1.0 + 0.08 * math.sin(2.4 * i)
            for k in range(3):
                self.assertAlmostEqual(st["settings"][k], _f32(base_bend[k] * factor), places=5, msg=f"{pname}[{k}]")
            want_delay = _f32(min(max(0.61 * L, 0.095), 0.26) * 1.055 * (1.0 + 0.09 * math.sin(1.7 * i)))
            self.assertAlmostEqual(st["settings"][ST.DELAY_INDEX], want_delay, places=6, msg=pname)

    def test_recipes_md_examples_cook_end_to_end(self):
        """Cook the exact three recipes documented in kiln/RECIPES.md:
        1. Hair with two presets (hair + frontLock)
        2. Beard (preset beard with bendStiffness override)
        3. Tail with own colliders (preset tail in an own body place)
        """
        # 1. Hair with two presets
        m_hair = self.make_mod("recipe_hair")
        hair_bones = [
            ("back_l_0", "j17_Head", (0.04, 1.66, -0.05)),
            ("back_l_1", "back_l_0", (0.04, 1.50, -0.08)),
            ("back_l_2", "back_l_1", (0.04, 1.34, -0.10)),
            ("front_l_0", "j17_Head", (0.07, 1.66, 0.02)),
            ("front_l_1", "front_l_0", (0.07, 1.54, 0.04)),
            ("front_l_2", "front_l_1", (0.07, 1.42, 0.05)),
        ]
        _strand_gltf(m_hair / "models/long_hair.glb", [], ["j17_Head", *[b[0] for b in hair_bones]], world_pos_own=hair_bones)
        (m_hair / "blocks/hair.json").write_text(json.dumps({
            "boneSets": {
                "long_hair": {
                    "model": "models/long_hair.glb",
                    "strands": [
                        {"rootJoint": "back_l_0", "tipJoint": "back_l_2", "preset": "hair"},
                        {"rootJoint": "front_l_0", "tipJoint": "front_l_2", "preset": "frontLock"},
                    ],
                }
            },
            "hair": {
                "flowing_locks": {
                    "name": "Flowing Locks",
                    "look": {
                        "model": "models/long_hair.glb",
                        "bones": "long_hair",
                        "materials": {"*": fakegame.MATERIAL},
                    },
                }
            },
        }))
        cp = m_hair / "assets/cook.json"
        cp.write_text(json.dumps({"format": 1, "tool": "modelcook", "mod": MOD, "out": "cooked", "steps": []}))
        rep = recipe.run(cp, self.k_client, self.types, update_manifest=True)
        self.assertTrue(rep["ok"], rep)
        kb = _decode_kst1((m_hair / "assets/cooked/long_hair.kbones").read_bytes())
        self.assertEqual((kb["strands"][0]["body_shapes"], kb["strands"][0]["support_kind"], kb["strands"][0]["support_index"]), (0xFFFF, 2, 9))
        self.assertEqual((kb["strands"][1]["body_shapes"], kb["strands"][1]["support_kind"], kb["strands"][1]["support_index"]), (0xFE1F, 0, 0))

        # 2. Beard
        m_beard = self.make_mod("recipe_beard")
        beard_bones = [
            ("beard_0", "j17_Head", (0.0, 1.59, 0.06)),
            ("beard_1", "beard_0", (0.0, 1.49, 0.07)),
            ("beard_2", "beard_1", (0.0, 1.39, 0.07)),
        ]
        _strand_gltf(m_beard / "models/long_beard.glb", [], ["j17_Head", *[b[0] for b in beard_bones]], world_pos_own=beard_bones)
        (m_beard / "blocks/beard.json").write_text(json.dumps({
            "boneSets": {
                "wizard_beard": {
                    "model": "models/long_beard.glb",
                    "strands": [
                        {
                            "rootJoint": "beard_0", "tipJoint": "beard_2", "preset": "beard",
                            "bendStiffness": [14, 10, 6], "wind": 0.4,
                        }
                    ],
                }
            },
            "beards": {
                "wizard": {
                    "name": "Wizard Beard",
                    "look": {
                        "model": "models/long_beard.glb",
                        "bones": "wizard_beard",
                        "materials": {"*": fakegame.MATERIAL},
                    },
                }
            },
        }))
        cp_b = m_beard / "assets/cook.json"
        cp_b.write_text(json.dumps({"format": 1, "tool": "modelcook", "mod": MOD, "out": "cooked", "steps": []}))
        rep_b = recipe.run(cp_b, self.k_client, self.types, update_manifest=True)
        self.assertTrue(rep_b["ok"], rep_b)
        kb_b = _decode_kst1((m_beard / "assets/cooked/wizard_beard.kbones").read_bytes())
        self.assertEqual((kb_b["strands"][0]["body_shapes"], kb_b["strands"][0]["support_kind"]), (0xFE1F, 0))
        self.assertEqual(kb_b["strands"][0]["outward"], (0.0, 0.0, 0.0))

        # 3. Tail / belt ornament with measured belt colliders (full skeleton bone names: j1_Pelvis, j2, j3_KneeL, j6, j7_KneeR)
        m_tail = self.make_mod("recipe_tail")
        tail_bones = [
            ("tail_0", "j1_Pelvis", (0.0, 0.96, -0.10)),
            ("tail_1", "tail_0", (0.0, 0.86, -0.22)),
            ("tail_2", "tail_1", (0.0, 0.78, -0.36)),
        ]
        _strand_gltf(m_tail / "models/fox_tail.glb", [], ["j1_Pelvis", *[b[0] for b in tail_bones]], world_pos_own=tail_bones)
        (m_tail / "blocks/tail.json").write_text(json.dumps({
            "boneSets": {
                "fox_tail": {
                    "model": "models/fox_tail.glb",
                    "strands": [
                        {
                            "rootJoint": "tail_0", "tipJoint": "tail_2", "preset": "tail",
                            "colliders": [
                                {
                                    "type": "capsule",
                                    "a": {"joint": "j1_Pelvis", "x": -0.088, "y": 0.944, "z": -0.037, "radius": 0.128},
                                    "b": {"joint": "j1_Pelvis", "x": 0.088, "y": 0.944, "z": -0.037, "radius": 0.128},
                                },
                                {
                                    "type": "capsule",
                                    "a": {"joint": "j2", "x": 0.099, "y": 0.939, "z": -0.041, "radius": 0.108},
                                    "b": {"joint": "j3_KneeL", "x": 0.150, "y": 0.547, "z": -0.029, "radius": 0.108},
                                },
                                {
                                    "type": "capsule",
                                    "a": {"joint": "j6", "x": -0.099, "y": 0.939, "z": -0.041, "radius": 0.108},
                                    "b": {"joint": "j7_KneeR", "x": -0.150, "y": 0.547, "z": -0.029, "radius": 0.108},
                                },
                            ],
                        }
                    ],
                }
            },
            "bodyParts": {
                "bushy_tail": {
                    "name": "Bushy Tail",
                    "place": "tail",
                    "look": {
                        "model": "models/fox_tail.glb",
                        "bones": "fox_tail",
                        "materials": {"*": fakegame.MATERIAL},
                    },
                }
            },
        }))
        cp_t = m_tail / "assets/cook.json"
        cp_t.write_text(json.dumps({"format": 1, "tool": "modelcook", "mod": MOD, "out": "cooked", "steps": []}))
        rep_t = recipe.run(cp_t, self.k_client, self.types, update_manifest=True)
        self.assertTrue(rep_t["ok"], rep_t)
        kb_t = _decode_kst1((m_tail / "assets/cooked/fox_tail.kbones").read_bytes())
        self.assertEqual((kb_t["strands"][0]["body_shapes"], kb_t["strands"][0]["mask"], kb_t["strands"][0]["support_kind"]), (0, 0b111, 0))
        self.assertEqual(len(kb_t["colliders"]), 3)
        self.assertEqual((kb_t["colliders"][1]["ja"], kb_t["colliders"][1]["jb"]), (2, 3))
        self.assertEqual((kb_t["colliders"][2]["ja"], kb_t["colliders"][2]["jb"]), (6, 7))
        # Verify glTF +X = +0.099 mirrored to game -0.099 on left thigh capsule
        self.assertAlmostEqual(kb_t["colliders"][1]["a"][0], -0.099, places=5)
        self.assertAlmostEqual(kb_t["colliders"][2]["a"][0], 0.099, places=5)

        # 4 & 5. RECIPES.md: separate resting pose (`rest`) and per-body `female: { rest, strands }`
        m_rest = self.make_mod("recipe_rest_female")
        seg = 0.060444
        hair_bind = [
            ("back_l_0", "j17_Head", (0.04, 1.66, -0.05)),
            ("back_l_1", "back_l_0", (0.04, 1.66 - seg, -0.05)),
            ("back_l_2", "back_l_1", (0.04, 1.66 - 2 * seg, -0.05)),
            ("back_l_3", "back_l_2", (0.04, 1.66 - 3 * seg, -0.05)),
        ]
        _strand_gltf(m_rest / "models/long_hair.glb", [], ["j17_Head", *[b[0] for b in hair_bind]], world_pos_own=hair_bind, multi_weight=True)
        _rest_pose_gltf(m_rest / "models/long_hair_rest.glb", world_pos_own=hair_bind, extra_rot={
            "back_l_0": TB.quat((1, 0, 0), 16.0), "back_l_1": TB.quat((1, 0, 0), 14.0), "back_l_2": TB.quat((1, 0, 0), 14.0),
        })
        _rest_pose_gltf(m_rest / "models/long_hair_female_rest.glb", world_pos_own=hair_bind, extra_rot={
            "back_l_0": TB.quat((1, 0, 0), 8.0), "back_l_1": TB.quat((0, 0, 1), 15.0), "back_l_2": TB.quat((1, 0, 0), 6.0),
        })
        (m_rest / "blocks/hair.json").write_text(json.dumps({
            "boneSets": {
                "long_hair": {
                    "model": "models/long_hair.glb",
                    "rest": "models/long_hair_rest.glb",
                    "strands": [{"rootJoint": "back_l_0", "tipJoint": "back_l_3", "preset": "hair"}],
                    "female": {
                        "rest": "models/long_hair_female_rest.glb",
                        "strands": [{"rootJoint": "back_l_0", "tipJoint": "back_l_3", "preset": "layeredHair"}],
                    },
                }
            },
            "hair": {
                "flowing_locks": {
                    "name": "Flowing Locks",
                    "look": {
                        "model": "models/long_hair.glb",
                        "bones": "long_hair",
                        "materials": {"*": fakegame.MATERIAL},
                    },
                }
            },
        }))
        cp_r = m_rest / "assets/cook.json"
        cp_r.write_text(json.dumps({"format": 1, "tool": "modelcook", "mod": MOD, "out": "cooked", "steps": []}))
        rep_r = recipe.run(cp_r, self.k_client, self.types, update_manifest=True)
        self.assertTrue(rep_r["ok"], rep_r)
        kb_r = _decode_kst1((m_rest / "assets/cooked/long_hair.kbones").read_bytes())
        self.assertEqual(len(kb_r["bodies"]), 2)
        self.assertNotEqual(kb_r["bind"], kb_r["bodies"][0]["rest"])
        self.assertNotEqual(kb_r["bodies"][0]["rest"], kb_r["bodies"][1]["rest"])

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
        self.assertEqual(kb["strands"][0]["outward"], (0.0, 0.0, -1.0))
        # L = 1.52 m -> upper clamped delay 0.26 * 1.055 = 0.2743
        self.assertAlmostEqual(kb["strands"][0]["settings"][ST.DELAY_INDEX], _f32(0.26 * 1.055), places=6)
        comp_guid = kb["routes"][0][1]
        comp_stem = ST.companion_stem("models_long", comp_guid)
        comp_side = json.loads((mod / f"assets/cooked/{comp_stem}.model.json").read_text())
        self.assertIn(254, comp_side["joints"])
        self.assertEqual(len(comp_side["joints"]), 153)

    def test_dependent_strands_valid_and_order_refusals(self):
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

        # Valid order: carrier first, then direct and indirect dependants (collider on carrier bone c0 also allowed for later strand!)
        s = BS.read(path, self.player, MOD, "dep_ok", where="blocks/x.json: boneSets.dep_ok", strands=[
            {"rootJoint": "c0", "tipJoint": "c2", "preset": "hair"},
            {"rootJoint": "d0", "tipJoint": "d1", "preset": "ribbon", "colliders": [
                {"type": "sphere", "x": 0, "y": 0, "z": 0, "radius": 0.05, "joint": "c0"}
            ]},
            {"rootJoint": "i0", "tipJoint": "i1", "preset": "ribbon"},
        ])
        self.assertEqual(len(s.strands), 3)
        kb = _decode_kst1(s.file())
        self.assertEqual(
            [(st["root"], st["tip"]) for st in kb["strands"]],
            [(102 + s.names.index(r), 102 + s.names.index(t)) for r, t in (("c0", "c2"), ("d0", "d1"), ("i0", "i1"))],
        )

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

        # colliderOrder: strand 0 cannot collide with a collider on its own bone or a later strand's bone
        with self.assertRaisesRegex(BS.BoneSetError, r"cannot use a collider on bone 'c1' of strand 0"):
            BS.read(path, self.player, MOD, "col_self", where="s", strands=[
                {"rootJoint": "c0", "tipJoint": "c2", "colliders": [
                    {"type": "sphere", "x": 0, "y": 0, "z": 0, "radius": 0.05, "joint": "c1"}
                ]},
            ])
        with self.assertRaisesRegex(BS.BoneSetError, r"cannot use a collider on bone 'd0' of strand 1"):
            BS.read(path, self.player, MOD, "col_later", where="s", strands=[
                {"rootJoint": "c0", "tipJoint": "c2", "colliders": [
                    {"type": "sphere", "x": 0, "y": 0, "z": 0, "radius": 0.05, "joint": "d0"}
                ]},
                {"rootJoint": "d0", "tipJoint": "d1"},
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
            "inputs": {"van": {"guid": fakegame.BASE_MODEL, "type": "keen::RenderModel"}},
            "steps": [
                {"op": "boneSet", "name": "over_set", "model": "models/over.glb", "strands": [{"rootJoint": "b0", "tipJoint": "b1", "preset": "beard"}]},
                {"op": "model", "gltf": "../models/over.glb", "base": "van", "guid": "@van", "mode": "override",
                 "bones": "over_set", "material": fakegame.MATERIAL, "stem": "van_beard"},
            ],
        }))
        rep = recipe.run(cook_path, self.k_client, self.types, update_manifest=True)
        self.assertTrue(rep["ok"], rep)

        comp_guid = ST.companion_guid(MOD, fakegame.BASE_MODEL, "over_set")
        kb = _decode_kst1((mod / "assets/cooked/over_set.kbones").read_bytes())
        self.assertEqual(kb["routes"], [(fakegame.BASE_MODEL, comp_guid)])

        man = json.loads((mod / "assets/assets.json").read_text())["entries"]
        res_by_guid = {e["guid"]: e for e in man if e["kind"] == "resource"}
        self.assertEqual(res_by_guid[fakegame.BASE_MODEL]["mode"], "override")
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

        write_recipe(25)
        self.assertTrue(recipe.run(cook_path, self.k_client, self.types, update_manifest=True, cache=mc)["ok"])
        self.assertEqual((mc.last_hits, mc.last_total), (0, 2))

        # A changed preset still changes the set hash without changing the tool version.
        with mock.patch.dict(ST.PRESETS["hair"], wind=0.125):
            self.assertTrue(recipe.run(cook_path, self.k_client, self.types, update_manifest=True, cache=mc)["ok"])
            self.assertEqual((mc.last_hits, mc.last_total), (0, 2))

    def test_swing_cache_is_independent_of_strand_presets(self):
        mod = self.make_mod("legacy")
        TB.rig(mod / "models/a.gltf", own=TB.LINE, weigh=("j17_Head", "a0", "a1", "a2"))
        path = mod / "assets/cook.json"
        path.write_text(json.dumps({"format": 1, "steps": [
            {"op": "boneSet", "name": "a", "model": "models/a.gltf", "swing": [TB.CHAIN]},
            {"op": "worn", "model": "models/a.gltf", "bones": "a", "materials": {"*": fakegame.MATERIAL}},
        ]}))
        sets, _ = recipe._bone_sets(recipe.load(path), path, mod, self.k_client, self.types)
        self.assertEqual(sets["a"].where, "step 0 (boneSet)")  # part of the legacy physics cache key
        mc = CA.ModelCache(mod / "_cache")
        self.assertTrue(recipe.run(path, self.k_client, self.types, update_manifest=True, cache=mc)["ok"])
        read = Path.read_bytes

        def changed(p):
            return read(p) + (b"\n" if p.name == "strand_presets.json" else b"")

        with mock.patch.object(Path, "read_bytes", changed), mock.patch.object(CA, "_TOOL_FP", None):
            self.assertTrue(recipe.run(path, self.k_client, self.types, update_manifest=True, cache=mc)["ok"])
            self.assertEqual((mc.last_hits, mc.last_total), (1, 1))

    def test_cook_refusals(self):
        mod = self.make_mod("refuse")
        own = [
            ("a0", "j17_Head", (0.0, -0.05, 0.0)), ("a1", "a0", (0.0, -0.05, 0.0)), ("a2", "a1", (0.0, -0.05, 0.0)),
            ("b0", "j17_Head", (0.05, -0.05, 0.0)), ("b1", "b0", (0.05, -0.05, 0.0)),
        ]
        path = _strand_gltf(mod / "models/ok.glb", own, ["j17_Head", "a0", "a1", "a2", "b0", "b1"])

        with self.assertRaisesRegex(BS.BoneSetError, "swing and strands cannot both be set"):
            BS.read(path, self.player, MOD, "both", swing=[TB.CHAIN], strands=[{"rootJoint": "a0", "tipJoint": "a2"}], where="s")
        with self.assertRaisesRegex(BS.BoneSetError, "bone of the player's"):
            BS.read(path, self.player, MOD, "p", strands=[{"rootJoint": "j17_Head", "tipJoint": "a1"}], where="s")
        with self.assertRaisesRegex(BS.BoneSetError, "is no bone of your own"):
            BS.read(path, self.player, MOD, "u", strands=[{"rootJoint": "a0", "tipJoint": "nope"}], where="s")
        with self.assertRaisesRegex(BS.BoneSetError, "does not hang below"):
            BS.read(path, self.player, MOD, "sib", strands=[{"rootJoint": "a0", "tipJoint": "b1"}], where="s")
        with self.assertRaisesRegex(BS.BoneSetError, "cannot share a bone"):
            BS.read(path, self.player, MOD, "sh", strands=[
                {"rootJoint": "a0", "tipJoint": "a2"},
                {"rootJoint": "a1", "tipJoint": "a2"},
            ], where="s")
        with self.assertRaisesRegex(BS.BoneSetError, "is no bone of the set"):
            BS.read(path, self.player, MOD, "col", strands=[
                {"rootJoint": "a0", "tipJoint": "a2", "colliders": [{"type": "sphere", "x": 0, "y": 0, "z": 0, "radius": 0.1, "joint": "no_such_joint"}]}
            ], where="s")
        # Wrong player bone suffix / typo refused with nearest right name
        with self.assertRaisesRegex(BS.BoneSetError, r"j3_KneeL"):
            BS.read(path, self.player, MOD, "col_typo1", strands=[
                {"rootJoint": "a0", "tipJoint": "a2", "colliders": [{"type": "sphere", "x": 0, "y": 0, "z": 0, "radius": 0.1, "joint": "j3_Knee"}]}
            ], where="s")
        with self.assertRaisesRegex(BS.BoneSetError, r"j17_Head"):
            BS.read(path, self.player, MOD, "col_typo2", strands=[
                {"rootJoint": "a0", "tipJoint": "a2", "colliders": [{"type": "sphere", "x": 0, "y": 0, "z": 0, "radius": 0.1, "joint": "j17_head"}]}
            ], where="s")
        # Short form 'j3' and full form 'j3_KneeL' both resolve to joint 3
        s_short = BS.read(path, self.player, MOD, "col_short", strands=[
            {"rootJoint": "a0", "tipJoint": "a2", "colliders": [{"type": "sphere", "x": 0, "y": 0, "z": 0, "radius": 0.1, "joint": "j3"}]}
        ], where="s")
        s_full = BS.read(path, self.player, MOD, "col_full", strands=[
            {"rootJoint": "a0", "tipJoint": "a2", "colliders": [{"type": "sphere", "x": 0, "y": 0, "z": 0, "radius": 0.1, "joint": "j3_KneeL"}]}
        ], where="s")
        self.assertEqual(s_short.strand_colliders, s_full.strand_colliders)
        zero_path = _strand_gltf(mod / "models/zero.glb", [("z0", "j17_Head", (0.0, -0.05, 0.0)), ("z1", "z0", (0.0, 0.0, 0.0))], ["z0", "z1"])
        with self.assertRaisesRegex(BS.BoneSetError, "sit at the same place"):
            BS.read(zero_path, self.player, MOD, "zero", strands=[{"rootJoint": "z0", "tipJoint": "z1"}], where="s")

        # Partial strand bone weights are allowed (a0 and a1 weighted, a2 unweighted: scalp root / tip past tips).
        _strand_gltf(mod / "models/unweighted.glb", own, ["j17_Head", "a0", "a1"])
        cook_path = mod / "assets/cook.json"
        cook_path.write_text(json.dumps({
            "format": 1, "tool": "modelcook", "mod": MOD, "out": "cooked",
            "steps": [
                {"op": "boneSet", "name": "s1", "model": "models/ok.glb", "strands": [{"rootJoint": "a0", "tipJoint": "a2"}]},
                {"op": "worn", "model": "models/unweighted.glb", "bones": "s1", "materials": {"*": fakegame.MATERIAL}},
            ],
        }))
        rep_unw = recipe.run(cook_path, self.k_client, self.types, update_manifest=True, cache=False)
        self.assertTrue(rep_unw["ok"], rep_unw)
        bs_unw = next(st for st in rep_unw["steps"] if st.get("op") == "boneSet")
        self.assertEqual(bs_unw["warnings"], [])
        kb_unw = _decode_kst1((mod / "assets/cooked/s1.kbones").read_bytes())
        self.assertEqual((kb_unw["strands"][0]["root"], kb_unw["strands"][0]["tip"]), (102, 104))
        self.assertEqual(kb_unw["names"][:3], ["a0", "a1", "a2"])
        skel_unw = Decoder(self.types, max_array=1 << 26).decode(
            self.types.get(HIERARCHY)["hash"], (mod / "assets/cooked/s1.skeleton").read_bytes()
        )
        self.assertEqual(skel_unw["jointCount"], 102 + len(own))
        comp_unw_stem = ST.companion_stem("models_unweighted", kb_unw["routes"][0][1])
        comp_unw_side = json.loads((mod / f"assets/cooked/{comp_unw_stem}.model.json").read_text())
        self.assertIn(102, comp_unw_side["joints"])
        self.assertIn(103, comp_unw_side["joints"])
        self.assertNotIn(104, comp_unw_side["joints"])

        cook_path.write_text(json.dumps({
            "format": 1, "tool": "modelcook", "mod": MOD, "out": "cooked",
            "steps": [
                {"op": "boneSet", "name": "s2", "model": "models/ok.glb", "strands": [{"rootJoint": "a0", "tipJoint": "a2"}]},
                {"op": "worn", "model": "models/ok.glb", "bones": "s2", "attach": "Head", "materials": {"*": fakegame.MATERIAL}},
            ],
        }))
        with self.assertRaisesRegex(steps.StepError, "skinned to the set's bones rather than attached rigidly"):
            recipe.run(cook_path, self.k_client, self.types)

        for bad_key, bad_val in (("support", 0), ("outward", [0, 0, -1]), ("leaveOut", [5]), ("delay", 0.14)):
            cook_path.write_text(json.dumps({
                "format": 1, "tool": "modelcook", "mod": MOD, "out": "cooked",
                "steps": [
                    {"op": "boneSet", "name": "s3", "model": "models/ok.glb", "strands": [{"rootJoint": "a0", "tipJoint": "a2", bad_key: bad_val}]},
                ],
            }))
            with self.subTest(bad_key), self.assertRaisesRegex(recipe.RecipeError, f"{bad_key}: not a field here"):
                recipe.load(cook_path)

        cook_path.write_text(json.dumps({
            "format": 1, "tool": "modelcook", "mod": MOD, "out": "cooked",
            "steps": [{"op": "boneSet", "name": "bad", "model": "models/ok.glb", "swing": [TB.CHAIN], "strands": [{"rootJoint": "a0", "tipJoint": "a2"}]}],
        }))
        with self.assertRaisesRegex(recipe.RecipeError, "swing and strands cannot both be set"):
            recipe.load(cook_path)

    def test_unweighted_bones_in_lod_hat_variant_and_unused_strand_warning(self):
        """New unweighted-strand rule:
        - Coarse LOD dropping weight on one bone of a strand cooks cleanly with no warning.
        - Hat variant dropping weight on an entire strand cooks cleanly with no warning while base hair weights it.
        - A strand weighted on NO model of the set (or with sub-byte weight rounding to 0) cooks cleanly with a warning.
        """
        own = [
            ("a0", "j17_Head", (0.0, -0.05, 0.0)), ("a1", "a0", (0.0, -0.05, 0.0)), ("a2", "a1", (0.0, -0.05, 0.0)),
            ("b0", "j17_Head", (0.05, -0.05, 0.0)), ("b1", "b0", (0.05, -0.05, 0.0)),
        ]
        # 1. Coarse LOD without a2's weight + hat variant omitting whole strand a0..a2 (only b0..b1 weighted)
        mod1 = self.make_mod("unw_lod_hat")
        _strand_gltf(mod1 / "models/base.glb", own, ["j17_Head", "a0", "a1", "a2", "b0", "b1"])
        _strand_gltf(mod1 / "models/base_lod1.glb", own, ["j17_Head", "a0", "a1", "b0", "b1"])  # a2 absent in LOD1
        _strand_gltf(mod1 / "models/hat.glb", own, ["j17_Head", "b0", "b1"])  # whole strand a0..a2 absent in hat
        (mod1 / "blocks/h.json").write_text(json.dumps({
            "boneSets": {
                "hat_set": {
                    "model": "models/base.glb",
                    "strands": [
                        {"rootJoint": "a0", "tipJoint": "a2", "preset": "hair"},
                        {"rootJoint": "b0", "tipJoint": "b1", "preset": "frontLock"},
                    ],
                }
            },
            "hair": {
                "with_hat": {
                    "look": {
                        "model": "models/base.glb",
                        "lods": ["models/base_lod1.glb"],
                        "variants": {"hat": "models/hat.glb"},
                        "bones": "hat_set",
                        "materials": {"*": fakegame.MATERIAL},
                    }
                }
            },
        }))
        cp1 = mod1 / "assets/cook.json"
        cp1.write_text(json.dumps({"format": 1, "tool": "modelcook", "mod": MOD, "out": "cooked", "steps": []}))
        rep1 = recipe.run(cp1, self.k_client, self.types, update_manifest=True, cache=False)
        self.assertTrue(rep1["ok"], rep1)
        bs1 = next(st for st in rep1["steps"] if st.get("op") == "boneSet")
        self.assertEqual(bs1["warnings"], [])
        kb1 = _decode_kst1((mod1 / "assets/cooked/hat_set.kbones").read_bytes())
        hat_src = derive(MOD, "model", "models/hat")
        hat_comp = ST.companion_guid(MOD, hat_src, "hat_set")
        hat_side = json.loads((mod1 / f"assets/cooked/{ST.companion_stem('models_hat', hat_comp)}.model.json").read_text())
        self.assertEqual(sorted(hat_side["joints"]), [17, 105, 106])  # only joints hat actually uses

        # 2. Strand b0..b1 weighted nowhere (including sub-byte weight 0.0001 rounding to 0) -> cooks with warning!
        mod2 = self.make_mod("unw_warn")
        bones, nodes, at = _build_armature_nodes(own)
        world = G.world_matrices(nodes)
        skin = [at[n] for n, _, _ in bones]
        s_head, s_a0, s_b0 = skin.index(at["j17_Head"]), skin.index(at["a0"]), skin.index(at["b0"])
        w_a0 = world[at["a0"]]
        pos = [
            (w_a0[0][3] + dx, w_a0[1][3] + dy, w_a0[2][3] + dz)
            for dx, dy, dz in ((-0.04, -0.04, -0.01), (0.04, -0.04, 0.01), (-0.04, 0.04, 0.01), (0.04, 0.04, -0.01))
        ]
        # b0 gets 0.0001 weight -> quantizes to 0/255, same as unweighted!
        prim = {
            "positions": pos,
            "indices": [0, 1, 2, 2, 1, 3],
            "joints": [(s_a0, s_head, s_b0, 0)] * 4,
            "weights": [(0.6, 0.3999, 0.0001, 0.0)] * 4,
        }
        nodes[0]["children"].append(len(nodes))
        nodes.append({"name": "hair_mesh", "mesh": 0, "skin": 0})
        (mod2 / "models").mkdir(exist_ok=True)
        write_gltf(mod2 / "models/tiny.glb", [[prim]], nodes, skins=[{"joints": skin, "ibm": [CH.inv_rigid(world[n]) for n in skin]}])
        cp2 = mod2 / "assets/cook.json"
        cp2.write_text(json.dumps({
            "format": 1, "tool": "modelcook", "mod": MOD, "out": "cooked",
            "steps": [
                {"op": "boneSet", "name": "warn_set", "model": "models/tiny.glb", "strands": [
                    {"rootJoint": "a0", "tipJoint": "a2"},
                    {"rootJoint": "b0", "tipJoint": "b1"},
                ]},
                {"op": "worn", "model": "models/tiny.glb", "bones": "warn_set", "materials": {"*": fakegame.MATERIAL}},
            ],
        }))
        rep2 = recipe.run(cp2, self.k_client, self.types, update_manifest=True, cache=False)
        self.assertTrue(rep2["ok"], rep2)
        bs2 = next(st for st in rep2["steps"] if st.get("op") == "boneSet")
        self.assertTrue(
            any("'b0' to 'b1'" in w and "nothing visible hangs on it" in w for w in bs2["warnings"]),
            bs2["warnings"],
        )
        self.assertFalse(any("'a0' to 'a2'" in w for w in bs2["warnings"]), bs2["warnings"])

    def test_rest_equal_to_bind_matches_omitted_rest_byte_for_byte(self):
        own_world = [
            ("h0", "j17_Head", (0.04, 1.66, -0.05)),
            ("h1", "h0", (0.04, 1.56, -0.06)),
            ("h2", "h1", (0.04, 1.46, -0.07)),
        ]
        cooked = {}
        for label, with_rest in (("omitted", False), ("same_as_bind", True)):
            mod = self.make_mod(f"rest_eq_{label}")
            _strand_gltf(mod / "models/h.glb", [], ["j17_Head", "h0", "h1", "h2"], world_pos_own=own_world, morphs=True, multi_weight=True)
            step = {"op": "boneSet", "name": "eq", "model": "models/h.glb", "strands": [{"rootJoint": "h0", "tipJoint": "h2", "preset": "hair"}]}
            if with_rest:
                _rest_pose_gltf(mod / "models/h_rest.glb", world_pos_own=own_world)
                step["rest"] = "models/h_rest.glb"
            cp = mod / "assets/cook.json"
            cp.write_text(json.dumps({
                "format": 1, "tool": "modelcook", "mod": MOD, "out": "cooked",
                "steps": [step, {"op": "worn", "model": "models/h.glb", "bones": "eq", "materials": {"*": fakegame.MATERIAL}}],
            }))
            rep = recipe.run(cp, self.k_client, self.types, update_manifest=True, cache=False)
            self.assertTrue(rep["ok"], rep)
            bs_rep = next(st for st in rep["steps"] if st.get("op") == "boneSet")
            if with_rest:
                self.assertTrue(
                    any("the rest file has the same pose as the model; was the pose exported?" in w for w in bs_rep["warnings"]),
                    bs_rep["warnings"],
                )
            else:
                self.assertEqual(bs_rep["warnings"], [])
            cdir = mod / "assets/cooked"
            cooked[label] = {
                p.name: p.read_bytes()
                for p in sorted(cdir.iterdir())
                if p.suffix in (".bin", ".blob", ".kbones", ".skeleton") or p.name.endswith(".model.json")
            }
        self.assertEqual(set(cooked["omitted"]), set(cooked["same_as_bind"]))
        for name in cooked["omitted"]:
            self.assertEqual(cooked["omitted"][name], cooked["same_as_bind"][name], f"rest=bind differed from omitted in {name}")

    def test_blender_trap_posed_nodes_with_stale_ibms_match_applied_rest_pose_byte_for_byte(self):
        """A2-rest.md 'Blender's trap': a rest file with posed node transforms and stale bind inverseBindMatrices
        must not be refused, must read node transforms (not IBMs), must emit no same-pose warning, and must cook
        byte-for-byte identical outputs to a clean Apply-Pose-as-Rest-Pose armature-only file."""
        seg = 0.060444
        own_world = [
            ("h0", "j17_Head", (0.04, 1.66, -0.05)),
            ("h1", "h0", (0.04, 1.66 - seg, -0.05)),
            ("h2", "h1", (0.04, 1.66 - 2 * seg, -0.05)),
            ("h3", "h2", (0.04, 1.66 - 3 * seg, -0.05)),
        ]
        bend_rot = {"h0": TB.quat((1, 0, 0), 16.0), "h1": TB.quat((1, 0, 0), 14.0), "h2": TB.quat((1, 0, 0), 14.0)}
        out_by_kind = {}
        for label, stale_ibms in (("clean_applied", False), ("stale_ibms", True)):
            mod = self.make_mod(f"blender_trap_{label}")
            _strand_gltf(mod / "models/h.glb", [], ["j17_Head", "h0", "h1", "h2", "h3"], world_pos_own=own_world, multi_weight=True)
            _rest_pose_gltf(mod / "models/h_rest.glb", world_pos_own=own_world, extra_rot=bend_rot, stale_bind_skin=stale_ibms)
            cp = mod / "assets/cook.json"
            cp.write_text(json.dumps({
                "format": 1, "tool": "modelcook", "mod": MOD, "out": "cooked",
                "steps": [
                    {"op": "boneSet", "name": "trap", "model": "models/h.glb", "rest": "models/h_rest.glb",
                     "strands": [{"rootJoint": "h0", "tipJoint": "h3", "preset": "hair"}]},
                    {"op": "worn", "model": "models/h.glb", "bones": "trap", "materials": {"*": fakegame.MATERIAL}},
                ],
            }))
            rep = recipe.run(cp, self.k_client, self.types, update_manifest=True, cache=False)
            self.assertTrue(rep["ok"], rep)
            bs_rep = next(st for st in rep["steps"] if st.get("op") == "boneSet")
            self.assertEqual(bs_rep["warnings"], [], f"{label}: unexpected warning {bs_rep['warnings']}")
            cdir = mod / "assets/cooked"
            out_by_kind[label] = {
                p.name: p.read_bytes()
                for p in sorted(cdir.iterdir())
                if p.suffix in (".bin", ".blob", ".kbones", ".skeleton") or p.name.endswith(".model.json")
            }
        self.assertEqual(set(out_by_kind["clean_applied"]), set(out_by_kind["stale_ibms"]))
        for name in out_by_kind["clean_applied"]:
            self.assertEqual(out_by_kind["clean_applied"][name], out_by_kind["stale_ibms"][name], f"mismatch in {name}")

    def test_maker_rest_files_fixtures(self):
        """Cook the real Blender-exported MIT fixtures (fixtures/strand-rest/{model,rest_applied,rest_unapplied}.glb):
        - tip lock_6 bind is (0, 1.579000, -0.150000) and rest is (0, 1.604735, -0.220706) in glTF metres;
        - both rest_applied.glb and rest_unapplied.glb cook with no refusal and no warning, agree in pose & mesh,
          and match their companion at resting pose to < 0.1 mm."""
        import shutil
        from kfc import animgraph

        fx = HERE / "fixtures" / "strand-rest"
        rb = BS.read_bones(fx / "model.glb")
        node_to_j = {node: j for j, node in rb.player.items()}
        parents = [0xFFFF if rb.above[rb.player[j]] is None else node_to_j[rb.above[rb.player[j]]] for j in range(102)]
        places, turns = [], []
        for j in range(102):
            p = parents[j]
            pos, rot = BS._local(SK._identity() if p == 0xFFFF else rb.world[rb.player[p]], rb.world[rb.player[j]])
            places.append(pos)
            turns.append(rot)
        real_player_val = animgraph.skeleton_value(PLAYER, [B.name(j) for j in range(102)], parents, places, turns)[0]
        k_real = fakegame.build(self.dir / f"real_player_{self.n + 1}", "client", self.types, extra=[(PLAYER, HIERARCHY, real_player_val)])
        try:
            real_player = steps.player_target(k_real, self.types)
            ht = self.types.get(HIERARCHY)["hash"]
            cooked_by_rest = {}
            verts_by_rest = {}
            for label, rfile in (("applied", "rest_applied.glb"), ("unapplied", "rest_unapplied.glb")):
                mod = self.make_mod(f"fx_{label}")
                shutil.copy2(fx / "model.glb", mod / "models/model.glb")
                shutil.copy2(fx / rfile, mod / "models/rest.glb")
                bs_set = BS.read(
                    mod / "models/model.glb", real_player, MOD, "fxlock",
                    strands=[{"rootJoint": "lock_0", "tipJoint": "lock_6", "preset": "hair"}],
                    rest=mod / "models/rest.glb", where="s",
                )
                self.assertEqual(bs_set.warnings, [], label)
                tip_i = bs_set.names.index("lock_6")
                bind_tip_gltf = ST.from_game(CH.pos(bs_set.bind[tip_i]))
                rest_tip_gltf = ST.from_game(CH.pos(bs_set.rest_world[tip_i]))
                for got, want in zip(bind_tip_gltf, (0.0, 1.579000, -0.150000)):
                    self.assertAlmostEqual(got, want, delta=1e-5, msg=f"{label} bind tip {bind_tip_gltf}")
                for got, want in zip(rest_tip_gltf, (0.0, 1.604735, -0.220706)):
                    self.assertAlmostEqual(got, want, delta=1e-5, msg=f"{label} rest tip {rest_tip_gltf}")

                cp = mod / "assets/cook.json"
                cp.write_text(json.dumps({
                    "format": 1, "tool": "modelcook", "mod": MOD, "out": "cooked",
                    "steps": [
                        {"op": "boneSet", "name": "fxlock", "model": "models/model.glb", "rest": "models/rest.glb",
                         "strands": [{"rootJoint": "lock_0", "tipJoint": "lock_6", "preset": "hair"}]},
                        {"op": "worn", "model": "models/model.glb", "bones": "fxlock", "materials": {"*": fakegame.MATERIAL}},
                    ],
                }))
                rep = recipe.run(cp, k_real, self.types, update_manifest=True, cache=False)
                self.assertTrue(rep["ok"], rep)
                bs_rep = next(st for st in rep["steps"] if st.get("op") == "boneSet")
                self.assertEqual(bs_rep["warnings"], [], label)

                kb = _decode_kst1((mod / "assets/cooked/fxlock.kbones").read_bytes())
                skel = Decoder(self.types, max_array=1 << 26).decode(ht, (mod / "assets/cooked/fxlock.skeleton").read_bytes())
                comp_stem = ST.companion_stem("models_model", kb["routes"][0][1])
                _, v_rest, _ = _lbs_vertices(self.types, (mod / "assets/cooked/models_model.bin").read_bytes(),
                                             (mod / "assets/cooked/models_model.blob").read_bytes(), real_player_val)
                _, v_comp, _ = _lbs_vertices(self.types, (mod / f"assets/cooked/{comp_stem}.bin").read_bytes(),
                                             (mod / f"assets/cooked/{comp_stem}.blob").read_bytes(), skel)
                worst = max(math.dist(a, b) for a, b in zip(v_rest, v_comp))
                self.assertLess(worst, 1e-4, f"{label}: rest vs companion differed by {worst * 1000:.4f} mm")
                cooked_by_rest[label] = {
                    p.name: p.read_bytes()
                    for p in sorted((mod / "assets/cooked").iterdir())
                    if p.suffix in (".bin", ".blob", ".kbones", ".skeleton") or p.name.endswith(".model.json")
                }
                verts_by_rest[label] = (v_rest, kb)

            # Both rest_applied.glb and rest_unapplied.glb agree in cooked companion bytes, REST geometry (< 1 um), and KST1 poses (< 1e-5)
            comp_bin_name = next(n for n in cooked_by_rest["applied"] if "-strand-" in n and n.endswith(".bin"))
            comp_blob_name = next(n for n in cooked_by_rest["applied"] if "-strand-" in n and n.endswith(".blob"))
            self.assertEqual(cooked_by_rest["applied"][comp_bin_name], cooked_by_rest["unapplied"][comp_bin_name])
            self.assertEqual(cooked_by_rest["applied"][comp_blob_name], cooked_by_rest["unapplied"][comp_blob_name])
            v_app, kb_app = verts_by_rest["applied"]
            v_unapp, kb_unapp = verts_by_rest["unapplied"]
            diff_v = max(math.dist(a, b) for a, b in zip(v_app, v_unapp))
            self.assertLess(diff_v, 1e-5, f"applied vs unapplied REST vertices differed by {diff_v * 1000:.5f} mm")
            for (pa, ra), (pu, ru) in zip(kb_app["bodies"][0]["rest"], kb_unapp["bodies"][0]["rest"]):
                self.assertLess(math.dist(pa, pu), 1e-5)
                self.assertLess(max(abs(x - y) for x, y in zip(ra, ru)), 1e-5)
        finally:
            k_real.close()

    def test_bent_rest_pose_44deg_93mm_bakes_rest_model_under_0_1mm_from_companion(self):
        """A2 proof: 44-degree cumulative bend (~93 mm tip shift) between bind and resting pose.
        Verifies KBN1 own rows = rest, KST1 bind = bind, skeleton defaultPose = rest while inverse binds stay bind,
        companion stays in bind, REST model matches companion at resting pose to < 0.1 mm (positions, normals,
        tangents, and Jaw01 shape key offsets, both neutral and under a 42-deg head turn)."""
        seg = 0.060444  # 3 links bent 16 + 14 + 14 = 44 deg -> exact 93.0 mm tip shift!
        own_world = [
            ("h0", "j17_Head", (0.04, 1.66, -0.05)),
            ("h1", "h0", (0.04, 1.66 - seg, -0.05)),
            ("h2", "h1", (0.04, 1.66 - 2 * seg, -0.05)),
            ("h3", "h2", (0.04, 1.66 - 3 * seg, -0.05)),
        ]
        # Right-handed rotation about +X tilts -Y backward toward -Z (over the back).
        bend_rot = {
            "h0": TB.quat((1, 0, 0), 16.0),
            "h1": TB.quat((1, 0, 0), 14.0),
            "h2": TB.quat((1, 0, 0), 14.0),
        }
        mod_plain = self.make_mod("bent_plain")
        mod_rest = self.make_mod("bent_rest")
        for m in (mod_plain, mod_rest):
            _strand_gltf(m / "models/h.glb", [], ["j17_Head", "h0", "h1", "h2", "h3"],
                         world_pos_own=own_world, morphs=True, multi_weight=True, tangents=True)
        _rest_pose_gltf(mod_rest / "models/h_rest.glb", world_pos_own=own_world, extra_rot=bend_rot)

        def run_case(m, rest_file=None):
            step = {"op": "boneSet", "name": "bent", "model": "models/h.glb", "strands": [{"rootJoint": "h0", "tipJoint": "h3", "preset": "hair"}]}
            if rest_file:
                step["rest"] = rest_file
            cp = m / "assets/cook.json"
            cp.write_text(json.dumps({
                "format": 1, "tool": "modelcook", "mod": MOD, "out": "cooked",
                "steps": [step, {"op": "worn", "model": "models/h.glb", "bones": "bent", "materials": {"*": fakegame.MATERIAL}}],
            }))
            rep = recipe.run(cp, self.k_client, self.types, update_manifest=True, cache=False)
            self.assertTrue(rep["ok"], rep)
            return rep

        run_case(mod_plain, None)
        run_case(mod_rest, "models/h_rest.glb")

        source_guid = derive(MOD, "model", "models/h")
        comp_guid = ST.companion_guid(MOD, source_guid, "bent")
        comp_stem = ST.companion_stem("models_h", comp_guid)

        # Companion .bin/.blob MUST stay identical (skin & companion keep bind of `model`)
        self.assertEqual((mod_plain / f"assets/cooked/{comp_stem}.bin").read_bytes(), (mod_rest / f"assets/cooked/{comp_stem}.bin").read_bytes())
        self.assertEqual((mod_plain / f"assets/cooked/{comp_stem}.blob").read_bytes(), (mod_rest / f"assets/cooked/{comp_stem}.blob").read_bytes())

        # Skeleton: skinToJointMatrices identical (bind), defaultPose/defaultPoseJoints hold resting pose!
        ht = self.types.get(HIERARCHY)["hash"]
        skel_plain = Decoder(self.types, max_array=1 << 26).decode(ht, (mod_plain / "assets/cooked/bent.skeleton").read_bytes())
        skel_rest = Decoder(self.types, max_array=1 << 26).decode(ht, (mod_rest / "assets/cooked/bent.skeleton").read_bytes())
        self.assertEqual(skel_plain["skinToJointMatrices"], skel_rest["skinToJointMatrices"])
        self.assertNotEqual(skel_plain["defaultPose"], skel_rest["defaultPose"])
        self.assertNotEqual(skel_plain["defaultPoseJoints"], skel_rest["defaultPoseJoints"])

        # .kbones: KBN1 own rows = rest, KST1 bind = bind
        kb = _decode_kst1((mod_rest / "assets/cooked/bent.kbones").read_bytes())
        self.assertEqual(len(kb["bodies"]), 1)
        self.assertNotEqual(kb["bind"], kb["bodies"][0]["rest"])
        # Verify tip shifted by ~93 mm from bind to rest
        bs_read = BS.read(mod_rest / "models/h.glb", self.player, MOD, "bent", strands=[{"rootJoint": "h0", "tipJoint": "h3"}],
                          rest=mod_rest / "models/h_rest.glb", where="s")
        tip_shift = math.dist(CH.pos(bs_read.bind[3]), CH.pos(bs_read.rest_world[3]))
        self.assertAlmostEqual(tip_shift, 0.093, delta=0.002)

        # REST model vs COMPANION at resting pose (neutral, head turn, and Jaw01 morph raised!)
        player_val = TB.player_value()
        rest_bin = (mod_rest / "assets/cooked/models_h.bin").read_bytes()
        rest_blob = (mod_rest / "assets/cooked/models_h.blob").read_bytes()
        comp_bin = (mod_rest / f"assets/cooked/{comp_stem}.bin").read_bytes()
        comp_blob = (mod_rest / f"assets/cooked/{comp_stem}.blob").read_bytes()

        for label, delta, mw in (
            ("neutral_rest", None, 0.0),
            ("head_turn_42deg", SK._trs((0.15, -0.05, 0.2), TB.quat((0.3, 1.0, -0.2), 42.0), (1.0, 1.0, 1.0)), 0.0),
            ("jaw01_morph_at_rest", None, 1.0),
        ):
            _, v_rest, n_rest = _lbs_vertices(self.types, rest_bin, rest_blob, player_val, delta, morph_weight=mw)
            _, v_comp, n_comp = _lbs_vertices(self.types, comp_bin, comp_blob, skel_rest, delta, morph_weight=mw)
            worst_v = max(math.dist(a, b) for a, b in zip(v_rest, v_comp))
            min_ndot = min(a[0] * b[0] + a[1] * b[1] + a[2] * b[2] for a, b in zip(n_rest, n_comp))
            self.assertLess(worst_v, 1e-4, f"{label}: rest vs companion differed by {worst_v * 1000:.4f} mm (limit 0.1 mm)")
            self.assertGreater(min_ndot, 0.99, f"{label}: normal dot dropped to {min_ndot}")

        # Verify REST model ACTUALLY moved by ~93 mm from bind-pose REST model!
        _, v_plain, _ = _lbs_vertices(self.types, (mod_plain / "assets/cooked/models_h.bin").read_bytes(),
                                      (mod_plain / "assets/cooked/models_h.blob").read_bytes(), player_val)
        _, v_baked, _ = _lbs_vertices(self.types, rest_bin, rest_blob, player_val)
        max_shift = max(math.dist(a, b) for a, b in zip(v_plain, v_baked))
        self.assertGreater(max_shift, 0.085)

    def test_two_bodies_one_shared_guid_and_two_bodies_separate_guids_and_per_body_support(self):
        """A2 proof:
        - Two bodies on ONE shared GUID: KST1 carries both bodies, REST model uses body 0's rest.
        - Two bodies with THEIR OWN GUIDs (`look.model` + `look.female`): male REST uses body 0 rest,
          female REST uses body 1 (female) rest (~47 mm apart at tips), both < 0.1 mm from companion at their body's rest.
        - Support and settings chosen PER BODY from each body's resting pose (body 0 rear -> 9, body 1 forward -> 10).
        - Female omitting `rest` or omitting `strands`, and a bone hanging in no strand of one body.
        """
        # Make a 0.30 m chain hanging from right/left of head (+X = +0.06 so side = 10):
        #   Bind: straight down at z = -0.02 -> (0.06, 1.36, -0.02)
        #   Body 0 (male) rest: tilted back 25 deg -> P.z < -0.080, D.y < -0.260 -> body:9 (rear)!
        #   Body 1 (female) rest: tilted forward 16 deg -> D.z > +0.050, D.y < -0.170 -> body:10 (side)!
        seg = 0.15
        own_world = [
            ("h0", "j17_Head", (0.06, 1.66, -0.02)),
            ("h1", "h0", (0.06, 1.66 - seg, -0.02)),
            ("h2", "h1", (0.06, 1.66 - 2 * seg, -0.02)),
            ("ex0", "j17_Head", (-0.06, 1.66, -0.02)),
            ("ex1", "ex0", (-0.06, 1.56, -0.02)),
        ]
        male_rot = {"h0": TB.quat((1, 0, 0), 25.0)}     # +X bends -Y toward -Z (rear -> body:9)
        female_rot = {"h0": TB.quat((-1, 0, 0), 16.0)}  # -X bends -Y toward +Z (forward -> body:10)

        # Case 1: ONE shared GUID (no look.female)
        mod1 = self.make_mod("two_one_guid")
        _strand_gltf(mod1 / "models/shared.glb", [], ["j17_Head", "h0", "h1", "h2", "ex0", "ex1"], world_pos_own=own_world, multi_weight=True)
        _rest_pose_gltf(mod1 / "models/m_rest.glb", world_pos_own=own_world, extra_rot=male_rot)
        _rest_pose_gltf(mod1 / "models/f_rest.glb", world_pos_own=own_world, extra_rot=female_rot)
        (mod1 / "blocks/h.json").write_text(json.dumps({
            "boneSets": {
                "dual": {
                    "model": "models/shared.glb",
                    "rest": "models/m_rest.glb",
                    "strands": [
                        {"rootJoint": "h0", "tipJoint": "h2", "preset": "hair"},
                        {"rootJoint": "ex0", "tipJoint": "ex1", "preset": "frontLock"},
                    ],
                    "female": {
                        "rest": "models/f_rest.glb",
                        # ex0..ex1 hangs in no strand on female: keeps its rest pose there!
                        "strands": [{"rootJoint": "h0", "tipJoint": "h2", "preset": "hair", "bendStiffness": [18, 12, 8]}],
                    },
                }
            },
            "hair": {"dual_one": {"look": {"model": "models/shared.glb", "bones": "dual", "materials": {"*": fakegame.MATERIAL}}}},
        }))
        cp1 = mod1 / "assets/cook.json"
        cp1.write_text(json.dumps({"format": 1, "tool": "modelcook", "mod": MOD, "out": "cooked", "steps": []}))
        rep1 = recipe.run(cp1, self.k_client, self.types, update_manifest=True, cache=False)
        self.assertTrue(rep1["ok"], rep1)

        kb1 = _decode_kst1((mod1 / "assets/cooked/dual.kbones").read_bytes())
        self.assertEqual(len(kb1["bodies"]), 2)
        self.assertEqual(len(kb1["routes"]), 1)
        # Body 0 gets rear support 9; Body 1 (female) gets side support 10 from its own resting pose!
        self.assertEqual((kb1["bodies"][0]["strands"][0]["support_kind"], kb1["bodies"][0]["strands"][0]["support_index"]), (2, 9))
        self.assertEqual((kb1["bodies"][1]["strands"][0]["support_kind"], kb1["bodies"][1]["strands"][0]["support_index"]), (2, 10))
        self.assertEqual(len(kb1["bodies"][0]["strands"]), 2)
        self.assertEqual(len(kb1["bodies"][1]["strands"]), 1)
        self.assertAlmostEqual(kb1["bodies"][1]["strands"][0]["settings"][0], 18.0, places=5)
        bs_rep1 = next(st for st in rep1["steps"] if st.get("op") == "boneSet")
        self.assertEqual(bs_rep1["bodies"], 2)
        self.assertEqual(bs_rep1["strands"][0]["support"], "body:9 (rear)")
        self.assertEqual(bs_rep1["female"]["strands"][0]["support"], "body:10 (side)")

        # Single shared REST model matches companion at body 0's resting pose to < 0.1 mm
        ht = self.types.get(HIERARCHY)["hash"]
        skel1 = Decoder(self.types, max_array=1 << 26).decode(ht, (mod1 / "assets/cooked/dual.skeleton").read_bytes())
        player_val = TB.player_value()
        comp_guid1 = kb1["routes"][0][1]
        comp_stem1 = ST.companion_stem("models_shared", comp_guid1)
        _, v_rest1, _ = _lbs_vertices(self.types, (mod1 / "assets/cooked/models_shared.bin").read_bytes(),
                                      (mod1 / "assets/cooked/models_shared.blob").read_bytes(), player_val)
        _, v_comp1_m, _ = _lbs_vertices(self.types, (mod1 / f"assets/cooked/{comp_stem1}.bin").read_bytes(),
                                        (mod1 / f"assets/cooked/{comp_stem1}.blob").read_bytes(), skel1, own_local_override=kb1["bodies"][0]["rest"])
        _, v_comp1_f, _ = _lbs_vertices(self.types, (mod1 / f"assets/cooked/{comp_stem1}.bin").read_bytes(),
                                        (mod1 / f"assets/cooked/{comp_stem1}.blob").read_bytes(), skel1, own_local_override=kb1["bodies"][1]["rest"])
        self.assertLess(max(math.dist(a, b) for a, b in zip(v_rest1, v_comp1_m)), 1e-4)
        self.assertGreater(max(math.dist(a, b) for a, b in zip(v_comp1_m, v_comp1_f)), 0.10)

        # Case 2: TWO bodies with THEIR OWN GUIDs (`look.model` + `look.female`)
        mod2 = self.make_mod("two_own_guids")
        _strand_gltf(mod2 / "models/hair_m.glb", [], ["j17_Head", "h0", "h1", "h2", "ex0", "ex1"], world_pos_own=own_world, multi_weight=True)
        _strand_gltf(mod2 / "models/hair_f.glb", [], ["j17_Head", "h0", "h1", "h2", "ex0", "ex1"], world_pos_own=own_world, multi_weight=True)
        _rest_pose_gltf(mod2 / "models/m_rest.glb", world_pos_own=own_world, extra_rot=male_rot)
        _rest_pose_gltf(mod2 / "models/f_rest.glb", world_pos_own=own_world, extra_rot=female_rot)
        (mod2 / "blocks/h.json").write_text(json.dumps({
            "boneSets": {
                "dual2": {
                    "model": "models/hair_m.glb",
                    "rest": "models/m_rest.glb",
                    "strands": [{"rootJoint": "h0", "tipJoint": "h2", "preset": "hair"}],
                    "female": {"rest": "models/f_rest.glb"},  # inherits strands, recomputes support from female rest!
                }
            },
            "hair": {"dual_two": {"look": {
                "model": "models/hair_m.glb",
                "female": "models/hair_f.glb",
                "bones": "dual2",
                "materials": {"*": fakegame.MATERIAL},
            }}},
        }))
        cp2 = mod2 / "assets/cook.json"
        cp2.write_text(json.dumps({"format": 1, "tool": "modelcook", "mod": MOD, "out": "cooked", "steps": []}))
        rep2 = recipe.run(cp2, self.k_client, self.types, update_manifest=True, cache=False)
        self.assertTrue(rep2["ok"], rep2)

        kb2 = _decode_kst1((mod2 / "assets/cooked/dual2.kbones").read_bytes())
        self.assertEqual(len(kb2["bodies"]), 2)
        self.assertEqual(len(kb2["routes"]), 2)
        self.assertEqual((kb2["bodies"][0]["strands"][0]["support_kind"], kb2["bodies"][0]["strands"][0]["support_index"]), (2, 9))
        self.assertEqual((kb2["bodies"][1]["strands"][0]["support_kind"], kb2["bodies"][1]["strands"][0]["support_index"]), (2, 10))

        skel2 = Decoder(self.types, max_array=1 << 26).decode(ht, (mod2 / "assets/cooked/dual2.skeleton").read_bytes())
        m_src = derive(MOD, "model", "models/hair_m")
        f_src = derive(MOD, "model", "models/hair_f")
        m_comp_stem = ST.companion_stem("models_hair_m", ST.companion_guid(MOD, m_src, "dual2"))
        f_comp_stem = ST.companion_stem("models_hair_f", ST.companion_guid(MOD, f_src, "dual2"))

        _, vm_rest, _ = _lbs_vertices(self.types, (mod2 / "assets/cooked/models_hair_m.bin").read_bytes(),
                                      (mod2 / "assets/cooked/models_hair_m.blob").read_bytes(), player_val)
        _, vm_comp, _ = _lbs_vertices(self.types, (mod2 / f"assets/cooked/{m_comp_stem}.bin").read_bytes(),
                                      (mod2 / f"assets/cooked/{m_comp_stem}.blob").read_bytes(), skel2, own_local_override=kb2["bodies"][0]["rest"])
        _, vf_rest, _ = _lbs_vertices(self.types, (mod2 / "assets/cooked/models_hair_f.bin").read_bytes(),
                                      (mod2 / "assets/cooked/models_hair_f.blob").read_bytes(), player_val)
        _, vf_comp, _ = _lbs_vertices(self.types, (mod2 / f"assets/cooked/{f_comp_stem}.bin").read_bytes(),
                                      (mod2 / f"assets/cooked/{f_comp_stem}.blob").read_bytes(), skel2, own_local_override=kb2["bodies"][1]["rest"])
        self.assertLess(max(math.dist(a, b) for a, b in zip(vm_rest, vm_comp)), 1e-4)
        self.assertLess(max(math.dist(a, b) for a, b in zip(vf_rest, vf_comp)), 1e-4)
        # Male REST and female REST models genuinely differ by > 100 mm!
        self.assertGreater(max(math.dist(a, b) for a, b in zip(vm_rest, vf_rest)), 0.10)

        # An explicit recipe for the female file still produces the same resting vertices.
        female_blob = mod2 / "assets/cooked/models_hair_f.blob"
        before = female_blob.read_bytes()
        original = cp2.read_text()
        explicit = json.loads(original)
        explicit["steps"] = [{"op": "worn", "model": "models/hair_f.glb", "bones": "dual2",
                              "materials": {"*": fakegame.MATERIAL}}]
        cp2.write_text(json.dumps(explicit))
        self.assertTrue(recipe.run(cp2, self.k_client, self.types, update_manifest=True, cache=False)["ok"])
        self.assertEqual(before, female_blob.read_bytes())
        cp2.write_text(original)
        self.assertTrue(recipe.run(cp2, self.k_client, self.types, update_manifest=True, cache=False)["ok"])

        # Female omitting `rest` (only `female.strands`) inherits body 0's resting pose
        s_fstrands = BS.read(mod2 / "models/hair_m.glb", self.player, MOD, "fstr",
                             strands=[{"rootJoint": "h0", "tipJoint": "h2", "preset": "hair"}],
                             rest=mod2 / "models/m_rest.glb",
                             female={"strands": [{"rootJoint": "h0", "tipJoint": "h2", "preset": "braid"}]},
                             where="s")
        self.assertEqual(len(s_fstrands.bodies), 2)
        self.assertEqual(s_fstrands.bodies[0].rest_local, s_fstrands.bodies[1].rest_local)
        self.assertEqual(s_fstrands.bodies[1].strands[0].preset, "braid")

        # Server cook produces matching manifest and .kbones for the 2-body female-variant mod
        man2_client = (mod2 / "assets/assets.json").read_text()
        kb2_client = (mod2 / "assets/cooked/dual2.kbones").read_bytes()
        rep2_srv = recipe.run(cp2, self.k_server, self.types, update_manifest=False)
        self.assertTrue(rep2_srv["ok"], rep2_srv)
        self.assertEqual((mod2 / "assets/cooked/dual2.kbones").read_bytes(), kb2_client)
        self.assertEqual((mod2 / "assets/assets.json").read_text(), man2_client)

        # needs_cook tracks rest and female.rest glTF edits!
        self.assertFalse(recipe.needs_cook(cp2))
        _rest_pose_gltf(mod2 / "models/f_rest.glb", world_pos_own=own_world, extra_rot={"h0": TB.quat((1, 0, 0), 20.0)})
        self.assertTrue(recipe.needs_cook(cp2))

    def test_float32_rotation_does_not_hide_a_forgotten_pose(self):
        mod = self.make_mod("same")
        q = [CH.f32(v) for v in TB.quat((1, 0, 0), 90)]
        own = [("a", "j17_Head", {"rotation": q}), ("b", "a", (0, -0.07, 0))]
        model = _rest_pose_gltf(mod / "models/a.gltf", own)
        spec = [{"rootJoint": "a", "tipJoint": "b"}]
        for angle, same in ((0, True), (0.009, True), (0.011, False)):
            rest = _rest_pose_gltf(mod / "models/rest.gltf", own, extra_rot={"b": TB.quat((1, 0, 0), angle)})
            s = BS.read(model, self.player, MOD, "a", strands=spec, rest=rest, where="boneSets.a")
            with self.subTest(angle=angle):
                self.assertEqual(any("same pose" in w for w in s.warnings), same)

    def test_female_pose_follows_the_cooked_guid(self):
        mod = self.make_mod("roles")
        for file in ("base.glb", "other.glb"):
            (mod / "models" / file).touch()
        path = mod / "assets/cook.json"
        female = "models/other.glb"
        look = {"model": "models/base.glb", "female": female, "bones": "a", "materials": {"*": "first"}}
        blocks = {
            "boneSets": {"a": {"model": look["model"], "strands": [{"rootJoint": "a", "tipJoint": "b"}],
                                "female": {"rest": "models/rest.glb"}}},
            "hair": {"first": {"look": look}},
        }

        def roles(steps):
            (mod / "blocks/h.json").write_text(json.dumps(blocks))
            doc = recipe.load(path, given={"format": 1, "steps": steps})
            return [(bool(s.get("look")), bool(s.get("femaleBody"))) for s in doc["steps"]
                    if s["op"] == "worn" and s["model"] == female]

        explicit = [{"op": "worn", "model": female, "bones": "a"}]
        with self.subTest("explicit recipe for female GUID"):
            self.assertEqual(roles(explicit), [(False, True)])
        blocks["hair"]["second"] = {"look": {"model": female, "bones": "a", "materials": {"*": "second"}}}
        with self.subTest("different materials create separate GUIDs"):
            self.assertEqual(roles([]), [(False, True), (True, False)])
        blocks["hair"]["second"]["look"]["materials"] = look["materials"]
        with self.subTest("shared GUID"):
            self.assertEqual(roles([]), [(False, False)])
            self.assertEqual(roles(explicit), [(False, False)])

    def test_recipe_error_names_file_set_and_field(self):
        path = self.make_mod("message") / "assets/cook.json"
        with self.assertRaisesRegex(recipe.RecipeError, r"cook\.json.*mane.*strands\[0\]\.damping"):
            recipe.load(path, given={"format": 1, "steps": [{"op": "boneSet", "name": "mane", "model": "mane.glb",
                         "strands": [{"rootJoint": "a", "tipJoint": "b", "damping": 70}]}]})

    def test_broken_or_foreign_rest_names_the_field_once(self):
        mod = self.make_mod("foreign")
        own = [("a", "j17_Head", (0, 0, 0)), ("b", "a", (0, -0.05, 0))]
        model = _strand_gltf(mod / "models/a.glb", own, ["a", "b"])
        rest = _rest_pose_gltf(mod / "models/rest.gltf", [*own, ("extra", "a", (0.1, 0, 0))])

        def read():
            return BS.read(model, self.player, MOD, "a", strands=[{"rootJoint": "a", "tipJoint": "b"}],
                           female={"rest": rest}, where="blocks/x.json: boneSets.a")

        with self.subTest("extra"), self.assertRaisesRegex(BS.BoneSetError, "female.rest.*extra"):
            read()
        with self.subTest("cut"), mock.patch.object(G, "_load", side_effect=[G._load(model), G.GltfError(
                "rest.gltf is cut off: copy or export the model again")]):
            with self.assertRaisesRegex(BS.BoneSetError, "female.rest.*rest.gltf is cut off") as err:
                read()
            self.assertEqual(str(err.exception).count("rest.gltf"), 1)
        rest.write_text(json.dumps({"nodes": [], "skins": [{"joints": None}]}))
        with self.subTest("joints"), self.assertRaisesRegex(BS.BoneSetError, "female.rest.*rest.gltf.*joints"):
            read()

    def test_bad_route_cannot_reach_the_strand_file(self):
        mod = self.make_mod("routes")
        model = _strand_gltf(mod / "models/a.glb", [("a", "j17_Head", (0, 0, 0)), ("b", "a", (0, -0.05, 0))], ["a", "b"])
        s = BS.read(model, self.player, MOD, "a", strands=[{"rootJoint": "a", "tipJoint": "b"}], where="boneSets.a")
        zero = "00000000-0000-0000-0000-000000000000"
        for src, dest in ((zero, PLAYER), (PLAYER, zero), (PLAYER, PLAYER)):
            with self.subTest(src=src, dest=dest), self.assertRaises(BS.BoneSetError):
                s.add_route(src, dest)

    def test_rest_cannot_collapse_a_short_link_or_move_a_joint_out_of_range(self):
        mod = self.make_mod("short")
        own = [("a", "j17_Head", (0, 0, 0)), ("b", "a", (0, -0.0005, 0))]
        spec = [{"rootJoint": "a", "tipJoint": "b"}]
        model = _strand_gltf(mod / "models/a.glb", own, ["a", "b"])
        for y in (0, math.nan):
            rest = _rest_pose_gltf(mod / "models/rest.gltf", [own[0], ("b", "a", (0, y, 0))])
            with self.subTest(y=y), self.assertRaisesRegex(BS.BoneSetError, "female.rest"):
                BS.read(model, self.player, MOD, "a", strands=spec, female={"rest": rest}, where="boneSets.a")
        far = _rest_pose_gltf(mod / "models/far.gltf", [("a", "j17_Head", (0, 101, 0)), own[1]])
        with self.assertRaisesRegex(BS.BoneSetError, "100 m"):
            BS.read(far, self.player, MOD, "a", strands=spec, where="boneSets.a")

    def test_scaled_rest_collider_uses_both_ends_and_names_the_field(self):
        mod = self.make_mod("scale")
        own = [("a", "j17_Head", (0, 0, 0)), ("b", "a", (0, -0.05, 0)), ("pin", "j17_Head", (0, 0, 0))]
        model = _strand_gltf(mod / "models/a.glb", own, ["a", "b"])
        end = dict(joint="pin", x=0, y=0, z=0, radius=0.5)
        for scale, col, reason in (
            (19, dict(type="sphere", **end), "not at scale 1"),
            (20, dict(type="sphere", **end), r"colliders\[0\].*radius.*10 m"),
            (38, dict(type="capsule", a=end, b=dict(end, joint="j17", y=0.2)), "not at scale 1"),
            (39, dict(type="capsule", a=end, b=dict(end, joint="j17", y=0.2)), r"colliders\[0\].*radius.*10 m"),
        ):
            rest = _rest_pose_gltf(mod / "models/rest.gltf", own, own_scale={"pin": (scale, 1, 1)})
            spec = [{"rootJoint": "a", "tipJoint": "b", "colliders": [col]}]
            with self.subTest(scale=scale), self.assertRaisesRegex(BS.BoneSetError, reason):
                BS.read(model, self.player, MOD, "a", strands=spec, female={"rest": rest}, where="boneSets.a")

    def test_rest_and_female_refusals(self):
        mod = self.make_mod("rest_refuse")
        own_world = [
            ("h0", "j17_Head", (0.04, 1.66, -0.05)),
            ("h1", "h0", (0.04, 1.56, -0.05)),
            ("h2", "h1", (0.04, 1.46, -0.05)),
        ]
        bind_path = _strand_gltf(mod / "models/bind.glb", [], ["j17_Head", "h0", "h1", "h2"], world_pos_own=own_world)
        ok_rest = _rest_pose_gltf(mod / "models/ok_rest.glb", world_pos_own=own_world, extra_rot={"h0": TB.quat((-1, 0, 0), 20.0)})

        # 1. rest/female without strands, and rest/female with swing
        with self.assertRaisesRegex(BS.BoneSetError, "only for bone sets with strands"):
            BS.read(bind_path, self.player, MOD, "r1", rest=ok_rest, where="s")
        with self.assertRaisesRegex(BS.BoneSetError, "cannot be used with swing"):
            BS.read(bind_path, self.player, MOD, "r2", swing=[{"rootJoint": "h0", "tipJoint": "h2"}], rest=ok_rest, where="s")
        with self.assertRaisesRegex(BS.BoneSetError, "only for bone sets with strands"):
            BS.read(bind_path, self.player, MOD, "r3", female={"rest": ok_rest}, where="s")
        with self.assertRaisesRegex(BS.BoneSetError, "cannot be used with swing"):
            BS.read(bind_path, self.player, MOD, "r4", swing=[{"rootJoint": "h0", "tipJoint": "h2"}], female={"rest": ok_rest}, where="s")
        with self.assertRaisesRegex(BS.BoneSetError, "list at least one strand"):
            BS.read(bind_path, self.player, MOD, "r5", strands=[{"rootJoint": "h0", "tipJoint": "h2"}], female={"strands": []}, where="s")
        with self.assertRaisesRegex(BS.BoneSetError, "not a field here"):
            BS.read(bind_path, self.player, MOD, "r6", strands=[{"rootJoint": "h0", "tipJoint": "h2"}], female={"bogus": 1}, where="s")
        with self.assertRaisesRegex(BS.BoneSetError, "not in the mod's folder"):
            BS.read(bind_path, self.player, MOD, "r7", strands=[{"rootJoint": "h0", "tipJoint": "h2"}], rest=mod / "models/missing.glb", where="s")

        # 2. Missing own bone in rest file
        miss_rest = _rest_pose_gltf(mod / "models/miss.glb", world_pos_own=own_world[:2])
        with self.assertRaisesRegex(BS.BoneSetError, r"missing own bone.*'h2'"):
            BS.read(bind_path, self.player, MOD, "r8", strands=[{"rootJoint": "h0", "tipJoint": "h2"}], rest=miss_rest, where="s")

        # 3. Changed parent in rest file (h2 hangs on h0 instead of h1)
        bad_parent = _rest_pose_gltf(mod / "models/bad_par.glb", world_pos_own=[
            own_world[0], own_world[1], ("h2", "h0", (0.04, 1.46, -0.05)),
        ])
        with self.assertRaisesRegex(BS.BoneSetError, r"bone 'h2' hangs on 'h0'.*hangs on 'h1'"):
            BS.read(bind_path, self.player, MOD, "r9", strands=[{"rootJoint": "h0", "tipJoint": "h2"}], rest=bad_parent, where="s")

        # 4. Link length differs > 1 mm via translation (1.5 mm refused; 0.5 mm accepted)
        stretch_1_5 = _rest_pose_gltf(mod / "models/stretch15.glb", world_pos_own=[
            own_world[0], ("h1", "h0", (0.04, 1.5585, -0.05)), ("h2", "h1", (0.04, 1.4585, -0.05)),
        ])
        with self.assertRaisesRegex(BS.BoneSetError, r"differs by 1\.5 mm.*limit 1 mm"):
            BS.read(bind_path, self.player, MOD, "r10", strands=[{"rootJoint": "h0", "tipJoint": "h2"}], rest=stretch_1_5, where="s")
        stretch_0_5 = _rest_pose_gltf(mod / "models/stretch05.glb", world_pos_own=[
            own_world[0], ("h1", "h0", (0.04, 1.5595, -0.05)), ("h2", "h1", (0.04, 1.4595, -0.05)),
        ])
        self.assertEqual(len(BS.read(bind_path, self.player, MOD, "r10_ok", strands=[{"rootJoint": "h0", "tipJoint": "h2"}], rest=stretch_0_5, where="s").bodies), 1)

        # 5. Link length differs > 1 mm via scale on parent bone, and leaf bone scale != 1
        scaled_parent = _rest_pose_gltf(mod / "models/scaled_p.glb", world_pos_own=own_world, own_scale={"h0": (1.05, 1.05, 1.05)})
        with self.assertRaisesRegex(BS.BoneSetError, r"limit 1 mm|not at scale 1"):
            BS.read(bind_path, self.player, MOD, "r11", strands=[{"rootJoint": "h0", "tipJoint": "h2"}], rest=scaled_parent, where="s")
        scaled_leaf = _rest_pose_gltf(mod / "models/scaled_l.glb", world_pos_own=own_world, own_scale={"h2": (1.05, 1.05, 1.05)})
        with self.assertRaisesRegex(BS.BoneSetError, r"not at scale 1"):
            BS.read(bind_path, self.player, MOD, "r12", strands=[{"rootJoint": "h0", "tipJoint": "h2"}], rest=scaled_leaf, where="s")

        # 6. Player bone moved > 2 mm in rest file (refused as error, NOT warning!)
        moved_player = _rest_pose_gltf(mod / "models/moved_p.glb", world_pos_own=own_world, player_shift={17: (0.0, 0.005, 0.0)})
        with self.assertRaisesRegex(BS.BoneSetError, r"more than 2 mm"):
            BS.read(bind_path, self.player, MOD, "r13", strands=[{"rootJoint": "h0", "tipJoint": "h2"}], rest=moved_player, where="s")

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

        # With bent rest pose + female body: Python and compiled mode produce identical bytes across all files
        seg = 0.060444
        own_w = [
            ("h0", "j17_Head", (0.04, 1.66, -0.05)),
            ("h1", "h0", (0.04, 1.66 - seg, -0.05)),
            ("h2", "h1", (0.04, 1.66 - 2 * seg, -0.05)),
            ("h3", "h2", (0.04, 1.66 - 3 * seg, -0.05)),
        ]
        by_mode_rest = {}
        for label, env_val in (("py", ""), ("rust", CM.EXE)):
            mod = self.make_mod(f"cmpr_{label}")
            _strand_gltf(mod / "models/hm.glb", [], ["j17_Head", "h0", "h1", "h2", "h3"], world_pos_own=own_w, morphs=True, multi_weight=True)
            _strand_gltf(mod / "models/hf.glb", [], ["j17_Head", "h0", "h1", "h2", "h3"], world_pos_own=own_w, morphs=True, multi_weight=True)
            _rest_pose_gltf(mod / "models/mr.glb", world_pos_own=own_w, extra_rot={"h0": TB.quat((-1, 0, 0), 20.0)})
            _rest_pose_gltf(mod / "models/fr.glb", world_pos_own=own_w, extra_rot={"h0": TB.quat((1, 0, 0), 15.0)})
            (mod / "blocks/h.json").write_text(json.dumps({
                "boneSets": {"rset": {
                    "model": "models/hm.glb",
                    "rest": "models/mr.glb",
                    "strands": [{"rootJoint": "h0", "tipJoint": "h3", "preset": "hair"}],
                    "female": {"rest": "models/fr.glb", "strands": [{"rootJoint": "h0", "tipJoint": "h3", "preset": "layeredHair"}]},
                }},
                "hair": {"dual": {"look": {"model": "models/hm.glb", "female": "models/hf.glb", "bones": "rset", "materials": {"*": fakegame.MATERIAL}}}},
            }))
            cp = mod / "assets/cook.json"
            cp.write_text(json.dumps({"format": 1, "tool": "modelcook", "mod": MOD, "out": "cooked", "steps": []}))
            with mock.patch.dict("os.environ", KILN_COOK_MODELS=env_val):
                rep = recipe.run(cp, self.k_client, self.types, update_manifest=True, cache=False)
            self.assertTrue(rep["ok"], rep)
            cooked = mod / "assets/cooked"
            by_mode_rest[label] = {
                p.name: p.read_bytes()
                for p in sorted(cooked.iterdir())
                if p.suffix in (".bin", ".blob", ".kbones", ".skeleton") or p.name.endswith(".model.json")
            }
        self.assertEqual(set(by_mode_rest["py"]), set(by_mode_rest["rust"]))
        for name in by_mode_rest["py"]:
            self.assertEqual(by_mode_rest["py"][name], by_mode_rest["rust"][name], f"rest+female mismatch in {name}")


if __name__ == "__main__":
    unittest.main()
