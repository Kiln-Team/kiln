# SPDX-License-Identifier: MIT
"""Unit tests for the shared pose-stack scratch verifier (anicook/posestack.py) and mod fixture acceptance."""
import json
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
REPO = ROOT.parents[1]
sys.path[:0] = [str(ROOT), str(HERE), str(REPO / "tools" / "kfc"), str(REPO / "tools" / "modelcook"),
                str(REPO / "native" / "services" / "playeranim" / "tests")]

import gen_posestack_cases as GPC  # noqa: E402
import test_playergraph as TP  # noqa: E402
from anicook import graphgen as G, playergraph as PG, playerstates as PS_STATES, posestack as PS, recipe as R  # noqa: E402
from anicook.skeleton import Skeleton  # noqa: E402


class PoseStackCorpusTest(unittest.TestCase):
    def test_shared_corpus_boundaries_and_errors(self):
        for name, val, joints, expect_ok, expect_fits in GPC.build_cases():
            with self.subTest(case=name):
                if not expect_ok:
                    with self.assertRaises(PS.Unknown):
                        PS.measure(val, joints)
                    _, msg, refused = PS.check(val, joints, mod="test-mod", graph=name)
                    self.assertFalse(refused, msg)  # told, never refused: nothing speaks against a graph that is not counted
                    self.assertIn("poses: not counted", msg)
                    self.assertIn("test-mod", msg)
                    self.assertIn(name, msg)
                else:
                    m = PS.measure(val, joints)
                    self.assertEqual(m["need_bytes"] <= PS.ROOM_BYTES, expect_fits, (name, m))
                    info, msg, refused = PS.check(val, joints, mod="test-mod", graph=name)
                    self.assertFalse(refused, (name, info, msg))  # the runtime makes room
                    self.assertEqual("Kiln makes room for them" in (msg or ""), not expect_fits, (name, info, msg))
                    _, msg, refused = PS.check(val, joints, mod="test-mod", graph=name, capacity=PS.ROOM_BYTES)
                    self.assertEqual(refused, not expect_fits, (name, info, msg))
                    if refused:
                        self.assertIn("test-mod", msg)
                        self.assertIn(name, msg)
                        self.assertIn(str(m["need_bytes"]), msg)

    def test_exact_numbers_from_design(self):
        self.assertEqual(PS.pose_bytes(103), 5008)
        self.assertEqual(PS.pose_bytes(104), 5008)
        self.assertEqual(PS.pose_bytes(105), 5200)
        self.assertEqual(PS.pose_bytes(256), 12304)
        self.assertEqual(PS.room(104), 26)
        self.assertEqual(PS.room(256), 10)
        # 26 poses at 104 = 130,208 B; 27 poses at 104 = 135,216 B
        m26 = PS.measure(GPC.make_nested_blend_graph(25), 104)
        m27 = PS.measure(GPC.make_nested_blend_graph(26), 104)
        self.assertEqual((m26["peak_depth"], m26["need_bytes"]), (26, 130208))
        self.assertEqual((m27["peak_depth"], m27["need_bytes"]), (27, 135216))
        # 10 poses at 256 = 123,040 B; 11 poses at 256 = 135,344 B; normal export at depth 1 = 40,992 B
        m10 = PS.measure(GPC.make_nested_blend_graph(9), 256)
        m11 = PS.measure(GPC.make_nested_blend_graph(10), 256)
        self.assertEqual((m10["peak_depth"], m10["eval_bytes"], m10["export_bytes"], m10["need_bytes"]), (10, 123040, 40992, 123040))
        self.assertEqual((m11["peak_depth"], m11["eval_bytes"], m11["need_bytes"]), (11, 135344, 135344))
        # High export with few pushes: eval_bytes <= 131,072 while export_bytes > 131,072
        m_exp = PS.measure(GPC.make_high_export_graph(23), 104)
        self.assertLessEqual(m_exp["eval_bytes"], PS.ROOM_BYTES)
        self.assertGreater(m_exp["export_bytes"], PS.ROOM_BYTES)
        self.assertEqual(m_exp["need_bytes"], m_exp["export_bytes"])
        # First cache miss inside LayerBlend: base clip (1,1) + cached 5-deep blend (peak 6, exit 1) -> peak 7
        m_cm = PS.measure(GPC.make_cache_miss_graph(5), 104)
        self.assertEqual((m_cm["peak_depth"], m_cm["export_depth"]), (7, 1))

    def test_changes_without_time_do_not_multiply(self):
        """Machines in machines, each with timed changes and one without time: each leaves one pose more, once. Counted as eight at a time
        in every machine, the player's own graph came to 1,310 poses, which has always run in the room of 26."""
        import copy
        g = GPC.make_nested_instant_sm_graph(True)
        m = PS.measure(g, 104)
        self.assertEqual((m["peak_depth"], m["export_depth"]), (4, 2))
        by = {n["value"]["debugName"]: n["value"] for n in g["nodeDefinitions"] if n["value"]["type"] == "StateMachine"}
        both = copy.deepcopy(g)
        outer = next(n["value"] for n in both["nodeDefinitions"] if n["value"].get("debugName") == "Outer")
        outer["globalTransitions"][1]["duration"] = 0.0
        m = PS.measure(both, 104)
        self.assertEqual((m["peak_depth"], m["export_depth"]), (5, 3))
        self.assertEqual(set(by), {"Inner", "Outer"})

    def test_own_mod_fixtures_stay_accepted(self):
        """Every player-states.json and cooked graph in our own sample/test mods stays accepted."""
        synth = TP.Synth()
        raw = synth.raw()
        facts = dict(synth.facts)
        # 1. Sample/test player-states.json mods
        for rel in (
            "mods/samples/WeaponMoves/assets/player-states.json",
            "mods/samples/PlayerStates/assets/player-states.json",
            "mods/tests/weapon-moves-test/assets/player-states.json",
            "mods/tests/player-anim-test/mods/pa-a/assets/player-states.json",
            "mods/tests/player-anim-test/mods/pa-b/assets/player-states.json",
            "mods/tests/player-anim-test/mods/pa-cast/assets/player-states.json",
        ):
            p = REPO / rel
            if not p.exists():
                continue
            with self.subTest(fixture=rel):
                ms = PS_STATES.load(p)
                f = dict(facts)
                for st in ms.states:
                    for _, guid in st.clips():
                        f.setdefault(guid, TP.facts())
                out, rep = PG.merge(raw, TP.TYPES, [ms], f.get)
                # Ensure no state was refused for pose-stack overflow
                for st in rep["states"]:
                    reason = st.get("reason") or ""
                    self.assertNotIn("pose stack", reason, (rel, st))
                self.assertIn(rep["graph"], ("merged", "untouched"), (rel, rep))
        # 2. animcook-test creature graphs (golem with circular blend + chain + additive layer, and 40-state nested graph)
        ac = REPO / "mods/tests/animcook-test/assets/cook.json"
        if ac.exists():
            cook_doc = json.loads(ac.read_text(encoding="utf-8"))
            names = ["root", "pelvis", "spine", "head", "arm_r", "hand_r"]
            rest = [((0.0, 0.0, 0.0), (0.0, 0.0, 0.0, 1.0), (1.0, 1.0, 1.0))] * len(names)
            skel = Skeleton(names, [0xFFFF, 0, 1, 2, 2, 4], rest, guid=G.derive("animcook-test", "skeleton", "golem"))
            clips = {}
            for st in cook_doc["steps"]:
                if st.get("op") == "clips":
                    for cname, cspec in st["clips"].items():
                        clips[cname] = {"guid": G.derive("animcook-test", "clip", cname), "duration": 1.0,
                                        "loop": bool(cspec.get("loop", True)), "rootMotion": bool(cspec.get("rootMotion", False)),
                                        "rootRotation": False, "events": bool(cspec.get("events"))}
            for st in cook_doc["steps"]:
                if st.get("op") == "graph":
                    with self.subTest(fixture=f"animcook-test/{st['name']}"):
                        val, info = G.Compiler("animcook-test", st["name"], st, skel, clips).compile()
                        for joints in (len(names), 104):
                            m = PS.measure(val, joints)
                            self.assertLessEqual(m["need_bytes"], PS.ROOM_BYTES, (st["name"], joints, m))


if __name__ == "__main__":
    unittest.main()
