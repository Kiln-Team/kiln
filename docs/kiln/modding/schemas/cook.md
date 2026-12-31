# Kiln cook recipe (assets/cook.json, impact/cook.json), format 1

<!-- Generated from schema/cook.schema.json by kiln_manage::lint::docs (cargo test -p kiln-manage --test lint with KILN_LINT_WRITE=1). Do not edit. -->

How a mod's game-derived files are made on the player's machine from the installed game (mods ship sources and a recipe, never game data). assets/cook.json holds model steps (tools/modelcook: op model, visual) sound steps (tools/soundcook: op sound, cue, voiceover) and animation steps (tools/animcook: op skeleton, clips, graph); each step's cooker is its own "tool", else the file's "tool", else modelcook. impact/cook.json ("tool": "impact") holds Impact programs (tools/impact). Every cooker reads the file with Python's json module: plain JSON, no comments, no trailing commas. Docs: docs/kiln/modding/models.md#cookjson-format-1, docs/kiln/modding/sounds.md, docs/kiln/modding/animations.md, docs/kiln/modding/impact.md.

- Files: `**/assets/cook.json`, `**/impact/cook.json`
- JSON: comments **not allowed**, trailing commas **not allowed**
- Schema: [`schema/cook.schema.json`](../../../../schema/cook.schema.json); rules: [lint.md](../lint.md)

## Top level

| Key | Type | Required | Notes |
|---|---|---|---|
| `format` | `1` | yes |  |
| `tool` | `"modelcook"` \| `"soundcook"` \| `"animcook"` \| `"impact"` |  | The default cooker of the steps (absent: modelcook). Default `"modelcook"`. |

## anchor

{"native": "getSelf", "nth": 0, "section": "code"}, {"pc": 13}, {"pc": 120, "to": 125} (or {"from": 120, "to": 125}, inclusive base pc range), or {"label": "start"\|"end"\|"<name>"}.

| Key | Type | Required | Notes |
|---|---|---|---|
| `from` | integer |  | min 0 |
| `label` | string |  | min length 1 |
| `native` | string |  |  |
| `nth` | integer or `"all"` |  |  |
| `pc` | integer |  | min 0 |
| `section` | `"code"` \| `"shutdown"` |  |  |
| `to` | integer |  | min 0 |

## animBlend

Clips mixed by an input. An item may be a blend again, with an input of its own.

| Key | Type | Required | Notes |
|---|---|---|---|
| `circular` | boolean |  | Default `true`. |
| `clips` | object | yes | Input value -> clip, or { "blend": ... }. |
| `input` | string | yes | moveDirection, hitDirection, leanYaw, leanPitch, lookYaw, lookPitch, targetLookYaw, targetLookPitch, headYaw, headPitch, groundSpeed; any other name is this mod's own float input, or <mod>:<name> for another mod's, or 0x<hash>. |
| `smoothing` | number |  | The engine's smoothing of the input; -1: none. Default `0.2`. min -1 |

## animClip

One clip: an animation of the step's glTF file, or (with "from") a clip reworked from another one at cook time. Its name is the key; other steps name it by that.

