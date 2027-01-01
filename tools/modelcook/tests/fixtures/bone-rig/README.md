# Cooked bone sets with a KRG1 block

Origin and license: created for Kiln's own tests (MIT license). `tools/modelcook/tests/make_bone_rig.py` writes them, with a made-up player of 102 bones
whose head and pelvis have axes of their own.

Read by `tools/modelcook/tests/test_rig.py` (which also makes them again and compares the bytes), by `managed/tests/Kiln.Blocks.Tests/BoneRigTests.cs` and by
`native/services/visuals/tests/bone_rig_files_test.cpp`. The layout is in `tools/modelcook/cook/rig.py`; own bones are counted from joint 102.

- `shapes.kbones`: no strand, no spring. `ear_L`, `tip_L`, `ear_R`, `tip_R`, `horn`; every bone but `horn` follows the body's proportions, every bone but
  `tip_R` is adjustable. Two bodies: the female ears and the horn sit 0.03125 m lower. Six routes.
- `ears.kbones`: the same bones, all following, with springs on `ear_L`, `tip_L` and `ear_R` (`tip_L` has the default settings) and another one for a female
  body, on `horn`. The female rest is the same as the other. One route.
- `slots.kbones`: one set for four slots of the body, with a file for each body: `pad_L`, `pad_R`, `pouch_L`, `pouch_R`, `tail`, `tail_tip`. All follow and are
  adjustable, all but `tail_tip` have the same spring, and the female body has the set's springs in a rest of its own. Eight routes.
- `addon.kbones`: the bones of `ears.kbones`, none of them following or adjustable, with the default spring on `ear_L` and `ear_R`, in one body. Its springs follow
  the set `refined-bodies:body-bones`, whose name stands at the end of the file. One route.
- `tail.kbones`: a KST1 with one strand (`tail_0` to `tail_2`, preset `tail`), then a KRG1 with a spring on `pouch` (joint 105); `tail_0` follows. One body;
  the two routes are in the KST1.
