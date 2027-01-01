# Bones that follow the body, sliders and springs

You put bones of your own in a model: ears, horns, a tail, wings, a belt with pouches. This page is about three things such
bones can do. All three work only on models that **you** weighted to those bones and cooked with their bone set. The game's own
models have no weights to a new bone, so a slider or a spring of yours never changes a piece of the game's body or armour. To
change one of those, [replace its model](#replace-one-of-the-games-own-models) with yours.

Since 0.2.0-dev.33.46 (mod API 0.2.86). Nobody has seen any of it in a real game yet, so this page
says what *should* happen.

| You want | You write in the bone set |
|---|---|
| The part stays on the body when a mod makes the head bigger or the legs longer and thicker | [`followProportions`](#following-the-body) |
| Each character has their own size, place and angle of the part: a slider | [`adjustable`](#sliders) |
| The part gives a little when the character stops, jumps or turns | [`springs`](#springs) |
| A long line of bones hangs and swings: hair, a tail, a ribbon | [`strands`](strands.md), not a spring. One set can have both |

- Your mod needs `"kiln": ">=0.2.0-dev.33.46"` in its `dependencies`, and `clients: mod`: every player needs your files.
- On a game version Kiln doesn't know yet, or wherever else Kiln can't move the bones, the player should see the same part
  standing still, in its resting shape.
- It should show in the world, and on your character's figure in the inventory, in the dye window, at the barber and in the
  character creator.
- Sets without these fields work and cook as before.

On this page: [first ears](#first-ears) · [in Blender](#in-blender) · [following the body](#following-the-body) ·
[sliders](#sliders) · [springs](#springs) · [tuning them in the game](#tune-springs-while-the-game-runs-since-112) ·
[an add-on that follows](#an-add-on-whose-springs-follow-another-mods-since-112) · [resting pose and female body](#resting-pose-and-female-body) ·
[replace a game model](#replace-one-of-the-games-own-models) · [C#](#the-same-in-c) ·
[when something is wrong](#when-something-is-wrong) · [limits](#limits)

## First ears

Long ears on two bones, one a side. They replace the character's own, follow the size of the head and lean back a little when
the character runs off. You need Blender for the model, and no code.

**1. Make the model.** Run `kiln skeleton player player.glb --body female`: it writes the player's skeleton from your own game.
Import the file in Blender and do this:

1. Select the armature and go into Edit Mode. Add a bone with its **head** where the left ear leaves the skin and its **tail**
   at the ear's tip. Name it `ear_L` and make it a child of `j17_Head` (**Ctrl P**, **Keep Offset**).
2. Do the same on the right side: `ear_R`. The left is the character's left, where X is above 0.
3. Model the two ears as one mesh, with their roots a few millimetres inside the head. Weights: what sits inside the skin goes
   to the head (`j17_Head`), the first row outside half and half, and the rest of each ear to its own bone.
4. Delete the mesh `reference_body`. It belongs to the game and must not be in your mod.
5. Export the mesh and the armature as `elf_ears.glb` with the default settings (**+Y Up**).

Everything about the file is in [Making the file](character-bones.md#making-the-file).

**2. Make a folder** for your mod, outside the game's folder:

```
elf-ears/
  kiln.mod.json
  blocks/ears.json
  models/elf_ears.glb
```

**3. `elf-ears/kiln.mod.json`** says what the mod is:

```json
{
  "id": "elf-ears",
  "name": "Elf Ears",
  "version": "1.0.0",
  "apiVersion": "0.2",
  "side": "both",
  "clients": "mod",
  "dependencies": { "kiln": ">=0.2.0-dev.33.46" }
}
```

**4. `elf-ears/blocks/ears.json`** says what the bones do, and gives the ears to a face the player can pick:

```json
{
  "format": 1,
  "boneSets": {
    "ear-bones": {
      "name": "Elf Ears",
      "model": "models/elf_ears.glb",
      "followProportions": true,
      "adjustable": true,
      "springs": [
        { "bone": "ear_L", "stiffness": 26, "damping": 0.6, "tilt": 10, "maxTilt": 12,
          "minOffset": [-0.004, -0.01, -0.01], "maxOffset": [0.004, 0.006, 0.01] },
        { "bone": "ear_R", "stiffness": 26, "damping": 0.6, "tilt": 10, "maxTilt": 12,
          "minOffset": [-0.004, -0.01, -0.01], "maxOffset": [0.004, 0.006, 0.01] }
      ]
    }
  },
  "bodyPlaces": { "ears": { "name": "Ears" } },
  "bodyRegions": {
    "human-ears": { "name": "Ears", "of": "head",
      "volumes": [ { "center": [0.1, 1.733, -0.024], "radii": [0.034, 0.076, 0.056], "mirror": true } ] }
  },
  "bodyParts": {
    "elf-ears": { "name": "Elf Ears", "place": "ears", "hiddenFor": [ "hood" ],
      "look": { "model": "models/elf_ears.glb", "bones": "ear-bones", "hidesRegions": [ "human-ears" ] } }
  },
  "characterPresets": {
    "elf": { "name": "Elf", "base": "Preset 06", "places": { "ears": "elf-ears" }, "inCreator": true }
  }
}
```

- `boneSets` names the model with the bones and says what they do. The three parts below explain each field.
- `bodyPlaces`, `bodyRegions` and `bodyParts` put the ears on the head and take the game's ears away
  ([parts in places of your own](cosmetics.md#parts-in-places-of-your-own-since-020-dev3334)). The look names the set with `bones`.
- `characterPresets` adds a face to the character creator and the barber that wears them
  ([mods' presets](../services/character-editor.md#mods-presets-in-the-games-own-list-since-020-dev3342)).
- Every block of a mod has a name of its own, whatever its kind: the bone set can't be called `ears` too, that is the place.

**5. Check it.** Run `kiln cook` in the `elf-ears` folder. It makes the files the game reads, with your own copy of the game,
and it prints what is wrong. It worked when the last line starts with `ok:`. The report,
`assets/cooked/cook-report.looks.json`, then has your model **twice**, and that is right: once standing still, and once moving
with your bones.

**6. Add it to the game.** Drop the `elf-ears` folder on the Kiln launcher window: the launcher adds the mod and switches it on.
Start the game and pick the face **Elf** when you make a character, or at a barber.

The ears have the colours of their own texture. To give them the character's skin colour, see
[`tintMask`](materials.md#skin-and-dyes).

## In Blender

First read [Making the file](character-bones.md#making-the-file). For the bones of this page also:

- **Put the bone's head where the part leaves the body.** The part turns and grows around this point, for a slider and for a
  spring.
- **Let the bone point along the part,** from its root to its tip. The bone's own Y then is the part's length: a size of
  `(1, 1.5, 1)` makes it half as long again and no thicker. A spring that leans the part takes this direction too. A bone that
  carries other bones of yours points to those.
- **One bone is enough** for an ear, a horn or a pouch. Give a part a second bone where a slider should change its end alone.
- **Share the first row** outside the skin between your bone and the player's bone under it, half and half, so that no gap opens.
- **All detail levels** have the same bones.

## Following the body

A mod can give a character [proportions](../services/appearance.md#proportions-since-020-dev3334): a bigger head, thicker arms,
longer legs. With `"followProportions": true` your bones go along: a bone sits where the longer or thicker body has its place,
and what is weighted to it grows as if it were weighted to the player's bone it hangs on. So the part stays on the skin and no
seam opens, however your bones are turned.

`bones` holds the exceptions, by the bone's name. Here a horn that keeps its place on a head of any size:

```jsonc
"followProportions": true,
"bones": { "horn": { "followProportions": false } }
```

- Without it a bone keeps the place it has on the body as the game made it, and a part on a longer arm or leg stands off.
- Height isn't one of the proportions: a taller character's parts are taller with or without this field.
- In a set with `strands` only the first bone of a strand follows with its place. The links keep their length.

## Sliders

With `"adjustable": true` a character's own look can move, turn and size your bones. The numbers are part of the look
(`BodyShape.OwnBones`): they are saved with the character, and every player with your mod sees them. `bones` can say
otherwise for single bones, in both directions:

```jsonc
"bones": { "ear_L": { "adjustable": true }, "ear_R": { "adjustable": true } }   // only these two
```

Kiln has no window for them. A mod with code draws the slider, for example on a
[tab of its own](../services/character-editor.md) at the barber, and says the number while the player drags:

```csharp
// 0.6 is a short ear, 1 the one you made, 1.8 a long one
private static void SetEars(float length)
{
    if (!CharacterEditor.Available || CharacterEditor.CurrentLook is not { } look) return;
    var ear = new BoneAdjustment { Scale = new(1, length, 1) };
    var bones = new Dictionary<string, BoneAdjustment>(look.Shape.OwnBones)
    {
        ["elf-ears:ear-bones/ear_L"] = ear,
        ["elf-ears:ear-bones/ear_R"] = ear,
    };
    CharacterEditor.SetDraft(look with { Shape = look.Shape with { OwnBones = bones } });
}
```

- A bone's full name is `mod:set/bone`. `CharacterBones.Sets` lists every set with its `AdjustableBones`, so one mod can
  make sliders for the parts of another.
- `Offset` moves the bone in metres, `Rotation` turns it, `Scale` sizes it along its own three axes. The slider's numbers lie
  over a clip that plays, so they hold while it moves. Its axes are those of [turns by code](character-bones.md#code).
- **Use a size of three different numbers only on the last bone of a line.** A bone hands its size down to the bones that hang
  on it. When those are turned another way, three different numbers push them askew: a square turns into a slanted one. One
  number for all three is fine everywhere.
- With three different numbers the light on the part should also be a little off, because the game's shader makes no
  correction for them. Worked out for a surface that slants by 45 degrees: 10 degrees off at a length of 1.2, 23 at 1.5.
- When your mod is missing, the numbers stay in the save. They work again when it is back.
- **Keep the range sensible.** The cook leaves room around the model for one adjusted bone at up to about twice its size, turned by
  up to 60°, or moved by up to 0.1 m. Far past that the part might disappear when it is near the edge of the screen.

## Springs

A spring lets one bone lag behind the body. When the character starts, stops, lands or turns, the bone stays a little behind,
swings back and settles. It works on one bone, so take it for things that sit on the body and give a little: ears, a pouch on
a belt, a pauldron. For a line of bones that hangs, take [`strands`](strands.md).

```json
{ "bone": "pouch", "stiffness": 20, "damping": 0.5, "minOffset": [-0.01, -0.02, -0.02], "maxOffset": [0.01, 0.01, 0.02] }
```

Only `bone` is required. **Begin with the limits** (`minOffset`, `maxOffset`): a hard stop takes most springs all the way to
them, so they say how far you see it go. Then set `stiffness`, then `damping`. How far a bone
would go with nothing to hold it, worked out with `damping` 0.85:

| With `stiffness` | A stop from a run (6 m/s in 0.15 s) | The steps of a run (4 cm up and down, 2.7 a second) |
|---|---|---|
| 8 | 29 cm | 1.8 cm |
| 16 | 12 cm | 1.2 cm |
| 30 | 4 cm | 0.5 cm |
| 60 | 1 cm | 0.15 cm |

| Field | Range and unit | Default | What you see when it goes up |
|---|---|---|---|
| `bone` | a bone of yours | | The bone it moves |
| `stiffness` | 0.5 to 200 (rad/s) | 16 | Stiffer: smaller, quicker swings, about `stiffness / 6.28` of them a second |
| `damping` | 0.05 to 4 | 0.85 | It settles sooner. At 0.3 it swings a few times, at 0.6 it goes past its place once, from 0.85 on hardly or not at all |
| `inertia` | 0 to 10 | 1 | The body's movement throws it further. One number, or an object with `linear` (walking and stopping), `vertical` (jumps and steps) and `angular` (turns); what you leave out is 1 |
| `gravityScale` | -10 to 10 | 0 | It sinks towards the ground when the body leans or lies down. 0: not at all, below 0: the other way. Standing as in the bind pose it changes nothing. A pose that turns the bone it hangs on, also the game's own way of standing, makes it sink a little |
| `drag` | 0 to 50 (1/s) | 0 | The air holds it back: it stays behind while the character runs. At 0 it comes back to its place at a steady run |
| `wind` | 0 to 10 | 0 | The wind moves it more. It takes hold through `drag`, so it needs a `drag` above 0 |
| `tilt` | 0 to 90 (degrees for each **centimetre**) | 0 | It leans further the way it is off its place. With `tilt` 2 a bone 1 cm (0.01 m) off leans 2 degrees. 0: it moves without leaning |
| `maxTilt` | 0 to 90 (degrees) | 10 | It may lean further |
| `squash` | 0 to 1 (share for each **centimetre**) | 0 | It stretches more above its place and flattens more below, and keeps its volume. With `squash` 0.1 a bone 1 cm (0.01 m) above is a tenth longer, if `maxSquash` lets it |
| `maxSquash` | 0 to 0.5 (share) | 0.05 | It may stretch and flatten further |
| `minOffset` | each -1 to 0 (metres) | -0.02 | Further from 0: it may go further to the character's **right**, **down** and **back** |
| `maxOffset` | each 0 to 1 (metres) | 0.02 | It may go further to the character's **left**, **up** and **forward** |
| `scaleWithBoneSize` | true or false | false | With true its way and its limits grow with the size a slider gives the bone. Turn it on for a part that has sliders, so that a longer ear also swings further |

All lengths are in metres; only `tilt` and `squash` count in centimetres. The three numbers of `minOffset` and `maxOffset` are x, y
and z as in the glTF file: x to the character's left, y up, z the way the face looks. They turn with the bone it hangs on, so
"back" stays the back of the head when the head turns. For a side that must not go into the body, give that side a 0. (A
slider's `BoneAdjustment.Offset` is another thing: it goes along the axes of the bone above, in the game's space, where x points the
other way.)

**Numbers to start from.** They are worked out, not tried in the game:

| For | `stiffness` | `damping` | Also |
|---|---|---|---|
| Long ears | 26 | 0.6 | `tilt` 10, `maxTilt` 12, limits around 0.01 |
| A crest of feathers | 45 | 0.7 | `tilt` 6, `maxTilt` 3, limits around 0.004 |
| A pouch or a bottle on a belt | 20 | 0.5 | limits around 0.02, and 0 towards the body |
| A shoulder plate | 35 | 0.8 | limits around 0.008, and 0 towards the body |

**Rules:**

- A bone takes one spring. A bone of a strand takes none, and `swing` can't be in the same set.
- It hangs on the bone above it: a player's bone or one of yours. That may have a spring of its own: then both add up.
- Springs come last, over clips, sliders and turns by code. A strand that hangs on a bone with a spring moves with it.
- A spring moves only what you see. Hits and collision don't know it.

**The player's own setting.** A player can turn the springs of all mods down, off or up on their PC: `graphics.springStrength`
in `kiln.json`, 0 to 4 (`CharacterBones.PlayerSpringStrength` in code). That one belongs to the player. For a setting of your own mod
use `SetSpringStrength`, which changes only your set. Client only, and gone when the mod unloads:

```csharp
_ = CharacterBones.SetSpringStrength("ear-bones", 0.5f);    // half as far; 0 switches them off
```

## Tune springs while the game runs (since 1.1.2)

Not yet seen in a real game. `CharacterBones.SetSpringTuning` changes how your bones spring while somebody plays: stiffer, bouncier,
with more lean. The numbers **multiply** the ones in your bone set, so 1 is always "as I made it". Nothing is cooked again, and the
player should feel the change at once, on every character and in the previews, without a jump.

This is a whole mod class. It gives the ears of [first ears](#first-ears) two sliders in Kiln's settings, keeps what the player
chose, and sets it again at the next start. Copy it into the C# project of your mod ([how to make one](mdk.md)), and put the name
of your own bone set in place of `ear-bones`:

```csharp
using Kiln;

public sealed class SpringSettings
{
    [Comment("How stiff the ears are. 1: as they were made. Higher: smaller, quicker swings."), Range(0.25, 4, 0.05)]
    public float Springiness { get; set; } = 1;

    [Comment("How much the ears bounce. 1: as they were made. Higher: they swing on for longer."), Range(0.25, 4, 0.05)]
    public float Bounce { get; set; } = 1;
}

public sealed class ElfEars : Mod
{
    private ModConfig<SpringSettings> _settings = null!;

    public override void OnLoad()
    {
        if (!Client.IsClient) return;                                      // a dedicated server draws nothing
        _settings = Config.Register<SpringSettings>(ConfigKind.Client);    // Kiln makes the sliders and the file
        _settings.Changed += _ => Tune();                                  // while the player drags
        Tune();                                                            // what they chose last time
    }

    private void Tune() => CharacterBones.SetSpringTuning("ear-bones", new SpringTuning
    {
        Stiffness = _settings.Value.Springiness,
        Damping = 1 / _settings.Value.Bounce,                              // less damping is more bounce
    });
}
```

The player finds the two sliders in Kiln's menu, **Settings**, on the page of your mod ([your settings](game-look-ui.md#your-settings)).

| In `SpringTuning` | Range | What you see above 1 |
|---|---|---|
| `Stiffness` | 0.1 to 10 | Stiffer: smaller, quicker swings |
| `Damping` | 0.1 to 10 | It settles sooner. Below 1 it bounces more |
| `Inertia` | 0 to 10 | The body's movement throws it further. 0: it doesn't notice that the body moves |
| `GravityScale` | 0 to 10 | It sinks more when the body leans, if the spring has a `gravityScale` |
| `Tilt` | 0 to 10 | It leans more, if the spring has a `tilt` |
| `Squash` | 0 to 10 | It stretches and flattens more, if the spring has a `squash` |
| `Strength` | 0 to 4 | All of it goes further. 0 switches the springs off. This is the number of `SetSpringStrength` |

- **What you leave out is 1.** Each call says the whole tuning, `Strength` too. To change one number and keep the others, start from
  what there is: `CharacterBones.GetSpringTuning("ear-bones") with { Damping = 0.5f }`. A mod with a slider for the strength as well puts
  that number into `Strength`, and doesn't need `SetSpringStrength` any more.
- **A change goes over in 0.15 seconds,** one of `SetSpringStrength` too, so nothing jumps. You can call it in every frame, for a slider or
  for an animation of your own: what you see is then at most 0.15 seconds behind. Something that goes up and down once a second comes out
  about a quarter flatter, and quicker ones more. After a teleport or a loading screen the new numbers count at once.
- **One bone:** `SetSpringTuning("ear-bones", tuning, "ear_L")`. What you say for the set and for the bone is multiplied.
  `GetSpringTuning("ear-bones", "ear_L")` gives back what you said for that bone alone.
- **Back to as made:** `CharacterBones.ClearSpringTuning("ear-bones")`, with all its bones, or with a bone's name as the second argument only
  that one.
- **Your limits always hold.** `minOffset`, `maxOffset`, `maxTilt` and `maxSquash` stay as in your set, so a part never goes
  further than you let it, whatever a player picks. Each number also stays inside the range of its field in the table [above](#springs).
- A number outside its range throws an `ArgumentOutOfRangeException` that names the field.
- It lasts until your mod unloads, and only on this PC: that is why the example sets it in `OnLoad`. There it returns false when the
  set comes from your `blocks/*.json` or `cook.json`, which are read a moment later. It is kept and counts once the set is there.
- You can only tune sets of your own mod. The player's `graphics.springStrength` still lies on top.
- Your mod needs `"kiln": ">=1.1.2"` in its `dependencies`.

## An add-on whose springs follow another mod's (since 1.1.2)

Not yet seen in a real game. A model is always cooked on a bone set of its own mod. So earrings for the elf ears above, made by
somebody else, have a set of their own with the same two bones and the same springs. They swing together, until Elf Ears or its player
tunes the ears: then the ears move one way and the rings another.

With `followSprings` your set says whose springs it goes with: `"<mod id>:<set>"`. Whatever that mod sets with `SetSpringTuning` and
`SetSpringStrength` then also counts for your set, at once. This is the whole `blocks/rings.json` of such an add-on, but for the looks:

```json
{
  "format": 1,
  "boneSets": {
    "ring-bones": {
      "name": "Ear Rings",
      "model": "models/ear_rings.glb",
      "followProportions": true,
      "springs": [
        { "bone": "ear_L", "stiffness": 26, "damping": 0.6, "tilt": 10, "maxTilt": 12,
          "minOffset": [-0.004, -0.01, -0.01], "maxOffset": [0.004, 0.006, 0.01] },
        { "bone": "ear_R", "stiffness": 26, "damping": 0.6, "tilt": 10, "maxTilt": 12,
          "minOffset": [-0.004, -0.01, -0.01], "maxOffset": [0.004, 0.006, 0.01] }
      ],
      "followSprings": "elf-ears:ear-bones"
    }
  }
}
```

- **Only the tuning comes from the other mod.** The springs are yours: give them the same numbers, on bones with the same
  names, in the same places, under the same bones of the player.
- What the other mod says for one bone counts for your bone of the same name. A bone it doesn't have takes only what it says for
  the whole set.
- **Nothing breaks without the other mod.** When it is missing, off, or loads later than yours, your springs are as you made them.
  They follow as soon as its set is there. So it needs no entry under `dependencies`.
- What your own mod says for such a set is kept, and counts while the other set isn't there.
- A set can only follow one that follows none. In a longer row the one at the end springs as made, and `kiln.log` says so.
- Nobody can change a set that doesn't ask for it.
- `CharacterBones.Sets` gives it back as `FollowSprings`; in C# the field of `BoneSetBlock` has the same name.
- Your mod needs `"kiln": ">=1.1.2"` in its `dependencies`: an older Kiln refuses the set
  ([KL338](lint.md#kl338-spring-kiln) says so).

## Resting pose and female body

`rest` and `female` work as for [strands](strands.md#resting-pose-female-body-hats-and-hoods), also in a set without strands.

- `rest` names a second file, the armature only, with the same bones in the pose they rest in. In a set without strands
  your bones may also move in it, not only turn.
- `female.rest` is her resting pose, `female.springs` her own list of springs. Leave one out and she uses the set's. An empty
  list, `"springs": []`, gives her none.
- When a look has a `female` model of its own, your bones stand in that file where the set's `model` has them. Where they stand on
  her goes into `female.rest`.

```jsonc
"female": { "rest": "models/elf_ears_female_rest.glb", "springs": [ { "bone": "ear_L", "stiffness": 30 }, { "bone": "ear_R", "stiffness": 30 } ] }
```

## Replace one of the game's own models

A slider or a spring needs weights to your bones, and the game's models have none. So make a model of your own in the place of
the game's: the two steps in `assets/cook.json` are the ones in
[strands.md](strands.md#replace-one-of-the-games-own-models), with the fields of this page in the `boneSet` step.

```json
{ "op": "boneSet", "name": "ear-bones", "model": "assets/src/elf_head.glb", "followProportions": true, "adjustable": true }
```

Every character who has that model then has yours, with the slider at its middle.

## The same in C#

```csharp
Blocks.Define("ear-bones", new BoneSetBlock
{
    Name = "Elf Ears", Model = "models/elf_ears.glb",
    FollowProportions = true,
    Adjustable = true,
    Bones = new Dictionary<string, BoneRules> { ["horn"] = new() { FollowProportions = false } },
    Springs =
    [
        new SpringBlock { Bone = "ear_L", Stiffness = 26, Damping = 0.6, Tilt = 10, MaxTilt = 12, MinOffset = new(-0.004f, -0.01f, -0.01f), MaxOffset = new(0.004f, 0.006f, 0.01f) },
        new SpringBlock { Bone = "ear_R", Stiffness = 26, Inertia = new SpringInertia { Angular = 0.6 } },
    ],
});
foreach (var set in CharacterBones.Sets)
    Log.Info($"{set.DisplayName}: {set.AdjustableBones.Count} bone(s) for sliders, {set.Springs.Count} spring(s)");
```

- One number for `Inertia` stands for all three: `Inertia = 0.5`. What you leave out of a `SpringInertia` is 1, as in the JSON. Only
  `default(SpringInertia)` is 0 for all three, and such a spring doesn't notice that the body moves.
- The cook doesn't read code. A set that is only in C# also needs its step in `assets/cook.json`
  ([bone sets](character-bones.md#cooking)).
- `CharacterBones.Sets` gives it all back, with every default filled in: `FollowingBones`, `AdjustableBones`, `Springs`,
  `FemaleSprings` and, since 1.1.2, `FollowSprings`.

## When something is wrong

`kiln cook` puts the field's path in front of its sentence (for example `boneSets.ear-bones.springs[0].bone:`).

| What you see | Why | What to do |
|---|---|---|
| The part never moves, also with a soft spring | The mesh isn't weighted to the bone, or Kiln can't move it here: a new game version | Weight the part to your bone. Update Kiln, cook again, look in `kiln.log` for the name of your mod |
| It snaps to one spot and stays there while the character runs | `drag` holds it at a limit | Lower `drag`, or raise `stiffness` |
| It moves, but only a little | The limits are close, or `stiffness` is high | Raise `minOffset` and `maxOffset` first |
| It goes into the body | A spring doesn't know the body | Set the limit on that side to 0 |
| It swings on and on | `damping` is low | 0.6 to 1 |
| A slider makes the end of the part slanted | Three different sizes on a bone that carries others | Put them on the last bone |
| A gap opens between the part and the skin on a larger head | The bone doesn't follow | `followProportions`, and share the first row of vertices with the player's bone |
| The part disappears near the edge of the screen | It is adjusted far past what the cook leaves room for | Make the slider's range smaller. A `model` step can give a larger box with [`bounds`](models.md#bounds) |
| Cook: `... a model is cooked on a bone set of its own mod, and '...' is another one: ...` | The look's `bones` names a set of another mod | Define the set in your mod too, from a glTF file with the same bones, and name that one |
| Cook: `'x' is no bone of your own in ...` | A name is wrong. Capitals count | Copy the name from Blender |
| Cook: `'j17_Head' is a bone of the player's: only bones of your own take this` | A spring or a rule on a player's bone | Hang a bone of your own on it |
| Cook: `... has a spring already (...): a bone takes one` | Two springs name one bone | Keep one |
| Cook: `... is a bone of the strand ...: a bone takes a spring or a strand` | The bone is on a strand's line | Put the spring on the bone above the strand's first one |
| Cook: `wind takes hold through drag: give drag a number above 0` | With no `drag` the wind would do nothing | Give it a `drag`, 0.5 for a start, or take `wind` out |
| Cook: `springs cannot be used with swing: ...` | The set has `swing` | Make the line a [strand](strands.md), or put the springs in a set of their own |
| Cook: `followSprings is only for bone sets with springs: ...` | The set has no `springs` of its own. It takes over only the other mod's tuning | Copy the other set's springs, or take `followSprings` out |
| Cook: `... is no bone set's full name: write "<mod id>:<set>"` | `followSprings` needs the other mod's id too | Write it like `elf-ears:ear-bones`. The id is in the other mod's `kiln.mod.json`, `CharacterBones.Sets` lists the names |
| Cook: `rest is only for bone sets with strands, followProportions, adjustable or springs: ...` | The set has none of them | Add one, or take `rest` out |

## Limits

| Limit | |
|---|---|
| Bones of your own in a set | 153 |
| Springs in a set | One for each bone |
| Bones one character has adjusted, all mods together | 256 |
| Models on one set | 16,384, or 4,096 when the set has strands. Looks that differ only in their materials count one each |

**File size.** Each worn model is cooked twice: once at rest and once moving. Models that differ only in their materials, such as
skin tones, share the mesh of both.

**Server and other players.** The server keeps and sends the numbers of the sliders. Of springs it knows nothing: each player's own
game moves them, so two players see slightly different swings on the same character. Removing the mod leaves only the sliders'
numbers in a save.
