# Screen effects

Tint the screen while a status is on a player, flash it when something hits, fade to black: a `ScreenEffectBlock` in C#, the same shape in a
`screenEffects` section of `blocks/*.json`. No shader, no compiler, no game data.

```csharp
var cold = Blocks.Define("cold", new ScreenEffectBlock
{
    Temperature = -0.6f, Saturation = 0.7f,
    Vignette = new ScreenVignette { Color = "#10243a", Amount = 0.6f },
    FadeIn = 1, FadeOut = 1,
});
Blocks.Define("frozen", new StatusBlock { Name = "Frozen", Seconds = 10, Screen = cold });
Blocks.Define("flashbang", new EffectBlock { Screen = new ScreenEffectBlock { Fill = "#ffffff", Seconds = 0.2f, FadeOut = 1.5f }, Area = /* ... */ });
ScreenEffects.Play(cold.Block);                                    // from code, on this client
```
```jsonc
{ "format": 1,
  "screenEffects": {
    "cold": { "temperature": -0.6, "saturation": 0.7, "vignette": { "color": "#10243a", "amount": 0.6 }, "fadeIn": 1, "fadeOut": 1 },
    "flash": { "fill": "#ffffff", "seconds": 0.2, "fadeOut": 1.5 } },
  "statuses": { "frozen": { "name": "Frozen", "seconds": 10, "screen": "cold" } },
  "effects": { "flashbang": { "screen": "flash" } } }
```

