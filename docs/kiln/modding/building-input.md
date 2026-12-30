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

**A material the build menu doesn't list doesn't stay.** The game puts its previous choice back within about 50 ms, also
when the player owns the material. `Queued` says that the input was sent, not that the game kept it. A mod can put more
materials into that list: [below](#materials-the-build-menu-doesnt-list-buildmaterials).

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

## Materials the build menu doesn't list (`BuildMaterials`)

Since 0.2.0-dev.33.45 (mod API 0.2.85). The build menu has one list of materials for terrain shapes, one for walls and
every other building shape, and one for roofs. `BuildMaterials` (Kiln.Client, client only) puts materials into one of
them, also ones the player doesn't have. The menu and the wheel should then show them, and `Select` should keep them.
Put `"kiln": ">=1.0.2-beta.1"` under [`dependencies`](manifest.md#requiring-a-particular-kiln-dev-release): the first 1.0
betas have the same mod API version (1.0.0) but no `BuildMaterials`.

```csharp
if (!BuildMaterials.Available || !BuildingInput.Available) return;   // Capabilities.Why(BuildMaterials.Capability) says why
BuildMaterials.Add(BuildShapeKind.Wall, palmWoodBlock);
var r = BuildingInput.Select(wallShape, slot: 0, material: palmWoodBlock);
if (!r.Ok) Log.Info(r.Reason!);
```

| Member | Does |
|---|---|
| `Add(shape, material)` | lists the material until your mod removes it or unloads |
| `Remove(shape, material)`, `Clear(shape)` | takes one, or all, of your mod's out |
| `Get(shape)`, `GetAll(shape)` | what your mod lists; what all mods list together, each once |

- **Whose.** Each mod has its own list. When two mods add the same material, it stays until both have taken it out.
- **Where.** Added materials come after the player's own, with the count 0, in every tab of the list. One the player has
  stays where it is, with its count. While the player holds a digging tool that a mod made, the list is that tool's.
- **Room.** The list has 105 places (64 on game builds 26404966 and 26430625), and a few stay free for the game. The
  player's own materials come first, then the added ones in the order they were added. What doesn't fit isn't shown;
  kiln.log says so once. `GameInput.AmmoOf(AmmoKinds.BuildingMaterial)` (`RoofMaterial`, `TerrainMaterial`) reads what
  the list shows.
- **On a server.** The list is in the player's own game, so it works the same for a player who joined one. A dedicated
  server has no build menu: `Available` is false there, and `Add` throws with that reason.
- **Overgrowth** has a fourth list, which `BuildMaterials` doesn't change.
- **Not checked in a real game yet.** Tell us what you see.

### What the game builds with

The list is only what the player can choose from. Whether the game builds with the choice is its own check, on the
player's game and again on the server, and Kiln doesn't change it:

| The material | What should happen |
|---|---|
| of the shape's own group (a wall material on a wall, a roof material on a roof, a terrain material on a terrain shape), the player has none | It stays selected and has a preview. Placing needs the stock as always. A server mod can make building free: `PlayerRules.BuildCost = 0` (Kiln.Rules) also takes away the "missing materials" of the cursor. |
| of another group (a terrain or roof material on a wall) | **The game refuses it.** It stands in the list and stays selected, but there is no preview and nothing is placed. Don't select it. |
| of a DLC the player doesn't own | The game refuses it. |

**A wall made of a terrain or roof material** needs the server's help. Leave a wall material selected, and let your mod's
server side choose what the hammer really places with [`HammerMaterials`](../services/gameplay-hammer.md) (Kiln.Gameplay).
The menu, the preview and the cost stay those of the selected material; the wall that is built is made of yours:

```csharp
// on the server (or the host), when your mod's client asks for it; `material` is the item the player chose in your mod
var catalog = await Content.LoadVoxelMaterialsAsync();
var chosen = catalog.FirstOrDefault(m => m.PlacingItems.Contains(material));
if (chosen is null || !HammerMaterials.Available) return;
var r = HammerMaterials.Set(player, chosen.CellId);   // until HammerMaterials.Clear(player)
if (!r.Ok) Log.Info(r.Reason!);
```

**A shape of your own** can have its own group instead, with the building materials you name: yours, and the game's. All
of them are wall materials, or all roof materials; terrain materials can't be in it. The group belongs to your new shape
only: the game's shapes keep theirs. Every player needs the mod, and a shape or group defined in code is there from the
next start ([custom pools](world-blocks.md#custom-pools-for-new-shapes-dev29)):

```csharp
Blocks.Define("cold-walls", new BuildingMaterialPoolBlock
{
    Name = "Cold Walls",
    Materials = [new(GameMaterial: "WoodRough"), new(GameMaterial: "StoneRough")],
});
Blocks.Define("cold-wall", new BlueprintBlock { Name = "Cold Wall", Cells = [["########"], ["########"]], MaterialPool = "cold-walls" });
```

## Testing

`Kiln.TestKit` has no game client and no input path: there `BuildingInput.Available` is false and every submit throws
`KilnUnavailableException` (reason offline), which tests your mod's fallback. In a real game, the client pass's "Building input" checks ([../client-pass.md](../client-pass.md#building-input)) walk through
select, place and remove, undo and dismantle, your own input first, and a joined client.

For kiln-mode (ShroudForge-format) mods, `runtime.world.building.submit / status / cancel` use the same input.
