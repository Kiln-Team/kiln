# Kiln model physics (assets/physics.json), format 1

<!-- Generated from schema/physics.schema.json by kiln_manage::lint::docs (cargo test -p kiln-manage --test lint with KILN_LINT_WRITE=1). Do not edit. -->

The cloth and bone chains a mod asks the cook to write into its models (tools/modelcook/cook/physics.py; docs/kiln/modding/models.md#physics). A body block's cloth and chains (Kiln.Blocks ModelClothBlock, ModelChainBlock) become the same tree; a model both name is refused. The game simulates them with its own cloth and chain code on a player's machine; a dedicated server only serves the cooked files. Writing them needs the cook features modelcook.cloth and modelcook.chains2, on since 0.2.0-dev.31 (not yet confirmed in a game client: guided check 16e-cc16e). Strict JSON: no comments, no trailing commas, a key twice, NaN and an unknown key are errors. Every refusal of the cook starts with the field path.

- Files: `**/assets/physics.json`
- JSON: comments **not allowed**, trailing commas **not allowed**
- Schema: [`schema/physics.schema.json`](../../../../schema/physics.schema.json); rules: [lint.md](../lint.md)

## Top level

| Key | Type | Required | Notes |
|---|---|---|---|
| `format` | `1` | yes |  |
| `models` | object | yes | Model file -> its cloth and chains. The key is the glTF file's path in the mod (forward slashes, no leading /, no . or .. parts), as a body block's or a recipe step's model names it. One model once (also not in another case: one file on Windows). |

## chain

| Key | Type | Required | Notes |
|---|---|---|---|
| `angleLimit` | number |  | Degrees two adjacent links may bend away from straight, the same at every bend. Use either angleLimit or angleLimits. Not given: no limit. Since 0.2.0-dev.33.34, not yet seen in a real game. min 0 max 180 |
| `angleLimits` | array of number |  | Degrees each bend may turn away from straight, 1 to 7 values from the first bend (between the first two links) onward; the last stands for those after it (a seventh value changes nothing). Cannot be set together with angleLimit. Not given: angleLimit if set, else no limit. Since 0.2.0-dev.33.43 (mod API 0.2.83). min items 1 max items 7 |
| `angularInertia` | number |  | How much of the body's turning the joints take over. The game's own chains use [0, 0.5]; higher values warn. Since 0.2.0-dev.33.43 (mod API 0.2.83). Default `0.2`. min 0 max 1 |
| `bendStiffness` | number |  | The game's own coefficient (no unit claimed). Known to work in [0, 1000000]; values outside warn. Default `5`. |
| `bendStiffnessTipScale` | number |  | Share of bendStiffness toward the tip (stored as a byte, 0 to 255): smaller values make the bends near the tip larger while keeping the root stiffer. Since 0.2.0-dev.33.43 (mod API 0.2.83). Default `1`. min 0 max 1 |
| `centrifugalInertia` | number |  | How much spinning the body flings the joints outward. The game's own chains use [0, 0.5]; higher values warn. Since 0.2.0-dev.33.43 (mod API 0.2.83). Default `0.2`. min 0 max 2 |
| `colliders` | array of [chainSphere](#chainsphere) |  | Spheres the chain does not pass through, in bind pose (metres, glTF axes), each on a joint. Up to 4 per chain work: the game uses none of them when a chain has more (the cook warns), and reads no capsule for a chain. Since 0.2.0-dev.33.28. |
| `compressionLimit` | number |  | How short a link may compress relative to its rest length (0 allows any compression). The game's own chains use [0.2, 1]; values below 0.2 warn. Since 0.2.0-dev.33.43 (mod API 0.2.83). Default `0.7`. min 0 max 1 |
| `damping` | number |  | Known to work in [0, 0.99]; values outside warn. Default `0.01`. |
| `friction` | number |  | How much rubbing against collider spheres slows the chain. The game's own chains use [0, 0.713]; higher values warn. Since 0.2.0-dev.33.43 (mod API 0.2.83). Default `0.1`. min 0 max 1 |
| `gravityScale` | number |  | How much of the game's gravity pulls the chain (the game keeps hundredths). Since 0.2.0-dev.33.34, not yet seen in a real game. Default `1`. min 0 max 2.55 |
| `inertia` | number |  | How much of the body's own motion the joints take over. Since 0.2.0-dev.33.34, not yet seen in a real game. Default `0.2`. min 0 max 2 |
| `inertiaVertical` | number |  | How much of the body's up-and-down motion the joints take over; overrides the vertical half of inertia (also without inertia, leaving sideways at 0.2). The game's own chains use [0, 0.5]; higher values warn. Not given: same as inertia, else 0.2. Since 0.2.0-dev.33.43 (mod API 0.2.83). min 0 max 2 |
| `particleMassKg` | number |  | The mass of one moving joint, not of the chain. Known to work in [0.001, 100] kg; values outside warn. Default `1`. |
| `particleRadius` | number |  | Metres, stored in u16 millimetres (known to work in [0, 1] m; larger values up to 65.535 m warn). Default `0`. min 0 max 65.535 |
| `reach` | number or array of number |  | Metres a joint may move from where the animated pose has it: one number, or one per joint after the root (the last stands for those after it). Not given: 1, 2, 3, 3, 3, 3, 3. Since 0.2.0-dev.33.34, not yet seen in a real game. |
| `restCurvatureScale` | number |  | How much of the bind pose's curve the chain tries to keep (0 straight, 1 full bind curve). Since 0.2.0-dev.33.43 (mod API 0.2.83). Default `0`. min 0 max 1 |
| `rootJoint` | string | yes | The first joint that swings; its parent stays animated. A name of the glTF's skeleton. min length 1 |
| `stiffness` | number |  | The game's own coefficient (no unit claimed). Known to work in [1, 1000000]; values outside warn. Default `10000`. |
| `stretchLimit` | number |  | How far a link may stretch relative to its rest length. The game's own chains use [1, 1.3]; higher values warn. Since 0.2.0-dev.33.43 (mod API 0.2.83). Default `1`. min 1 max 2 |
| `tipJoint` | string | yes | The last joint, below the root along one branch: 2 to 8 joints from root to tip. min length 1 |
| `wind` | number |  | How much of the game's breeze moves the chain while the body stands: 0 for none, 1 about as the game's cloth is meant to look beside it, more for lighter hair and ribbons. Tried in numbers up to 10; stronger ones warn. Since 0.2.0-dev.33.42 (mod API 0.2.82). Default `0`. min 0 |

## chainSphere

| Key | Type | Required | Notes |
|---|---|---|---|
| `joint` | string | yes | The skeleton joint it follows (all its weight). min length 1 |
| `radius` | number | yes | Metres (known to work up to 8 m; larger radii warn). |
| `type` | `"sphere"` | yes |  |
| `x` | number | yes |  |
| `y` | number | yes |  |
| `z` | number | yes |  |

## cloth

| Key | Type | Required | Notes |
|---|---|---|---|
| `colliders` | array of [collider](#collider) |  | Spheres and capsules the cloth does not pass through, in bind pose (metres, glTF axes). The colliders of all cloth entries of a model are its one list, each once. The game allows up to 32 spheres per cloth mesh including the character's own (a capsule counting as two); above 32 the game uses none of them (the cook warns). A worn piece on the player needs no colliders for the body: the body's own 28 shapes are already there, leaving room for up to 4 spheres or 2 capsules more; with more, the cook warns and only the mod's own shapes should count. |
| `damping` | number |  | Known to work in [0, 0.99]; values outside warn. Default `0.4`. |
| `gravity` | number |  | m/s², downwards. Known to work in [0, 50]; values outside warn. Default `9.81`. |
| `massKg` | number |  | The whole cloth's mass, spread over its particles by the area around each. Known to work in [0.001, 100] kg; values outside warn. Default `1`. |
| `mesh` | integer | yes | The glTF mesh, by its index in the file. min 0 |
| `particleIds` | array of integer |  | One id per POSITION element of the primitive. Equal ids weld the copies a UV or normal seam made: they sit within 1e-6 m and carry the same skin. Particles are numbered in the order their id first appears. Absent: every vertex is its own particle. min items 1 max items 65535 |
| `pin` | array of number | yes | One value per particle (in particle order): 1 holds it on the model, 0 lets it hang, between makes it heavier and limits its motion. Every connected piece of cloth needs a particle with 1. min items 1 max items 65535 |
| `primitive` | integer | yes | The primitive of that mesh, by its index. min 0 |
| `stiffness` | number |  | One stiffness for stretch and bend. Known to work in (0, 1]; values outside warn. Default `0.8`. |

## collider

| Key | Type | Required | Notes |
|---|---|---|---|
| `type` | `"sphere"` \| `"capsule"` | yes |  |

## end

An end of a capsule: a sphere without "type".

Type: [sphere](#sphere)

## model

| Key | Type | Required | Notes |
|---|---|---|---|
| `chains` | array of [chain](#chain) |  | Bone chains (needs a skinned model). |
| `cloth` | array of [cloth](#cloth) |  | Cloth meshes, each a glTF primitive. At most 255 per model; a primitive once. max items 255 |

## sphere

| Key | Type | Required | Notes |
|---|---|---|---|
| `joint` | string \| null |  | The skeleton joint it follows (all its weight), or null: rigid on the model. min length 1 |
| `radius` | number | yes | Metres (known to work up to 8 m; larger radii warn). |
| `x` | number | yes |  |
| `y` | number | yes |  |
| `z` | number | yes |  |

