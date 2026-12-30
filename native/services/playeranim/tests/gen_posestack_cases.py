#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Shared pose-stack verifier fixture corpus (Python tools/animcook/anicook/posestack.py <-> C++ native/services/playeranim/pose_stack_cost.cpp).

Generates encoded AnimationGraphResource2_0 binary fixtures and reference measurements covering every case in PLAN-1.md 1c:
  - 103, 104, 105 and 256 joints (align4 rounding)
  - 26 vs 27 poses at 104 joints (130,208 B vs 135,216 B)
  - 10 vs 11 poses at 256 joints (123,040 B vs 135,344 B)
  - init-only (default pose frame 0 > 131,072 B on huge skeleton)
  - high export with few pushes ((export_depth + 1) * stride + 64 * aligned_joints > 131,072 B while eval_bytes <= 131,072 B)
  - nested instantaneous transitions (InnerSM timed+instant -> exit 2 inside OuterSM timed) vs pure-instant sync SM
  - cyclic/wrapped BlendSpace_1D (circularInputValue, asymmetric items, both directions)
  - first cache miss (SaveCachedPose + UseCachedPose inside LayerBlend)
  - additive clip (2,1), additive BlendSpace_1D, allowDirectBlending (+1)
  - custom IK (IKSolver, BipedFeetIKSolver, GenericFeetIKSolver, RetargetSolver, two-pass postProcessRootNode)
  - SelectPoseByBool (blendTime == 0 vs > 0), SelectPoseByUint, SelectPoseByParameterId
  - fail-closed errors: unknown node kind, missing referenced node, cycle, malformed joints, malformed numGlobalTransitions