| Field | Means |
|---|---|
| `exposure` | -8..8 stops |
| `temperature` | -1 cold .. 1 warm |
| `contrast`, `saturation`, `gamma` | 1 changes nothing; saturation 0 is grey |
| `tint` | `"#rrggbb"`, or `{ "color": "#rrggbb", "amount": 0.5 }`: multiplies the picture |
| `vignette` | how much (`0.6`), or `{ "amount", "color", "radius", "softness" }` |
| `fill` | as `tint`: the picture goes to this colour. A fade, or a flash with `seconds: 0` and a `fadeOut` |
| `strength` | 0..1 of the whole effect |
| `fadeIn`, `seconds`, `fadeOut` | `seconds` left out: until stopped |
| `order` | several at once: lower first |
| `range` | metres: an effect at a place shows to players this near. Default 30 |
| `place` | `"screen"`, the default: over all the game shows, its HUD too. `"world"`: [on the world alone](#on-the-world-alone-since-111), under the HUD. Since 1.1.1 |
| `distance` | only what is far away, or only what is near: `20`, or `{ "from", "full", "sky", "around" }`. [On the world alone](#on-the-world-alone-since-111). Since 1.1.1 |

Every field is in [schemas/kiln-blocks.md](schemas/kiln-blocks.md#screeneffect).

| Field that takes one | Shows |
|---|---|
| `StatusBlock.Screen` | On the screen of the player who has it, while they have it, then by its fade out |
| `EffectBlock.Screen` | For the target, when it is a player, for its `seconds`; at a place, for the players within its `range`. It needs `seconds` |
| `ScreenEffects.Play` from code | Client code: here. Server code: every Kiln client; `PlayFor(player, …)`, `PlayNear(at, radius, …)` |

From code, `ScreenEffects.SetStrength(h, 0.3f)` changes its strength while it plays, and since 1.0 `ScreenEffects.StrengthOf(h)` reads it
back (on a server, the last value sent); `ScreenEffects.ShownOf(h)` (client only) says how much the last frame showed, the strength times
its fade. Both read null once it has ended.

**What players need:** nothing for the screen effect itself (`clients: none`). Each play is sent with the whole effect to Kiln clients that should
see it; a vanilla client just doesn't see it. The status or spell carrying it asks what it always asks.

**It draws over the game's UI,** unless its place is the world: the effect goes on the finished frame, HUD and menus included. Kiln's own windows
draw over it.

**If something goes wrong,** `kiln/config/screen.json` with `{"enabled": false}` turns screen effects off before the game creates its swapchain. A
failure turns them off by itself with one line in `kiln.log`, `screen: off, the game carries on: …`, and the game carries on.

## On the world alone (since 1.1.1)
With `"place": "world"` an effect goes on the finished picture of the world, and the HUD, the menus, names and damage numbers over it keep their
colours. With a `distance` it also follows how far away things are: a haze that begins at 20 metres, a world that is grey beyond the
torchlight, a glow only around the player. A distance is on the world by itself; you don't need to say `place`.

```csharp
ScreenEffects.Play(new ScreenEffect { Saturation = 0, Place = ScreenPlace.World });                       // a grey world, the HUD in colour
ScreenEffects.Play(new ScreenEffect { Fill = new ScreenColor("#a8bccb", 0.7f), Distance = 20 });          // haze: begins at 20 m, all of it from 40 m on
ScreenEffects.Play(new ScreenEffect { Exposure = -3, Distance = new ScreenDistance { From = 6, Full = 25, Sky = 0.5f } });
ScreenEffects.Play(new ScreenEffect { Tint = "#ffb060", Distance = new ScreenDistance { From = 8, Full = 4 } });  // only within 8 m of the player
```
```jsonc
{ "format": 1,
  "screenEffects": {
    "grey-world": { "saturation": 0, "place": "world" },
    "haze": { "fill": { "color": "#a8bccb", "amount": 0.7 }, "distance": 20, "fadeIn": 2, "fadeOut": 2 },
    "torchlight": { "exposure": -3, "distance": { "from": 6, "full": 25, "sky": 0.5 } } },
  "statuses": { "lost-in-fog": { "name": "Lost in fog", "seconds": 30, "screen": "haze" } } }
```

| In `distance` | Means | Left out |
|---|---|---|
| `from` | metres, 0 to 10000: none of the effect up to here. The short form `20` is this one | 0 |
| `full` | metres, 0 to 10000: all of it from here on, softly in between. **Below `from` it turns round:** all of it on what is nearer than `full`, none beyond `from` | twice `from` |
| `sky` | 0..1: how much of it the sky gets | 1; 0 when turned round |
| `around` | `"player"`: from each client's own player, wherever their camera stands (the camera while the game shows no player). `"camera"`: from the camera | `"player"` |

- **What counts how far:** solid things where they are, and water where its surface is. Smoke, flames and glass count as what is behind them, so
  a near fire in front of a far hill gets the hill's share. What mods draw into the world with `DrawSurface` or on world panels is drawn later and
  keeps its colours, like the HUD.
- Effects on the world run before the ones over everything, each group by `order`.
- **It needs Kiln 1.1.1.** Put `"kiln": ">=1.1.1"` under `dependencies` in your manifest, or in a C# project
  `<KilnDependency Include="kiln" Version=">=1.1.1" />` in the `.csproj`: an older Kiln refuses a block with one of these fields
  ([KL335](lint.md#kl335-screen-kiln) says so). A server sends such an effect on; a client whose Kiln is older shows nothing.
- **Where it can't be drawn it isn't drawn at all,** never over the HUD instead: on a game version Kiln doesn't know the place in, or a graphics card that
  can't do it. `ScreenEffects.WorldAvailable` says whether it can, `ScreenEffects.Status().World.Reason` why not, and `kiln.log` says it once.
- `ScreenEffects.EffectOf(h)` reads the whole effect back while it plays, its place and distance filled in and its strength as last set.
- Effects over everything cost what they always did. One on the world costs about the same, and each different distance a little more
  ([the numbers](../services/screen.md#on-the-world-alone-since-111)). Two effects with the same distance share it.

Not yet seen in a running game: checked on three graphics cards, NVIDIA and AMD, with pictures made for it.

The service: [services/screen.md](../services/screen.md).
