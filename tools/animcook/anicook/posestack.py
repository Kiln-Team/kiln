# SPDX-License-Identifier: MIT
"""How much pose-stack scratch memory an animation graph needs at most on one creature while the game evaluates it, and whether it fits.

Proved on client (svn 27410447) and server (svn 27410843), matching native/services/playeranim/pose_stack_cost.cpp 1:1:
  - JointStackInit (C 0x920670 / S 0x758690) allocates 131,072 bytes (0x20000) and stores capacity = 0x20000; nothing in
    the animation evaluator reads stack->capacity.
  - Pose stride: aligned_joints = align_up(joints, 4); pose_stride = 48 * aligned_joints + 16.
  - Frame 0 default-pose copy inside JointStackInit fits within init_bytes = pose_stride.
  - PoseWorkerEval (C 0x94e57e / S 0x787c7e) and PoseSyncEval (C 0x94dbab / S 0x7872ab) evaluate pass 0 (rootNode) and
    pass 1 (postProcessRootNode, if non-zero) in separate JointStackInit..free spans starting at depth 0.
  - ExportJoints (C 0x92b3f0 / S 0x763ab0) writes 64 * aligned_joints bytes starting at buffer + (exit_depth + 1) * pose_stride,
    ending at export_bytes = (exit_depth + 1) * pose_stride + 64 * aligned_joints.
  - Total need_bytes = max over passes of max(init_bytes, peak_depth * pose_stride, export_bytes).
  - Node semantics (evalPoseNode C 0x92d910):
      * Leaves (EmptyOverridePose, EmptyAdditivePose, PostProcessInput): (1, 1).
      * SampleAnimationClip: (1, 1) when additiveType == None, else (2, 1) (clip + reference pose).
      * Pass-through (PoseResult, StateMachineState, Container, ContainerInput, CharacterToLocalPose,
        LocalToCharacterPose, RotateBone, OffsetBone, ConstraintOrientation, RetargetSolver): (P(in), E(in)).
      * IK solvers (IKSolver, BipedFeetIKSolver, GenericFeetIKSolver): (max(P(in), E(in) + 1), E(in)).
      * SaveCachedPose: normal (max(1, P(in)), max(1, E(in))); freezePoseAfterFirstEvaluation & silentEvaluateWhileFrozen:
        (max(P(in), E(in) + 1), E(in) + 1).
      * UseCachedPose: on first cache miss evaluates its SaveCachedPose at caller's stack depth -> (P(cached), E(cached)).
      * LayerBlend / LayerBlendCharacterSpace: evaluates base then layer on top, pops 1 when both > 0.
      * BlendSpace_1D: evaluates adjacent pairs (and wrapped pair when circularInputValue) in both directions, plus +1 depth
        when allowDirectBlending (with positive/absent directBlendingDuration) and max(peak, exit + 1) when additive.
      * SelectPoseByBool / SelectPoseByUint / SelectPoseByParameterId: ordered pairs when blendTime is non-zero (> 1e-6).
      * StateMachine (C 0x9350b9..0x935172, 0x9360c9, 0x92ce70): when no timed (duration > 0) transition exists, instant
        transitions skip fromState and leave no extra pose; when timed transitions exist, up to 8 active transitions can chain
        and any instant (duration <= 0) transition skips the blend pop, leaving an extra pose on the stack.
      * Any unknown node kind, missing non-zero reference, cycle, malformed size, or overflow fails closed (raises Unknown).
"""
import math

ROOM_BYTES = 131072
MAX_JOINTS = 65535
MAX_ACTIVE_TRANSITIONS = 8
BLEND_ZERO_EPS = 1e-6
CLOSE = 3  # fewer poses than this to spare is close (warning only when still fitting)
UINT64_MAX = (1 << 64) - 1