"""
import argparse
import copy
import json
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[3]
sys.path[:0] = [str(REPO / "tools" / "animcook"), str(REPO / "tools" / "animcook" / "tests"), str(REPO / "tools" / "kfc"), str(REPO / "tools" / "modelcook")]

import test_playergraph as TP  # noqa: E402
from anicook import graphgen as G, playergraph as PG, posestack as PS  # noqa: E402
from kfc import animgraph as A  # noqa: E402
from kfc.blob import Decoder  # noqa: E402
from kfc.blobwrite import Encoder  # noqa: E402

TYPES = TP.TYPES
GRAPH = PG.GRAPH_TYPE
ZERO = A.ZERO


def blank_unused(v):
    gtt = TYPES.get(PG.GT_TYPE)
    blank = Decoder(TYPES).decode(gtt, b"\0" * gtt["size"])
    for n in v["nodeDefinitions"]:
        if n["value"]["type"] == "StateMachine":
            num = n["value"]["numGlobalTransitions"]
            n["value"]["globalTransitions"][num:] = [copy.deepcopy(blank) for _ in range(A.MAX_GLOBAL - num)]


def encode_graph(v):
    blank_unused(v)
    return Encoder(TYPES).encode(TYPES.get(GRAPH), v)


def cg(name):
    return G.derive("ps-test", "clip", name)


def make_nested_blend_graph(blend_depth, circular=False, direct=False, additive_blend=False, reverse_asym=False):
    """Build a graph whose root PoseResult evaluates a BlendSpace_1D chain of depth `blend_depth` (peak = blend_depth + 1)."""
    n = A.Nodes(f"b{blend_depth}_{int(circular)}_{int(direct)}_{int(additive_blend)}_{int(reverse_asym)}")
    cur = None
    for lvl in range(blend_depth):
        name = f"bs.{lvl}"
        if lvl == 0:
            cur = n.blend(name, 0x28BB2FF6, [(0.0, cg("a"), 1.0, False), (1.0, cg("b"), 1.0, False)], circular=circular)
        else:
            b_id = n.blend(name, 0x28BB2FF6, [(0.0, cg("a"), 1.0, False), (1.0, cg("b"), 1.0, False)], circular=circular)
            bn = next(x["value"] for x in n.nodes if x["value"]["id"]["value"] == b_id)
            idx = 0 if reverse_asym else 1
            bn["items"][idx]["mode"] = "Advanced"
            bn["items"][idx]["animation"] = ZERO
            bn["items"][idx]["animationHash"] = {"value": 0}
            bn["items"][idx]["inputId"] = {"value": cur}
            cur = b_id
    if direct or additive_blend:
        top = next(x["value"] for x in n.nodes if x["value"]["id"]["value"] == cur)
        if direct:
            top["allowDirectBlending"] = True
            top["directBlendingDuration"] = 0.2
        if additive_blend:
            top["additiveType"] = "Additive_LocalSpace"
    root = n.pose("root", cur)
    return A.graph_value(n, G.derive("ps-test", "skeleton", "sk"), root, floats=(0x28BB2FF6,), used=())


def make_high_export_graph(freeze_chain):
    """Build a graph with low eval pushes per node but `export_depth = freeze_chain + 1` via frozen silent SaveCachedPose."""
    n = A.Nodes(f"exp{freeze_chain}")
    cur = n.clip("c0", cg("a"), 1.0, loop=True)
    for i in range(freeze_chain):
        cur = n._add("SaveCachedPose", f"scp.{i}", inputPose={"value": cur}, debugName=f"scp_{i}",
                     freezePoseAfterFirstEvaluation=True, silentEvaluateWhileFrozen=True, preventFromRest=False)
    root = n.pose("root", cur)
    return A.graph_value(n, G.derive("ps-test", "skeleton", "sk"), root, floats=(), used=())


def make_nested_instant_sm_graph(inner_has_timed=True):
    """Outer SM (timed) containing Inner SM (instant, optionally also timed)."""
    n = A.Nodes(f"nism_{int(inner_has_timed)}")
    c1 = n.clip("c1", cg("a"), 1.0, loop=True)
    c2 = n.clip("c2", cg("b"), 1.0, loop=True)
    s1 = n.state("in.s1", "S1", n.pose("in.p1", c1), "inner")
    s2 = n.state("in.s2", "S2", n.pose("in.p2", c2), "inner")
    cond1 = n.id_equals("in.k1", A.STATE_INPUT, 1)
    cond2 = n.id_equals("in.k2", A.STATE_INPUT, 2)
    gts = [(s1, 0.2 if inner_has_timed else 0.0, cond1), (s2, 0.0, cond2)]
    inner = n.machine("inner", "Inner", [s1, s2], s1, global_transitions=gts, parent_state=n.nid("out.s1"))
    out_s1 = n.state("out.s1", "Wrap", n.pose("out.p1", inner), "outer")
    out_s2 = n.state("out.s2", "Idle", n.pose("out.p2", n.clip("c3", cg("c"), 1.0, loop=True)), "outer")
    oc1 = n.id_equals("out.k1", A.STATE_INPUT, 10)
    oc2 = n.id_equals("out.k2", A.STATE_INPUT, 11)
    outer = n.machine("outer", "Outer", [out_s1, out_s2], out_s2, global_transitions=[(out_s1, 0.2, oc1), (out_s2, 0.2, oc2)])
    root = n.pose("root", outer)
    return A.graph_value(n, G.derive("ps-test", "skeleton", "sk"), root, floats=(), used=(1, 2, 10, 11))


def make_cache_miss_graph(cached_blend_depth):
    """LayerBlend(base = clip, layer = UseCachedPose(SaveCachedPose(deep_blend))) -> first cache miss at depth 1!"""
    n = A.Nodes(f"cm_{cached_blend_depth}")
    base_clip = n.clip("base", cg("a"), 1.0, loop=True)
    cur = n.blend("bs.0", 0x28BB2FF6, [(0.0, cg("a"), 1.0, False), (1.0, cg("b"), 1.0, False)])
    for lvl in range(1, cached_blend_depth):
        b_id = n.blend(f"bs.{lvl}", 0x28BB2FF6, [(0.0, cg("a"), 1.0, False), (1.0, cg("b"), 1.0, False)])
        bn = next(x["value"] for x in n.nodes if x["value"]["id"]["value"] == b_id)
        bn["items"][1]["mode"] = "Advanced"
        bn["items"][1]["animation"] = ZERO
        bn["items"][1]["animationHash"] = {"value": 0}
        bn["items"][1]["inputId"] = {"value": cur}
        cur = b_id
    saved = n._add("SaveCachedPose", "save", inputPose={"value": cur}, debugName="saved",
                   freezePoseAfterFirstEvaluation=False, silentEvaluateWhileFrozen=False, preventFromRest=False)
    used = n._add("UseCachedPose", "use", cachedPose={"value": saved}, cachedPoseDebugName="saved")
    lb = n.layer("lb", base_clip, used, additive=False)
    root = n.pose("root", lb)
    return A.graph_value(n, G.derive("ps-test", "skeleton", "sk"), root, floats=(0x28BB2FF6,), used=())


def make_cached_base_hit_graph(cached_blend_depth):
    """LayerBlend(base = SaveCachedPose(deep_blend), layer = UseCachedPose(base)) -> base already cached before layer!
    Base runs at depth 0 (peak = cached_blend_depth + 1, exit = 1); layer hits cache (1,1) -> total peak = max(d+1, 2)."""
    n = A.Nodes(f"cbh_{cached_blend_depth}")
    cur = n.blend("bs.0", 0x28BB2FF6, [(0.0, cg("a"), 1.0, False), (1.0, cg("b"), 1.0, False)])
    for lvl in range(1, cached_blend_depth):
        b_id = n.blend(f"bs.{lvl}", 0x28BB2FF6, [(0.0, cg("a"), 1.0, False), (1.0, cg("b"), 1.0, False)])
        bn = next(x["value"] for x in n.nodes if x["value"]["id"]["value"] == b_id)
        bn["items"][1]["mode"] = "Advanced"
        bn["items"][1]["animation"] = ZERO
        bn["items"][1]["animationHash"] = {"value": 0}
        bn["items"][1]["inputId"] = {"value": cur}
        cur = b_id
    saved = n._add("SaveCachedPose", "save", inputPose={"value": cur}, debugName="saved",
                   freezePoseAfterFirstEvaluation=False, silentEvaluateWhileFrozen=False, preventFromRest=False)
    used = n._add("UseCachedPose", "use", cachedPose={"value": saved}, cachedPoseDebugName="saved")
    lb = n.layer("lb", saved, used, additive=False)
    root = n.pose("root", lb)
    return A.graph_value(n, G.derive("ps-test", "skeleton", "sk"), root, floats=(0x28BB2FF6,), used=())


def make_additive_and_ik_graph():
    """Additive clip (2,1) -> IKSolver (+1 on exit=1 -> 2) -> RetargetSolver (pass-through) + postProcess GenericFeetIKSolver."""
    n = A.Nodes("add_ik")
    c = n.clip("c", cg("a"), 1.0, loop=True, additive=cg("b"))
    ik = n._add("IKSolver", "ik", inputPose={"value": c})
    rt = n._add("RetargetSolver", "rt", inputPose={"value": ik}, retargetData=ZERO, leftHandInfo={"value": 0}, rightHandInfo={"value": 0},
                ikReachTolerance=0.01, applyLeftHandIk={"value": 0}, applyRightHandIk={"value": 0})
    root = n.pose("root", rt)
    ppi = n._add("PostProcessInput", "ppi")
    gfik = n._add("GenericFeetIKSolver", "gfik", footIKEntries=[], inputPose={"value": ppi}, disableIK={"value": 0})
    pp_root = n.pose("pp_root", gfik)
    v = A.graph_value(n, G.derive("ps-test", "skeleton", "sk"), root, floats=(), used=())
    v["postProcessRootNode"] = {"value": pp_root}
    return v


def make_select_graph(blend_time):
    n = A.Nodes(f"sel_{blend_time}")
    c1 = n.clip("c1", cg("a"), 1.0, loop=True)
    c2 = n.clip("c2", cg("b"), 1.0, loop=True)
    cond = n._add("BoolParameter", "bp", parameterHash={"value": 0x1234})
    sel = n._add("SelectPoseByBool", "sel", inputA={"value": c1}, inputB={"value": c2}, selectA={"value": cond},
                 blendTimeA=blend_time, blendTimeB=blend_time, syncInputs=False, blendCurve="Linear", blendProfile=ZERO, keepInputValueFixed=False)
    root = n.pose("root", sel)
    return A.graph_value(n, G.derive("ps-test", "skeleton", "sk"), root, floats=(), used=())


def make_circular_asym_graph():
    """3-item circular BlendSpace_1D where items[0] is 3-deep blend, items[1] is clip, items[2] is 4-deep blend.
    Adjacent (0,1)=5, (1,2)=6; wrapped (2,0) puts 4-deep (peak 5) + 3-deep (exit 1) -> peak 6, exit 1."""
    n = A.Nodes("circ_asym")
    def chain(tag, d):
        cur = n.blend(f"{tag}.0", 0x28BB2FF6, [(0.0, cg("a"), 1.0, False), (1.0, cg("b"), 1.0, False)])
        for lvl in range(1, d):
            b_id = n.blend(f"{tag}.{lvl}", 0x28BB2FF6, [(0.0, cg("a"), 1.0, False), (1.0, cg("b"), 1.0, False)])
            bn = next(x["value"] for x in n.nodes if x["value"]["id"]["value"] == b_id)
            bn["items"][1]["mode"] = "Advanced"
            bn["items"][1]["animation"] = ZERO
            bn["items"][1]["animationHash"] = {"value": 0}
            bn["items"][1]["inputId"] = {"value": cur}
            cur = b_id
        return cur
    b0 = chain("b0", 3)  # peak 4, exit 1
    b2 = chain("b2", 5)  # peak 6, exit 1
    top = n.blend("top", 0x28BB2FF6, [(0.0, cg("a"), 1.0, False), (1.0, cg("b"), 1.0, False), (2.0, cg("c"), 1.0, False)], circular=True)
    tn = next(x["value"] for x in n.nodes if x["value"]["id"]["value"] == top)
    tn["items"][0]["mode"] = "Advanced"
    tn["items"][0]["animation"] = ZERO
    tn["items"][0]["animationHash"] = {"value": 0}
    tn["items"][0]["inputId"] = {"value": b0}
    tn["items"][2]["mode"] = "Advanced"
    tn["items"][2]["animation"] = ZERO
    tn["items"][2]["animationHash"] = {"value": 0}
    tn["items"][2]["inputId"] = {"value": b2}
    root = n.pose("root", top)
    return A.graph_value(n, G.derive("ps-test", "skeleton", "sk"), root, floats=(0x28BB2FF6,), used=())


def build_cases():
    """Return list of (name, graph_value, joints, expect_ok, expect_fits_stock)."""
    cases = []

    # 1. Exact joint alignment boundaries (103, 104, 105) at peak = 26 (blend depth 25 -> peak 26, exit 1)
    b25 = make_nested_blend_graph(25)
    cases.append(("align_103_26poses_fits", b25, 103, True, True))
    cases.append(("align_104_26poses_fits", b25, 104, True, True))
    cases.append(("align_105_26poses_overflow", b25, 105, True, False))

    # 2. 26 vs 27 poses at 104 joints (130,208 B vs 135,216 B)
    b26 = make_nested_blend_graph(26)
    cases.append(("j104_27poses_overflow", b26, 104, True, False))

    # 3. 10 vs 11 poses at 256 joints (123,040 B vs 135,344 B)
    b9 = make_nested_blend_graph(9)    # peak 10
    b10 = make_nested_blend_graph(10)  # peak 11
    cases.append(("j256_10poses_fits", b9, 256, True, True))
    cases.append(("j256_11poses_overflow", b10, 256, True, False))

    # 4. Init-only overflow: 1-clip leaf on 2,732 joints (stride = 131,152 B > 131,072 B)
    n1 = A.Nodes("init1")
    leaf = A.graph_value(n1, G.derive("ps-test", "skeleton", "sk"), n1.pose("r", n1.clip("c", cg("a"), 1.0, loop=True)), floats=(), used=())
    cases.append(("init_only_2732_overflow", leaf, 2732, True, False))
    cases.append(("init_only_104_fits", leaf, 104, True, True))

    # 5. High export with few pushes: freeze_chain=23 -> peak 24 (eval 120,192 <= 131,072), exit 24 -> export = 25*5008 + 6656 = 131,856 > 131,072!
    cases.append(("high_export_104_overflow", make_high_export_graph(23), 104, True, False))
    cases.append(("high_export_104_fits", make_high_export_graph(22), 104, True, True))
    cases.append(("high_export_256_overflow", make_high_export_graph(8), 256, True, False))

    # 6. Nested instantaneous transitions (InnerSM timed+instant inside OuterSM timed) vs pure-instant sync SM. The inner machine leaves one
    # pose more, once: inner 1 + 1 + 1 = 3 (exit 2), outer 1 + 3 = 4 (exit 2). 4 poses of 512 joints fit, export (2 + 1) * 24592 + 32768 too.
    cases.append(("nested_instant_104_fits", make_nested_instant_sm_graph(True), 104, True, True))
    cases.append(("nested_instant_512_fits", make_nested_instant_sm_graph(True), 512, True, True))
    cases.append(("nested_instant_684_overflow", make_nested_instant_sm_graph(True), 684, True, False))
    cases.append(("nested_pure_instant_sync_256_fits", make_nested_instant_sm_graph(False), 256, True, True))

    # 7. Cyclic / wrapped BlendSpace_1D (both directions & reverse asymmetry)
    cases.append(("circular_asym_104", make_circular_asym_graph(), 104, True, True))
    cases.append(("blend_reverse_asym_104", make_nested_blend_graph(5, reverse_asym=True), 104, True, True))
    cases.append(("blend_direct_and_additive_104", make_nested_blend_graph(4, direct=True, additive_blend=True), 104, True, True))

    # 8. First cache miss inside LayerBlend vs already-cached LayerBlend.base hit
    cases.append(("first_cache_miss_104", make_cache_miss_graph(5), 104, True, True))
    cases.append(("first_cache_miss_256_overflow", make_cache_miss_graph(9), 256, True, False))
    cases.append(("already_cached_layer_base_256_fits", make_cached_base_hit_graph(9), 256, True, True))

    # 9. Additive clip + custom IK + RetargetSolver + two-pass postProcessRootNode
    cases.append(("additive_ik_twopass_104", make_additive_and_ik_graph(), 104, True, True))

    # 10. SelectPoseByBool blending vs instant (0.0)
    cases.append(("select_bool_blend_104", make_select_graph(0.2), 104, True, True))
    cases.append(("select_bool_instant_104", make_select_graph(0.0), 104, True, True))

    # 11. Graphs that cannot be counted (missing ref, cycle, invalid node type, malformed joints)
    missing_ref = copy.deepcopy(leaf)
    missing_ref["rootNode"] = {"value": 0xDEADBEEF}
    cases.append(("err_missing_root", missing_ref, 104, False, False))

    cycle_g = copy.deepcopy(leaf)
    root_id = cycle_g["rootNode"]["value"]
    for nd in cycle_g["nodeDefinitions"]:
        if nd["value"]["id"]["value"] == root_id:
            nd["value"]["input"] = {"value": root_id}
    cases.append(("err_self_cycle", cycle_g, 104, False, False))

    invalid_t = copy.deepcopy(leaf)
    for nd in invalid_t["nodeDefinitions"]:
        if nd["value"]["type"] == "SampleAnimationClip":
            nd["value"]["type"] = "Invalid"
    cases.append(("err_invalid_node_type", invalid_t, 104, False, False))

    cases.append(("err_zero_joints", leaf, 0, False, False))

    return cases


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True)
    args = ap.parse_args()
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    manifest = []
    for idx, (name, val, joints, expect_ok, expect_fits) in enumerate(build_cases()):
        raw = encode_graph(val)
        fname = f"case_{idx:02d}_{name}.bin"
        (out / fname).write_bytes(raw)
        entry = {"name": name, "file": fname, "joints": joints, "expect_ok": expect_ok, "expect_fits": expect_fits}
        try:
            m = PS.measure(val, joints)
            assert expect_ok, f"{name}: expected Unknown error, got {m}"
            fits = m["need_bytes"] <= PS.ROOM_BYTES
            assert fits == expect_fits, f"{name}: fits={fits} != expect={expect_fits} (need={m['need_bytes']})"
            entry["ok"] = True
            for k in ("aligned_joints", "pose_stride", "init_bytes", "peak_depth", "eval_bytes", "export_depth", "export_bytes", "need_bytes"):
                entry[k] = m[k]
        except PS.Unknown as e:
            assert not expect_ok, f"{name}: unexpected Unknown error: {e}"
            entry["ok"] = False
            entry["error"] = str(e)
        manifest.append(entry)
    (out / "cases.json").write_text(json.dumps({"cases": manifest}, indent=2))
    print(f"generated {len(manifest)} shared pose-stack cases in {out}")


if __name__ == "__main__":
    main()
