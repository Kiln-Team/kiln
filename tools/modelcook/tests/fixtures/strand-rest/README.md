# Strand resting-pose test fixtures

Origin and license: created for Kiln's own strand solver tests (MIT license; the only reference data are the player skeleton's 102 bones).

- `model.glb`: 52-triangle strip bound to `lock_0` through `lock_6` under `j17_Head`. Bind tip (`lock_6`) is `(0, 1.579000, -0.150000)` in glTF metres.
- `rest_applied.glb`: same armature with `lock_2` bent 40 degrees using Blender's **Apply Pose as Rest Pose** (no mesh). Tip (`lock_6`) is `(0, 1.604735, -0.220706)`.
- `rest_unapplied.glb`: same posed nodes and tip (`lock_6` at `(0, 1.604735, -0.220706)`), exported from Pose Mode without applying as rest pose so the skin retains the original bind inverse bind matrices.
