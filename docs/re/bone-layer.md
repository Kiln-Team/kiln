# The bone layer: what was read in the game (0.2.0-dev.33.34)

Behind `native/services/visuals/bone_layer.{cpp,h}`, `bone_layer_core.h`, `body_proportions_core.h`, `own_follow_core.h` and
`sigdb/symbols/{client,server}.d/bone-layer.json`. Addresses are those of client 27410447. Static reading only:
**nothing here is seen in a running game yet.** `native/services/visuals/tests/bone_layer_sigdb_test.py` checks the
addresses on the six measured clients and five measured servers.

## The tap (`anim/GraphPoseReady`, `combat.graphEval.poseReady`)

- The graph evaluator `0x935870` takes the instance (`rcx`), the pass (`r8b`) and dt. Near its end, at `0x935c61`, it
  calls `0x92b3f0`, which builds the 36 attachment slots from the frame on top of the pose stack. The callers copy the
  stack to the finished joints (`instance+0x630`) after the evaluator returns. So a change made to the top frame at the
  call is seen by the slots and by the drawing.
- The block from its two guarding tests to the call is the same, instruction for instruction, on the client and the
  server (`0x76e321` on 27410843). Registers: `rdi` instance, `rcx` pose stack, `r14` graph, `r15b` pass.

## Once a frame: the last pass only

- The animation jobs run the evaluator with pass 0 (`0x94de80`) and, for instances on the two-pass list, again with
  pass 1 (`0x94e0d0`). `instance+0x508` says which an instance is; it is set when the instance is made (`0x93b7e0`) and
  by the preview's setter (`0x948260`), from whether the graph has a second root.
- So the layer acts when `pass == (instance[0x508] ? 1 : 0)`.
- Node type 59 (`0x92de2c`) starts from the last finished joints. In the player's graph the two passes' trees have no
  node in common and the post process input is only in pass 1, so a change made in the last pass is not fed back into
  the next frame.
- The evaluator returns early for a pose nothing changed (`instance+0x428`, not `instance+0xf52`, the same input hash)
  and clears `instance+0xf52` as it starts (`0x93595c`). Kiln sets that byte on the instances in its table, and in the
  first of two passes.

## The pose stack (`anim/PoseStackTop`, `0x93e370`)

Depth at `+0x30`, aligned joint stride `+0x38` (`ModelPose.alignedJointCount` from `hierarchy+0x34+0x08`, set by
`0x920670`: `104` for the `102`-joint player skeleton, rounded up to 4 for SIMD), frame size `+0x28` (`48 * stride + 16`),
buffer `+0x18`; the top frame is `buffer + (depth - 1) * frame`, three arrays of 16-byte elements strided by `stride`:
turns at `0`, places at `16 * stride`, sizes at `32 * stride`. At depth 0 the game reads static tables instead: Kiln
leaves it. A hierarchy has its unaligned joint count (`102`) at `+0x30` and its parents (`u16`, `0xffff` for the root)
at `+0x18` as a relative offset.

## The instance of a graph handle (`anim/GraphInstance`, `0x941920`)

The program `client_update_animation_graph_2` passes its `AnimationGraphSystem` to `0x2886b0`, which calls
`0x941880`, one of two identical copies of "system, handle → instance". It takes the system's lock, so Kiln calls the
other copy instead of reading the table.

## The pose store and the matrices

- `anim/PoseSubmit` (`0x114920`) shows how a render pose handle names a record: index in the low 16 bits, shard and
  slot by the store's shift and mask, record at `slot * stride` of the shard. The record has the joints' first index and
  count into the store's local joints (48 bytes each) and model matrices (64 bytes each). The store is
  `RenderScene+0xa0` (`+0x98` on 26430625). The submit leaves a pose clean when its local joints did not change.
- `anim/PoseMatrices` (`0x173dd0`: out span, in span, hierarchy) makes the model matrices, child times parent. A
  matrix's first three rows are the joint's X, Y and Z axes times its size, the fourth its place. Thickness therefore
  scales rows after it: a bone's own two other axes, nothing handed to its children's size.

## When the hips stay where the game has them

Longer legs lift the hips, but not off a seat, a bed, a wall, a hook, a glider or a mount. What counts is the state the
game itself goes by (`0x220ae0`, [player-state.md](player-state.md)): `currentState`, plus what the running action
sequence sets (`setStateMask`), minus what it takes away (`unsetStateMask`), the last two only while the sequence's
`IsActive` flag is on. `currentState` alone misses whoever sits, sleeps or glides by a sequence.