PASSTHROUGH = {
    "PoseResult": "input",
    "StateMachineState": "poseResult",
    "Container": "poseResult",
    "ContainerInput": "inputPose",
    "CharacterToLocalPose": "inputPoseCS",
    "LocalToCharacterPose": "inputPoseLS",
    "RotateBone": "inputPose",
    "OffsetBone": "inputPose",
    "ConstraintOrientation": "inputPose",
    "RetargetSolver": "inputPose",
}
ONE = frozenset(("EmptyOverridePose", "EmptyAdditivePose", "PostProcessInput"))
IK_SOLVERS = frozenset(("IKSolver", "BipedFeetIKSolver", "GenericFeetIKSolver"))
NON_POSE = frozenset((
    "FloatConstant", "Float3Constant", "FloatMultiply", "SaveCachedFloatValue", "UseCachedFloatValue",
    "FloatParameter", "GameplayStateProgression", "AnimationStateProgression", "IsRightFootDominant",
    "IsRightFootNext", "IntConstant", "IntParameter", "UintConstant", "UintParameter", "BoolConstant",
    "BoolParameter", "BoolIniDebug", "IDConstant", "IDParameter", "StateMachineTransition",
    "BoolNegate", "BoolAnd", "BoolOr", "BoolOrMultiple", "BoolEquals", "FloatCurve", "FloatRemap",
    "FloatGreaterThan", "FloatLessThan", "FloatEquals", "FloatGreaterThanConstant", "FloatLessThanConstant",
    "FloatEqualsConstant", "SelectFloatByParameterId", "IdEquals", "IdEqualsConstant",
    "IdParameterEqualsConstant", "IdParameterEqualsConstantList", "IntEquals", "IntEqualsConstant",
    "UintEquals", "UintEqualsConstant", "IsOverlayActive", "IsOverlayActiveList",
    "RelevantAnimTimeRatio", "RelevantAnimTimeRemainingRatio",
))


class Unknown(Exception):
    """The graph holds an unknown node, missing reference, cycle, malformed size, or overflow."""


def _check_u64(v):
    if v < 0 or v > UINT64_MAX:
        raise Unknown("pose stack calculation overflow")
    return v