| Key | Type | Required | Notes |
|---|---|---|---|
| `animation` | string |  | The glTF animation's name. Default: the clip's key. Not with "from". |
| `blend` | object |  | Mixes in another clip, stretched to this one's length: by "weight" every joint, by "bones" only the named joints (not their children unless "children": true). |
| `events` | array of object |  | Timed events inside the clip: {at, sound \| vfx \| foot: left/right \| noise: range \| ground: kind, slot, offset, attach, volumeHint}. |
| `from` | string |  | Rework a clip instead of sampling glTF: @input (one of the game's clips, an input of type keen::JointAnimation) or the key of a clip an earlier entry or step made. The operations run in this order, whatever the order of the keys: trim, reverse, speed, mirror, blend, offset. min length 1 |
| `fromSkeleton` | string |  | The skeleton "from" was made for, when it is not the step's: @input (keen::ModelHierarchyResource) or an earlier skeleton step. The operations run on it, then the clip is moved onto the step's skeleton. min length 1 |
| `guid` | [guidOrInput](#guidorinput) |  | Default: follows from the mod and the clip's name. @input with a game clip overrides it. |
| `loop` | boolean |  | Default `false`. |
| `mirror` | boolean or object |  | Swaps left and right: true, or { pairs, axis, tolerance }. Pairs are found from the rest pose. |
| `mode` | `"new"` \| `"override"` |  |  |
| `offset` | object |  | Joint -> { rotate: [x, y, z] degrees, translate: [x, y, z] metres }, added on top of every frame in the joint's parent space (glTF's axes). |
| `retarget` | [animRetarget](#animretarget) |  | With "fromSkeleton": how the two skeletons pair (map, byName, translate, scale). Between two game skeletons, joints pair by their stored names. |
| `reverse` | boolean |  | Plays it backwards. |
| `rootMotion` | boolean or object |  | Moves the joint's motion to the entity: true, or {joint (default the root), axes (default xz), rotation}. |
| `speed` | number |  | The length divided by this (2 plays twice as fast), sampled again at 60 frames a second. |
| `tolerance` | [animTolerance](#animtolerance) |  |  |
| `trim` | array of number |  | [start, end]: keeps that span, in seconds of the source. min items 2 max items 2 |

## animRetarget

The file's animations are on a rig of their own: play them on `skeleton` by pairing joints. Each paired joint turns as its source turns away from the reference pose; translations carry over on the hips, scaled by the rigs' heights.

| Key | Type | Required | Notes |
|---|---|---|---|
| `byName` | boolean |  | Pair joints of the same name that the map leaves out. Default `true`. |
| `map` | object or `"names"` |  | Source joint (the file's) -> target joint (the skeleton's; j<index> on a game skeleton). Joints of the same name pair by themselves. |
| `reference` | object |  | A pose of the source that shows the target's rest posture (a T-pose clip for a T-pose skeleton). Default: the file's rest pose. |
| `root` | string |  | The source rig's root joint, for a file without a skin. |
| `scale` | number or `"auto"` |  | How far translations go on the target; auto: the rigs' heights. Default `"auto"`. |
| `skin` | integer |  | Which skin of the file is the source rig. min 0 |
| `translate` | array of string or `"all"` |  | Source joints whose movement carries over, or "all" (rigs that move props or IK helpers by translation). Default: the topmost paired joints, and the hips below a root bone on the ground. |

## animSource

What a state or a layer plays: clip, or blend.

| Key | Type | Required | Notes |
|---|---|---|---|
| `blend` | [animBlend](#animblend) |  |  |
| `clip` | string |  | A clip of this recipe. |
| `loop` | boolean |  | Default: the clip's. |
| `speed` | number |  | Default `1`. |

## animStep

| Key | Type | Required | Notes |
|---|---|---|---|
| `op` | `"skeleton"` \| `"clips"` \| `"graph"` | yes | animcook steps are "skeleton", "clips" or "graph" |
| `tool` | [stepTool](#steptool) |  |  |

## animTolerance

Largest error the key reduction may leave.

| Key | Type | Required | Notes |
|---|---|---|---|
| `position` | number |  | Metres. Default `0.0002`. |
| `rotation` | number |  | Quaternion components. Default `0.0005`. |
| `scale` | number |  | Default `0.0005`. |

## assetsRecipe

assets/cook.json: model, sound and animation steps.

| Key | Type | Required | Notes |
|---|---|---|---|
| `blockSounds` | array of string |  | soundcook: the steps `soundcook.py blocks` wrote from the sound blocks of blocks/*.json; it replaces them on its next run. Leave it to the tool. |
| `experimental` | array of `"modelcook.cloth"` \| `"modelcook.chains2"` |  | modelcook: cook features to turn on for this mod while a release holds them (the cook prints one warning line): modelcook.cloth (cloth), modelcook.chains2 (bone chains). Both are on since 0.2.0-dev.31, so the key changes nothing today. A model that asks for one that is off is refused. |
| `game` | [game](#game) |  |  |
| `guidNamespace` | [guid](#guid) |  | soundcook: GUIDs of new sounds are UUIDv5(namespace, "<op>:<name>"); pick it once, never change it. |
| `inputs` | object |  | Vanilla inputs read from the installed game: id -> {guid, type, part}. |
| `manifest` | [path](#path) |  | soundcook: the kiln.assets manifest it updates. Default `"assets.json"`. |
| `mod` | string |  | animcook and skinned models: the mod id in the ids of what it makes. Default: the id in the nearest kiln.mod.json. min length 1 |
| `out` | string |  | Output folder, relative to cook.json (gitignored). Default `"cooked"`. min length 1 |
| `steps` | array |  |  |
| `voiceoverFallback` | [voLang](#volang) or null |  | soundcook: the mod-wide default for empty voice slots (null / absent: silence, as the game). |

## attach

A rigid model on one joint: a slot of the skeleton (Head, Chest, HandPalmR, ...) or j<index>. The mesh has no skin; its origin is the joint.

Type: string

## boneRules

What one bone of a set does differently from the rest of it (Kiln.Blocks BoneRules). Since 0.2.0-dev.33.46, not yet seen in a real game.

| Key | Type | Required | Notes |
|---|---|---|---|
| `adjustable` | boolean |  | Left out: as the set says. |
| `followProportions` | boolean |  | Left out: as the set says. |

## boneSetMoved

A bone set whose bones Kiln moves: with strands, springs, or bones that follow the body or can be adjusted.

## code

Type: string or object

## cueFields

Cue fields (tools/soundcook/sndcook/recipe.py CUE_FIELDS).

| Key | Type | Required | Notes |
|---|---|---|---|
| `avoidRepeatingLastX` | integer |  | min 0 max 4294967295 |
| `gamepadSpeaker` | boolean |  |  |
| `gamepadSpeakerVolume` | number |  |  |
| `gamepadVibration` | boolean |  |  |
| `gamepadVibrationIntensity` | number |  |  |
| `hasRandomPosition` | boolean |  |  |
| `loop` | boolean |  |  |
| `loopSameChosenEntry` | boolean |  |  |
| `maxCount` | integer |  | min 0 max 4294967295 |
| `muteOnMain` | boolean |  |  |
| `pitch` | number |  |  |
| `pitchRandomness` | number |  |  |
| `playScene` | `"Ui"` \| `"Game"` \| `"Music"` \| `"Ambience"` \| `"LoreVoiceover"` |  |  |
| `positional` | [positional](#positional) |  |  |
| `priority` | integer |  | min 0 max 65535 |
| `randomFrontBack` | number |  |  |
| `randomLeftRight` | number |  |  |
| `scene` | `"Sfx"` \| `"Music"` \| `"Ui"` \| `"Voice"` |  |  |
| `sleep` | number |  | Seconds. min 0 |
| `sleepRandomness` | number |  | Seconds. min 0 |
| `stealingMode` | `"Oldest"` \| `"Furthest"` \| `"Ignore"` |  |  |
| `useMaxCountLimiting` | boolean |  |  |
| `volume` | number |  |  |
| `volumeRandomness` | number |  |  |

## cueObject

Type: object

## edit

tools/impact/impact/patch.py: set, config, var, swap, label, insert, replace, remove, streams, stack.

| Key | Type | Required | Notes |
|---|---|---|---|
| `after` | [anchor](#anchor) |  |  |
| `at` | [anchor](#anchor) |  |  |
| `before` | [anchor](#anchor) |  |  |
| `code` | [code](#code) |  |  |
| `config` | string |  |  |
| `insert` | [code](#code) |  |  |
| `label` | string |  | Pattern `^[A-Za-z_][A-Za-z0-9_.]*$`. |
| `pc` | integer |  | min 0 |
| `remove` | [anchor](#anchor) |  |  |
| `replace` | [anchor](#anchor) |  |  |
| `section` | `"code"` \| `"shutdown"` |  |  |
| `set` | string |  |  |
| `stack` | integer |  | min 1 |
| `streams` | string |  |  |
| `swap` | string |  |  |
| `var` | string |  |  |
| `with` | string |  |  |

## furniture

A chest's lid or a door, instead of states: the clips of the closed pose and of each way it opens. The game decides when it opens and closes (docs/kiln/modding/world-blocks.md).

| Key | Type | Required | Notes |
|---|---|---|---|
| `back` | [furnitureWay](#furnitureway) |  | door: how it opens for someone who stands behind it. |
| `blend` | number |  | Seconds one clip fades into the next. Tested up to 60 s; larger warns. Default `0.3`. min 0 |
| `closed` | string | yes | The clip of the closed pose, also what it looks like before anyone touched it. min length 1 |
| `front` | [furnitureWay](#furnitureway) |  | door: how it opens for someone who stands in front of it. |
| `kind` | `"lid"` \| `"door"` | yes | lid: a container's. door: a door's. |
| `leaf` | string or object |  | door: the joint its solid part follows. A double door names both of its slots: { "FootL": joint, "FootR": joint }. |
| `lid` | [furnitureWay](#furnitureway) |  | lid: how it opens and closes. |

## furnitureWay

| Key | Type | Required | Notes |
|---|---|---|---|
| `close` | string | yes | The clip that closes it; plays once. min length 1 |
| `open` | string | yes | The clip that opens it; plays once. min length 1 |
| `opened` | string | yes | The clip it holds while open. min length 1 |

## game

Informational: the side and build the recipe was written on.

| Key | Type | Required | Notes |
|---|---|---|---|
| `madeOn` | string |  |  |
| `side` | `"client"` \| `"server"` |  |  |

## guid

a GUID (xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx)

Type: string

## guidOrInput

a GUID or @<input id>

Type: [guid](#guid) or [inputRef](#inputref)

## impact

impact/cook.json: Impact programs (tools/impact).

| Key | Type | Required | Notes |
|---|---|---|---|
| `game` | [game](#game) |  |  |
| `inputs` | object |  |  |
| `manifest` | [path](#path) |  | The kiln.assets manifest that serves the outputs. Default `"../assets/assets.json"`. |
| `natives` | array of [path](#path) |  | Kiln natives the programs call (impact/natives.json). |
| `out` | string |  | Default `"../assets/cooked/impact"`. min length 1 |
| `steps` | array of object |  |  |
| `tool` | `"impact"` | yes |  |

## input

| Key | Type | Required | Notes |
|---|---|---|---|
| `guid` | [guid](#guid) | yes | Names a **resources** entry (checked against the catalog). |
| `part` | integer |  | Default `0`. min 0 |
| `type` | string | yes | min length 1 |

## inputRef

@<input id>: that input's GUID. Pattern `^@.+$`.

Type: string

## materialRef

a GUID, @<input id>, or the name of a material in this mod's blocks/*.json

Type: [guid](#guid) or [inputRef](#inputref) or string

## modPath

a path relative to the mod's folder min length 1 A file that must exist.

Type: string

## modelStep

| Key | Type | Required | Notes |
|---|---|---|---|
| `op` | `"model"` \| `"visual"` \| `"worn"` \| `"region"` \| `"boneSet"` \| `"boneClip"` | yes | modelcook steps are "model", "visual", "worn", "region", "boneSet" or "boneClip" (a sound step needs "tool": "soundcook") |
| `tool` | [stepTool](#steptool) |  |  |

## path

a path relative to this recipe min length 1 A file that must exist.

Type: string

## positional

positional: {"min": m, "max": m}, false or null

Type: object or `false` or null

## soundName

a name of letters, digits, _ . - (up to 96; unique per op)

Type: string

## soundStep

| Key | Type | Required | Notes |
|---|---|---|---|
| `guid` | [guidOrInput](#guidorinput) |  |  |
| `mode` | `"new"` \| `"override"` |  |  |
| `name` | [soundName](#soundname) | yes |  |
| `op` | `"sound"` \| `"cue"` \| `"voiceover"` | yes | soundcook steps are "sound", "cue" or "voiceover" (a model step needs "tool": "modelcook") |
| `tool` | [stepTool](#steptool) |  |  |

## sourceOpts

gain and normalize exclude each other

| Key | Type | Required | Notes |
|---|---|---|---|
| `channels` | `"mono"` \| `"stereo"` \| `"keep"` |  |  |
| `end` | number |  | min 0 |
| `gain` | number |  |  |
| `normalize` | number |  | Loudness target in LUFS (e.g. -24). |
| `start` | number |  | min 0 |

## spring

A spring on one bone of a set (Kiln.Blocks SpringBlock): the bone stays behind when the body moves, swings back and settles. Since 0.2.0-dev.33.46, not yet seen in a real game.

| Key | Type | Required | Notes |
|---|---|---|---|
| `bone` | string | yes | The bone it moves, as the glTF file names it. min length 1 |
| `damping` | number |  | How soon it settles: below 1 it swings past its place, at 1 and above it does not. Default `0.85`. min 0.05 max 4 |
| `drag` | number |  | How much the air holds it back, per second. With 0 the bone comes back to its place at a steady run. Default `0`. min 0 max 50 |
| `gravityScale` | number |  | How much of the game's gravity pulls at it when the body leans: 0 none, below 0 it lifts. Default `0`. min -10 max 10 |
| `inertia` | number or object |  | How much of the body's movement it takes up: one number, or linear, vertical and angular. Default `1`. |
| `maxOffset` | array of number |  | How far it may go to the character's left (x), up (y) and forward (z), in metres. Default `[0.02,0.02,0.02]`. min items 3 max items 3 |
| `maxSquash` | number |  | The most it stretches or squashes the bone, as a share of its size. Default `0.05`. min 0 max 0.5 |
| `maxTilt` | number |  | The most it turns the bone, in degrees. Default `10`. min 0 max 90 |
| `minOffset` | array of number |  | How far it may go to the character's right (x), down (y) and back (z), in metres. Default `[-0.02,-0.02,-0.02]`. min items 3 max items 3 |
| `scaleWithBoneSize` | boolean |  | Its way and its limits grow with the size the character's look gives the bone. Default `false`. |
| `squash` | number |  | Share of its size it stretches the bone per centimetre (0.01 m, although the limits are in metres) it is above its place, and squashes it per centimetre below: 0.1 makes it a tenth longer at 1 cm, as far as maxSquash lets it. Default `0`. min 0 max 1 |
| `stiffness` | number |  | How stiff it is, in radians a second: a bone that is let go swings about stiffness / 6.28 times a second. Default `16`. min 0.5 max 200 |
| `tilt` | number |  | Degrees it turns the bone per centimetre (0.01 m, although the limits are in metres) it is off its place: 2 turns it by 2 degrees at 1 cm. Default `0`. min 0 max 90 |
| `wind` | number |  | How much of the wind moves it. It takes hold through drag: above 0 it needs a drag above 0. Default `0`. min 0 max 10 |

## stepTool

This step's cooker (default: the file's tool).

Type: `"modelcook"` \| `"soundcook"` \| `"animcook"`

## strand

A strand of 2 to 153 own bones driven by Kiln's own hair and strand solver. Since 0.2.0-dev.33.43, not yet seen in a real game.

| Key | Type | Required | Notes |
|---|---|---|---|
| `bendStiffness` | number or array of number |  | Restoring angular frequency in rad/s, [0, 32] (warns below 2). One number or [root, middle, tip]. |
| `cohesion` | number or array of number |  | Fraction blended toward nearby strands, [0, 1]. One number or [root, middle, tip]. |
| `colliders` | `"body"` \| `"none"` or array of [strandCollider](#strandcollider) |  | Omitted: the preset's body-shape choice. "body": all body shapes. "none": no colliders. Array: custom spheres and capsules on any earlier bone (up to 32 distinct colliders across the set, or 16 when any strand uses the body). |
| `damping` | number or array of number |  | Angular velocity decay coefficient in 1/s, [0, 30] (warns below 1). One number or [root, middle, tip]. |
| `gravityScale` | number or array of number |  | Gravity multiplier, [-10, 10] (warns outside [-3, 3]): 0 floats, negative rises. One number or [root, middle, tip]. |
| `inertia` | number or array of number |  | Multiplier on acceleration response, [0, 10]. One number or [root, middle, tip]. |
| `lag` | number or array of number |  | Response gain along the strand, [0, 3]. One number or [root, middle, tip]. |
| `preset` | `"hair"` \| `"sideLock"` \| `"layeredHair"` \| `"crownFront"` \| `"crownBack"` \| `"bob"` \| `"frontCurl"` \| `"templeCurl"` \| `"curl"` \| `"looseCurl"` \| `"beard"` \| `"braid"` \| `"tail"` \| `"ribbon"` \| `"chain"` \| `"frontLock"` |  | Starting preset from strand_presets.json, resolved to finished numbers at cook time. Other fields override it. Default `"hair"`. |
| `radius` | number or array of number |  | Lock thickness in metres added to contact surfaces, [0, 0.5] (warns above 0.1 m). One number or [root, middle, tip]. |
| `rootJoint` | string | yes | The first bone of the strand, as the glTF file names it. min length 1 |
| `tipJoint` | string | yes | The last bone of the strand, below rootJoint along one branch (2 to 153 bones). min length 1 |
| `wind` | number or array of number |  | Ambient wind multiplier, [0, 10]. One number or [root, middle, tip]. |

## strandCapsuleEnd

One end of a strand capsule collider, in glTF bind model space (metres).

| Key | Type | Required | Notes |
|---|---|---|---|
| `joint` | string | yes | The joint this end follows: any bone of the player or an earlier bone of this bone set. min length 1 |
| `radius` | number | yes | Metres, [0.01, 0.5] (both ends of a strand capsule must use the same radius). min 0.01 max 0.5 |
| `x` | number | yes | End X in glTF bind model space (metres). min -100 max 100 |
| `y` | number | yes | End Y in glTF bind model space (metres). min -100 max 100 |
| `z` | number | yes | End Z in glTF bind model space (metres). min -100 max 100 |

## strandCollider

A sphere or capsule collider a strand does not pass through, in glTF bind model space (metres).

Type: [strandSphere](#strandsphere) or object

## strandSphere

A sphere collider for a strand, in glTF bind model space (metres).

| Key | Type | Required | Notes |
|---|---|---|---|
| `joint` | string | yes | The joint it follows: any bone of the player (j17_Head, ...) or an earlier bone of this bone set. min length 1 |
| `radius` | number | yes | Metres, [0.01, 0.5]. min 0.01 max 0.5 |
| `type` | `"sphere"` | yes |  |
| `x` | number | yes | Centre X in glTF bind model space (metres). min -100 max 100 |
| `y` | number | yes | Centre Y in glTF bind model space (metres). min -100 max 100 |
| `z` | number | yes | Centre Z in glTF bind model space (metres). min -100 max 100 |

## take

a take is a sound name, @input, a GUID or {"sound": ..., "chance": c}

Type: string or object

## voLang

a voice-over language: en, de, fr, es, zh (or En_Us, De_De, Fr_Fr, Es_Es, Zh_Cn)

Type: string