- Kiln reads them off `ClientActor` (through `BaseActor`, `ActionSequence` and `ActionSequencePlaybackContext`), and off
  `NetworkActor` where the client has no actor of its own for the character. All offsets come from the game's own type
  description.
- The hips stay in `Sitting`, `Sleeping`, `Dead`, `Climbing`, `ClimbingTransition`, `Attached`, `AttachedToHook` and
  `HangGliding`, and while `EntityAttachment.attachedToEntityId` names an entity (a rider: neither 0 nor all ones).
- Between the two the hips take 250 ms. Not read in this step: they stay as they were. Whether another player's
  `ClientActor` has the sequence masks on this PC is not known; it should, as the client plays the sequence too.

## The clock and the time a step has

- A clip's start and end are stamped by the managed side with the performance counter. The native side reads the same
  clock (`std::chrono::steady_clock`), never `GetTickCount64`: the two drift apart by seconds and the second moves in
  steps of 16 ms.
- `kiln.world` takes a stage out for good when it needs over 1 ms ten times in a row. Both bone stages stop at 400 us a
  slice; whoever is left keeps the bones it had and comes first in the next step. The log says so once, with the names.
- Every call into the game and every read of its memory is guarded on the spot: a fault must not unwind past a lock.
  After one the service takes its stages out, and its capability row says why.
- The game does not unlink what is bound to a pose it takes back (`0x1096e0`). A pose of a mod's own bones is therefore
  released two steps after it was last handed out.

## The player's skeleton

102 joints, X runs along a bone. 1 pelvis, 2 to 5 and 6 to 9 the legs (hip, knee, ankle, toe), 17 head with 18 to 38
under it, 39 and 69 the shoulders, 100 and 101 helpers. Sets of a mod's own bones put theirs after joint 101.

## The `.kbones` set file (`KBN1`, optional `KST1` and `KRG1` blocks)

Cooked by `tools/modelcook/cook/boneset.py` (`cook/strands.py` for strands), read by `native/services/visuals/own_pose_core.h`
(`kop::Set`), `native/services/visuals/strand_file_core.h` (`kst::File`) and `managed/services/Kiln.Blocks/Items/BoneFiles.cs`
(`BoneCooked`). Little-endian throughout. After the names come tagged blocks, each at most once and in this order: `KST1`
(strands), `KRG1` (rig, since 0.2.0-dev.33.46). Anything else there, a cut block or a byte too many: the whole file is refused
with a reason in the log, and its models keep their resting shape.

- **Base `KBN1` header (48 bytes):** `char[4] "KBN1"`, `u16 version` (1), `u16 game_joints` (102), `u16 own` (1..153),
  `u16 flags` (bit 0: every own bone swings), `u8 skeleton[16]`, `u8 cloth_collider[16]` (all zero), `u32 number` (FNV-1a 32 of
  `"mod:name"`, non-zero).
- **Own bone rows (`own * 48` bytes):** `u16 parent` (`< 102 + i`), `u16 flags` (bit 0: native swing), `f32 rot[4]` (xyzw),
  `f32 pos[3]`, `f32 scale[3]`, `u32 name_offset` (from file start). For strand sets, these rows hold body 0's resting pose (`bodies[0].rest`).
- **Names** are packed in joint order from `48 + 48 * own`, each immediately following the previous NUL terminator.
  The cook requires distinct, nonempty names made of ASCII letters, digits and underscores. A leading `j` followed by
  a digit is reserved for player bones. Sets without a block end at the last NUL byte. The file limit is 32 MiB.
