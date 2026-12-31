# Preview figure strand slots: what was read in the game (0.2.0-dev.33.43)

Behind `native/services/visuals/strand_figure_core.h`, `strand_figure.{h,cpp}`,
`sigdb/symbols/client.d/strands-figure.json`, and the narrow hooks in `strand_slots.{h,cpp}`,
`preview_subject.{h,cpp}`, `preview_parts.{h,cpp}`, `preview_shape.{h,cpp}`, `body_places.{h,cpp}`, and
`visuals.cpp`. Addresses are those of client `27410447` unless noted otherwise. Static reading only: **nothing here
has been observed in a running game yet.** `native/services/visuals/tests/strand_figure_sigdb_test.py` checks the new
probe `@preview/Update.finished`, exact offsets, `26430625` exclusion, and mutation isolation on all six measured
clients (`26430625`, `27054636`, `27063612`, `27093864`, `27234833`, `27410447`).

## 1. Preview scene, pose table, and timing

- Preview creation (`0x244280`) builds a preview `RenderScene` with a multi-pose store (`256` slots, `32768` joints)
  using the same `ownpose/{Create,Submit,Release}` thunks as the world scene (`0xf4d90`, `0xf8480`, `0xf7d80`).
- `preview/Update` (`0x2464a0`) holds:
  - `RenderScene*` at `+0x20` (`preview/figure.scene`)
  - animation graph instance pointer at `+0xd8` (`preview/figure.graph`)
  - finished local-joint span `{locals, count}` at `+0xe8` / `+0xf0` (`preview/figure.locals`, `preview/figure.count`)
  - base 102-joint render pose handle at `+0xf8` (`preview/figure.pose`)
  - 24 slot records starting at cursor `+0x102` (`preview/figure.slots`), with model GUID at `-6` (`+0xfc`), primary
    instance handle at `+10` (`+0x10c`), secondary instance handle at `+0x120`, stride `0x28`.
- During `preview/Update`, the graph evaluates (one-pass or two-pass; the final pass targets the preview buffer at
  `+0xe8/+0xf0`), submits those 102 finished joints to `base_pose` (`+0xf8`), and then walks the 24 slots (`0x2470c0`
  to `0x247586`). Unlike the world worker, a hidden slot in `preview/Update` writes a **zero GUID** (`0x2470c0`) and
  removes its primary instance. Colours, hair/beard gradient, morphs, transform (Y rotation `-turn * 0.5` from
  `options+0x8bc`), and visibility (`0xffffffff`) are rewritten every update. Secondary handles are left untouched.
- `preview/Render` (`0x2456d0`) runs separately from `preview/Update`. Kiln never creates, submits, binds, or removes
  in `preview/Render`; all companion work runs in `preview/Update` callbacks on the preview update thread.

## 2. Per-preview isolation, subject identity, and shared placed-part poses

- `strand_figure_core.h` keeps one isolated `kss::Runtime` per live `preview` pointer (so inventory/tinting and the
  character creator can stay alive simultaneously with identical integer pose/instance handles and independent solver
  histories). World and figure never share solver state, and preview figures never query the world's entity clip/turn
  table (`kop::build_for_entity`).
- Subject identity uses `preview_subject.cpp` (`kpw::User::kStrands` on `preview/AppearancePrefix`):
  - Marked figures of the player's own equipment (`Own`: inventory, item tinting, and local `Ui.CreateCharacterPreview`),
    the barber (`Barber`), the active character creator slot (`Creator(slot)`), and main menu character selection slots
    (`Selection(slot)`) are animated; unmarked figures (Journal NPC directory & questlog, `Ui.CreateEntityPreview`) keep
    their resting models.
  - Solver state resets cleanly from rest whenever any of `(preview, scene, renderer, models_mgr, subject kind/slot,
    link round, preview_parts figure revision, placed-parts list sequence, base pose, set revision, body bit 0)`
    changes.
- Pure GUID-routed styles work even when `preview_parts.cpp` has no active figure or placed list.
- For mods' placed parts bound to a strand set on the preview figure, `body_places.cpp::Live::pose_for` calls a narrow
  `kpl::FigureStrandHooks::preview_pose_for` hook returning the figure's current base pose (zero during the first-update
  hold on a new base pose, and zero for non-strand sets so figures without strands match `abbfd00eac`). `strand_figure`
  reads drawn placed parts via `kpl::preview_placed_drawn` and swaps routed placed parts onto the same per-preview
  scene-local strand pose shared with the figure's 24 slots.
