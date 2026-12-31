# The player's body

Everything a mod can do to how the player character is built and moves, and where to read on. Most of it is new since
0.2.0-dev.33.34 (mod API 0.2.79) and **not yet seen in a real game**; the 15 body slots, tints and
heights are older.

## What do you want to do?

| You want | Use | Read |
|---|---|---|
| Swap a piece of the body for a model of yours: head, hands, hair, beard ... | a `bodyParts` block with `part`, `BodyParts.Wear` | [Body parts](cosmetics.md#body-parts-since-020-dev3318) |
| **Add** something to the body, and leave the game's pieces as they are | a `bodyPlaces` block, a `bodyParts` block with `place`, `BodyPlaces.Set` | [Places of your own](cosmetics.md#parts-in-places-of-your-own-since-020-dev3334) |
| Take a piece of the game's body away (its ears, a finger) and keep the face, skin and settings | a `bodyRegions` block, `hidesRegions` in a look or `BodyRegions.Hide` | [Places of your own](cosmetics.md#parts-in-places-of-your-own-since-020-dev3334), *Regions* |
| Bones the player's skeleton doesn't have, that swing by themselves or that you animate | a `boneSets` block, `bones` in a look | [Bones of your own](character-bones.md) |
| Long hair, a beard, a tail or ribbons that hang, swing and stay out of the body | a `boneSets` block with `strands`, `bones` in a look | [Hair that moves](strands.md) |
| Ears, horns or a pouch that stay on a bigger head, take a slider's numbers or give a little when the character moves | a `boneSets` block with `followProportions`, `adjustable` or `springs`, `bones` in a look | [Follow, slide, spring](springs.md) |
| Another posture or movement over the game's own animation, on the player's bones or yours | a `boneClips` block (with `while`, no code at all), `CharacterBones.Play` | [Clips](character-bones.md#clips) |
| One bone turned, moved or sized from code, every frame if you like | `CharacterBones.Set` | [Code](character-bones.md#code) |
| Bones of your own shaped for each character: longer ears, bigger horns, with a slider in the creator | `BodyShape.OwnBones`, `CharacterBody.Set` or `CharacterEditor.SetDraft` | [An ear slider and a horn slider](#an-ear-slider-and-a-horn-slider-since-020-dev3346) |
| Longer legs, thicker arms, a bigger head | `BodyShape.Proportions`, `CharacterBody.Set` | [Proportions](../services/appearance.md#proportions-since-020-dev3334) |
| The whole character larger or smaller, wider or narrower | `BodyShape.Uniform`, `CharacterBody.Set` | [Appearance](../services/appearance.md) |
| Other colours of skin, hair, eyes; whole looks to pick | `characterColors`, `characterPresets`, `Appearance.Set` | [Mod looks](../services/appearance.md#mod-looks) |
| Something to wear over the body in a vanity slot | a `cosmetics` block | [Cosmetics](cosmetics.md) |
| A whole new animation state with rules of its own, in the game's animation graph | `assets/player-states.json` | [Animations](animations.md) |

They go together: a part in a place can have bones of its own, clips move those bones and the player's at once, and it all
follows the character's proportions.

## From nothing to something that moves

A part that hangs on the body, on two bones of its own, and lifts while the player sprints. Nothing of it is code:

```jsonc
// blocks/body.json
{ "format": 1,
  "bodyPlaces": { "back": { "name": "Back" } },
  "boneSets":   { "fin-bones": { "name": "Fin", "model": "models/fin.glb" } },
  "bodyParts":  { "fin": { "name": "Back Fin", "place": "back",
      "look": { "model": "models/fin.glb", "bones": "fin-bones" } } },
  "boneClips":  { "fin-up": { "gltf": "models/fin_up.glb", "set": "fin-bones", "while": "Sprinting" } } }
```

1. `kiln skeleton player player.glb` writes the player's skeleton from your own game. Model on it, add your bones to its
   armature ([Making the file](character-bones.md#making-the-file)).
2. `kiln cook` makes the files the game reads. Every player's PC does this by itself when the mod is installed.
3. Put it on: code calls `BodyPlaces.Set`, or a preset names it (`"places": { "back": "fin" }`).

And from code, on the server:

```csharp
BodyPlaces.Set(player.Entity, "my-mod:back", "my-mod:fin");             // worn from now on, saved with the character
foreach (var (place, part) in BodyPlaces.Of(player.Entity))
    Log.Info($"{place.DisplayName}: {part.DisplayName}");

BodyRegions.Hide(player.Entity, "my-mod:human-ears");                   // a region of the game's body, with no part at all
foreach (var hidden in BodyRegions.HiddenOn(player.Entity)) Log.Info(hidden.DisplayName);

CharacterBones.SetPlace(player.Entity, "fin-up", 0.5f);                 // a clip held half way: any value of yours can drive it
var playing = CharacterBones.Playing(player.Entity);

var shape = CharacterBody.Of(player.Entity) ?? BodyShape.Normal;        // keep the height somebody else set
CharacterBody.Set(player.Entity, shape with { Proportions = new() { Legs = new(Length: 1.15f) } });

BodyPlaces.Clear(player.Entity, "my-mod:back");                         // and back again
BodyRegions.Show(player.Entity, "my-mod:human-ears");
CharacterBones.Stop(player.Entity, "fin-up");
CharacterBody.Set(player.Entity, shape with { Proportions = null });
```

## An ear slider and a horn slider (since 0.2.0-dev.33.46)

Each player picks how long their character's ears and how big its horns are. The shape is part of the look, so it should show in
the creator at once, be saved with the character and reach every player with Kiln. It shows **only on models you cooked with
the bone set**: the game's own ears have no such bones. Not yet seen in a real game.

You need a head with two ears and two horns, weighted to bones of your own ([Making the file](character-bones.md#making-the-file)):

```jsonc
// blocks/elf.json
{ "format": 1,
  "boneSets":  { "elf": { "name": "Elf", "model": "models/elf.glb", "adjustable": true } },
  "bodyParts": { "elf-head": { "name": "Elf Head", "part": "head", "look": { "model": "models/elf.glb", "bones": "elf" } } } }
```

`"adjustable": true` lets a character's look change the set's bones. A bone's full name is `mod-id:set/bone`. The tab, on the
client:

```csharp
private IDisposable? _elfTab;

[Subscribe]
private void EditorOpened(CharacterEditorOpenedEvent e) => ShowElfTab();

[Subscribe]
private void DraftReset(CharacterEditorDraftResetEvent e) => ShowElfTab();     // the sliders go back with the draft

private void ShowElfTab()
{
    if (!CharacterEditor.NativeTabsAvailable || CharacterEditor.CurrentLook is not { } look) return;
    float Size(string bone) => look.Shape.OwnBones.TryGetValue(bone, out var a) ? a.Scale.Y : 1f;

    _elfTab = CharacterEditor.SetTab(new EditorTab("elf", "Elf",
    [
        new EditorSliderRow("ears", "Ear Length", 0.6f, 1.8f, Size("my-mod:elf/ear_L"),
            OnChange: v => Adjust(new() { Scale = new(1, v, 1) }, "my-mod:elf/ear_L", "my-mod:elf/ear_R")),
        new EditorSliderRow("horns", "Horn Size", 0.5f, 2f, Size("my-mod:elf/horn_L"),
            OnChange: v => Adjust(new() { Scale = new(v, v, v) }, "my-mod:elf/horn_L", "my-mod:elf/horn_R")),
    ], CharacterEditorShow.Both, Camera: CharacterEditorCamera.Head));
}

private static void Adjust(BoneAdjustment change, params string[] names)
{
    if (!CharacterEditor.Available || CharacterEditor.CurrentLook is not { } look) return;
    var bones = new Dictionary<string, BoneAdjustment>(look.Shape.OwnBones);   // the other sliders and mods keep theirs
    foreach (var name in names) bones[name] = change;
    CharacterEditor.SetDraft(look with { Shape = look.Shape with { OwnBones = bones } });
}
```

1. **Start from `CurrentLook`** and copy its bones, as `Adjust` does. A new dictionary with only yours in it would take the other
   mods' changes off.
2. **`Scale`** is along the bone's own three axes. Blender's bones point along their Y, so `(1, v, 1)` makes one longer and
   `(v, v, v)` larger all round. A size passes on to the bones that hang on it. So give an uneven size (three different numbers) to the last bone
   of a line only: the bones below it would be skewed.
3. **A turn or a place instead of a size:** `BoneAdjustment.Euler(0, 0, 15)` turns by degrees, `new BoneAdjustment { Offset = new(0,
   0.01f, 0) }` moves by a centimetre. The axes are the game's, as for `CharacterBones.Set` ([Code](character-bones.md#code)).
4. **Nothing else to do.** Finishing the creator or the barber saves the draft. A server the player only joined takes it too.

To set it without the editor, call `CharacterBody.Set` on the server ([Bones of mods'
sets](../services/appearance.md#bones-of-mods-sets-since-020-dev3346)).

## Who decides, who sees it, what is saved

| | Set where | Players with Kiln see it | Saved with the character |
|---|---|---|---|
| Parts in slots and places, regions, size, proportions, the shape of your own bones, colours | the server | yes, also who joins later | yes |
| Clips | the server | yes, also who joins later, at the same point | no: start them again when a player joins (`while` does it by itself) |
| Turns (`CharacterBones.Set`), `BodyPlaces.TryOn` | each PC for itself | only this PC | no |
| Item copies and glider turns | the server | yes, including late joiners | no |
| `PlayerAttachments.TryOn` | each PC for itself | only this PC | no |

- **Try-ons and turns** end when the player or creature leaves this client's world, including when the game unloads it
  at a distance. Apply them again when it returns or your own character respawns with a new id. Looking away or taking
  off an equipped part keeps them. Your own character should keep them through travel or respawn while the client
  still identifies the same local player. If the client loses its peer or misses a batch of entity events, Kiln
  clears all try-ons and turns because it cannot tell which ids changed hands.
- **A client never changes another player's body, nor its own, for others.** Kiln has no message for it. A mod that lets players
  choose sends its own request and lets the server decide.
- **Players without Kiln** see the game's own body and are sent nothing of this. A Kiln before 0.2.0-dev.33.34 shows the same.
- **The server's hits, reach and collision** go by the game's own pose and body. `BodyShape`'s height and width also scale the
  capsule; proportions, the shape of your own bones, parts, clips and turns change nothing there.
- **Without the mod** a character keeps what it wears in its save. It isn't drawn meanwhile, and is there again with the mod.
  **A Kiln before 0.2.0-dev.33.34 does lose it:** once the character has been in a world of an older Kiln (a server, or your own
  game after going back), that Kiln saves the look without the places, hidden regions and proportions it doesn't know. A Kiln
  before 0.2.0-dev.33.46 loses the shape of your own bones in the same way.

## What a mod needs

- `"clients": "mod"` as soon as a file of yours is drawn or a region is hidden: every player's PC makes its files from its own
  game. Bone sets and clips are such files. A part that is `like` a game item's, and proportions, need `kiln`.
- `"apiVersion": "0.2.79"` in a data-only mod that uses `bodyPlaces`, `bodyRegions`, `boneSets`, `boneClips` or a part with a
  `place`. Older Kilns then say that the mod needs a newer Kiln. Without it they load the rest of the mod and log one error for
  each of these sections. A mod with code gets this from the SDK it is built with.
- Ask what this game can draw before you offer it in a menu:

```csharp
var parts = Capabilities.Is(BodyPlaces.Capability);                     // parts in places
var regions = Capabilities.Is(BodyRegions.Capability);                  // hidden regions
var bones = Capabilities.Is(CharacterBones.OwnBonesCapability);         // bones of mods' own
var layer = Capabilities.Is(CharacterBones.LayerCapability);            // clips and turns on the player's bones
var sizes = Capabilities.Is(CharacterBody.ProportionsCapability);       // proportions
if (!parts) Log.Info(Capabilities.Why(BodyPlaces.Capability));          // the reason, for your log
```

## Names

A block's full name is `mod-id:name`. Two mods can both call a place, a set or a clip `back`: they are two different things. The
full name always works. `CharacterBones` reads a short name as one of your own mod's; `BodyPlaces` and `BodyRegions` take a short
name when only one loaded mod uses it. Renaming a block? Keep its old name in `was`, or saved characters lose what they wear there.

## A bow on the back while a sword is in hand

Since 1.0. Give the holster a place in your mod's blocks, for example
`"bodyPlaces": { "back": { "name": "Back" } }`. On the server tick, set it once for each player.

```csharp
var holster = new PlayerAttachment("j15_Chest", EquipmentSlot.RangedWeapon)
{
    Offset = new System.Numerics.Vector3(0.08f, 0, -0.18f),
    Rotation = System.Numerics.Quaternion.CreateFromAxisAngle(System.Numerics.Vector3.UnitZ, 0.7f),
    Scale = 0.9f, HideWhenDrawn = true, HideOriginal = true
};
PlayerAttachments.Set(player.Entity, "my-mod:back", holster);
if (PlayerAttachments.Of(player.Entity, "my-mod:back") is { } current)
    Log.Info(current.DisplayName);
```

The copy follows a bow or staff swap. Empty the slot and it goes away. Omit the slot to follow the item in hand,
or pass `Item: itemId` to show a particular item, such as a quiver, even when the player has none. A joint takes
one bone name, such as `j1_Pelvis`. Offset is in metres along its axes. Each copy has its own size. Kiln waits for
the model and the joint before it shows the copy. It never spawns an entity or moves gear.

Call `Set` again as a slider moves. Only the last fit in a tick goes out. On a client, pass the server choice's
`Attachment` with your changes to `PlayerAttachments.TryOn`, or try a named item. `Shown` reads the local choice
and `EndTryOn` takes the preview off. `Of` reads the latest server tick on either side. `BodyPlaces.StateOf`
tells you whether the renderer drew the model. `PlayerAttachments.Clear`, unloading the mod or leaving the world
ends the temporary choice. It takes precedence over a saved part in that place without changing the save.

The item supplies its model and materials, including variants built into it. Kiln also copies the item's three tint
colours. Separate effects such as enchantment particles and an animated bowstring aren't part of a rigid copy.
`HideWhenDrawn` uses the ranged hand on each PC. `HideOriginal` only masks a matching dynamic model on that
player's chest, back or pelvis. A model in a hand stays visible.

The optional `kiln:player-models` channel carries whole lists by player, including wing turns. A 33.x client sees
the usual game models. A 1.0 client with a 33.x server can preview a named item locally but gets no server choices.
Kiln needs the place and item on each PC. The fit and wing mount still need a check in a running game.

For a client program that follows other entities itself, call `EcsPrograms.ClientIncarnation(EntityId.None)` on
load to start watching births. Compare `context.ClientIncarnation` with `EcsPrograms.ClientIncarnation(id)`
on the same PC. A new record under the same id gets a different number. Zero means unknown, including an entity
created before the first watch. Never treat two zeroes as a match.

## Turn a glider

Since 1.0. The turn applies to the whole wing. On each server tick of a trick, give it a turn around the same mount as the
player's hands. The game still controls where the player flies and when the wing opens.

```csharp
var roll = System.Numerics.Quaternion.CreateFromAxisAngle(System.Numerics.Vector3.UnitZ, radians);
if (doingTrick)
    GliderWing.Set(player.Entity, roll);
else
    GliderWing.Clear(player.Entity);
var lastTurn = GliderWing.Of(player.Entity);
```

## Cast with an animation of your own

Animate the arms on the [player armature](character-bones.md#clips) and cook the clip with your mod.
Leave out `set` to move the player's own bones. Each client needs the mod.

```jsonc
{ "format": 1, "boneClips": {
    "cast": { "gltf": "models/cast.glb", "bones": ["Arms", "Hands"], "loop": false }
} }
```

Start the clip once when the cast begins on the server. It ends by itself. Starting a one-shot every tick
would hold it at the beginning. The clip changes the pose, leaving the spell's timing to your code.

```csharp
if (castingStarted)
    CharacterBones.Play(player.Entity, "cast", new() { Fade = 0.08f });
if (interrupted)
    CharacterBones.Stop(player.Entity, "cast", 0.1f);
var clips = CharacterBones.Playing(player.Entity);
```

## Not there yet

A whole skeleton of your own with the game's animations on it; clips and `swing` lines on your own bones in the game's
own previews (sets with [`strands`](strands.md), and since 0.2.0-dev.33.46 sets with `adjustable` bones, should show there; a [body shape](../services/character-editor.md#body-shape-in-the-preview-since-020-dev3342) and all other
[parts](../services/character-editor.md#body-parts-in-the-preview-since-020-dev3342) show there since 0.2.0-dev.33.42); hits that follow what is drawn. More in [limits.md](limits.md) and at the end of
each page above.