- **Optional `KST1` tagged block (starts right after the last name's NUL byte):** present only for sets with `strands`. When
  present, `KBN1.flags` bit 0 and every bone's swing bit stay `0`.
  - **Block header (12 bytes):** `char[4] "KST1"`, `u16 version` (1), `u16 solver_version` (1), `u32 payload_length` (must reach
    the exact end of the file or the start of a `KRG1`).
  - **Set header (12 bytes):** `u16 body_count` (`1` or `2`), `u16 route_count` (0..4096), `u32 flags` (0), `u32 reserved` (0).
  - **Bind pose (`own * 28` bytes, always present):** `own` × `{ f32 turn[4] (xyzw), f32 place[3] (xyz) }` relative to parent in
    game space (scale 1), exposed as `kst::File::bind`. Strand sets also require unit scale in the KBN1 rows.
    Each local position component must be within 100 m of the parent. In each body the link lengths must agree with
    the bind lengths within 1 mm, allowing for float32 rounding. Links along a strand must measure 1 µm to 10 m.
  - **Bodies (`body_count` entries, accessed via `kst::File::body(bool female)`):** each starts with an 8-byte body header
    (`u16 strand_count` 1..76, `u16 collider_count` 0..32 or 0..16 when any strand in that body uses body shapes, `u32 reserved` 0).
    Body 0 takes its `rest` pose from KBN1's own rows; body 1 (optional female) writes its own resting pose (`own * 28` bytes,
    same `{ f32 turn[4], f32 place[3] }` layout) right after its body header. Then that body's strands and colliders:
    - **Strands (`strand_count` entries):** `u16 root_joint`, `u16 tip_joint` (both own joints `102..102+own-1`, 2..153 bones along
      one branch, disjoint within the body; any strand anchored on a bone of another strand comes after its carrier), `u32 collider_mask` (bit `i`
      enables body collider `i`, bits `>= collider_count` zero), `u16 body_shapes` (16-bit mask: bit `n` enables Kiln body shape `n`;
      strand uses the body when `body_shapes != 0`; every mask value is accepted), `u16 settings_count`
      (`>= 32`, `<= 256`), `u8 support_kind` (`0` none, `1` own collider `< collider_count`, `2` body shape `< 16` requiring `body_shapes != 0`, bit need not be set),
      `u8 support_index` (`0` when kind `0`), `u16 reserved` (`0`), `f32 outward[3]` (upright game bind model space, `|c| <= 1000`,
      zero = solver derives it), followed at byte 28 by `f32[settings_count]` in exact `kiln::strands::v1::Settings` order: 8 curves of 3 floats
      (`bendStiffness` `[0, 32]`, `damping` `[0, 30]`, `lag` `[0, 3]`, `gravityScale` `[-10, 10]`, `inertia` `[0, 10]`, `wind` `[0, 10]`,
      `radius` `[0, 0.5]`, `cohesion` `[0, 1]`), 5 scalars (`delay` `[0, 0.5]`, `drag` `[0, 10]`, `angular` `[0, 10]`,
      `maxSlope` `[0.01, 4]`, `lift` `[-4, 4]`), and 1 vector (`axisResponse` `[0, 32]` each). Trailing floats past 32 are checked finite and ignored
      by v1.
    - **Colliders (`collider_count * 32` bytes):** `u16 joint_a`, `u16 joint_b` (`< 102 + own`; an active collider used by strand `i`
      must not attach to a bone owned by or below strand `>= i`), `f32 a[3]`, `f32 b[3]` (upright game bind model space, `|c| <= 100` m;
      sphere repeats joint and point), `f32 radius` (`[0.01, 0.50]` m). At runtime the file's own
      colliders come first (keeping their `collider_mask` bits) and Kiln's body shapes follow. A custom collider used
      for support is active even if its bit is clear. The radius at rest must be below 10 m after scaling by the mean
      of the two endpoint width ratios between rest and bind.
  - **Routes (`route_count * 32` bytes):** `u8 source_guid[16]` (REST model GUID, non-zero, unique), `u8 companion_guid[16]`
    (derived companion GUID, non-zero, `!= source_guid`).