- Hook priority is `-100` on `preview/Update` BEFORE and `+100` on AFTER (after `preview_shape` and `preview_parts` at priority
  `0`), so `strand_figure` sees `preview_parts`'s updated hide/fit masks in BEFORE and sees placed parts plus
  `body_regions` hidden-region blend shapes already applied in AFTER. An optional `-100` observe tap on
  `preview/HairGradientTap` captures modded barber/creator hair and beard gradients after `character_editor.cpp`.

### Bone shapes and proportions on a preview

Since 0.2.0-dev.33.46 (mod API 0.2.86). Sets with a rig block and no strands are drawn on the figure too
([strand-slots.md](strand-slots.md#sets-with-a-rig-block-and-no-strands)).

- A figure never reads a character's rows in the world. Its bone shapes are the ones of `set_preview_shapes`: save slot -1 for the
  figure of the character creator, the barber, the inventory and the dye window, the save slot's own for a character in the main
  menu's list (`LiveFigureGame::save_slot`, from the subject's kind and slot).
- Its sizes are the ones the figure is drawn with (`kps::preview_sizes`): the same layer the preview's thickness comes from. An
  unsized slot and an unmarked figure have none.
- `publish_preview_pose_thickness` takes the set's bone flags beside its parents, so bones that follow the body are thickened
  along the player's bone here as in the world. Test: `own_bones_follow` in `bone_service_test.cpp`.

## 3. Clock, first-update hold, shape thickness, and clean-up

- **Clock:** `preview/Update` receives signed `nowNs` (`r8`) and `elapsedNs` (`r9`). `ClockState` uses `nowNs` delta
  when `nowNs` advances (capturing real page-closed gaps, handed on uncapped to `ksm::Motion`), treats repeated `nowNs`
  as `step_nothing` (keeps `Motion::last()` on the new 102 joints without stepping), treats backward `nowNs` or
  negative `elapsedNs` as `jumped`, and falls back to `elapsedNs` on the first update or when `nowNs == 0`. Cancelled
  or unwinding updates never advance or corrupt the clock.
- **First-update hold & corroboration:** mirrors `body_places.cpp` by holding a newly observed `base_pose` for one
  update (warming model loads during the hold). Finished joints from `+0xe8/+0xf0` are accepted only with a non-null
  graph (`+0xd8`), non-null `base_pose` (`+0xf8`), exact count `102`, finite values, and byte equality against
  `base_pose`'s stored locals in `RenderScene` (`kbl::find_pose`).
- **Place, wind, and thickness:** passes `figure_transform(turn_rad)` at the scene origin with zero wind indoors.
  `preview_shape.cpp` exposes `preview_thickness`, `publish_preview_pose_thickness`, and `clear_preview_pose_thickness`
  so strand poses receive body thickness with the set's extended parent indices before first visible use and stay
  synchronized when body width sliders change.
- **Teardown:** preview destruction (`0x244a10`) calls `preview/Update` with `options.valid == 0` (`0x244a58`) before
  destroying the scene (`0x244a61`). On invalid options, unmarked/replaced subject, or disabled/unloaded sets,
  `strand_figure` cleans up in `preview/Update` **BEFORE** while the matching scene is still alive (unbind companions,
  remove instances, unpublish thickness, release empty poses, release matching held model refs). A changed or missing
  scene/renderer is forget-only — never called into — and updating one preview never touches another preview's scene.
  Zero subscriptions exist while no bone set with strands is loaded.

## 4. New sigdb probe (`sigdb/symbols/client.d/strands-figure.json`)

One scoped probe inside `preview/Update` (`size: 4815`), zero new function addresses or game gate definitions:

| Probe | Scope | Capture (`27054636..27410447`) | What it verifies |
|---|---|---|---|
| `@preview/Update.finished` | `preview/Update` (`0x2464a0`, size `4815`) | `preview/figure.locals = +0xe8` (232), `preview/figure.count = +0xf0` (240), cross-checks `preview/figure.pose = +0xf8` (248) | The paired `r14` loads (`mov rcx, [r14+0xe8]; mov rax, [r14+0xf0]`), stack span stores, null test, and `mov edx, [r14+0xf8]` immediately preceding `@preview/Update.figure_submit`. |

- Client `26430625` is outside the qualification list for `visuals.strands_figure`. The shared probes resolve there.
  Each screen also needs its own producer anchor. This build lacks the barber and character creator anchors.
- Clients `27054636`, `27063612`, `27093864`, `27234833`, and `27410447` are statically qualified in
  `sigdb/symbols/client.d/strands-figure.json`.
