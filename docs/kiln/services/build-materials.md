# kiln.build.materials (BuildMaterials)

A mod adds materials to the lists the build menu offers for terrain, wall and roof shapes, and takes them out again:
`kiln.build.materials` v1 (`native/core/abi/services/kiln_build_materials.h`, registered by `kiln-tools`), in C#
`Kiln.BuildMaterials` (Kiln.Client). Client only. Since 0.2.0-dev.33.45, mod API 0.2.85. For mods, with examples and what
the game builds with: [../modding/building-input.md](../modding/building-input.md#materials-the-build-menu-doesnt-list-buildmaterials).

> **Not checked in a real game yet.** Checked so far: the game's code on all 7 clients and 6 servers, host tests of the
> real hooks and of the lists with pages, C# tests, and the Windows build.

## The table

`KilnBuildMaterialsApi`, 32 bytes. Any thread; nothing waits for the game.

| Offset | Member | Does |
|---:|---|---|
| 8 | `add(owner, shape, item)` | lists `item` (not 0) for `owner`; `shape` is `KILN_BUILD_SHAPE_TERRAIN` 0, `WALL` 1 or `ROOF` 2. Again is fine. |
| 16 | `remove(owner, shape, item)` | takes `item` out of `owner`'s list, or all of them when `item` is 0 |
| 24 | `get(owner, shape, out_items, capacity, out_count)` | `owner`'s items in the order added; with `owner` 0 every mod's, each once |

An owner's items go when it retires. There is no limit on how many a mod lists.

## How it works

The game makes its seven selector lists anew at every HUD update, in `tools/MaterialSelector`: a set for the wheel, the
input and the selection, and a set for the build menu, which mostly copies the first. `kiln-tools` has two checked taps
inside that function already (`tools/MaterialSelectorBody` and `tools/MaterialSelectorDone`); its first bytes and the call
Building Tools changes stay as they are.

1. **At its start** Kiln takes its own rows out again. Some tabs keep their rows from one update to the next, so a removed
   material would stay otherwise. The game then works on its own rows only.
2. **At its end** Kiln adds a row with stock 0 for each listed material that has none, behind the game's rows.

**Which rows are Kiln's.** Each added row carries a mark in seven bytes the game leaves unused (row + 9 to + 0xf). Stock 0
without a container would not do: Sample Material adds just such a row to the list itself.

**Some rows stay free** (`kRowsLeftForGame`, 4). Lists have a fixed size: 105 rows, 64 on 26404966 and 26430625.
Sample Material (game builds from 27054636 on) adds its row to a full list too, and that stops the game. The pages of `kiln-worldtables` leave the same rows free
([worldtables.md](worldtables.md#build-menu-pools)).

**Lists with pages.** When a building-material mod makes the list too long, `kiln-worldtables` pages it. The added rows go
into the whole list before the page is chosen, so all of them are shown, on the last pages.

**The selection.** The game keeps a selected item that its list has, also with stock 0 (`ui/AmmoSelectAction`). While Kiln's
rows are out, it remembers a selected one and selects it again.

With no mod listing a material, an update costs two reads of a flag: no lock, no memory, no row touched.

## What stays the game's

`ResolveSelectedMaterial` decides, on the client for the preview and on the server for the placement. On a wall or roof
shape it takes only the items of the held shape's `VoxelBlueprintMaterialPool`, and answers "no material" (status `0x1f`)
for any other. On a terrain shape it takes items that place a voxel material. Then come the player's right to the item,
the cost and the stock. Kiln changes none of it.

## The capability row

`client.build_materials` (kiln-tools, client only) is on when both taps and the list's layout fit this game build
(`qualified/ui.ammo.list`). Otherwise `BuildMaterials.Add` throws with the reason: `wrong-side` on a dedicated server,
`policy` on a game build Kiln doesn't know or with hooks off, `symbol-missing`, `conflict` when another program changed the
same place, `faulted`. The menu is the game's own then.
