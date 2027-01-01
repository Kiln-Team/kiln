#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Writes fixtures/bone-rig: cooked bone sets with a KRG1 block (cook/rig.py), one of each kind, which the cook's, the managed and the native
tests read. fixtures/bone-rig/README.md says what is in them.

    python3 tools/modelcook/tests/make_bone_rig.py [folder]

The sets are read from glTF files as the cook reads a mod's. Every turn in those files is written out in numbers, so that no sine or cosine of
this machine is in the bytes: test_rig.py makes the files again and compares them."""
import json
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path[:0] = [str(HERE), str(HERE.parent), str(HERE.parent.parent / "kfc"), str(HERE.parent.parent / "animcook")]

from anicook.graphgen import derive  # noqa: E402
from cook import bodybones as B, boneset as BS, skin as SK, steps, strands as ST  # noqa: E402

FOLDER = HERE / "fixtures" / "bone-rig"
MOD = "rigmod"
HEAD, CHEST, PELVIS = 17, 15, 1

# A made-up player: the head and the pelvis have axes of their own, as the game's bones do. Game space.
PARENTS = [None, 0, *([PELVIS] * 13), PELVIS, CHEST, 16, *([HEAD] * 84)]
PLACES = [(0.0, 0.0, 0.0), (0.0, 1.0, 0.0), *([(0.0, 0.125, 0.0)] * 13), (0.0, 0.25, 0.0), (0.0, 0.25, 0.0), (0.0, 0.125, 0.0), *([(0.0, 0.0625, 0.0)] * 84)]
TURNS = [(0.0, 0.0, 0.0, 1.0)] * 102
TURNS[PELVIS], TURNS[HEAD] = (0.0, 0.6, 0.0, 0.8), (0.48, 0.0, 0.64, 0.6)


def quat_of_head():
    """The head's axes in the character's space: what the frame of a spring that hangs on it says."""
    from anicook.gltfdoc import mat_to_quat
    return mat_to_quat([row[:3] for row in player().bind[HEAD][:3]])


def _in_gltf(t, q):
    """A game-space local transform in a glTF file's axes."""
    return {"translation": [-t[0], t[1], t[2]], "rotation": [q[0], -q[1], -q[2], q[3]]}


def player():
    return SK.Target.from_skeleton(type("Skeleton", (), {
        "names": [B.name(j) for j in range(102)], "parents": [0xFFFF if p is None else p for p in PARENTS],
        "rest": [(t, q, (1.0, 1.0, 1.0)) for t, q in zip(PLACES, TURNS)], "source": "made up"}), steps.PLAYER_SKELETON)


def gltf(path, own):
    """A set's file: the player's 102 bones and `own` [(name, parent's name, place, turn)], in glTF's axes beside the parent."""
    bones = [(B.name(j), None if p is None else B.name(p), _in_gltf(PLACES[j], TURNS[j])) for j, p in enumerate(PARENTS)]
    bones += [(name, parent, {"translation": list(t), "rotation": list(q)}) for name, parent, t, q in own]
    at = {name: i for i, (name, *_) in enumerate(bones)}
    nodes = [{"name": name, "children": [], **trs} for name, _, trs in bones]
    for name, parent, _ in bones:
        if parent is not None:
            nodes[at[parent]]["children"].append(at[name])
    path.write_text(json.dumps({"asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": [0]}], "nodes": nodes}))
    return path


STRAIGHT = (0.0, 0.0, 0.0, 1.0)
EARS = [("ear_L", "j17_Head", (0.0625, 0.125, 0.0), (0.0, 0.0, 0.6, 0.8)), ("tip_L", "ear_L", (0.0, 0.125, 0.0), STRAIGHT),
        ("ear_R", "j17_Head", (-0.0625, 0.125, 0.0), (0.0, 0.0, -0.6, 0.8)), ("tip_R", "ear_R", (0.0, 0.125, 0.0), STRAIGHT),
        ("horn", "j17_Head", (0.0, 0.25, 0.03125), STRAIGHT)]
EARS_FEMALE = [(n, p, (t[0], t[1] - 0.03125, t[2]) if p == "j17_Head" else t, q) for n, p, t, q in EARS]
TAIL = [("tail_0", "j1_Pelvis", (0.0, 0.0, -0.125), (0.6, 0.0, 0.0, 0.8)), ("tail_1", "tail_0", (0.0, 0.0, -0.25), STRAIGHT), ("tail_2", "tail_1", (0.0, 0.0, -0.25), STRAIGHT),
        ("pouch", "j1_Pelvis", (0.125, 0.0, 0.0), STRAIGHT)]