- **Optional `KRG1` tagged block (after the names, or after a `KST1`; since 0.2.0-dev.33.46, mod API 0.2.86):** present only for
  sets with `followProportions`, `adjustable` or `springs`. No bone of such a set swings, and the KBN1 rows have scale 1, as with
  strands.
  - **Block header (12 bytes):** `char[4] "KRG1"`, `u16 version` (1), `u16 spring_solver_version` (1), `u32 payload_length` (to
    the exact end of the file).
  - **Set header (16 bytes):** `u16 body_count` (`1` or `2`; the `KST1`'s when there is one), `u16` 0, `u32 flags` (bit 0
    `HasRests`: set without a `KST1`, clear with one; bit 1 `FollowsSprings`, since 1.0.5), `u32 route_count` (0..16384; 0 with a `KST1`), `u32` 0.
  - **Bone flags (`own` bytes, then zeros up to a multiple of 4):** bit 0 the bone follows the body's proportions, bit 1 a
    character can adjust it.
  - **With `HasRests`:** the bind pose, then with two bodies the female rest, both `own * 28` bytes as in `KST1`. Body 0's rest is
    KBN1's rows. Each place within 100 m of the parent.
  - **Springs, once per body:** `u16 spring_count` (0..own), `u16` 0, then the springs, ascending by joint, one per bone and none
    on a strand's bone: `u16 joint`, `u16 settings_count` (`>= 22`, `<= 64`), `u32 flags` (bit 0: offsets grow with the bone's
    size), `f32[settings_count]`. Floats past 22 are checked finite and ignored. The 22, in order:

    | # | Setting | Unit | Range |
    |---|---|---|---|
    | 0 | stiffness | rad/s | 0.5 to 200 |
    | 1 | damping | of critical | 0.05 to 4 |
    | 2, 3, 4 | inertia: level, vertical, turning | factor | 0 to 10 |
    | 5 | gravityScale | factor | -10 to 10 |
    | 6 | wind | factor | 0 to 10 |
    | 7 | drag | 1/s | 0 to 50 |
    | 8 | tilt | degrees per cm of offset | 0 to 90 |
    | 9 | maxTilt | degrees | 0 to 90 |
    | 10 | squash | factor | 0 to 1 |
    | 11 | maxSquash | factor | 0 to 0.5 |
    | 12, 13, 14 | minOffset x, y, z | m | -1 to 0 |
    | 15, 16, 17 | maxOffset x, y, z | m | 0 to 1 |
    | 18 to 21 | the spring's frame, x y z w | turn | length 1 (its square within 0.1 %) |

    The frame turns the axes of the spring's anchor, which is the bone's parent, at the bind pose into the character's upright ones.
  - **Routes (`route_count * 32` bytes):** as in `KST1`, in ascending order of `source_guid`.
  - **With `FollowsSprings`:** `u16 length` (not 0) and the full name of the set of another mod whose strength and tuning the
    springs take over, `<mod id>:<set>` in UTF-8, then zeros to a multiple of 4. The managed side does the following
    (`SpringStrengths.cs`); native only checks the field. It is in the file for a set that only `assets/cook.json` names.

A Kiln before 1.0.5 refuses a file with `FollowsSprings`, as it refuses the block. Without the field a file is byte for byte what it was.

A Kiln before 33.46 looks only for a `KST1` behind the names. It takes a file with a `KRG1` alone as a plain set without routes,
and refuses the strands of a file with both. In either case the resting models are drawn.

## The layers of an own bone

Since 0.2.0-dev.33.46 (mod API 0.2.86). What an own bone's joint, relative to its parent, is made of, one after the other:

1. the set's rest, of the character's body where the file has two;
2. clips (`set_playing`);
3. the character's own shape (`set_shapes`, `set_preview_shapes`): only bones with the adjustable flag; of two rows for a bone the
   later one;
4. turns by code (`set_turns`);
5. the body's proportions, only bones with the follow flag: the place here, the thickness on the matrices (below);
6. springs;
7. strands.

`kiln.internal.own_bones` `drawn` gives the joint after all of them, as it was submitted. Thickness is on the matrices and isn't
in it. A row of the shape for an unknown set or for a bone that can't be adjusted is kept and draws nothing. The shapes go with
their owner, and one owner's set can be another owner's to shape. Tests: `own_pose_test.cpp`, `strand_slots_test.cpp`,
`strand_figure_test.cpp`.

## Bones that follow the body

