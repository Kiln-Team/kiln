# The bone layer: what was read in the game (0.2.0-dev.33.34)

Behind `native/services/visuals/bone_layer.{cpp,h}`, `bone_layer_core.h`, `body_proportions_core.h` and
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

## The `.kbones` set file (`KBN1` and optional `KST1` block)

Cooked by `tools/modelcook/cook/boneset.py` (`cook/strands.py` for strands), read by `native/services/visuals/own_pose_core.h`
(`kop::Set`), `native/services/visuals/strand_file_core.h` (`kst::File`) and `managed/services/Kiln.Blocks/Items/BoneFiles.cs`
(`BoneCooked`). Little-endian throughout:

- **Base `KBN1` header (48 bytes):** `char[4] "KBN1"`, `u16 version` (1), `u16 game_joints` (102), `u16 own` (1..153),
  `u16 flags` (bit 0: every own bone swings), `u8 skeleton[16]`, `u8 cloth_collider[16]` (all zero), `u32 number` (FNV-1a 32 of
  `"mod:name"`, non-zero).
- **Own bone rows (`own * 48` bytes):** `u16 parent` (`< 102 + i`), `u16 flags` (bit 0: native swing), `f32 rot[4]` (xyzw),
  `f32 pos[3]`, `f32 scale[3]`, `u32 name_offset` (from file start). For strand sets, these rows hold body 0's resting pose (`bodies[0].rest`).
- **Names** are packed in joint order from `48 + 48 * own`, each immediately following the previous NUL terminator.
  The cook requires distinct, nonempty names made of ASCII letters, digits and underscores. A leading `j` followed by
  a digit is reserved for player bones. Sets without strands end at the last NUL byte. The file limit is 32 MiB.
- **Optional `KST1` tagged block (starts right after the last name's NUL byte):** present only for sets with `strands`. When
  present, `KBN1.flags` bit 0 and every bone's swing bit stay `0`.
  - **Block header (12 bytes):** `char[4] "KST1"`, `u16 version` (1), `u16 solver_version` (1), `u32 payload_length` (must reach
    exact EOF).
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