# one set for four slots of the body: pads on the chest, pouches and a tail on the pelvis, all lower and closer on a female body
SLOTS = [("pad_L", "j15_Chest", (0.125, 0.0625, 0.125), (0.0, 0.6, 0.0, 0.8)), ("pad_R", "j15_Chest", (-0.125, 0.0625, 0.125), (0.0, -0.6, 0.0, 0.8)),
         ("pouch_L", "j1_Pelvis", (0.125, 0.0, 0.0), STRAIGHT), ("pouch_R", "j1_Pelvis", (-0.125, 0.0, 0.0), STRAIGHT),
         ("tail", "j1_Pelvis", (0.0, 0.0, -0.125), (0.6, 0.0, 0.0, 0.8)), ("tail_tip", "tail", (0.0, 0.0, -0.25), STRAIGHT)]
SLOTS_FEMALE = [(n, p, t if p == "tail" else (t[0] * 0.875, t[1] - 0.03125, t[2]), q) for n, p, t, q in SLOTS]
FOLLOWED = "refined-bodies:body-bones"
SLOT_FILES = [f"models/{slot}{body}" for slot in ("chest", "waist", "crotch", "legs") for body in ("", "_f")]

EAR = {"bone": "ear_L", "stiffness": 18, "damping": 0.75, "inertia": {"linear": 1, "vertical": 0.5, "angular": 0.25}, "gravityScale": -0.5, "wind": 0.125, "drag": 1.5, "tilt": 2,
       "maxTilt": 12, "squash": 0.25, "maxSquash": 0.125, "minOffset": [-0.0625, -0.03125, 0], "maxOffset": [0.015625, 0.0078125, 0.25], "scaleWithBoneSize": True}


def _routes(s, n):
    for i in range(n):
        s.add_route(f"{(i * 37) % 251 + 1:08x}-0000-4000-8000-{i:012x}", f"{i + 1:08x}-1111-4000-8000-{i:012x}")


def sets():
    """{file name: OwnSet}"""
    p = player()
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        ears, female, tail = gltf(tmp / "ears.gltf", EARS), gltf(tmp / "ears_f.gltf", EARS_FEMALE), gltf(tmp / "tail.gltf", TAIL)
        slots, hers = gltf(tmp / "slots.gltf", SLOTS), gltf(tmp / "slots_f.gltf", SLOTS_FEMALE)
        out = {
            # what follows and what a character may adjust, no spring and no strand, and another rest for a female body
            "shapes.kbones": BS.read(ears, p, MOD, "shapes", where="shapes", female={"rest": female},
                                     rig={"followProportions": True, "adjustable": True, "bones": {"horn": {"followProportions": False}, "tip_R": {"adjustable": False}}}),
            # springs on ears; those of a female body are others, on the same rest
            "ears.kbones": BS.read(ears, p, MOD, "ears", where="ears", female={"springs": [{"bone": "horn", "inertia": 0.5}]},
                                   rig={"springs": [{"bone": "tip_L"}, EAR, dict(EAR, bone="ear_R")], "followProportions": True}),
            # a strand and beside it a pouch on a spring, in one set
            "tail.kbones": BS.read(tail, p, MOD, "tail", where="tail", strands=[{"rootJoint": "tail_0", "tipJoint": "tail_2", "preset": "tail"}],
                                   rig={"springs": [{"bone": "pouch", "stiffness": 12, "gravityScale": 1}], "bones": {"tail_0": {"followProportions": True}}}),
            # worn by eight models at once: four slots, a file for each body
            "slots.kbones": BS.read(slots, p, MOD, "slots", where="slots", female={"rest": hers},
                                    rig={"springs": [{"bone": b, "minOffset": [-0.0078125, -0.015625, 0], "maxOffset": [0.0078125, 0.0078125, 0.015625]}
                                                     for b in ("tail", "pad_L", "pad_R", "pouch_L", "pouch_R")], "followProportions": True, "adjustable": True}),
            # an add-on's bones, whose springs go with those of another mod's set
            "addon.kbones": BS.read(ears, p, MOD, "addon", where="addon", rig={"springs": [{"bone": "ear_L"}, {"bone": "ear_R"}], "followSprings": FOLLOWED}),
        }
    for name, n in (("shapes.kbones", 6), ("ears.kbones", 1), ("tail.kbones", 2), ("addon.kbones", 1)):
        _routes(out[name], n)
    for name in SLOT_FILES:
        source = derive(MOD, "model", name)
        out["slots.kbones"].add_route(source, ST.companion_guid(MOD, source, "slots"))
    return out


def main(folder):
    folder.mkdir(parents=True, exist_ok=True)
    for name, s in sets().items():
        (folder / name).write_bytes(s.file())


if __name__ == "__main__":
    main(Path(sys.argv[1]) if len(sys.argv) > 1 else FOLDER)
