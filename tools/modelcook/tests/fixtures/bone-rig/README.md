# Cooked bone sets with a KRG1 block

Origin and license: created for Kiln's own tests (MIT license). `tools/modelcook/tests/make_bone_rig.py` writes them, with a made-up player of 102 bones
whose head and pelvis have axes of their own.

Read by `tools/modelcook/tests/test_rig.py` (which also makes them again and compares the bytes), by `managed/tests/Kiln.Blocks.Tests/BoneRigTests.cs`, and
free for native tests. The layout is in `tools/modelcook/cook/rig.py`; own bones are counted from joint 102.

- `shapes.kbones`: no strand, no spring. `ear_L`, `tip_L`, `ear_R`, `tip_R`, `horn`; every bone but `horn` follows the body's proportions, every bone but
  `tip_R` is adjustable. Two bodies: the female ears and the horn sit 0.03125 m lower. Six routes.
- `ears.kbones`: the same bones, all following, with springs on `ear_L`, `tip_L` and `ear_R` (`tip_L` has the default settings) and another one for a female
  body, on `horn`. The female rest is the same as the other. One route.
- `tail.kbones`: a KST1 with one strand (`tail_0` to `tail_2`, preset `tail`), then a KRG1 with a spring on `pouch` (joint 105); `tail_0` follows. One body;
  the two routes are in the KST1.
