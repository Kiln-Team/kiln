#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Writes a bone set and a clip with the cook's own writers (tools/modelcook), for the native readers' test bone_files_test.cpp, which knows
what is in them. Usage: cooked_bones.py <folder>"""
import math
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
strand_rest = [((0.0, -0.05, 0.0), (0.0, 0.0, 0.0, 1.0))] * 5
strand_set = boneset.OwnSet(
    full="mymod:strands", number=0x23456789, guid="11223344-5566-7788-99aa-bbccddeeff00",
    names=["lock_0", "lock_1", "lock_2", "side_0", "side_1"],
    parents=[17, 102, 103, 103, 105], bind=[],
    rest=strand_rest, bind_local=strand_rest,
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
(out / "strand.spec.sha256").write_text(strands.spec_hash(parsed_strands), encoding="ascii")

# a 2-body strand set with distinct bind pose, body 0 rest pose, body 1 (female) rest pose, and per-body strands
bind_local_2 = [((0.0, -0.08, 0.0), (0.0, 0.0, 0.0, 1.0))] * 5
s20, c20 = math.sin(math.radians(20.0) / 2.0), math.cos(math.radians(20.0) / 2.0)
s35, c35 = math.sin(math.radians(35.0) / 2.0), math.cos(math.radians(35.0) / 2.0)
male_rest_2 = [((0.0, -0.08, 0.0), (s20, 0.0, 0.0, c20)), *bind_local_2[1:]]
female_rest_2 = [((0.0, -0.08, 0.0), (0.0, 0.0, s35, c35)), *bind_local_2[1:]]
female_strands = strands.parse_strands([
    {"rootJoint": "lock_0", "tipJoint": "lock_2", "preset": "frontLock"},
], "cooked_bones.female_strands")
body0_2 = strands.StrandBody(
    rest_local=tuple(male_rest_2),
    strands=parsed_strands,
    strand_joints=((102, 104), (105, 106)),
    colliders=((17, 17, (0.0, 0.1, 0.0), (0.0, 0.1, 0.0), 0.08),
               (15, 17, (0.0, 0.0, 0.0), (0.0, 0.25, 0.02), 0.11)),
    collider_masks=(0, 3),
    supports=(strands.StrandSupport(strands.SUPPORT_BODY_SHAPE, 9, parsed_strands[0].outward),
              strands.StrandSupport(strands.SUPPORT_NONE, 0, parsed_strands[1].outward)),
    baked_settings=(strands.bake_settings(parsed_strands[0], 0, 0.16), strands.bake_settings(parsed_strands[1], 1, 0.08)),
    strand_chains=((102, 103, 104), (105, 106)),
)
body1_2 = strands.StrandBody(
    rest_local=tuple(female_rest_2),
    strands=female_strands,
    strand_joints=((102, 104),),
    colliders=(),
    collider_masks=(0,),
    supports=(strands.StrandSupport(strands.SUPPORT_NONE, 0, female_strands[0].outward),),
    baked_settings=(strands.bake_settings(female_strands[0], 0, 0.16),),
    strand_chains=((102, 103, 104),),
)
female_set = boneset.OwnSet(
    full="mymod:strands_female", number=0x456789ab, guid="33445566-7788-99aa-bbcc-ddeeff001122",
    names=["lock_0", "lock_1", "lock_2", "side_0", "side_1"],
    parents=[17, 102, 103, 103, 105], bind=[],
    rest=male_rest_2, bind_local=bind_local_2,
    chains=(), swinging=set(), warnings=[], mod="mymod", key="strands_female",
    bodies=(body0_2, body1_2),
    routes=[("aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee", "11111111-2222-3333-4444-555555555555")],
)
(out / "strand_female.kbones").write_bytes(female_set.file())

# Every preset from strand_presets.json once in a single cooked .kbones (for C++ strand_file_test verification)
preset_names = list(strands.PRESETS)
preset_specs = strands.parse_strands(
    [{"rootJoint": f"p{i}_0", "tipJoint": f"p{i}_1", "preset": name} for i, name in enumerate(preset_names)],
    "cooked_bones.all_presets",
)
preset_names_list, preset_parents, preset_rest, preset_joints, preset_chains = [], [], [], [], []
for i in range(len(preset_names)):
    r = 102 + 2 * i
    preset_names_list += [f"p{i}_0", f"p{i}_1"]
    preset_parents += [17, r]
    preset_rest += [((0.0, -0.05, 0.0), (0.0, 0.0, 0.0, 1.0)), ((0.0, -0.30, 0.0), (0.0, 0.0, 0.0, 1.0))]
    preset_joints.append((r, r + 1))
    preset_chains.append((r, r + 1))
all_presets_set = boneset.OwnSet(
    full="mymod:all_presets", number=0x3456789a, guid="22334455-6677-8899-aabb-ccddeeff0011",
    names=preset_names_list, parents=preset_parents, bind=[], rest=preset_rest,
    chains=(), swinging=set(), warnings=[], mod="mymod", key="all_presets",
    strands=preset_specs, strand_joints=tuple(preset_joints), strand_chains=tuple(preset_chains),
    strand_colliders=(), strand_masks=(0,) * len(preset_names),
    routes=[("cccccccc-dddd-eeee-ffff-000000000000", "33333333-4444-5555-6666-777777777777")],
)
(out / "all_presets.kbones").write_bytes(all_presets_set.file())
# 31 frames, one second: the head turns 90 degrees about z and stays where it is; the first own bone moves up a metre and doubles
turn, place, size = boneclip.TURN, boneclip.PLACE, boneclip.SIZE

still, one = (0.0, 0.0, 0.0), (1.0, 1.0, 1.0)
frames = [f / 30 for f in range(31)]
head = [(still, (0.0, 0.0, math.sin(t * math.pi / 4), math.cos(t * math.pi / 4)), one) for t in frames]
first = [((0.0, t, 0.0), (0.0, 0.0, 0.0, 1.0), (1.0 + t, 1.0, 1.0)) for t in frames]
(out / "line.kbclip").write_bytes(boneclip._file([(17, turn, 1.0, head), (102, place | size, 0.5, first)], [39], 31, 1.0, True, line))