def aligned_joints(joints):
    if not isinstance(joints, int) or isinstance(joints, bool) or joints <= 0 or joints > MAX_JOINTS:
        raise Unknown(f"malformed skeleton joint count ({joints})")
    return ((joints + 3) // 4) * 4


def pose_bytes(joints):
    a = aligned_joints(joints)
    return _check_u64(48 * a + 16)


def room(joints, capacity=ROOM_BYTES):
    return capacity // pose_bytes(joints)


def _read_ref(obj, field, required=True):
    if not isinstance(obj, dict):
        raise Unknown(f"malformed reference container for '{field}'")
    if field not in obj or obj[field] is None:
        if required:
            raise Unknown(f"a node has no '{field}'")
        return 0
    v = obj[field]
    if isinstance(v, dict):
        iv = v.get("value")
        if not isinstance(iv, int) or isinstance(iv, bool) or iv < 0:
            raise Unknown(f"malformed reference field '{field}'")
        return iv
    if isinstance(v, int) and not isinstance(v, bool) and v >= 0:
        return v
    raise Unknown(f"malformed reference field '{field}'")


def _ref_item(x, what):
    if isinstance(x, dict):
        iv = x.get("value")
        if not isinstance(iv, int) or isinstance(iv, bool) or iv < 0:
            raise Unknown(f"malformed {what}")
        return iv
    if isinstance(x, int) and not isinstance(x, bool) and x >= 0:
        return x
    raise Unknown(f"malformed {what}")


def _read_bool(obj, field, default=False):
    if field not in obj or obj[field] is None:
        return default
    v = obj[field]
    if isinstance(v, bool):
        return v
    if isinstance(v, int):
        return v != 0
    raise Unknown(f"malformed boolean field '{field}'")


def _read_float(obj, field):
    if field not in obj or obj[field] is None:
        return False, 0.0
    v = obj[field]
    if isinstance(v, (int, float)) and not isinstance(v, bool):
        return True, float(v)
    raise Unknown(f"malformed float field '{field}'")


def _additive_nonzero(obj):
    if "additiveType" not in obj or obj["additiveType"] is None:
        return False
    v = obj["additiveType"]
    if isinstance(v, str):
        return v != "None"
    if isinstance(v, int) and not isinstance(v, bool):
        return v != 0
    raise Unknown("malformed additiveType field")


def _combine_seq(a, b):
    pa, ea = a
    pb, eb = b
    peak = max(pa, _check_u64(ea + pb))
    sum_e = _check_u64(ea + eb)
    exit_d = sum_e - 1 if (ea > 0 and eb > 0) else sum_e
    return peak, exit_d


def _combine_pair_both(a, b):
    p1, e1 = _combine_seq(a, b)
    p2, e2 = _combine_seq(b, a)
    return max(p1, p2), max(e1, e2)


def _node_kind(v):
    if "type" not in v or v["type"] is None:
        raise Unknown("a node has no 'type'")
    t = v["type"]
    if isinstance(t, str):
        return t
    raise Unknown(f"a node of the kind {t}")


def _collect_children(v, nodes):
    kind = _node_kind(v)
    if kind in ONE or kind == "SampleAnimationClip" or kind in NON_POSE:
        return []
    if kind in PASSTHROUGH:
        r = _read_ref(v, PASSTHROUGH[kind], required=True)
        return [r] if r else []
    if kind in IK_SOLVERS:
        r = _read_ref(v, "inputPose", required=True)
        return [r] if r else []
    if kind == "SaveCachedPose":
        r = _read_ref(v, "inputPose", required=True)
        return [r] if r else []
    if kind == "UseCachedPose":
        r = _read_ref(v, "cachedPose", required=True)
        return [r] if r else []
    if kind in ("LayerBlend", "LayerBlendCharacterSpace"):
        cs = kind == "LayerBlendCharacterSpace" or "baseCS" in v
        b = _read_ref(v, "baseCS" if cs else "base", required=True)
        l = _read_ref(v, "layerCS" if cs else "layer", required=True)
        return [r for r in (b, l) if r]
    if kind == "BlendSpace_1D":
        items = v.get("items")
        if not isinstance(items, list):
            raise Unknown("BlendSpace_1D has no 'items' list")
        kids = []
        for it in items:
            if not isinstance(it, dict):
                raise Unknown("malformed BlendSpace_1D item")
            mode = it.get("mode")
            is_regular = False
            if mode is not None:
                if mode in ("Regular", 0):
                    is_regular = True
                elif mode in ("Advanced", 1):
                    is_regular = False
                else:
                    raise Unknown("unknown BlendSpace_1D item mode")
            inp = _read_ref(it, "inputId", required=False)
            if not is_regular and inp:
                kids.append(inp)
        return kids
    if kind == "SelectPoseByBool":
        a = _read_ref(v, "inputA", required=True)
        b = _read_ref(v, "inputB", required=True)
        return [r for r in (a, b) if r]
    if kind in ("SelectPoseByUint", "SelectPoseByParameterId"):
        poses = v.get("inputPoses")
        if not isinstance(poses, list):
            raise Unknown(f"{kind} has no 'inputPoses' list")
        kids = []
        for x in poses:
            r = _ref_item(x, f"inputPoses entry in {kind}")
            if r:
                kids.append(r)
        return kids
    if kind == "StateMachine":
        states = v.get("states")
        if not isinstance(states, list):
            raise Unknown("StateMachine has no 'states' list")
        kids = []
        for s in states:
            sid = _ref_item(s, "state reference in StateMachine")
            if sid:
                kids.append(sid)
        entry = _read_ref(v, "entryState", required=False)
        if entry:
            kids.append(entry)
        ngt = v.get("numGlobalTransitions", 0)
        if ngt is None:
            ngt = 0
        if not isinstance(ngt, int) or isinstance(ngt, bool) or ngt < 0:
            raise Unknown("malformed numGlobalTransitions in StateMachine")
        gts = v.get("globalTransitions")
        if ngt > 0:
            if not isinstance(gts, list) or ngt > len(gts):
                raise Unknown("numGlobalTransitions exceeds globalTransitions length")
            for gt in gts[:ngt]:
                if not isinstance(gt, dict):
                    raise Unknown("malformed globalTransitions entry")
                to = _read_ref(gt, "toState", required=False)
                if to:
                    kids.append(to)
        trans = v.get("transitions")
        if trans is not None:
            if not isinstance(trans, list):
                raise Unknown("malformed transitions list in StateMachine")
            for t in trans:
                tid = _ref_item(t, "transition reference in StateMachine")
                if not tid:
                    continue
                if tid not in nodes:
                    raise Unknown(f"missing referenced node 0x{tid:08x}")
                tn = nodes[tid]
                if _node_kind(tn) != "StateMachineTransition":
                    raise Unknown(f"StateMachine transition 0x{tid:08x} is not a StateMachineTransition")
                fs = _read_ref(tn, "fromState", required=False)
                ts = _read_ref(tn, "toState", required=False)
                if fs:
                    kids.append(fs)
                if ts:
                    kids.append(ts)
        return kids
    raise Unknown(f"a node of the kind {kind}")


def _compute_cache_sets(nid, v, nodes, must_cache, uses_cache):
    kind = _node_kind(v)
    mc = set()
    uc = set()
    if kind == "SaveCachedPose":
        r = _read_ref(v, "inputPose", required=True)
        freeze = _read_bool(v, "freezePoseAfterFirstEvaluation", False)
        silent = _read_bool(v, "silentEvaluateWhileFrozen", False)
        if r:
            mc.update(must_cache[r])
            uc.update(uses_cache[r])
        if not (freeze and silent):
            mc.add(nid)
    elif kind == "UseCachedPose":
        r = _read_ref(v, "cachedPose", required=True)
        if r:
            mc.update(must_cache[r])
            uc.update(uses_cache[r])
            uc.add(r)
    elif kind in PASSTHROUGH:
        r = _read_ref(v, PASSTHROUGH[kind], required=True)
        if r:
            mc.update(must_cache[r])
            uc.update(uses_cache[r])
    elif kind in IK_SOLVERS:
        r = _read_ref(v, "inputPose", required=True)
        if r:
            mc.update(must_cache[r])
            uc.update(uses_cache[r])
    elif kind in ("LayerBlend", "LayerBlendCharacterSpace"):
        cs = kind == "LayerBlendCharacterSpace" or "baseCS" in v
        b = _read_ref(v, "baseCS" if cs else "base", required=True)
        l = _read_ref(v, "layerCS" if cs else "layer", required=True)
        # LayerBlend unconditionally evaluates base before layer (C 0x930fe0..0x930ff7 & 0x93115c).
        if b:
            mc.update(must_cache[b])
            uc.update(uses_cache[b])
        if l:
            uc.update(uses_cache[l])
    else:
        for k in _collect_children(v, nodes):
            uc.update(uses_cache[k])
    must_cache[nid] = frozenset(mc)
    uses_cache[nid] = frozenset(uc)


def _eval_with_cached(root_id, cached_set, nodes, top_memo, must_cache, uses_cache):
    if root_id == 0:
        return (0, 0)
    local_memo = {}
    stack = []

    def push(nid):
        if nid in local_memo:
            return
        if not (uses_cache[nid] & cached_set):
            local_memo[nid] = top_memo[nid]
            return
        n = nodes[nid]
        if _node_kind(n) == "UseCachedPose":
            r = _read_ref(n, "cachedPose", required=True)
            if r and r in cached_set:
                local_memo[nid] = (1, 1)
                return
        stack.append([nid, n, _collect_children(n, nodes), 0])

    push(root_id)
    while stack:
        top = stack[-1]
        if top[3] < len(top[2]):
            child = top[2][top[3]]
            top[3] += 1
            push(child)
            continue
        local_memo[top[0]] = _compute_node(top[1], nodes, local_memo, cached_set, top_memo, must_cache, uses_cache)
        stack.pop()
    return local_memo[root_id]


def _compute_node(v, nodes, memo, cached_set, top_memo, must_cache, uses_cache):
    def cost_of(nid):
        return (0, 0) if nid == 0 else memo[nid]

    kind = _node_kind(v)
    if kind in NON_POSE:
        return (0, 0)
    if kind in ONE:
        return (1, 1)
    if kind in PASSTHROUGH:
        return cost_of(_read_ref(v, PASSTHROUGH[kind], required=True))
    if kind == "SampleAnimationClip":
        return (2, 1) if _additive_nonzero(v) else (1, 1)
    if kind in IK_SOLVERS:
        p, e = cost_of(_read_ref(v, "inputPose", required=True))
        return max(p, _check_u64(e + 1)), e
    if kind == "SaveCachedPose":
        r = _read_ref(v, "inputPose", required=True)
        p, e = cost_of(r) if r else (1, 1)
        freeze = _read_bool(v, "freezePoseAfterFirstEvaluation", False)
        silent = _read_bool(v, "silentEvaluateWhileFrozen", False)
        if freeze and silent:
            pushed = _check_u64(e + 1)
            return max(p, pushed), pushed
        return max(1, p), max(1, e)
    if kind == "UseCachedPose":
        r = _read_ref(v, "cachedPose", required=True)
        if r and r in cached_set:
            return (1, 1)
        return cost_of(r) if r else (1, 1)
    if kind in ("LayerBlend", "LayerBlendCharacterSpace"):
        cs = kind == "LayerBlendCharacterSpace" or "baseCS" in v
        b = _read_ref(v, "baseCS" if cs else "base", required=True)
        l = _read_ref(v, "layerCS" if cs else "layer", required=True)
        cb = cost_of(b)
        cl = cost_of(l)
        if b and l:
            bmc = must_cache[b]
            luc = uses_cache[l]
            if bmc and luc and ((bmc - cached_set) & luc):
                cl = _eval_with_cached(l, cached_set | bmc, nodes, top_memo, must_cache, uses_cache)
        return _combine_seq(cb, cl)
    if kind == "BlendSpace_1D":
        ic = []
        for it in v["items"]:
            mode = it.get("mode")
            is_regular = mode in ("Regular", 0)
            inp = _read_ref(it, "inputId", required=False)
            if is_regular:
                ic.append((1, 1))
            elif inp:
                ic.append(cost_of(inp))
            elif mode is not None:
                ic.append((0, 0))
            else:
                ic.append((1, 1))
        if not ic:
            bp, be = 0, 0
        elif len(ic) == 1:
            bp, be = ic[0]
        else:
            bp, be = 0, 0
            circular = _read_bool(v, "circularInputValue", False)
            for i in range(len(ic) - 1):
                pp, pe = _combine_pair_both(ic[i], ic[i + 1])
                bp, be = max(bp, pp), max(be, pe)
            if circular:
                pp, pe = _combine_pair_both(ic[-1], ic[0])
                bp, be = max(bp, pp), max(be, pe)
        direct = _read_bool(v, "allowDirectBlending", False)
        if direct:
            bp = _check_u64(bp + 1)
            be = max(1, be)
        if _additive_nonzero(v):
            bp = max(bp, _check_u64(be + 1))
        return bp, be
    if kind == "SelectPoseByBool":
        ca = cost_of(_read_ref(v, "inputA", required=True))
        cb = cost_of(_read_ref(v, "inputB", required=True))
        rp, re_ = max(ca[0], cb[0]), max(ca[1], cb[1])
        has_ta, ta = _read_float(v, "blendTimeA")
        has_tb, tb = _read_float(v, "blendTimeB")
        if not has_ta or not (abs(ta) <= BLEND_ZERO_EPS):
            p, e = _combine_seq(ca, cb)
            rp, re_ = max(rp, p), max(re_, e)
        if not has_tb or not (abs(tb) <= BLEND_ZERO_EPS):
            p, e = _combine_seq(cb, ca)
            rp, re_ = max(rp, p), max(re_, e)
        return rp, re_
    if kind in ("SelectPoseByUint", "SelectPoseByParameterId"):
        cs = [cost_of(_ref_item(x, f"inputPoses entry in {kind}")) for x in v["inputPoses"]]
        if not cs:
            return (0, 0)
        rp = max(c[0] for c in cs)
        re_ = max(c[1] for c in cs)
        has_bt, bt = _read_float(v, "blendTime")
        if len(cs) >= 2 and (not has_bt or not (abs(bt) <= BLEND_ZERO_EPS)):
            e1, e2 = (0, 1) if cs[0][1] >= cs[1][1] else (1, 0)
            p1, p2 = (0, 1) if cs[0][0] >= cs[1][0] else (1, 0)
            for i in range(2, len(cs)):
                if cs[i][1] > cs[e1][1]:
                    e2, e1 = e1, i
                elif cs[i][1] > cs[e2][1]:
                    e2 = i
                if cs[i][0] > cs[p1][0]:
                    p2, p1 = p1, i
                elif cs[i][0] > cs[p2][0]:
                    p2 = i
            cand = (e1, e2, p1, p2)
            for i in cand:
                for j in cand:
                    if i == j:
                        continue
                    p, e = _combine_seq(cs[i], cs[j])
                    rp, re_ = max(rp, p), max(re_, e)
        return rp, re_
    if kind == "StateMachine":
        all_states = []
        for s in v["states"]:
            sid = _ref_item(s, "state reference in StateMachine")
            if sid:
                all_states.append(sid)
        entry = _read_ref(v, "entryState", required=False)
        if entry:
            all_states.append(entry)
        has_global_timed = has_timed = has_inst = False
        timed_to, inst_to, local_from = [], [], []
        ngt = v.get("numGlobalTransitions", 0) or 0
        for gt in (v.get("globalTransitions") or [])[:ngt]:
            to = _read_ref(gt, "toState", required=False)
            if to:
                all_states.append(to)
            has_d, d = _read_float(gt, "duration")
            if has_d and d > 0.0:
                has_timed = has_global_timed = True
                if to:
                    timed_to.append(to)
            else:
                has_inst = True
                if to:
                    inst_to.append(to)
        for t in v.get("transitions") or []:
            tid = _ref_item(t, "transition reference in StateMachine")
            if not tid:
                continue
            tn = nodes[tid]
            fs = _read_ref(tn, "fromState", required=False)
            ts = _read_ref(tn, "toState", required=False)
            if fs:
                all_states.append(fs)
            if ts:
                all_states.append(ts)
            has_d, d = _read_float(tn, "duration")
            if has_d and d > 0.0:
                has_timed = True
                if fs:
                    local_from.append(fs)
                if ts:
                    timed_to.append(ts)
            else:
                has_inst = True
                if ts:
                    inst_to.append(ts)
        max_p_s = max((cost_of(s)[0] for s in all_states), default=0)
        max_e_s = max((cost_of(s)[1] for s in all_states), default=0)
        if not has_timed:
            return max_p_s, max_e_s
        from_src = all_states if (has_global_timed or not local_from) else local_from
        d0 = max((cost_of(s)[1] for s in from_src), default=1)
        if d0 < 1:
            d0 = 1
        max_p_timed = max((cost_of(u)[0] for u in timed_to), default=0)
        leak_timed = max((cost_of(u)[1] - 1 for u in timed_to if cost_of(u)[1] > 1), default=0)
        max_p_inst = max((cost_of(u)[0] for u in inst_to), default=0)
        max_e_inst = max((cost_of(u)[1] for u in inst_to), default=0)
        cache_leak = _check_u64((d0 - 1) + _check_u64(MAX_ACTIVE_TRANSITIONS * leak_timed)) if (d0 > 1 or leak_timed > 0) else 0
        seven_leaks = _check_u64((MAX_ACTIVE_TRANSITIONS - 1) * leak_timed)
        eight_leaks = _check_u64(MAX_ACTIVE_TRANSITIONS * leak_timed)
        base7 = _check_u64(cache_leak + d0)
        pre_timed = _check_u64(base7 + seven_leaks)
        t_peak = _check_u64(pre_timed + max_p_timed)
        t_exit = _check_u64(base7 + eight_leaks)
        best_peak = max(max_p_s, t_peak)
        best_exit = max(max_e_s, t_exit)
        if has_inst:
            pre_inst = _check_u64(pre_timed + 1)
            i_peak = _check_u64(pre_inst + max(max_p_timed, max_p_inst))
            i_exit = _check_u64(pre_timed + max(1, max_e_inst))
            best_peak = max(best_peak, i_peak)
            best_exit = max(best_exit, i_exit)
        return best_peak, best_exit
    raise Unknown(f"a node of the kind {kind}")


def _eval_graph(value):
    if not isinstance(value, dict):
        raise Unknown("graph value is not a struct")
    defs = value.get("nodeDefinitions")
    if not isinstance(defs, list):
        raise Unknown("graph has no 'nodeDefinitions'")
    nodes = {}
    for w in defs:
        if not isinstance(w, dict):
            raise Unknown("malformed entry in nodeDefinitions")
        v = w["value"] if "value" in w else w
        if not isinstance(v, dict):
            raise Unknown("malformed entry in nodeDefinitions")
        nid = _read_ref(v, "id", required=True)
        if nid in nodes:
            raise Unknown(f"duplicate node id 0x{nid:08x}")
        nodes[nid] = v

    root_id = _read_ref(value, "rootNode", required=True)
    pp_id = _read_ref(value, "postProcessRootNode", required=False)

    memo = {}
    state = {}  # 0/absent=unvisited, 1=visiting, 2=done
    must_cache = {}
    uses_cache = {}
    empty_set = frozenset()

    def eval_root(rid):
        if rid == 0:
            return (0, 0)
        if rid not in nodes:
            raise Unknown(f"missing referenced node 0x{rid:08x}")
        if state.get(rid) == 2:
            return memo[rid]
        stack = []

        def push(nid):
            st = state.get(nid, 0)
            if st == 2:
                return
            if st == 1:
                raise Unknown(f"a node that leads back to itself (cycle at 0x{nid:08x})")
            if nid not in nodes:
                raise Unknown(f"missing referenced node 0x{nid:08x}")
            n = nodes[nid]
            kids = _collect_children(n, nodes)
            state[nid] = 1
            stack.append([nid, n, kids, 0])

        push(rid)
        while stack:
            top = stack[-1]
            if top[3] < len(top[2]):
                child = top[2][top[3]]
                top[3] += 1
                push(child)
                continue
            _compute_cache_sets(top[0], top[1], nodes, must_cache, uses_cache)
            c = _compute_node(top[1], nodes, memo, empty_set, memo, must_cache, uses_cache)
            memo[top[0]] = c
            state[top[0]] = 2
            stack.pop()
        return memo[rid]

    c0 = eval_root(root_id)
    c1 = eval_root(pp_id) if pp_id else None
    return c0, c1, memo


def measure(value, joints):
    """Exact worst-case pose-stack scratch need of `value` with a `joints`-joint skeleton. Raises Unknown."""
    aj = aligned_joints(joints)
    stride = pose_bytes(joints)
    init_bytes = stride
    export_scratch = _check_u64(64 * aj)

    c0, c1, memo = _eval_graph(value)

    def pass_bytes(c):
        peak, exit_d = c
        ev = _check_u64(peak * stride)
        ex = _check_u64(_check_u64(_check_u64(exit_d + 1) * stride) + export_scratch)
        return peak, exit_d, ev, ex, max(init_bytes, ev, ex)

    p0, e0, ev0, ex0, n0 = pass_bytes(c0)
    peak, exit_d, eval_b, exp_b, need_b = p0, e0, ev0, ex0, n0
    if c1 is not None:
        p1, e1, ev1, ex1, n1 = pass_bytes(c1)
        peak = max(peak, p1)
        exit_d = max(exit_d, e1)
        eval_b = max(eval_b, ev1)
        exp_b = max(exp_b, ex1)
        need_b = max(need_b, n1)

    return {
        "joints": joints,
        "aligned_joints": aj,
        "pose_stride": stride,
        "init_bytes": init_bytes,
        "peak_depth": peak,
        "eval_bytes": eval_b,
        "export_depth": exit_d,
        "export_bytes": exp_b,
        "need_bytes": need_b,
        "node_costs": memo,
    }


def most(value):
    """The most poses an AnimationGraphResource2_0 value (cooked or decoded) stacks at once in a single pass. Raises Unknown."""
    c0, c1, _ = _eval_graph(value)
    return max(c0[0], c1[0]) if c1 is not None else c0[0]


def new_shapes(value):
    """The graph holds something no cook before 0.2.0-dev.33.28 wrote: a blend inside a blend, or a foot solver."""
    return bool((value.get("genericFeetIkNodeId") or {}).get("value")) or \
        any(it["inputId"]["value"] for n in value["nodeDefinitions"] if n["value"]["type"] == "BlendSpace_1D" for it in n["value"]["items"])


def format_refusal(mod, graph_label, m, capacity=ROOM_BYTES):
    prefix = (f"mod {mod}, " if mod else "") + f"graph {graph_label}: "
    return (f"{prefix}pose stack needs {m['need_bytes']} bytes (peak {m['peak_depth']} pose(s), "
            f"export depth {m['export_depth']} -> {m['export_bytes']} B, stride {m['pose_stride']} B "
            f"for {m['joints']} joint(s)), above limit {capacity} bytes")


def check(value, joints, raw=False, capacity=None, mod=None, graph=None):
    """-> (info dict with most/room/needBytes/exportBytes/capacityBytes, message or None, whether refused).
    Refuses any graph whose proven scratch need exceeds `capacity` (default ROOM_BYTES), or that holds an unknown node,
    missing reference, cycle, or malformed structure. Close-to-the-end graphs that still fit warn without refusing."""
    cap = ROOM_BYTES if capacity is None else capacity
    try:
        r_count = room(joints, cap)
    except Unknown as e:
        label = (f"mod {mod}, " if mod else "") + (f"graph {graph}: " if graph else "")
        return {"room": 0, "capacityBytes": cap}, f"{label}poses: refused, {e}", True
    try:
        m = measure(value, joints)
    except Unknown as e:
        label = (f"mod {mod}, " if mod else "") + (f"graph {graph}: " if graph else "")
        return {"room": r_count, "capacityBytes": cap}, f"{label}poses: refused, {e}", True
    except (KeyError, TypeError, AttributeError, RecursionError) as e:
        if not raw:
            raise
        label = (f"mod {mod}, " if mod else "") + (f"graph {graph}: " if graph else "")
        said = f"a node or the graph has no {e}" if isinstance(e, KeyError) else "its nodes are not written as tools/kfc decodes them"
        return {"room": r_count, "capacityBytes": cap}, f"{label}poses: refused, {said}", True
    deep = m["peak_depth"]
    need = m["need_bytes"]
    info = {
        "most": deep,
        "room": r_count,
        "needBytes": need,
        "exportBytes": m["export_bytes"],
        "capacityBytes": cap,
    }
    over = need > cap
    if not over and r_count - deep >= CLOSE:
        return info, None, False
    if over:
        if mod or graph:
            message = format_refusal(mod, graph or "<graph>", m, cap) + ". The game does not check: a creature that needs more writes past its memory"
        else:
            message = (f"poses: up to {deep} stacked at once (needs {need} bytes, export {m['export_bytes']} bytes); "
                       f"{joints} joints have room for {r_count} ({cap} bytes). "
                       "The game does not check: a creature that needs more writes past its memory. "
                       "Fewer blends inside blends, layers or joints make room")
        return info, message, True
    message = (f"poses: up to {deep} stacked at once; {joints} joints have room for {r_count}. "
               "Close to the end. Fewer blends inside blends, layers or joints make room")
    return info, message, False
