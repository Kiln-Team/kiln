# Hair, beards, tails and ribbons that move

Kiln has its own solver for hair. You put bones in your model and list each line of bones as a **strand**. The strand should
then hang, swing when its wearer moves, and stay out of the body.

Since 0.2.0-dev.33.43 (mod API 0.2.83), experimental in 0.2 (`KILNX037`) and part of the regular API in 1.0. Nobody has seen a strand in a real game yet, so this page
says what *should* happen.

- Your mod needs `"kiln": ">=0.2.0-dev.33.43"` in its `dependencies`, and `clients: mod`: every player needs your files.
- On a game version that Kiln doesn't know yet, or wherever else Kiln can't move it, the player should see the same hair
  standing still, in its resting shape.
- A player without your mod doesn't see it at all. With `clients: mod` they can't join your server. If a server lets them in
  anyway, they see the game style that your look names in `like`, or a plain one.
- It should move in the world, and on your character's figure in the inventory, in the dye window, at the barber and in the
  character creator.

A model with strands is worn like any other [worn model](cosmetics.md): hair, beard, body part, cosmetic or armour. A tail is
usually a [part in a place of your own](cosmetics.md#parts-in-places-of-your-own-since-020-dev3334).

**Example files:** [moving-hair-1.zip](https://dl.frostdev.io/kiln/examples/moving-hair-1.zip) holds a long beard and a long
hairstyle with a braid, two ribbons and a chain, with their Blender files (MIT).

On this page: [a first beard](#a-first-beard) · [in Blender](#in-blender) · [presets](#choose-a-preset) ·
[fields](#the-fields) · [resting pose, female body, hats](#resting-pose-female-body-hats-and-hoods) ·
[colliders](#colliders) · [replace a game style](#replace-one-of-the-games-own-models) · [C#](#the-same-in-c) ·
[`swing` or `strands`](#swing-or-strands) · [when something is wrong](#when-something-is-wrong) · [limits](#limits)

## A first beard

A beard with five strands of ten bones. You don't need Blender or C# for it, only two text files and `beard.glb` from the
[example files](https://dl.frostdev.io/kiln/examples/moving-hair-1.zip).

**1. Make a folder** for your mod, outside the game's folder:

```
my-beard/
  kiln.mod.json
  blocks/beard.json
  models/beard.glb        <- from moving-hair-1.zip
```

**2. `my-beard/kiln.mod.json`** says what the mod is:

```json
{
  "id": "my-beard",
  "name": "My Beard",
  "version": "1.0.0",
  "apiVersion": "0.2",
  "side": "both",
  "clients": "mod",
  "dependencies": { "kiln": ">=0.2.0-dev.33.43" }
}
```

**3. `my-beard/blocks/beard.json`** says which bones are strands, and adds the beard to the game:

```json
{
  "format": 1,
  "boneSets": {
    "long_beard": {
      "model": "models/beard.glb",
      "strands": [
        { "rootJoint": "outer_L_00", "tipJoint": "outer_L_09", "preset": "beard" },
        { "rootJoint": "inner_L_00", "tipJoint": "inner_L_09", "preset": "beard" },
        { "rootJoint": "centre_00", "tipJoint": "centre_09", "preset": "beard" },
        { "rootJoint": "inner_R_00", "tipJoint": "inner_R_09", "preset": "beard" },
        { "rootJoint": "outer_R_00", "tipJoint": "outer_R_09", "preset": "beard" }
      ]
    }
  },
  "beards": {
    "long_locks": {
      "name": "Long Locks",
      "look": { "model": "models/beard.glb", "bones": "long_beard" }
    }
  }
}
```

- `boneSets` names the model with the bones, and the strands.
- `beards` adds a beard. Its look names the model and, with `bones`, the set.

**4. Check it.** Run `kiln cook` in the `my-beard` folder. It makes the files the game reads, with your own copy of the game,
and it prints what is wrong. It worked when the last line starts with `ok:`. The report,
`assets/cooked/cook-report.looks.json`, then has your model **twice**, and that is right: first standing still (`"joints": 1`,
it follows the player only), then moving (`"joints": 51`, it follows your 50 bones too).

**5. Add it to the game.** Drop the `my-beard` folder on the Kiln launcher window: the launcher adds the mod and switches it on.
(Or copy the folder into `kiln/mods/` in the game's folder.) Start the game.

**6. Wear it.** At a barber, or when you make a character, choose the beard **Long Locks**. It should hang from the chin and
swing when you turn your head, run and stop.

The beard has the colours of its own texture. To give it the player's hair colour, write a material block with
[`gradient`](materials.md#hair) and name it in the look's `materials`.

## In Blender

First read [Making the file](character-bones.md#making-the-file): you get the player's skeleton, you add your bones to it, and
you keep the player's bones as they are. The example `.blend` files show all of it (**Shift Alt Z** shows the bones).

**Place the bones**

- 1 unit is 1 metre. Z is up, the character faces -Y. Apply rotation and scale before you bind the mesh.
- A strand is one line of bones, each the child of the one before. Give a whole lock one strand.
- The first bone of a strand is a child of what carries the lock: `j17_Head` for hair, `j35` (the jaw) for a beard. A chain at
  the end of a braid is a child of the braid's last bone. The strand starts at **your** first bone, never at a player bone.
- Put the **head** of the first bone where the lock leaves the skin or the knot: this point stays fixed while the rest swings.
  Don't start all neighbouring strands at the same height (shift them 5 to 12 mm), or they fold in a straight line.
- Follow the curve of the hanging lock. Try 20 mm for the first bone, then 25 to 40 mm. That is about 4 or 5 bones for 10 cm,
  8 to 12 for 30 cm, 13 to 17 for 50 cm. The **head** of the last bone is the tip of the strand, so end with a small bone there.
- A bone's local +Y follows the bone. Keep its local Z on the same side all the way, so the lock doesn't twist (**Shift N** in
  Edit Mode sets the roll again).

**Paint the weights**, most important first:

1. What must not move stays on the head (or jaw) bone: the closed cap under the hair, the root you sink into the skin, hair
   that is combed back and tied.
2. A hanging lock: sink its root 5 to 10 mm into the skin, go to half and half where it comes out, give the first row that
   hangs free fully to the first bone of its strand, and blend from bone to bone down the **same** strand. Give hanging hair no
   chest or shoulder weight: it then sticks to the body, although the bones move.
3. What lies at the same height of a lock gets the same weights: both edges of a hair card, every point around a ring of a
   braid, and an inner side that can be seen.
4. At most 4 bones on a vertex, adding up to 1 (**Weights > Limit Total**, then **Normalize All**). The cook stores weights in
   steps of 1/255, so a very small one can disappear. Every bone beside visible hair needs weight; bones inside the head or past
   the tips may have none. A strand with little weight looks stiff, and the cook only warns when it has none at all.
5. Don't let neighbouring locks change from head to strand all at the same height, or you see a straight ridge.
6. Lift the locks in Pose Mode and look at the scalp from behind. The cap must lie just above the skin everywhere, also in the
   middle of its faces, on both bodies and with the head tilted. Check every detail level and every hat and hood model.
7. Test: turn the first bone of one strand by 20°. If the first 40 mm stays stiff, the head has too much weight there. Clear
   the pose after the test.

**Export** the mesh and the armature as `.glb`: **+Y Up**, with skinning, UVs and normals. Turn animation and leaf bones off.
For hair cards with two sides, turn **Backface Culling** off in the material, and don't bend custom normals more than 90° away
from their faces. Use 20,000 to 35,000 triangles for short hair and 40,000 to 60,000 for long hair. All detail levels of a
model have the same bones.

## Choose a preset

A preset sets all the numbers of a strand. Start with one and change single fields only when you need to.

| Preset | For | What it does by itself |
|---|---|---|
| `hair` (the default) | Long hair that falls | Soft, swings freely |
| `layeredHair` | A quieter lock, for hair tied half up | Comes to rest sooner than `hair` |
| `bob` | A short, light cut | Comes to rest sooner than `hair` |
| `sideLock` | A lock beside the face that lies on the shoulder | Swings a little less than `hair` |
| `frontLock` | A lock that hangs forward and frames the face | Ignores the shoulders and upper arms, so it doesn't catch on them |
| `crownFront`, `crownBack` | Short hair on top of the head | Moves very little, and the locks stay together |
| `curl` | Curls behind the head | A bit heavier than `hair` |
| `frontCurl` | Curls on the chest | Like `curl`, and ignores the shoulders and upper arms |
| `templeCurl` | Curls beside the face | Like `curl`, slowed less by the air |
| `looseCurl` | Loose curls in front | Bounces more up and down than `frontCurl` |
| `beard` | Beards | Thicker than hair, ignores the shoulders and upper arms |
| `braid` | Braids | Thicker towards the tip |
| `tail` | Tails | Thick, little wind |
| `ribbon` | Ribbons and cloth strips | A soft tip that trails behind, most wind |
| `chain` | Chains, earrings | Heavy, little wind, the tip stays close to the links above |

Some presets can also give a strand a wider shape to rest on: see [colliders](#colliders).

The numbers of the presets. Three numbers are the values at the root, the middle and the tip:

| Preset | `bendStiffness` | `damping` | `lag` | `gravityScale` | `inertia` | `wind` | `radius` | `cohesion` |
|---|---|---|---|---|---|---|---|---|
| `hair`, `sideLock`, `frontLock` | 13.3, 9.4, 7.4 | 8.2, 5.6, 4 | 1.1, 1.28, 1.5 | 0.92 | 1 | 0.5 | 0.006 | 0.23 |
| `layeredHair`, `bob` | 13.3, 9.4, 7.4 | 9.184, 6.272, 4.48 | 1.1, 1.28, 1.5 | 0.92 | 1 | 0.5 | 0.006 | 0.23 |
| `crownFront`, `crownBack` | 13.3, 9.4, 7.4 | 8.2, 5.6, 4 | 0.108, 0.168, 0.24 | 0.92 | 1 | 0.5 | 0.006 | 0.44 |
| `curl`, `templeCurl`, `looseCurl` | 13.3, 9.4, 7.4 | 9.184, 6.272, 4.48 | 1.1, 1.28, 1.5 | 1.14 | 1 | 0.5 | 0.006 | 0.32 |
| `frontCurl` | 13.3, 9.4, 7.4 | 9.184, 6.272, 4.48 | 0.26, 0.9, 1.68 | 1.14 | 1 | 0.5 | 0.006 | 0.32 |
| `beard` | 15, 11, 8 | 9, 6, 5 | 0.91, 1.1, 1.32 | 1 | 1 | 0.5 | 0.012 | 0.2 |
| `braid` | 14.7, 10.6, 8.4 | 10, 7, 5 | 1.75, 1.35, 1.12 | 1 | 1.15 | 0.4 | 0.012, 0.016, 0.02 | 0.14 |
| `tail` | 11, 8, 5 | 8, 6, 4 | 1, 1.2, 1.4 | 1 | 1 | 0.25 | 0.018 | 0 |
| `ribbon` | 10.6, 6.9, 4.1 | 10.8, 5.8, 3.2 | 0.94, 1.5, 2.28 | 1 | 0.84 | 1 | 0.006 | 0.1 |
| `chain` | 18, 17.5, 17 | 8.1, 7.7, 7.5 | 1.21, 0.88, 0.72 | 1.65 | 1.9 | 0.1 | 0.006 | 0 |

## The fields

A strand has these fields. Only `rootJoint` and `tipJoint` are required.

| Field | Range and unit | What you see when it goes up |
|---|---|---|
| `rootJoint` | a bone of yours | The first bone of the strand |
| `tipJoint` | a bone below it | The last bone, down the same line: 2 to 153 bones |
| `preset` | a name above | Left out: `hair` |
| `bendStiffness` | 0 to 32 (rad/s) | Pulls back to the resting shape harder: stiffer, with smaller and quicker swings. Below 2 it may never come to rest |
| `damping` | 0 to 30 (1/s) | Swinging dies down sooner. Below 1 it may never come to rest |
| `lag` | 0 to 3 | The strand answers more to everything that moves it: bigger swings. At 0 it hardly moves |
| `gravityScale` | -10 to 10 | Gravity pulls it harder when the head or body tilts away from the resting pose. 0: no such pull, below 0: the other way. It never makes hair stand up by itself. The cook warns outside -3 to 3 |
| `inertia` | 0 to 10 | Starts, stops and jumps throw it further |
| `wind` | 0 to 10 | The wind moves it more. 0: not at all |
| `radius` | 0 to 0.5 (metres) | A thicker lock: it stays farther from the body. The cook warns above 0.1 |
| `cohesion` | 0 to 1 | It moves more together with the strands next to it |
| `colliders` | [below](#colliders) | What it stays out of |

`bendStiffness` to `cohesion` take one number, or three numbers `[root, middle, tip]`. The three go by a link's place in the
strand, not by centimetres (a link is the stretch from one bone to the next): the first link takes `root`, the one halfway
`middle`, the last `tip`. A strand of two bones has one link and uses only the first number.

A field you write replaces the preset's value completely, also when you write one number. Every preset is stiffer at the root
than at the tip; keep it so, and let the first bend move. If you leave `bendStiffness` out, the cook makes each strand a little
different (up to 8 %), so that the locks don't all move in step.

```json
{ "rootJoint": "beard_0", "tipJoint": "beard_2", "preset": "beard", "bendStiffness": [14, 10, 6], "wind": 0.4 }
```

**Rules for a set:**

- Up to 76 strands, and up to 153 bones of your own.
- A strand can hang on a bone of the player, on a bone of yours that doesn't move, or on a bone of a strand **earlier in the
  list**. So list a braid before the chain that hangs from it.
- Two strands can't share a bone. A bone of yours that is in no strand keeps its place, unless it has a [spring](springs.md#springs).
- The model is skinned: weight the mesh to the bones. `attach` isn't for a set with strands.
- A bone without weight is fine. The cook warns only when a whole strand has no weight on any model of the set.

## Resting pose, female body, hats and hoods

**Resting pose.** `model` holds the pose you weighted the mesh in. It is often easier to model hair straight, though it should
hang in a curve. Put the curve into a second file and name it in `rest`: the armature only, with the same bones, posed. The
strands then settle into this pose, and the hair that stands still has this shape too.

```jsonc
"long_hair": { "model": "models/long_hair.glb", "rest": "models/long_hair_rest.glb", "strands": [ ... ] }
```

In Blender: save your file, work on a copy, pose **your** bones, then **Pose > Apply > Apply Pose as Rest Pose**, and export
only the armature, without animation. Only turn your bones: each one keeps its length (within 1 mm) and scale 1, and the
player's bones don't move (within 2 mm). The cook warns if the pose in the file is the same as in `model`. `hair_rest.glb` in
the [example files](https://dl.frostdev.io/kiln/examples/moving-hair-1.zip) is such a file, for `hair.glb`; the zip's README
has the block file for the two.

**Female body.** `female` on a set holds what differs for her:

```jsonc
"female": { "rest": "models/long_hair_female_rest.glb",
  "strands": [ { "rootJoint": "back_l_0", "tipJoint": "back_l_3", "preset": "layeredHair" } ] }
```

`female.rest` is her resting pose, `female.strands` her own list of strands (the same bones). Leave one out and she uses the
set's own.

- A model that **both bodies** wear, also one with a `Female` shape key, moves to `female.rest` on a female character. Where it
  stands still, it has the shape of the set's own `rest`.
- A look with a **female file of its own** (`"female": "models/..."` in the look) has `female.rest` when it stands still too.
  Use this when the two poses are very different.

**Hats and hoods** work as on any hair: a `Hat` or `Hood` shape key, or other models in the look's `variants`
(`"variants": { "hat": "models/x_hat.glb", "hood": "models/x_hood.glb" }`). Such a model uses the same set and moves too. It
may leave some bones without weight, for example a braid that is tucked under the hood.

## Colliders

A strand stays out of shapes. Kiln brings two kinds:

- **Body shapes:** head, neck, back, chest, shoulders and upper arms. They stop at the chest.
- **A wider shape to rest on:** behind the head on the upper back, at the side on the shoulder or in front on the chest. Only
  `hair`, `sideLock`, `bob`, `layeredHair`, the curls and `braid` use one, at most one per strand. The preset and the places of
  the bones in the resting pose decide which. The cook report shows the choice for each strand: `body:9 (rear)`, `(side)`,
  `(front)`, `(curls)` (behind, for curls) or `none`.

| `colliders` | Body shapes | Wider shape |
|---|---|---|
| left out | The preset's choice (`beard`, `frontLock`, `frontCurl`: no shoulders and no upper arms) | As above |
| `"body"` | All of them | As above |
| `"none"` | None | None |
| a list | None: your list **replaces** them, and the strand stays out of your shapes only | None |

A list holds spheres (`"type": "sphere"`, with `joint`, `x`, `y`, `z`, `radius`) and capsules (`"type": "capsule"`, with two
ends `a` and `b`, each with `joint`, `x`, `y`, `z`, `radius`; both ends have the same `radius`).

- Places are metres in the file as you exported it, in the bind pose: x to the character's left, y up, z forward. A point
  `(x, y, z)` in Blender is `(x, z, -y)` here; a point `(x, y, z)` here is `(x, -z, y)` in Blender. `radius` is 0.01 to 0.5.
- A shape follows its `joint`: a bone of the player (`j1_Pelvis`, `j2`, `j3_KneeL`, `j17_Head`) or an earlier bone of the set.
  Each end of a capsule can follow another bone. The cook refuses a name it doesn't know and lists the nearest ones.

For a ribbon or chain on a belt, these three capsules cover the hips and thighs. Put the list into each strand that hangs from
the belt:

```jsonc
"colliders": [
  { "type": "capsule",
    "a": { "joint": "j1_Pelvis", "x": -0.088, "y": 0.944, "z": -0.037, "radius": 0.128 },
    "b": { "joint": "j1_Pelvis", "x":  0.088, "y": 0.944, "z": -0.037, "radius": 0.128 } },
  { "type": "capsule",
    "a": { "joint": "j2", "x": 0.099, "y": 0.939, "z": -0.041, "radius": 0.108 },
    "b": { "joint": "j3_KneeL", "x": 0.150, "y": 0.547, "z": -0.029, "radius": 0.108 } },
  { "type": "capsule",
    "a": { "joint": "j6", "x": -0.099, "y": 0.939, "z": -0.041, "radius": 0.108 },
    "b": { "joint": "j7_KneeR", "x": -0.150, "y": 0.547, "z": -0.029, "radius": 0.108 } }
]
```

The sizes fit the player's skeleton as `kiln skeleton player` writes it. Change them for a wide belt, and check the heels.

## Replace one of the game's own models

A `hair` or `beards` block **adds** a style. To change a style the game already has, override its model by the model's GUID.
Every character who wears that style then has yours. This needs steps in `assets/cook.json`.

**1. Find the model.** Hairstyles and beards are items. `python3 tools/kfc/kfc.py find-items 'VC_Beard'` (or `'VC_Hair'`) lists
them, each with its model's GUID in `visualModel`. One item can have more models, for a female body, under a hat or under a
hood: `python3 tools/kfc/kfc.py decode <item GUID> keen::ItemInfo` lists them in `equipment.visualModels`.

**2. Make the folder.** `kiln.mod.json` is as in [the first beard](#a-first-beard), with your own `id`.

```
my-override/
  kiln.mod.json
  assets/cook.json
  assets/src/beard.glb      <- your model; here the example beard
```

(The example beard is in [moving-hair-1.zip](https://dl.frostdev.io/kiln/examples/moving-hair-1.zip).)

**3. `my-override/assets/cook.json`:** one step makes the bone set, one step replaces the game's model. Put the model's GUID in
place of `<game model GUID>`.

```json
{
  "format": 1,
  "tool": "modelcook",
  "out": "cooked",
  "inputs": {
    "game_beard": { "guid": "<game model GUID>", "type": "keen::RenderModel" }
  },
  "steps": [
    { "op": "boneSet", "name": "long_beard", "model": "assets/src/beard.glb",
      "strands": [
        { "rootJoint": "outer_L_00", "tipJoint": "outer_L_09", "preset": "beard" },
        { "rootJoint": "inner_L_00", "tipJoint": "inner_L_09", "preset": "beard" },
        { "rootJoint": "centre_00", "tipJoint": "centre_09", "preset": "beard" },
        { "rootJoint": "inner_R_00", "tipJoint": "inner_R_09", "preset": "beard" },
        { "rootJoint": "outer_R_00", "tipJoint": "outer_R_09", "preset": "beard" }
      ] },
    { "op": "model", "gltf": "src/beard.glb", "base": "game_beard", "guid": "@game_beard", "mode": "override",
      "bones": "long_beard", "materials": "gltf", "stem": "my_beard" }
  ]
}
```

**Paths start in two different places:**

| Field | Starts at | Here |
|---|---|---|
| `model`, `rest`, `female.rest` of a `boneSet` step | the **mod's folder** | `assets/src/beard.glb` |
| `gltf`, `lods` of a `model` step | the folder **`assets/`** | `src/beard.glb` |

- The two steps are enough: Kiln finds the cooked set when the mod loads. Only code that wants the set by name (`CharacterBones.Sets`)
  should also declare it, as a [`boneSets` block](character-bones.md) or in C#.
- Once strands are on, `kiln.log` has a line such as `strands: 1 set(s) for 1 model(s) of my-override`. No such line: Kiln has no cooked
  set of your mod, run `kiln cook` and look for a warning about `.kbones`.
- The set only takes the bones from its `model`. With detail levels, name any one that has all the bones: the farthest one works
  and is the smallest. The `model` step takes the finest file as `gltf` and the others as `lods`.
- `"materials": "gltf"` uses your file's own textures. For the player's hair colour, name a material block with
  [`gradient`](materials.md#hair) in `material` instead.
- A hat or hood model of the style: one more `model` step with the same `bones`.
- A female model of the style: one more `model` step. A `model` step always shapes the standing-still hair with the set's own
  `rest`, so if she needs another pose, give her a set of her own (a second `boneSet` step with her `rest`).

## The same in C#

`StrandBlock` is a strand, and `BoneSetBlock.Strands` is the list:

```csharp
Blocks.Define("long_beard", new BoneSetBlock
{
    Model = "models/beard.glb",
    Strands =
    [
        new StrandBlock { RootJoint = "outer_L_00", TipJoint = "outer_L_09", Preset = "beard" },
        new StrandBlock { RootJoint = "inner_L_00", TipJoint = "inner_L_09", Preset = "beard" },
        new StrandBlock // this one shows how to change fields
        {
            RootJoint = "centre_00", TipJoint = "centre_09", Preset = "beard",
            BendStiffness = new StrandCurve(14, 10, 6), Wind = 0.4, Colliders = StrandColliders.Body,
        },
        new StrandBlock { RootJoint = "inner_R_00", TipJoint = "inner_R_09", Preset = "beard" },
        new StrandBlock { RootJoint = "outer_R_00", TipJoint = "outer_R_09", Preset = "beard" },
    ],
});
Blocks.Define("long_locks", new BeardBlock
{
    Name = "Long Locks",
    Look = new WornLook { Model = "models/beard.glb", Bones = "long_beard" },
});
```

- A number is a `StrandCurve` with the same value everywhere. `StrandColliders` is `Body`, `None` or `Of(...)` with your shapes;
  null keeps the preset's choice. `Rest` and `Female` (`BoneSetFemaleBlock`) are on the set.
- The cook doesn't read code. A set or look that is only in C# also needs its step in `assets/cook.json`
  ([bone sets](character-bones.md#cooking), [looks](cosmetics.md#the-cook)).
- `CharacterBones.Sets` lists the `Strands` of every loaded set (`RootBone`, `TipBone`, `Preset`).

## `swing` or `strands`

A [bone set](character-bones.md#bone-sets) takes one of them, never both.

| | `swing` | `strands` |
|---|---|---|
| Who moves the bones | The game's own springs | Kiln's solver |
| Bones in a line | 2 to 8 | 2 to 153 |
| You set | Stiffness, limits, balls | A preset and its fields, a resting pose, colliders, another list for the female body |
| In the game's character screens | Stands still | Should move |
| Seen in a real game | Yes, by the wearer | Not yet |
| Take it for | Short, firm things: a small tail, a skirt's chains | Long hair, beards, braids, long tails, ribbons |

For a single bone that gives a little (an ear, a pouch), take a [spring](springs.md#springs). A set with strands can have springs on its
other bones, let its bones [follow the body](springs.md#following-the-body) and take a [slider's](springs.md#sliders) numbers (since 0.2.0-dev.33.46).

Nothing changes for the sets you have with `swing`.

## When something is wrong

`kiln cook` puts the field's path in front of its sentence (for example `boneSets.long_beard.strands[0].tipJoint:`). In the
game, look in Kiln's log for lines that start with `strands:`.

**Hair inside the body:** first give the strand room in the resting pose, `rest` and `female.rest` (turn its bones, don't
stretch them). Raise `radius` only after that.

| What you see | Why | What to do |
|---|---|---|
| The first centimetres of a strand stay stiff | The head or jaw bone has too much weight near the root | Give the first row you can see fully to the strand |
| One wisp stretches into a long thread | Its vertices follow a strand that is far from them | Weight them to a nearer strand, or add a strand for that lock |
| Hair goes into the back or the shoulders | The resting pose is too close to the body, the strand doesn't use those shapes, or it is too thin | Move it out in `rest` and `female.rest`. See that it uses the shapes (`"colliders": "body"`: all body shapes). Then raise `radius` |
| A braid's tassel dips into the back at a sudden start or when gliding | A known weak point | Bend the braid farther from the back in `rest` and `female.rest`. Look at it standing still (the body breathes) and after a hard stop before you raise the tip's `radius`: tested without the game, a larger radius alone made one tassel sink in further |
| A ribbon on a belt goes into the legs | The body shapes stop at the chest | Give it the three [belt capsules](#colliders) |
| The hair stands still in its resting shape | Kiln can't move it here: a new game version, an older Kiln, or a problem that the log names | Update Kiln, cook again, read the `strands:` lines |
| Part of the hair never moves | Those vertices aren't weighted to strand bones, or head, chest or shoulder weights hold them | Weight them to the strand. The cook warns: `strand 'a' to 'b' has no weight on any model that uses this bone set: nothing visible hangs on it` |
| Cook: `swing and strands cannot both be set on one bone set: keep one` | The set has both | Keep one |
| Cook: `'j17_Head' is a bone of the player's, which the game's animations move, so it cannot be on a strand: ...` | A strand starts or ends on a player bone | Start at your own first bone. It hangs on the player's bone by itself |
| Cook: `'x' is no bone of your own in ... (nearest: ...), so use a name from that armature` | A name is wrong. Capitals count | Copy the name from Blender |
| Cook: `'x' does not hang below 'y' in ..., so choose a tip farther down the same branch` | `tipJoint` isn't below `rootJoint` | Pick the last bone of the same line |
| Cook: `... two strands cannot share a bone` | Two strands run over one bone | Make one of them shorter or start it lower |
| Cook: `... which comes later in the list: put the carrying strand first` | A strand hangs on a later one | Move the carrying strand up |
| Cook: `both ends of a strand capsule must have the same radius (...)` | A capsule's two ends differ in `radius` | Give `a` and `b` one `radius` |
| Cook: `... limit 1 mm): only rotate own bones in the resting pose, without stretching or scaling them` | The `rest` file moved or stretched a bone | Pose with rotation only and export again |
| Cook: `... is not at scale 1: ...` | A scale wasn't applied | In Blender: Ctrl+A, All Transforms, then export |
| Cook warns: `the rest file has the same pose as the model; was the pose exported?` | The pose was not applied before the export | **Apply Pose as Rest Pose**, then export |

## Limits

| Limit | |
|---|---|
| Bones of your own in a set | 153 |
| Strands in a set | 76 |
| Bones in a strand | 2 to 153 |
| Colliders of your own in a set | 32 different ones, or 16 when any strand uses the body |

**File size.** Each worn model is cooked twice on every player's PC: once at rest and once moving. As a guide, the cooked files
of a style are about as large as its model files, half for each copy. Keep that in mind when you make many styles.

**Speed.** Tested without the game: characters more than 20 m away should move at half the rate. When very many are near, some
may keep their last shape for a moment. They don't jump back.

**Not covered.** Strands don't touch walls, the ground, water or other characters. They only stay out of the body shapes and your
own colliders. The launcher's preview shows the hair at rest.

**Server and other players.** A server knows nothing about the hair. Each player's own game moves it, so two players see
slightly different strands on the same character. Nothing is saved: removing the mod leaves nothing in a save.