`own_follow_core.h` has the places, `kbl::thicken` in `body_proportions_core.h` the matrices. Let `a` be the player's bone an own
bone hangs on (the head for everything in 17 to 38), `length` and `t` its two factors, `T = (t, t, t)` for a round bone (the
head's block, 39, 69) and `(1, t, t)` for any other, and `N` the own bone's turn and size from `a`, rows as the engine has them.

- **Place, on a player's bone:** scaled by `(length, t, t)` along that bone's axes. In the head's block along the head's, as the
  player's own face bones are. That uses the finished turns of the bones between. Without the player's skeleton
  (`set_player_skeleton`) it is the bone's own axes, which is the same unless the head's length and thickness differ.
- **Place, on another own bone:** only when both follow: `place x N x T x N^-1` with the parent's `N`.
- **Matrix:** the three axis rows become `N x T x N^-1` times themselves. `thicken` reads that off the finished rows of `a` before
  `a` is thickened itself, so the turn of clips, shapes, springs and strands is in it without anything published each frame. A
  bone's own X is not the axis: an own bone may be turned against the player's.
- A bone without the flag is drawn as before 33.46: its place stays, in the head's block it takes the head's thickness, anywhere
  else none. In a strand only the first bone's place follows, the links keep their length.

What the tests hold it to (`own_follow_test.cpp`, and `bone_service_test.cpp` through the services): with a length of 1, or on a
round bone a length equal to its thickness, a corner on such a bone lies where it would lie on the player's bone, for any turn,
depth and thickness, within a thousandth of a millimetre. So there should be no seam. The size of a shape and the thickness
multiply once: a scale of 1.5 on a body of thickness 1.2 is 1.8 across.

- **Three different sizes on a bone shear its children.** A parent's size is handed down in its own axes, so a child that is
  turned against it comes out skewed. Uneven sizes belong on last bones.
- **Light under uneven sizes.** Normals and tangents go through the same matrix as the places in the G-buffer vertex shader
  (`Model_GBuffer_GpuCulling2_Instanced`, client 27410447) **[spv]**, not through its inverse transpose. That is right for turns
  and for a size that is the same on all axes. Under uneven sizes a normal leans the wrong way: at 45 degrees by about 10 degrees
  for a factor of 1.2 and 23 for 1.5 **[inf]**. The body's own thickness has had the same error since proportions exist. The other
  passes' vertex shaders were not read, and nobody has compared the light in a game.
- **The edge of the picture.** The GPU culling (`Culling2_Instanced` in `renderer/culling_2/culling_2.gpc`) tests the model's
  `boundingSphere` times the instance's size at the instance's place: too few pixels, outside the frustum, behind the depth
  pyramid **[spv]**. No joint and no pose goes into it. So a bone that reaches far out of the cooked sphere, by a clip, a shape, a
  spring or a longer body, should take the whole part with it when the sphere leaves the picture. The cook has to leave room;
  nothing at run time does. Whether the sphere of a single mesh is tested as well, and what `boundingBox` is for, was not read.

## Springs

Since 0.2.0-dev.33.46 (mod API 0.2.86). `spring_motion_core.h` (`ksp`) has the motion, without the game; `Runtime::step_springs` in
`strand_slots_core.h` calls it. A spring is a mass behind its bone. The bone's place after layers 1 to 5 is `P`, the mass is at
`P + y`, in metres of a character of height 1:

`y'' + (2 damping stiffness + drag) y' + stiffness^2 y = -drag (V - wind) + gravityScale 9.81 (down - down at the bind pose)`

- **A step is the exact solution**, whatever the time: `P` goes straight through a frame, and what its speed changed by goes into
  `y'` at the start, weighted by `inertia` (the anchor's turning, level, up and down). At a steady pace nothing pulls, so without
  drag the bone is at its rest while the character runs.
- **Limits** are in the spring's frame, which its anchor carries along. The offset is never past one. A mass at a limit stays there
  until the pull has used up the push it came with.
- **Drawn:** the offset on the bone's place; `tilt` by the part of it square to the bone, whose direction is the one to its child
  bones, or its Y axis when it has none; `squash` times the centimetres up or down on the axis nearest the character's up, the
  other two so that the volume stays. The strength multiplies all three, and the bone still keeps its limits.
- **Strength and tuning** (`kop::Table`: per owner, for a set or one joint of it; the tuning since 1.0.5, `set_spring_tuning`). Each
  factor multiplies the cooked setting, the player's strength, the set's and the bone's multiply each other, and the product is
  clamped to the setting's cooked range, so a step never gets a number the file could not hold. The limits are not tuned. A change
  takes over in 0.15 s (`kEases`, `Motion::settle`): the factors go to the new ones in a straight line, the mass keeps its place and
  its speed, and each frame is still the exact solution with the factors of that frame. So the bone neither jumps nor gets a push.
  Factors that change in every frame are followed 0.15 s less one frame behind, at any frame rate; of a wave of 1 Hz about three
  quarters of its height are left, of 4 Hz a quarter. The C table takes each factor from 0 to 100, as it only guards the sums; what a
  mod may say is narrower (`SpringTuning.cs`: strength 0 to 4, stiffness and damping 0.1 to 10, the others 0 to 10).
  Before 1.0.5 a changed strength took over within one frame. At strength 0 the bone goes to its rest in that time and then costs
  what it did before. A motion that starts from rest has the new factors at once.
- **From rest, without a kick:** another body, file, base pose or world, a teleport, more than 3 m or 60 m/s in a frame, a pause
  over 0.25 s, strength 0 before, and a figure's clock going back. A change of the shape or the proportions moves `P` and is no
  movement: the swing goes on as it was. So does a change of the character's height.
- **At rest it is the rest**, bit for bit, when nothing pulls.
- **Between frame rates:** a free spring differs from one at 1440 frames a second by 0.4 mm in the mean and 1.3 mm at most at 60,
  1.5 and 5 at 30. Hard against limits of 2 cm it is 2 mm in the mean and 14 at most at 60, because what the character did is known
  only once a frame.
- **Cost of a step** (measured on a server with a fast core): 0.03 us at strength 0, 0.8 us for one spring, 4 for 8, 19 for 40.

Tests: `spring_motion_test.cpp`, `strand_slots_test.cpp`, `strand_figure_test.cpp`, and the scenarios `springs` of both service
tests. Nobody has seen one in a game yet.

## Not done

Clips, turned bones and a mod's own bones on the game's character previews: those are other instances of the graph, without an
entity of the client's world. Only the body shape reaches them (below), and parts that need no bones of a mod's own.

## The character preview

`native/services/visuals/preview_shape.cpp` (whose figure it is: `preview_subject.cpp`), `sigdb/symbols/client.d/body-preview.json` (feature `visuals.body_preview`, since
0.2.0-dev.33.42). Offsets are captured from the instructions that use them; `tests/preview_shape_sigdb_test.py` checks them on every
measured client.

- `preview/Update` (gate function `preview.update`) runs the figure on one thread: it evaluates the graph of the preview's own
  instance, hands the finished joints to the preview's pose in the preview's own scene (`0x246eaa`), and has the models drawn
  from that pose once both are there (`0x246fb2`).
- While such a call runs, the tap above lays the shape over the pose when the evaluated instance is the preview's. The
  instances use the same skeleton and the same retarget tables as in the world and the shape goes on after them, in the last
  pass, so a size lands on the same bone in both. The barber's figure uses the world's two-pass graph, the inventory's a
  one-pass one.
- Thickness goes on the matrices `anim/PoseMatrices` makes, for the one pose of that figure.
- One preview serves the barber, the inventory and item tinting in the world; PreGame has its own (`[pregame+0x250]`). The
  call to `preview/Update` cannot distinguish identical outfits on different characters. On client 27410447 the local
  equipment, item tinting, barber and selection list call `preview/AppearancePrefix` at `0x38dbce`, `0xc199b5`, `0xbfc05f`
  and `0x84ef75` (the fifth caller, `0x463860`, fills the Journal's NPC-only directory and stays unmarked). Every slot in
  the selection list carries a `u16` key. The creator uses the save slot. Selection uses the slot occupant's display ID, which changes with its GUID.
  The character editor service supplies the active mode/slot and the PreGame slot table (`[pregame+0x140]` → `SaveSystem*`).
  Local `Ui.CreateCharacterPreview` copies the marked `0x840`-byte local records verbatim and passes them to `preview/Update`,
  so `preview_shape` accepts valid current-round `Own` marks from outside the game image while `Ui.CreateEntityPreview`
  (which calls `AppearancePrefix` from `kiln.ui`, unmarked) stays untouched.
- A source marker travels with the transient 0x840-byte copy of the records. The producer walks 24 records at stride
  0x58 with RSI at +0x50. Its last field is the single byte at +0x54 (`0x1250da2`). Update walks the copy with R15 at
  this flag (`0x24709f`, `0x2473a5`, `0x2474be`, `0x247518`). Kiln uses padding at +0x56 and +0x57 of the first six
  records for the subject kind (`Own`, `Barber`, `Creator`, `Selection`), slot, link generation and signature. It erases an
  old marker on reuse by another producer. The marker never enters CharacterSetup or a save. Per-preview mesh tracking lets
  inventory and `Ui.CreateCharacterPreview` hold independent poses at once; a missing marker, an unsized slot, another
  subject or an empty preview drops that preview's thickness before the game can reuse the pose. A new generation ignores an
  update still in progress.
- The links are in only while there is a shape (active or selection slot). The one that marks the records stays while a
  mod's body parts or strands use it too ([building.md](building.md) 3.2.5).
- Not done: camera auto-framing (main menu and inventory camera presets stay fixed).
