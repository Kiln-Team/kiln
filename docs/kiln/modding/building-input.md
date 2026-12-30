# Building as the local player (BuildingInput)

`BuildingInput` (Kiln.Client, since 0.2.0-dev.30.3) sends the local player's ordinary building input from a mod: select a
building item, place, remove, undo, dismantle. Kiln writes it into the game's own input for the player, as if the
player pressed it, so the server checks permissions, resources, range and placement exactly as for the player's own
input. The native layer and its rules: [../services/client-building-input.md](../services/client-building-input.md).

> **Not checked in a real game yet.** It is a supported API on game client 26430625, covered by host tests, C# tests and
> Windows tests of the input path; the guided checks in the client pass are what a real game has not confirmed. Tell
> us what you see.

```csharp
using System.Numerics;
using Kiln;

if (!BuildingInput.Available) { Log.Info(Capabilities.Why(BuildingInput.Capability)); return; }
var r = BuildingInput.Select(roughWoodBlock, slot: 0);
if (!r.Ok) { Log.Info(r.Reason!); return; }
while (r.Request!.State is BuildingInputState.Queued or BuildingInputState.Pressed) await Client.NextTick();
r = BuildingInput.Place(at, Quaternion.Identity);
```

## What you can send

| Member | Does | Then |
|---|---|---|
| `Select(item, slot, material = default)` | picks a building item for an actionbar slot and optionally sets the shape's material | dispatched at once |
| `Place(position, rotation, scale = null)` | the primary building action at a transform | pressed, released at the next input |
| `Remove(position, rotation, scale = null)` | the secondary building action at a transform | pressed, released at the next input |
| `Undo()` | the game's own building undo | pressed, released at the next input |
| `Dismantle(prop, position, rotation, scale = null)` | dismantles one exact prop | held for 1.2 s |

Since 0.2.0-dev.33.44, `Select` changes only the material for the shape you select (terrain, wall or roof). If Kiln
can't identify the shape's pool, or you omit `material`, it still selects the item and leaves all materials alone.

**Materials not already in the build menu (`BuildMaterials`, since 0.2.0-dev.33.45, mod API 0.2.85).** The game's
client selection sync (`client_cycle_inventory_stock`) keeps a selected material only when it is listed in the active
build-menu selector group for that shape; otherwise the game writes its previous choice back within about 50 ms
(whether or not the player owns the item). `Queued` says that the input was sent, not that the game kept it.

To list extra or unowned materials for a shape kind (wall, roof or terrain) so that the build menu, HUD wheel and
`BuildingInput.Select` should keep them, add them with `BuildMaterials.Add` (Kiln.Client, client only, capability
`client.build_materials`; [../services/build-materials.md](../services/build-materials.md)):

```csharp
using Kiln;

if (BuildMaterials.Available && BuildingInput.Available)
{
    BuildMaterials.Add(BuildShapeKind.Wall, palmWoodBlock);
    var listed = BuildMaterials.Get(BuildShapeKind.Wall);
    var r = BuildingInput.Select(wallShape, slot: 0, material: palmWoodBlock);
    if (!r.Ok) Log.Info(r.Reason!);
    // Later, when your mod no longer wants to offer it:
    // BuildMaterials.Remove(BuildShapeKind.Wall, palmWoodBlock);
}
```

- **Per mod, owned by the caller.** `Add`, `Remove`, `Clear` and `Get` scope to the calling mod (`GetAll` reads the
  combined union across all mods). Entries are removed automatically when your mod unloads. Owned materials from
  backpack, base stock and linked storage keep their real counts and positions; added unowned materials should appear
  at count 0.
