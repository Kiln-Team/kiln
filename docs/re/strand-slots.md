# World strand slots: what was read in the game (0.2.0-dev.33.43)

Behind `native/services/visuals/strand_slots_core.h`, `strand_slots.{h,cpp}`, `sigdb/symbols/client.d/strands.json`,
and the hooks in `own_pose.{h,cpp}`, `body_places.{h,cpp}`, `bone_layer.{h,cpp}` and `visuals.cpp`. Addresses are those
of client `27410447` unless noted otherwise. Static reading only: **nothing here has been observed in a running game
yet.** `native/services/visuals/tests/strand_slots_sigdb_test.py` checks both new probes, `body/InstanceLookup` target
agreement, mutation isolation, and program/reflection layouts on all six measured clients (`26430625`, `27054636`,
`27063612`, `27093864`, `27234833`, `27410447`).

## 1. Option C: companion model beside the game's slot

- `render_equipment_models_ag2` (`0x38dd30`) runs `body/EquipmentWorker` (`0x38e520`) per character. It resolves all
  24 `VisualEquippedItems` slots, selects variants via `visuals/SelectEquipmentModel` (`0xeb0d50`), compares each slot's
  selected model GUID against `RenderEquipment.lastModels` (`+0x60`, 24 × 16 B) and `RenderEquipment.renderPoseHandle`
  (`+0x310`), recreates/binds changed instances, writes transforms/teleports, colours (`RenderEquipment.colors`,
  `+0x1e0`, 24 × 12 B), blend shapes, hair/beard gradients (`body/slot.hair = 1`, `body/slot.beard = 3`), and calls
  `body/InstanceSetVisibility` (`0x100c20` via thunk `0xf8e00`) with view mask `0xffffffff` on every visit for every
  live handle (`0x38ebd2`).
