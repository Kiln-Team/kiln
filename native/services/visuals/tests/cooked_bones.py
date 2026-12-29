#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Writes a bone set and a clip with the cook's own writers (tools/modelcook), for the native readers' test bone_files_test.cpp, which knows
what is in them. Usage: cooked_bones.py <folder>"""
import pathlib
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[4] / "tools" / "modelcook"))
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[4] / "tools" / "kfc"))
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[4] / "tools" / "animcook"))
from cook import boneclip, boneset, strands  # noqa: E402

out = pathlib.Path(sys.argv[1])
out.mkdir(parents=True, exist_ok=True)
half = 0.5 ** 0.5
# three bones in a line on the head (joint 17), the last one swings by itself
line = boneset.OwnSet(full="mymod:line", number=0x12345678, guid="00112233-4455-6677-8899-aabbccddeeff", names=["line_1", "line_2", "line_3"],
                      parents=[17, 102, 103], bind=[], rest=[((0.0, 0.1, 0.0), (0.0, 0.0, 0.0, 1.0)), ((0.2, 0.0, 0.0), (0.0, 0.0, half, half)),
                                                            ((0.3, 0.0, 0.0), (0.0, 0.0, 0.0, 1.0))],
                      chains=(), swinging={104}, warnings=[])
(out / "line.kbones").write_bytes(line.file())
# a 5-bone strand set with two strands (second hangs on bone 103 of the first), two colliders, and two routes
parsed_strands = strands.parse_strands([
    {"rootJoint": "lock_0", "tipJoint": "lock_2", "preset": "hair", "bendStiffness": [25, 15, 8], "cohesion": 0.3, "colliders": "body"},
    {"rootJoint": "side_0", "tipJoint": "side_1", "preset": "ribbon", "colliders": [
        {"type": "sphere", "x": 0.0, "y": 0.1, "z": 0.0, "radius": 0.08, "joint": "j17_Head"},
        {"type": "capsule", "a": {"x": 0.0, "y": 0.0, "z": 0.0, "radius": 0.11, "joint": "j15_Chest"},
         "b": {"x": 0.0, "y": 0.25, "z": 0.02, "radius": 0.11, "joint": "j17_Head"}},
    ]},
], "cooked_bones.strands")
strand_set = boneset.OwnSet(
    full="mymod:strands", number=0x23456789, guid="11223344-5566-7788-99aa-bbccddeeff00",
    names=["lock_0", "lock_1", "lock_2", "side_0", "side_1"],
    parents=[17, 102, 103, 103, 105], bind=[],
    rest=[((0.0, -0.05, 0.0), (0.0, 0.0, 0.0, 1.0))] * 5,
    chains=(), swinging=set(), warnings=[], mod="mymod", key="strands",
    strands=parsed_strands, strand_joints=((102, 104), (105, 106)),
    strand_chains=((102, 103, 104), (105, 106)),
    strand_colliders=((17, 17, (0.0, 0.1, 0.0), (0.0, 0.1, 0.0), 0.08),
                      (15, 17, (0.0, 0.0, 0.0), (0.0, 0.25, 0.02), 0.11)),
    strand_masks=(0, 3),
    routes=[("aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee", "11111111-2222-3333-4444-555555555555"),
            ("bbbbbbbb-cccc-dddd-eeee-ffffffffffff", "22222222-3333-4444-5555-666666666666")],
)
(out / "strand.kbones").write_bytes(strand_set.file())
# 31 frames, one second: the head turns 90 degrees about z and stays where it is; the first own bone moves up a metre and doubles
turn, place, size = boneclip.TURN, boneclip.PLACE, boneclip.SIZE
import math  # noqa: E402

still, one = (0.0, 0.0, 0.0), (1.0, 1.0, 1.0)
frames = [f / 30 for f in range(31)]
head = [(still, (0.0, 0.0, math.sin(t * math.pi / 4), math.cos(t * math.pi / 4)), one) for t in frames]
first = [((0.0, t, 0.0), (0.0, 0.0, 0.0, 1.0), (1.0 + t, 1.0, 1.0)) for t in frames]
(out / "line.kbclip").write_bytes(boneclip._file([(17, turn, 1.0, head), (102, place | size, 0.5, first)], [39], 31, 1.0, True, line))