- **Mechanism only; the game's cost, stock and server checks stay the game's.** Kiln does not filter which non-zero
  `ItemId` a mod adds, and does not work around the server's checks:
  - **In-pool material the player does not own (e.g. another wall block on a wall shape, or a terrain material on a
    terrain shape):** the game's `ResolveSelectedMaterial` should accept it for preview and selection, while placement
    still runs the game's normal cost, stock and entitlement checks. On the server, supply stock or relax build cost
    (for example with `PlayerRules.BuildCost` or `Creative` in `Kiln.Rules`) if the player should place without stock.
  - **Out-of-pool / cross-type material (e.g. a terrain or roof material selected while holding a wall shape):** the
    menu and `BuildingInput.Select` should list and keep it selected, but the game's `ResolveSelectedMaterial` checks
    that a wall or roof shape's `VoxelBlueprintMaterialPool` contains the selected item and refuses anything outside
    that pool on both client preview and server placement. If your mod needs to place a material the held shape's pool
    does not accept, handle it on the server: use `HammerMaterials.Set` (Kiln.Gameplay) while keeping a pool-accepted
    material selected, define a `BuildingMaterialPoolBlock` at boot (both sides) for a custom shape, or place directly
    with `Kiln.Build`.
- **Not checked in a real game yet:** covered by static verification across all client and server builds, native host
  tests and C# tests; live in-game verification is still pending.

Each takes `expectedSession` last: 0 for the live client world, or `Client.ClientWorldSession` to refuse when the
world changed. Positions are world metres, rotations quaternions (normalized for you), each scale component in
(0, 1024]. A bad argument throws `ArgumentException` (or `ArgumentOutOfRangeException`) before anything is sent.

## Results and states

A submit answers a `BuildingInputResult`: `Ok` means queued, never "built". Read it (KILN120 warns when nobody does).
- **Refusals** (`Refusal`, with a `Reason`): `Busy` (one request slot for the whole client: every mod and kiln mode
  share it, at most 5 s), `Stale` (no client world, or another session), `NoLocalPlayer` (not spawned yet),
  `ModUnloaded`, `Rejected` (a native rule the C# checks let through).
- **Not available** throws `KilnUnavailableException` naming `client.building_input`: a dedicated server, another game
  build, safe idle, or (rarely) the first request's hook could not go in. Ask `BuildingInput.Available` first.
- **`Request.State`:** `Queued` -> `Pressed` -> `Dispatched` (sent as input; the server still decides), or `TimedOut`
  (not taken within 5 s), `Cancelled` (`Request.Cancel()`, your mod unloaded, the client world stopped). `Unknown`
  for any request but your mod's latest.

## Rules worth knowing

- **Game client only, the local player only.** A mod cannot drive another player's input. On a joined server it is your
  client's input that the server receives.
- **Your own input first.** While the player holds a building action, Kiln's request waits.
- **Any thread, never waits.** Every member may be called from any thread in mod code (OnLoad, ticks, client ticks,
  `Client.Post` work, event handlers, Kiln tasks).
- **Hooked at the first request.** Kiln hooks the game's input path only when a mod first submits, never at the start: a
  player without such a mod never has it. That first submit takes a few milliseconds more.
- **The game decides.** Building costs, permissions and the building mode are the game's: check in your mod that the
  player can build where you place. The reach is the held item's, from the character (a Flame Altar: 8 m).
- **Not the player's crosshair (since 0.2.0-dev.32.2).** Where the player's own crosshair points (the sky, nothing, a
  spot the game would refuse) no longer refuses your `Place`, `Remove` or `Dismantle`: Kiln clears the four bits of the
  player's own cursor verdict that the server would take along. The server still checks the area occupied, the
  character, zone, fog, reach, limits, materials and permission on your spot. **The surface is yours to check**: only
  the player's client judged the surface normal. Check the surface under your spot before you place (`Crosshair.TryGet`'s
  `Normal` when the spot came from the crosshair, else `Queries.GroundBelow` around it on the server) and refuse a wall
  or a slope your item should not stand on. On a game build without the sigdb feature `client.cursor_verdict` the
  player's crosshair still counts, as before ([the player's crosshair](../services/client-building-input.md#the-players-crosshair-since-020-dev322)).

## Testing

`Kiln.TestKit` has no game client and no input path: there `BuildingInput.Available` is false and every submit throws
`KilnUnavailableException` (reason offline), which tests your mod's fallback. In a real game, the client pass's "Building input" checks ([../client-pass.md](../client-pass.md#building-input)) walk through
select, place and remove, undo and dismantle, your own input first, and a joined client.

For kiln-mode (ShroudForge-format) mods, `runtime.world.building.submit / status / cancel` use the same input.
