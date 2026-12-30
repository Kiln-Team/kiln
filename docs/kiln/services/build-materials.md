# kiln.build.materials (BuildMaterials)

`kiln.build.materials` v1 (`native/core/abi/services/kiln_build_materials.h`, served by `kiln-tools`, C# face
`Kiln.BuildMaterials` in `Kiln.Client`, since 0.2.0-dev.33.45, mod API 0.2.85) lets a mod add and remove item ids in
the build menu's material selector list for a shape kind (terrain, wall or roof), per mod, with a read beside it.

> **Not checked in a real game yet.** Covered by static binary verification across all 7 archived clients and 6 servers,
> native host tests over the real selector hooks and pool pager, C# ABI/unit tests and Windows x64 cross-builds.

## Native ABI

Service name `kiln.build.materials`, version 1 (`KilnBuildMaterialsApi`, 32 bytes):

| Offset | Member | Behaviour |
|---:|---|---|
| 8 | `add(owner, shape, item)` | Adds `item` (nonzero) for `owner` to `shape` (`KILN_BUILD_SHAPE_TERRAIN` 0, `WALL` 1, `ROOF` 2). Idempotent; bounded to 512 per owner per shape. |
| 16 | `remove(owner, shape, item)` | Removes `item` from `owner`'s list for `shape`, or all of `owner`'s entries for `shape` when `item == 0`. |
| 24 | `get(owner, shape, out_items, capacity, out_count)` | Reads `owner`'s additions in add order (`owner != 0`) or the deduplicated union across all owners (`owner == 0`). |

All members may be called from any thread and never wait for the game. Owner retirement drops all entries for that
owner automatically.

## How it works on the client

The game client's `player_ui` rebuilds two 7-group selector arrays (`groups1` for HUD/input/selection sync, `groups2`
for the build menu) via `tools/MaterialSelector` on every HUD update. `kiln-tools` already hooks that function through
two checked mid-function taps (`tools/MaterialSelectorBody` and `tools/MaterialSelectorDone`) without touching the
function's entry bytes or finalizer call, preserving compatibility with Building Tools.

1. At `tools/MaterialSelectorBody` (before vanilla runs), `kiln-tools` strips only the zero-stock rows it previously
   appended to that group, so modes that preserve rows across frames (active Mode 0 and Mode 3) drop removed or retired
   mod entries cleanly on the next build.
2. Vanilla `MaterialSelector` runs unchanged (backpack, base stock, `kiln-items` linked storage, Mode 2 amount sort,
   `ui/AmmoFinalizer`).
3. At `tools/MaterialSelectorDone`, missing mod-added items are appended at stock 0 (without duplicating or altering
   owned vanilla rows) up to the group's capacity (`64` on clients 26404966/26430625, `105` on clients
   27054636..27410447). When `kiln-worldtables`'s pool pager is armed, mod additions are applied onto the full expanded
   gather buffer before paging and preserved as zero-stock entries in Modes 0 and 2 so they page past native width.
4. `client_cycle_inventory_stock` (`ui/AmmoSelectAction`) keeps any selected item that is present in `groups1[active]`,
   even at stock 0, so `BuildingInput.Select` and menu clicks should stick instead of reverting within ~50 ms.

## What stays the game's (and what a mod must do on the server)

Kiln does not filter which non-zero items a mod adds, and does not work around the server's checks:

- **Cost, owned stock and entitlements** stay the game's. Unowned materials added here should appear at count 0 and
  fail placement outside Creative / zero-cost rules unless a server mod supplies stock or adjusts build cost (for
  example `PlayerRules.BuildCost` or `Creative` in `Kiln.Rules`).
- **Pool validation (`ResolveSelectedMaterial`)** runs on both the client cursor (`client_cursor`) and the server
  (`server_cursor_no_prediction`, `player_building_blueprints`). For wall and roof shapes it checks
  `PoolContainsItemForShape` against the held shape's `VoxelBlueprintMaterialPool` and refuses any item outside that
  pool (status `0x1f`, returning null) before cost or placement runs. For terrain shapes, standard terrain material
  items with `placeVoxelMaterial` set skip that pool check.
- If the server refuses an out-of-pool or cross-type material, handle placement on the server: use
  `HammerMaterials.Set` (`Kiln.Gameplay`) while keeping a pool-accepted material selected, define a
  `BuildingMaterialPoolBlock` at boot on both sides for a custom shape, or write directly with `Kiln.Build`.

## Capability row

`client.build_materials` (produced by `kiln-tools`, client only): available when the client build qualifies the
material selector taps (`qualified/ui.ammo.list`) and both checked taps (`tools/MaterialSelectorBody`,
`tools/MaterialSelectorDone`) installed without faulting. Dedicated servers report `wrong-side`; unqualified builds
report `symbol-missing` (or `conflict`/`faulted` if refused) and leave vanilla behaviour unchanged.