- Kiln never writes `RenderEquipment` or hooks slot selection. Instead, for any routed source model (on any of the 24
  game slots or on a mod's placed part in `body_places.cpp`), the game keeps its resting-model instance bound to the
  102-joint player pose while Kiln manages a companion instance of the extended-skeleton model bound to Kiln's strand
  pose.
- Until the companion model finishes loading (`visuals.creature_model_loading`), its extended pose exists with allocated
  local joints (`anim/PoseSubmit` store check), and a first solved step has been submitted and verified, only the game's
  resting-model instance is visible. When ready, Kiln updates the companion's transform, colours, gradient, blend shapes
  and hidden regions, shows the companion for the exact view mask the game gave the original, and hides those view bits
  on the original in the same visit.

## 2. Two stages, one step

- Direct program registration ordinals on client `27410447`: render transforms (`551`/`554`/`556`), animation graph
  (`600`–`604`), pose (`624`, `update_animation_graph_pose_2`, `0x31fee0`), local hide (`626`), equipment (`627`,
  `render_equipment_models_ag2`, `0x38dd30`). Both `624` and `627` are pinned exclusive `RenderScene` writers on the
  client world thread.
- **Stage 1 (`AFTER update_animation_graph_pose_2`, `own_pose.cpp` -> `strand_slots.cpp`):** creates missing strand
  poses (`ownpose/Create`), reads the character's 102 finished graph joints, and prepares `102 + own` joints starting
  from `kst::File::body(female).rest` plus any bone-layer clips/turns, **without** calling `ownpose/Submit`. Also
  flushes retired poses whose bound-companion count has reached zero.
- **Stage 2 (`AFTER render_equipment_models_ag2`, `body_places.cpp` -> `strand_slots.cpp`):** runs after placed-part
  updates and `body_regions` hidden-region blending. Reads the exact `RenderTransform` and `RenderTeleportCount` the
  game just used for the character, verifies the strand pose's storage in `RenderScene` (`kbl::find_pose`), corroborates
  Stage 1's prepared input against the base pose's current 102 locals (or rebuilds directly when Stage 1 was skipped or
  body type changed), steps the solver (`ksm::Motion`) once per `(character, set)` under `ksm::Budget` (400 µs slice
  budget, using `Motion::last()` on the new 102 joints when skipped — never snapping to rest), calls `ownpose/Submit`
  once, reads back the submitted locals to confirm acceptance, publishes `Drawn` with that same placement, publishes
  matrix thickness into `bone_layer` before first visible use, then creates/binds/places/colours/blends/switches every
  matching companion.
- **Time and passes.** The client frame calls `0x9dc1a0` at `0x880fca`. It takes the nonnegative difference of the
  frame timestamp and the previous one at `world+0x15feeb8` (`0x9dc401..0x9dc42e`, helper `0x141670`) and stores it
  at `world+0xe19a88` (`0x9dc505`), or `storage+0x4c8`. The fixed clock period is next to it at `storage+0x4c0`.
  `SimStep` copies both to the worker record at +0x50 (`0xa335f2`), then `types/ProgramRunner` copies them to the
  job at +0x50 (`0x9b5f24`, job at `rsp+0x40` at `0x9b6385`). `rules/StepDelta` (`0x9cbad0`) returns the second
  value, `[job+0x58]`, in nanoseconds even on frames without a new tick.
- Kiln's `slice->step` counts client Pre calls. A repeated number still starts a new pass when the steady clock
  advances and an entity already seen in this pass reappears. Use the client's frame delta on both kinds of frame.
  Measuring between equipment callbacks only on repeats loses time spent on prediction before the previous callback
  (`0xa26fe9..0xa2703e`). Only a missing delta or a gap in Pre numbers needs the steady-clock interval. Pass it
  uncapped to `ksm::Motion`. Slices in one pass share the same interval and never sweep absent entities mid-pass.

### Sets with a rig block and no strands

Since 0.2.0-dev.33.46 (mod API 0.2.86). A set whose `.kbones` has a `KRG1` ([bone-layer.md](bone-layer.md)) but no strands goes
the same way: resting model in the game's slot, companion, routes, one pose per character and set, the same switch and the same
clean-up. "Is it ours to pose" is `kst::File::is_ours()`: strands or a rig block.

- Both stages make the pose with `Runtime::build_input`: rest, clips, the character's shape, turns, proportions. Stage 1 prepares
  it, stage 2 takes it while the player's joints under it are still the same, and makes it again otherwise.
  A set that no slot showed on its last visit is left out by stage 1; stage 2 makes its pose on the first visit that shows it.
- Without strands there is no `ksm::Motion`, no resting player skeleton (`set_player_rest`) and no share of the solver's budget:
  every visit submits. A set with strands needs all three, as before.
- Springs have one place, in stage 2, after the visit's time is known and before the strands. The figure's stage goes through the
  same code. Stage 1 has neither the character's placement nor the time and steps nothing. On a repeated time (`step_nothing`) the
  last motion is laid on the pose of now. They have no part in the budget: one step a visit, near or far, and none while every
  slot is hidden or at strength 0. In a set with strands they go on in the visits the strands sit out.
- The pose is refused, and the resting model shown, when a joint isn't finite, a turn has no direction, a place is over 100 km or
  a size over a million. Sets with strands keep the solver's tighter limits.
- Another body or another file under the same number starts the pose over from its own rest.
- Tests: `strand_slots_test.cpp` runs the whole life of the runtime a second time with such sets, `strand_slots_service_test.cpp`
  has the scenarios `rig` and `rig_broken`. Nobody has seen one in a game yet.

## 3. Clean-up order and independent Client Pre way out

- In `body/InstanceBindPose` (`0x114220`), instances bound to a pose live on an intrusive doubly-linked list rooted at
  the pose record (`prev`/`next` pointers on each instance). Releasing a pose while any instance is still linked does
  not unlink the instances; a subsequent bind can create a cycle in the pose list and hang the renderer.
- Kiln therefore tracks an explicit handle list per pose (`dep_handles`). Teardown always unbinds every companion first
  (`body/InstanceBindPose(h, 0)`), removes it (`visuals/RemoveInstances`), and only calls `ownpose/Release` once
  `dep_handles` is empty.
- **Independent recovery:** while any strand set is loaded or any companion/pose is live, `strand_slots.cpp` subscribes
  its own `KILN_TICK_PRE` callback on the client main thread (between `SimStep`s, after `StepPrograms` joins all jobs).
  - Requires `world.lifecycle` so `game_world_session(KILN_WORLD_CLIENT)` changes when a world stops (`WorldDestroy`),
    preventing any call into a gone `RenderScene`.
  - If either stage stops/faults or Stage 2 fails to arrive for 4 consecutive Pre ticks while the same world session is
    still alive, Pre restores every live suppressed original (verified via `body/InstanceLookup`), unbinds and removes
    every companion, releases held model references, and releases every empty pose.

## 4. New sigdb probes (`sigdb/symbols/client.d/strands.json`)

Both probes are scoped inside functions already resolved by `body-places.json` and capture no new function addresses
(zero new hooks or `gameFunctions` entries):

| Probe | Scope | Capture (all 6 clients `26430625..27410447`) | What it verifies |
|---|---|---|---|
| `@body/InstanceBindPose.pose` | `body/InstanceBindPose` (`0x114220`, size `640`) | `body/instance.pose = +0x130` (304, `min_votes: 2`) | Both the read (`+0xbf`: call to `body/InstanceLookup`, null check, `mov eax, [rax+0x130]`, compare to `ebx`) and the write (`+0x1ab`: `mov [rdi+0x130], ebx` before link/dirty call). Used to verify that `InstanceBindPose` actually bound the companion to the expected strand pose before showing it. |
| `@body/InstanceSetVisibility.views` | `body/InstanceSetVisibility` (`0x100c20`, size `160`) | `body/instance.views = +0x114` (276, `min_votes: 1`) | Call to `body/InstanceLookup` (`+0x3c`), null check, `mov ecx, [rax+0x114]`, `test r14b, r14b`, OR/AND-NOT mask, skip if unchanged, dirty helper call (`0xfa3f0` on `27410447`). Used to read the exact view mask the game just assigned to the original instance before copying it to the companion and clearing it on the original. |

- `body/render.instances` is `+0x98` (152) on `26430625` and `+0xa0` (160) on `27054636..27410447`.
- `visuals.strands` fails closed on any missing probe, constant, prerequisite feature (`visuals.own_bones`,
  `visuals.body_places`, `visuals.body_places_blend`, `visuals.creature_model_loading`, `world.lifecycle`), or missing
  `RenderEquipment.lastModels` reflection, without disabling any sibling visuals feature.
