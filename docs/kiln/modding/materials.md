# Materials

## Folder and package installs

Material JSON and its PNG texture paths are relative to the mod root in both folder and `.kiln` installs. Kiln gives native material readers a read-only content cache, so texture paths do not point inside a zip.

For your own file reads, use [`Context.Files`](mod-files.md) (`Open`, `ReadAllBytes`, `Exists`, `Enumerate`). Use `Context.DataDirectory` (`kiln/data/<id>/`) for writable state; settings stay under `kiln/config/`. Kiln’s `.kiln-content/<sha256>/` subtree is host-owned and replaced on package updates, not a place for mod writes.

A material is a surface for a model: its colour, how metal and rough it is, what glows. You write one from PNGs and numbers, in `blocks/*.json` or C#. There is no game material to start from, no GUID to type and no compiler to install. It draws with the game's own shaders.

**Status:** the bytes pass every check below, and the game's own G-buffer shader reads them correctly on real GPUs, offscreen. Seen in the game with 0.2.0-dev.33.39, single player: a prop with a cooked model and a material from `blocks/materials.json` shows its own PNG. The other kinds, the glow and joined players have not been seen in the game yet.

```jsonc
{ "format": 1,
  "materials": {
    "frost_steel": {
      "kind": "metal",
      "albedo": "textures/steel.png",
      "normal": "textures/steel_n.png",
      "metallicRoughness": "textures/steel_mr.png",
      "tint": "#dff2ff",
      "emissive": { "map": "textures/runes.png", "color": "#7fd4ff", "strength": 8 }
    } } }
```
```csharp
var steel = Blocks.Define("frost_steel", new MaterialBlock
{
    Kind = MaterialKind.Metal,
    Albedo = "textures/steel.png",
    Normal = "textures/steel_n.png",
    MetallicRoughness = "textures/steel_mr.png",
    Tint = "#dff2ff",
    Emissive = new EmissiveBlock { Map = "textures/runes.png", Color = "#7fd4ff", Strength = 8 },
});
```

**Use a data file or an SDK bake for anything a model names.** The game lists the textures of every material once at start, before mod code runs. A block in `blocks/*.json` is there at once. Kiln.Sdk can also bake C# materials into `blocks/generated/<mod>.json` for the first start ([baked.md](baked.md)). A material first defined at runtime is kept for the next start. Check `handle.Status` or the toast. Until the material is available, a model that names it doesn't draw.

A mod with a material needs `"clients": "mod"`: every player has to have the textures. `kiln lint` says so (KL211).

**Which PNGs the build packs.** Every PNG a material names, in `blocks/*.json` or in C# that the build bakes, whatever folder of the mod it lies in
(since 0.2.0-dev.33.40), and all PNGs under `textures/`. Before, only the folders of `KilnModFolders` were packed, and `textures/` is not one of
them: with an older SDK add `<None Update="textures/**" CopyToOutputDirectory="PreserveNewest" />` to the project. A name with no file behind it
is warning `KILN049` of the build (the game refuses that one material), and `kiln lint` says it too (`KL501`). The whole list: [packages.md](packages.md#which-files-are-packed).

## Kinds
A kind says what the surface is, and where the other fields start from. A field you write always wins.

| `kind` | What | Starts with | The game's pipelines |
|---|---|---|---|
| `opaque` (default) | Solid | roughness 0.7, metallic 0 | `Model_{Visibility,GBuffer,Shadow}` |
| `metal` | Solid metal | metallic 1, roughness 0.35 | the same |
| `cutout` | Holes where the albedo's alpha is under 0.5: chain mail, lace | `alphaTest` | `_Discard` for visibility and shadows |
| `foliage` | Leaves: a cutout seen from both sides, light comes through | `alphaTest`, `doubleSided`, `translucent` 1, roughness 0.8 | `_Discard_DoubleSided` |
| `cloth` | Thin and rough, seen from both sides | `doubleSided`, roughness 0.85 | `_DoubleSided` |
| `emissive` | Glows: with its own `emissive`, or else with its surface | emissive strength 4 | as opaque |
| `dithered` | Soft edges from a dither pattern: hair, fur, thin things | hashed alpha test | `_HashedAlpha` |
| `transparent` | See-through, drawn by your own surface shader: glass, veils, force fields. Unlit, rigid models only. See [Transparent](#transparent) | the faint grid below | `GridRfx_Transparent` |

## Fields
| Field | Value | Default |
|---|---|---|
| `albedo` | PNG, sRGB. Its alpha is what a cutout cuts by | white |
| `tint` | `#rrggbb`. Multiplies the albedo, built into the texture; without one it is the colour | white |
| `tintMask` | PNG, linear: R, G and B say where the wearer's colours 0, 1 and 2 multiply the albedo. See [Skin and dyes](#skin-and-dyes). Since 0.2.0-dev.33.42 | none |
| `gradient` | Takes the wearer's hair or beard colour. See [Hair](#hair). Since 0.2.0-dev.33.42 | false |
| `anisotropy` | The shine along the strands: 0 to 1, a direction PNG, or `{"map", "strength", "rotation"}`. See [Hair](#hair). Since 0.2.0-dev.33.42 | none |
| `height` | PNG, linear, in R: where rain collects. Black gets wet first, white never. Since 0.2.0-dev.33.42 | none |
| `normal` | PNG, tangent space, green up as in glTF and Blender; or `{"map", "strength", "yDown"}`, `yDown` for DirectX maps | flat |
| `metallicRoughness` | PNG in glTF's layout: G roughness, B metallic | |
| `occlusion` | PNG, in R | none |
| `params` | PNG in the game's layout: R metallic, G roughness, B occlusion. Instead of the two above | |
| `roughness`, `metallic` | 0 to 1. The value without a map, a factor with one | by kind |
| `reflectance` | Non-metal specular (warns above 1); or `"params"`, read from the alpha of `params` | 0.503 |
| `emissive` | PNG, `#rrggbb`, or `{"map", "color", "strength", "exposure"}`. `exposure` (warns outside 0 to 1) is how much it follows the camera | none; 0.75 |
| `alphaTest` | `true` or the alpha to cut under. The game's shaders cut at 0.5, so another value rescales the albedo's alpha. A `shader` that [cuts holes](#cutting-holes) needs it too | by kind |
| `doubleSided` | Draw both faces, turning the normal on the back | by kind |
| `flipBackNormals` | With `doubleSided`: `false` leaves the normal on the back as it is, so both faces are lit alike. Since 0.2.0-dev.33.42 | true |
| `shadows`, `contactShadows` | Default true | true |
| `frost`, `snow`, `wetness` | Whether the weather shows on it | true |
| `vertexColor` | Multiply the albedo by the model's vertex colour | false |
| `vertexAlpha` | Multiply the albedo's alpha by the model's vertex alpha. For a material that cuts by alpha. Since 0.2.0-dev.33.42 | false |
| `translucent` | Light through from behind (warns above 1) | by kind |
| `dissolve` | `true` or `{"color", "width", "noiseTiling", "noiseBlend"}`: the game can fade it in and out with an edge glow | off |
| `uvScale` | Repeats of every map: a number or `[u, v]`. Textures always wrap. `secondLayer` and `detail` have their own | 1 |
| [`secondLayer`](#fine-detail-and-two-blended-layers) | A second surface blended over the first by a mask PNG or a vertex colour channel, with optional height blending. Since 1.1.0 | none |
| [`detail`](#fine-detail-and-two-blended-layers) | Fine repeating detail normal map and optional ambient occlusion (scratches, weave, pores). Since 1.1.0 | none |
| `shader` | Compiled surface hook, a `.spv` relative to your mod's folder. Required for `transparent` (since 1.0); optional on solid kinds (since 1.1.0, see [Solid surface shaders](#solid-surface-shaders)). Not allowed with `edits` | |
| `shaderConstants` | Up to 16 finite numbers `shader` reads, in order (requires `shader` on the same material). Since 1.0 for `transparent`; since 1.1.0 for solid kinds | none |
| [`pictures`](#pictures-of-its-own) | Up to 4 PNGs `shader` reads itself, each a path or `{"map", "color"}` (requires `shader` on the same material). Solid kinds, without `secondLayer`. Since 1.1.1 | none |
| `was` | The old name after a rename: the id stays | |
| [`subsurface`](#light-under-the-skin) | `true` for skin, `false` or an object | off |
| [`edits`](#change-one-of-the-games-own-materials) | GUID of a game material to give `subsurface` | |

PNGs are relative to your mod's folder, a power of two on both sides, 4 to 16384 (sizes above 4096 warn because of memory and cook time). What's missing is a small constant texture Kiln makes, shared by every material that needs the same one. Textures are compressed the first time and cached in `kiln/data/vfx/cache`: BC7 for colour, BC5 for normals, BC4 for tint masks, height and the subsurface map, BC7 for the direction of the shine, BC1 for the rest. Since 0.2.0-dev.27 `kiln/data/vfx/cache/index.json` also remembers which cached textures each material was made of: a later start whose material definition and PNGs are byte for byte the same takes them from the cache without decoding a PNG (kiln.log: "vfx: N material(s) taken as the last start built them, M built from their textures"). A changed PNG or definition, or a cache entry that is gone, builds that material again; so does a material no start has used for eight starts. Since 0.2.0-dev.33.31 a Kiln or game update alone builds nothing again: only a Kiln that makes textures differently starts over, and the index of 0.2.0-dev.27 to 33.30 is taken over. What has to be built is built on all processor cores but two (at least four where there are four), and `kiln.log` says how far it is about every five seconds ("vfx: materials 80 of 200"). Deleting the folder is always safe: the next start builds everything. The index is only a hint, checked against this start's files; the cache folder itself, like the cooked files, is trusted as part of the player's own data and is no barrier against code running under the player's account.

A mistake names the block and the field: `frost-fx: blocks/m.json: materials.steel.roughness: 2 is more than 1`. A wrong block registers nothing, and the file's other blocks still load. Schema: `schema/kiln-vfx.schema.json`.

## Skin and dyes
Since 0.2.0-dev.33.42. With `tintMask` a material of your own takes the colours of who wears it: a mod's own body gets the player's skin, eyebrow and eye colour, and armour gets dyes. Tested on the built files and the shader's formula; not yet seen in the game.

```jsonc
{ "format": 1,
  "materials": {
    "skin": { "albedo": "textures/skin.png", "normal": "textures/skin_n.png", "roughness": 0.6, "tintMask": "textures/skin_mask.png" },
    "coat-cloth": { "kind": "cloth", "albedo": "textures/coat.png", "tintMask": "textures/coat_mask.png" } },
  "bodyParts": {
    "chest": { "name": "Chest", "part": "chest", "look": { "model": "models/chest.glb", "materials": { "*": "skin" } } } },
  "cosmetics": {
    "coat": { "name": "Coat", "slot": "upperBody", "dyes": true, "look": { "model": "models/coat.glb", "materials": { "*": "coat-cloth" } } } } }
```
```csharp
Blocks.Define("coat-cloth", new MaterialBlock { Kind = MaterialKind.Cloth, Albedo = "textures/coat.png", TintMask = "textures/coat_mask.png" });
Blocks.Define("coat", new CosmeticBlock
{
    Name = "Coat", Slot = CosmeticSlot.UpperBody, Dyes = true,
    Look = new WornLook { Model = "models/coat.glb", Materials = { ["*"] = "coat-cloth" } },
});
```

The PNG has the same UVs as the albedo. White takes the colour fully, black not at all, and grey in between:

| Channel | A body or a [part in a place of your own](cosmetics.md#parts-in-places-of-your-own-since-020-dev3334) | Armour and vanity |
|---|---|---|
| R: colour 0 | Skin | The dye's or the item's first colour, usually the main cloth |
| G: colour 1 | Eyebrows. On a face: G where the brows are, R everywhere else | The second colour |
| B: colour 2 | Iris of the eye | The third colour |

- **Paint the albedo pale and almost grey where the mask is white.** The colour multiplies it, so it can only get darker. Keep the shading and the pores, and leave the skin's own colour out. An albedo of `#ece4e0` under the skin colour (178, 140, 120) becomes `#c9aea0`. An albedo that is brown already comes out too dark on every player.
- **Leave black what keeps its own colour:** lips, nails, scars, buckles.
- **Don't let two channels overlap at full strength.** The game adds them up, so the place gets brighter than either colour. For a soft edge let one fade out as the other fades in.
- **A PNG that is grey in every pixel is one mask, for colour 0.** Three equal channels would give up to three times the colour.
- **What is see-through counts as black.** A PNG with nothing painted warns, and the material takes no colour.
- **Each painted channel is one streamed texture** ([limits](#limits)), an empty one costs nothing. The mask can be smaller than the albedo, as some of the game's own are. Keep it large where an edge has to be sharp, around brows and eyes.
- `tint` is something else: one fixed colour, built into the albedo.
- **What else sets the colours works too:** `PartColors` on a part, a mod's [colour blocks](../services/appearance.md#mod-looks), and on armour `Visuals.SetItemDye`, whose `ItemDyeChannels` counts the painted channels. A vanity piece needs `"dyes": true`.
- **The mod needs Kiln 0.2.0-dev.33.42**: put `"kiln": ">=0.2.0-dev.33.42"` in the manifest's `dependencies`. An older Kiln doesn't know the field and refuses the material.

**A head of your own on the game's neck.** Where your head meets the game's body, give its edge the values of the game's body skin,
or a light or dark ring shows. Within 1 cm of the neck seam the game's body has:

| | Female body | Male body |
|---|---|---|
| Albedo | `#ccc9c9` | `#cdcbcb` |
| `tintMask`, red | 255: the full skin colour | 255 |
| Roughness | 0.63 | 0.63 |
| Metallic | 0 | 0 |
| Occlusion | about 0.9 | about 0.9 |
| Points in the neck ring | 24 | 20 |

A head painted as pale as `#ece4e0` right down to the seam gets a light ring. Blend from your own paint to these values over the
last centimetres, and use the same points for your neck edge so that no gap shows. These numbers were measured in the game's
files; a head with them has not yet been seen in the game.

## Hair
Since 0.2.0-dev.33.42. A mod's own hair or beard can take the hair colour its player chose, on strands you painted, and shine along those strands as the game's hair does. Tested on the built files and with the game's own shader on a graphics card; not yet seen in the game. To make hair hang and
swing, see [Hair, beards, tails and ribbons that move](strands.md).

```jsonc
{ "format": 1,
  "materials": {
    "strands": { "kind": "dithered", "albedo": "textures/strands.png", "normal": "textures/strands_n.png", "roughness": 0.45,
                 "gradient": true, "anisotropy": { "map": "textures/strands_d.png", "strength": 0.5 },
                 "doubleSided": true, "flipBackNormals": false } },
  "hair": {
    "long-braid": { "name": "Long Braid", "look": { "model": "models/braid.glb", "materials": { "*": "strands" } } } } }
```
```csharp
Blocks.Define("strands", new MaterialBlock
{
    Kind = MaterialKind.Dithered, Albedo = "textures/strands.png", Normal = "textures/strands_n.png", Roughness = 0.45f,
    Gradient = true, Anisotropy = new() { Map = "textures/strands_d.png", Strength = 0.5f },
    DoubleSided = true, FlipBackNormals = false,
});
Blocks.Define("long-braid", new HairBlock { Name = "Long Braid", Look = new WornLook { Model = "models/braid.glb", Materials = { ["*"] = "strands" } } });
```

**The colour.** Every hair colour of the game is a gradient, from the shade at the roots to the shade at the tips. With `gradient` the albedo no longer says a colour, it says a place on that gradient:

- **Only red counts, in linear light.** Green and blue do nothing, so paint in grey:

| Grey in the PNG | 0 | 64 | 128 | 188 | 225 | 255 |
|---|---|---|---|---|---|---|
| Place on the gradient | 0 (its start) | 0.05 | 0.22 | 0.50 | 0.75 | 1 (its end) |

- **Paint most strands between 180 and 250,** as the game's own are, some lighter and some darker. A sheet around 128 takes nearly all its colour from the first quarter.
- **Alpha is the shape of the strands,** as on any `dithered` or `cutout` material.
- **Leave `tint`, `tintMask` and `vertexColor` out.** They multiply the albedo first and only then does its red pick the place, so they move it towards the start and their own hue is lost. A `tintMask` beside `gradient` warns.

**Who gets the colour:**

| Where the material is | What it takes |
|---|---|
| A `hair` or `beards` block, or a body part in the hair or beard slot | The hair or beard colour the player chose. A free colour or another mod's is drawn with the closest of the game's gradients, as on the game's hair |
| A [part in a place of your own](cosmetics.md#parts-in-places-of-your-own-since-020-dev3334) | The one its `"gradient": "hair"` or `"beard"` names. Without it none, with a warning |
| The barber and the character creator | The same for the game's own colours. A free colour doesn't show there, on the game's hair either |
| Armour, a vanity piece, any other body part, an item, a prop | None: the albedo is drawn as painted, so mostly grey. A look that is worn there warns |

**The shine.** On `anisotropy` the light of the sun and of lamps is drawn out across the strands into a band, instead of a round spot:

- **A number is enough** when the strands run along the texture's V, up and down the picture. The game's hair has 0.29 to 1, its furs 0.05 to 0.5.
- **A map** is for strands that bend or cross in the picture. It means what glTF's `KHR_materials_anisotropy` says: R and G are the direction the shine stretches in, which is **across** the strands, and B is how strong it is there. (255, 128, 255) is a strand along V, (128, 255, 255) one along U.
- **A map of the strands themselves** (a flow or direction map from a hair tool) holds the direction along them: give `"rotation": 90`. A map with the opposite sign means the same.
- **Such a surface can't glow.** The game keeps the direction where the glow would stand, so `emissive` on it does nothing and warns.

The other fields the game's hair uses: `flipBackNormals: false` lights both sides of a strip alike, `vertexAlpha` thins out roots and tips by the model's vertex alpha, `height` says where rain wets it first, and `occlusion` or `params` darken the depth between the strands.

- `gradient` costs nothing. `anisotropy` is one more streamed texture, the same one for every material without a map of its own, and `height` one more ([limits](#limits)).
- **The mod needs Kiln 0.2.0-dev.33.42**: put `"kiln": ">=0.2.0-dev.33.42"` in the manifest's `dependencies`. An older Kiln doesn't know the fields and refuses the material.
- A glTF's own material brings none of this along: write a block and name it in `materials`.

## Light under the skin

On skin, wax or other soft surfaces, sunlight should spread a little across the edge of a shadow while highlights stay sharp.
On thin parts such as ears, light from behind should show through.

Since 0.2.0-dev.33.42. **Not yet seen in a real game.** Older versions of Kiln refuse a block with a field they don't
know. For either `subsurface` or `edits`, put `"kiln": ">=0.2.0-dev.33.42"` in the manifest's `dependencies`.

Start with `"subsurface": true` for skin. To control where light comes through, give it a thickness map.

```json
{
  "format": 1,
  "materials": {
    "skin": {
      "albedo": "textures/skin.png",
      "subsurface": {
        "color": "#ff6e40",
        "radius": 6,
        "strength": 1,
        "thickness": "textures/skin_t.png",
        "mask": "textures/skin_m.png"
      }
    }
  }
}
```

| Field | What to write | Default |
|---|---|---|
| `color` | `#rrggbb`. How far each colour travels as a fraction of the radius. Kiln reads the numbers directly, without gamma correction. All three may be below `ff`. | `#ff6e40` |
| `radius` | Distance in millimetres, 0.5 to 64 | 6 |
| `strength` | How much of the light spreads, 0 to 1 | 1 |
| `thickness` | PNG, red channel. White is thick, black lets light through, as in glTF. | Thick everywhere unless `translucent` says otherwise |
| `mask` | PNG, red channel. White gives the full effect, grey reduces it, black keeps the game's light. Use full white where light should come through. | White everywhere |
| `comment` | A note to yourself | Empty |

How to paint `thickness`: black is half a radius thick or less, white is six radii or more, and the greys between
are even steps. For skin with a radius of 6 mm:

| The part is | Grey (0 to 255) | Light that comes through |
|---|---|---|
| 3 mm or thinner, the rim of an ear | 0 | most |
| 10 mm, the side of a nose or a finger | 54 | a little under half of that |
| 20 mm | 131 | about an eighth |
| 36 mm or thicker, a skull, an arm, a body | 255 | none |

For another radius: grey = 255 × (thickness / radius − 0.5) / 5.5. The light starts at nothing next to white, so a
white that becomes 254 in the compressed texture doesn't show. Paint soft steps on purpose, and keep everything white
that has bone behind it.

The default `color` was chosen on light skin. The light is multiplied by the albedo, so dark skin shows less of it.
Check both the darkest and lightest skin colours in the character creator.

Omit `subsurface` or set it to `false` to keep the game's light. Zero radius, zero strength or black also turn it off,
with a warning. Kiln warns and uses the nearest end of the range for other numbers outside it. The material stores
32 levels for each number, so a very small strength can round to zero.

On a new material, `translucent` sets how thin the whole surface is. A thickness map takes its place, with a warning
if you wrote both. The two PNGs share one BC4 texture at the larger width and height. Identical textures count once.
Without either PNG there is no extra texture. Kiln takes thickness only where the mask is white. Texture
filtering blends nearby values, so light can still come through at a mask edge. Check the edge from a distance too.

The effect covers characters, items and props drawn by the game's four supported model shaders. Terrain, walls,
particles, glowing pixels, brushed metal and surfaces using the game's old translucency keep their usual light.
So does hair with [`anisotropy`](#hair): a material that has both warns.
Torches and lamps soften the turn from light to dark as a surface curves away from them. Only sunlight spreads
across the edge of a cast shadow. Ambient light stays the same.

**Light under the skin** is on by default. Players can turn it off in settings or set `"ui": {"subsurface": false}`
in `kiln.json`. `KILN_SUBSURFACE=0` or `1` takes precedence. Changes take effect at the next start. The capability
`vfx.subsurface` says whether the lighting shader is active. Check `Capabilities.Why("vfx.subsurface")` and
`kiln.log` if it isn't. Without a mod asking for the effect Kiln leaves the shaders alone for this feature.

## Change one of the game's own materials

Use `edits` to keep a game material and add light under the skin wherever that material is used. For example,
`char_player_female_face_01_tint` covers the skin of one head. Eyes and lashes have separate materials.

```json
{
  "format": 1,
  "materials": {
    "face_light": {
      "edits": "d1555d61-2ed6-41cb-a540-6311cc651983",
      "subsurface": true
    }
  }
}
```

```csharp
Blocks.Define("face_light", new MaterialBlock
{
    Edits = "d1555d61-2ed6-41cb-a540-6311cc651983",
    Subsurface = new SubsurfaceBlock { Color = "#ff6e40", Radius = 6, Strength = 1 },
});
```

Only `subsurface` and an optional `comment` go with `edits`. The original textures and settings stay in place,
except that a mask or thickness map replaces the game's translucency map and strength for the whole material.
A black mask or the player's switch turns off the effect without restoring the old translucency. Omit both PNGs
to keep it. To change the surface itself, use [`replaces`](#in-place-of-one-of-the-games-materials).
Both use the game's GUID and take no new material slot.
The [same ownership rules](#it-belongs-to-your-mod) apply to either kind of change. The first mod in load order
wins and the next stands by. Restart to see the change on a model the game already loaded.

`kiln-vfxcook check` checks the fields and PNGs. At startup Kiln reads the material the asset service has for that
GUID, before applying any material blocks for it. This can include a whole replacement already supplied through
`assets.json`. If Kiln can't read it, the shader isn't PBR or the layout can't carry the edit safely, Kiln leaves the edit out and says why
in `kiln.log`. When a material has parts that keep the game's light, Kiln warns and the other parts can still use it.

## Fine detail and two blended layers

Since 1.1.0. **Status:** verified on the built bytes and through the game's own G-buffer shader on a real GPU, offscreen; not yet seen in a running game client. Put `"kiln": ">=1.1.0"` in your manifest's `dependencies` (an older Kiln refuses fields it does not know).

Use `detail` to tile a small normal and ambient-occlusion picture many times over a surface for close-up grain (cloth weave, scratches, pores). Use `secondLayer` to blend a second whole surface over the first (moss over stone, frost or rust over steel) using either a mask PNG or a channel of the model's vertex colour, optionally guided by `height` maps. Both work on every Pbr kind (`opaque`, `metal`, `cutout`, `foliage`, `cloth`, `emissive`, `dithered`), with `replaces`, and beside `subsurface` (neither goes with `transparent` or `edits`).

### Recipe: woven cloth detail and frosted steel

Start with `detail` for close-up grain, or add `secondLayer` with a mask PNG (`blend`). Plain values work without pictures on the second layer, just as on the first:

```jsonc
{
  "format": 1,
  "materials": {
    "woven_cloth": {
      "kind": "cloth",
      "tint": "#2a2f3a",
      "detail": {
        "normal": "textures/weave_n.png",
        "occlusion": "textures/weave_ao.png",
        "uvScale": 8
      }
    },
    "frosted_steel": {
      "kind": "metal",
      "albedo": "textures/steel.png",
      "normal": "textures/steel_n.png",
      "metallicRoughness": "textures/steel_mr.png",
      "height": "textures/steel_h.png",
      "secondLayer": {
        "blend": { "map": "textures/frost_mask.png", "heightRange": 0.35 },
        "tint": "#d8ecff",
        "roughness": 0.85,
        "metallic": 0
      }
    }
  }
}
```
```csharp
Blocks.Define("woven_cloth", new MaterialBlock
{
    Kind = MaterialKind.Cloth,
    Tint = "#2a2f3a",
    Detail = new MaterialDetailBlock { Normal = "textures/weave_n.png", Occlusion = "textures/weave_ao.png", UvScale = 8 },
});

Blocks.Define("frosted_steel", new MaterialBlock
{
    Kind = MaterialKind.Metal,
    Albedo = "textures/steel.png",
    Normal = "textures/steel_n.png",
    MetallicRoughness = "textures/steel_mr.png",
    Height = "textures/steel_h.png",
    SecondLayer = new MaterialLayerBlock
    {
        Blend = new MaterialBlendBlock { Map = "textures/frost_mask.png", HeightRange = 0.35f },
        Tint = "#d8ecff",
        Roughness = 0.85f,
        Metallic = 0f,
    },
});
```

The pictures are in `mods/samples/MaterialSample/textures`, to start from:

| Picture | What it shows |
|---|---|
| `weave_n.png`, `weave_ao.png` | One small patch of weave that repeats without a seam: its slopes, and how dark it is between the threads |
| `steel.png`, `steel_n.png`, `steel_mr.png` | The steel: colour, slopes, metal and roughness |
| `steel_h.png` | How high the steel stands, in grey: white is high. With `heightRange` below 1 the frost fills the low places first |
| `frost_mask.png` | Where the frost lies: black is bare steel, white is all frost, grey a mix |

Then name the blocks in your model step, `"materialMap": { "blade": "frosted_steel", "grip": "woven_cloth" }` ([On a model](#on-a-model)), and cook. The sample's Frosted Sword wears such a pair, `frost_weathered` and `frost_grip_woven`.

### `detail` fields
Short form: `"detail": "textures/pores_n.png"` sets `normal` at `uvScale` 1 and full strength everywhere.

| Field | Value | Default |
|---|---|---|
| `normal` | PNG, tangent space, green up; or `{"map", "strength", "yDown"}`. Optional when `occlusion` is set (Kiln emits a flat normal so the game's shader applies `occlusion`) | flat when `occlusion` is set |
| `occlusion` | PNG, linear, in R. Multiplies the surface's occlusion | none |
| `uvScale` | Repeats of the detail maps: a number or `[u, v]` | 1 |
| `vertexChannel` | `"r"`, `"g"`, `"b"` or `"a"`: weight the detail by that channel of the model's vertex colour (`0` none, `1` full) | full strength everywhere |

### `secondLayer` fields
`secondLayer` takes the same per-surface fields as the first layer (`albedo`, `tint`, `tintMask`, `normal`, `params`, `metallicRoughness`, `occlusion`, `roughness`, `metallic`, `reflectance`, `emissive`, `height`, `anisotropy`, `uvScale`) plus required `blend`:

- **Starts from plain solid defaults** (`roughness` 0.7, `metallic` 0, `reflectance` 0.503, `uvScale` 1), whatever `kind` the material has, so adding rust or moss onto a `metal` material stays non-metallic unless you set `metallic` on `secondLayer`.
- **Short forms for `blend`:** a PNG path (`"textures/mask.png"`, linear R: black shows layer 1, white shows layer 2), or a vertex colour channel (`"r"`, `"g"`, `"b"`, `"a"`).
- **Object form for `blend`:**

| Field | Value | Default |
|---|---|---|
| `map` | PNG, linear, in R (`0` first layer, `1` second). Set either `map` or `vertexChannel`, not both | |
| `uvScale` | Repeats of `map`: a number or `[u, v]`. Only with `map` | 1 |
| `vertexChannel` | `"r"`, `"g"`, `"b"` or `"a"`: read the blend weight from the model's vertex colour instead of a PNG | |
| `heightRange` | Transition width for height blending, above `0` up to `1` (warns above `1`). Smaller values (for example `0.25`) sharpen the seam where one layer's `height` map rises above the other's | 1 (linear blend, height maps ignored) |

**How the game draws both:**
- Every map shares the model's single UV set (`TEXCOORD_0`), multiplied by its own `uvScale` (first layer, second layer, blend map and detail each tile independently, always wrap).
- A model without vertex colours counts as white, 1 in every channel: `"blend": "r"` then shows the second layer alone, and `detail.vertexChannel` changes nothing. A glTF whose colours have no alpha has 1 in `a`. Paint the channel in your 3D program first, or use a mask PNG.
- On the back of a double-sided surface (`cloth` and `foliage` are, by default) the slopes of `detail.normal`, and those of the maps under it, count only about a third. `"flipBackNormals": false` keeps them in full.
- On `cutout`, `foliage` and `dithered` materials, alpha cut and dithering always come from the first layer's `albedo` alone.
- `anisotropy` and `emissive` still share one G-buffer slot across the whole material: setting `anisotropy` on either layer disables glow on both (with a warning).
- Each distinct texture counts toward the shared 16,383 streamed-texture budget (plain constant maps are shared across layers and materials). Each UV group keeps its own feedback list of up to 8 textures.

## On a model
In a model step of `assets/cook.json`, `material` and `materialMap` take a block's name as well as a game material ([models.md](models.md)):
```json
{ "op": "model", "gltf": "src/frost_sword.gltf", "guid": "<a fixed GUID>", "mode": "new", "name": "frost_sword", "stem": "frost_sword",
  "materialMap": { "blade": "frost_steel", "grip": "frost_grip" } }
```
The model needs no `base`. The step looks for a name in `blocks/*.json` first, then in the SDK's `blocks/generated/*.json`, just as the game does at startup. For a C# material, run the recipe against the mod folder that contains the bake. A definition saved at runtime for the next start cannot supply a model step. Changing a block's `kind` can change both the flags and the vertex format, so cook again when `modelcook.py recipe --check` reports a change. Transparent materials require a rigid model.

If you set `mod` in the recipe, it must match the `id` in `kiln.mod.json` when the model uses a transparent block. The id determines which material the mesh draws with. If files give the same name to a transparent block and another material, the first valid definition wins. Kiln still reports a malformed definition. A valid transparent block keeps its name and tint even if Kiln cannot load its shader.

### From a glTF's own materials
`"materials": "gltf"` makes a block of every glTF material the step doesn't otherwise map:
```json
{ "op": "model", "gltf": "src/ember_sword.gltf", "guid": "<a fixed GUID>", "mode": "new", "stem": "ember_sword", "materials": "gltf" }
```
It writes `blocks/<stem>.materials.json`, with blocks named `<stem>.<glTF material>`, and any PNGs embedded in the glTF to `<out>/materials/<stem>/`. A PNG beside the glTF stays where it is, and has to be inside the mod. Files in `blocks/` are read in filename order and the first definition of a name wins. To change a block, copy it into your own file under a distinct name and use that name in `materialMap`.

For a rigid model, `"materialMap": { "blade": "veil" }` can assign a transparent block to the blade while the grip keeps its glTF material. The cook omits the blade's default block so it cannot hide a baked transparent material or reuse its old name. An unmapped `BLEND` material still uses dithering.

The blocks file comes from your glTF and material choices. A server and every player's game write the same bytes, and only when they differ. Cook before you pack and ship that file with the mod so the cook leaves it unchanged on every machine ([models.md](models.md), "What a cook writes").

| glTF | Block |
|---|---|
| `baseColorTexture`, `baseColorFactor` | `albedo`, `tint` |
| `metallicRoughnessTexture`, `metallicFactor`, `roughnessFactor` | `metallicRoughness`, `metallic`, `roughness` |
| `normalTexture`, its `scale` | `normal`, `strength` |
| `occlusionTexture` | `occlusion`. Its `strength` isn't kept: a warning |
| `emissiveTexture`, `emissiveFactor`, `KHR_materials_emissive_strength` | `emissive` |
| `alphaMode` `MASK`, `alphaCutoff` | `kind: cutout`, `alphaTest` |
| `alphaMode` `BLEND` | `kind: dithered`, with a warning |
| `doubleSided` | `doubleSided` |
| `KHR_texture_transform` scale | `uvScale`. An offset or rotation is dropped, with a warning |
| `COLOR_0` that isn't all white | `vertexColor` |

The cook refuses by name what can't work: an image that isn't a PNG, a size that isn't a power of two, a second UV set. A sampler that doesn't repeat, and `KHR_materials_unlit`, warn.

## Transparent
```json
{ "materials": { "veil": { "kind": "transparent", "tint": "#80c0ff", "shader": "surfaces/build/veil.spv", "shaderConstants": [0.4, 2] } } }
```
A transparent material is a record of the game's grid effect, the one effect its model draws send to the transparent pass (`GridRfx_Transparent_GpuCulling2_Instanced`: blended, no depth write, both faces). Kiln writes it with no flags and no textures, so it costs no streamed texture and no slot of the 625 above. It takes `tint`, `shader`, `shaderConstants`, `was` and `comment`. Every other field is an error, as is `replaces`: the game's models carry meshes for the effect they have.

On a model, modelcook gives every primitive with a transparent material a position-only mesh (format P, half floats, local metres), which is all that pass reads. The model must be rigid: a skinned step, cloth or morph targets refuse it. One model can mix transparent and ordinary materials, in every LOD. A particle can't take a transparent material.

### Its shader
`shader` names a *surface hook*: one HLSL function that colours a pixel of the surface, built with the surface kit. Put the source in `surfaces/` and build it with `kiln-vfxcook surface build --mod <your mod>`, which writes `surfaces/build/<name>.spv` (the path `shader` names):
```hlsl
#include "kiln_surface.hlsl"
float4 veil(KilnSurface s)
{
    float lines = kiln_grid(s, s.c0.y, 0.05f);                     // anti-aliased lines every c0.y metres
    float glow = 0.5f + 0.5f * kiln_noise2(s.worldXZ * 0.7f);
    return float4(s.tint, s.c0.x * lerp(glow, 1.0f, lines));      // straight linear RGB and alpha
}
#define KILN_SURFACE veil
#include "kiln_surface_main.hlsl"
```
`KilnSurface` holds the pixel's world X and Z in metres (`worldXZ`; the game's grid pass hands over nothing else of the position, so a vertical face shows the same X/Z along its height), how far that moves across one pixel (`footprint`, for anti-aliasing), the material's `tint` in linear RGB, and its `shaderConstants` as `c0`..`c3` (four numbers each, 0 past the end of the list). Return straight (not premultiplied) linear RGB and alpha. The kit's helpers: `kiln_grid`, `kiln_line`, `kiln_fade` (fades detail smaller than a pixel), `kiln_noise2`, `kiln_hash2`, `kiln_constant(s, i)`, `kiln_srgb`.

A hook is arithmetic only: no textures, buffers, derivatives (`ddx`, `fwidth`: use `footprint`) or `discard`. Kiln's cook checks the file at every start as it checks a particle hook ([shaders.md](shaders.md)): every loop gets a cap, every array index is clamped, and a colour that isn't finite draws nothing; alpha is kept to 0..1 and RGB to 0..65,504 before Kiln premultiplies it once. Then it links every transparent material's hook into one module of Kiln's: each distinct hook file once, one case per material with its own tint and constants. A shader Kiln can't use leaves the material with the game's grid pattern in its tint, and the warning names the file and why: mods' shaders turned off in `kiln/config/vfx.json` (`"shaders": false`, or the mod listed in `"skipShaderMods"`), a missing or unreadable file, a path outside the mod's folder (never read), a file that isn't SPIR-V, or a hook that fails its checks. The material is still served either way. `kiln-vfxcook surface check <file>` runs the same checks.

The build copies and packs the compiled hooks under `surfaces/` by itself (`surfaces/**/*.spv`, since API 1.0.0); the `.hlsl` sources stay out. A hook in another folder, a mod with its own `KilnModFolders` list without `surfaces`, or an older SDK needs `<None Update="surfaces/build/*.spv" CopyToOutputDirectory="PreserveNewest" />` in the project file. When a material names a `.spv` that isn't in the mod folder, the build warns (KILN045) and says what to do. It never fails the build.

**How it draws.** The stock pattern is a faint line every metre and a stronger one every five, aligned to the world, in the material's tint. When the game creates its grid pass, kiln.ui finds the pass's fragment shader by its inputs and shape (never by a name or a hash of the game's file) and has kiln.vfx graft this start's module into it: every instruction of the game's shader stays, and only the colour it writes becomes the hook's, for a record the cook wrote for a material with a hook. Every other record, the building grid's included, draws as before. If the driver refuses the grafted shader, kiln.ui hands it the game's own and remembers that in `kiln/state/surface-patch.off`. If the game ends while the driver builds it, `kiln/state/surface-patch.trying` turns the patch off at the next start. A different set of hooks is tried again; delete `surface-patch.off` to retry the same set after a driver update. Players can turn the patch off with `"ui": {"surfacePatch": false}` in `kiln.json`, or with `KILN_SURFACE_PATCH=0`, which wins over kiln.json (`KILN_SURFACE_PATCH=1` turns it on). The patch needs the overlay's Vulkan hooks at startup. Turning off the overlay at startup leaves the tinted stock pattern. A later failure to draw the overlay can leave those shader hooks running.

Capability `vfx.surface_transparent` describes the client's Grid pass. It stays pending when there are no transparent materials, or while a linked module waits for a pipeline. It becomes available when the driver creates a pipeline with the hooks. If the graft or driver refuses a Grid variant, the row stays unavailable for the rest of that session, even if a different variant runs. Check `kiln.log` for the affected shader and the reason.

| Unavailable reason | When it applies |
|---|---|
| `policy` | The patch is off, shaders are off, or `skipShaderMods` covers every served transparent material. |
| `service-missing` | Kiln lacks the UI or VFX service. A dedicated server checks the materials without a renderer and reports the row off. |
| `service-older` | An older VFX service lacks support for transparent materials. |
| `faulted` | No enabled hook passed, the build or graft failed, the driver refused the shader, or Kiln found a crash marker for the same hooks. |

The result of defining a transparent material from code carries `shader`. `linked` means this start's module includes the hook. `stock` means the material draws the grid in its tint. `pending` means the definition or hook changed after the build. Kiln logs a warning and keeps the original until the next start.

**Status:** these are tested offline:
- The material, its record and its model meshes are checked byte for byte through the game's reflection, the pass routing table and every LOD.
- The cook links surface hooks into one module that passes `spirv-val`. That module draws each material's hook only for the exact record the cook wrote, on a CPU simulator (`tools/vfxcook/tests/test_surface.py`).
- The game's own Grid fragment shader, read from the installed game, takes the graft and passes `spirv-val`. On a real GPU, headless, a hooked record draws its hook. A hostile hook (an endless loop, NaN, huge values) ends and is clamped. Every other record draws bit for bit what the game's unchanged shader draws. The same hooked records draw the stock pattern on the unchanged shader (`tools/vfxcook/tests/grid_gpu.py`).
- kiln.ui's patch layer is tested against a fake driver: refusals, the crash marker, the switches and a device lost while building (`native/services/ui/tests/surface_shader_test.cpp`).

None of it has been seen in a game client yet, so `vfx.surface_transparent` has not been available in a real game.

**Limit:** the game keeps 128 grid records alive at once, shared with the building grid it draws while you build. Once they are taken, models that need another one do not draw, the game's own included; the game does not stop, so Kiln warns and still loads the mod ([limits](limits.md#known-to-work-and-above-it)). How many the building grid takes while a world runs is not measured, so the room the builder reports is an upper bound. A game update that changes the grid record or the model records it is drawn from turns transparent materials off alone, with a line naming the type; Pbr materials and VFX stay on.

## Solid surface shaders
Since 1.1.0. Any solid `MaterialBlock` kind (`opaque`, `metal`, `cutout`, `foliage`, `cloth`, `emissive`, `dithered`, including `replaces`, excluding `edits`) may carry an optional `shader` and `shaderConstants`:

```json
{ "materials": { "frosted_iron": { "kind": "metal", "tint": "#6f757d", "shader": "surfaces/build/creeping_frost.spv", "shaderConstants": [0.5, 3.0, 1.0] } } }
```

In C#: `Shader = "surfaces/build/creeping_frost.spv", ShaderConstants = [0.5f, 3f, 1f]` on the `MaterialBlock`.

This one needs no pictures. To see it:
1. Save shader 2 [below](#ready-to-copy-solid-shaders) as `surfaces/creeping_frost.hlsl` in your mod's folder.
2. Run `kiln-vfxcook surface build --mod <your mod>`. It writes `surfaces/build/creeping_frost.spv`.
3. Put the JSON above in `blocks/materials.json`, with `"kiln": ">=1.1.0"` in your manifest's `dependencies` (an older Kiln refuses a shader on a solid material).
4. Give the material to a model ([On a model](#on-a-model)) and start the game. `kiln.log` says why if a shader isn't used.

`albedo`, `normal` and the other pictures work as on any material: your function gets what they show, and changes it.

Your function runs inside the game's solid model G-buffer pass (`Model_GBuffer_*GpuCulling2*`, rigid and skinned/bending models alike — items, worn armour, props and creatures) right after the game has sampled the material's own textures (albedo, normal, metallic, roughness, AO, emissive, tint masks and dissolve) and before the game's highlight, weather (wetness, frost and snow) and G-buffer packing run. The surface keeps all of the game's direct and indirect lighting, shadows, fog and wetness.

### Writing and building a solid hook
Put your HLSL file under `surfaces/` and build it with `kiln-vfxcook surface build --mod <your mod>`, which detects `#include "kiln_solid.hlsl"` / `kiln_solid_main.hlsl` automatically and writes `surfaces/build/<name>.spv`. It needs `glslangValidator` on your PATH, or `--glslang PATH` ([Build](shaders.md#build)); players need no compiler. As with transparent hooks, `Kiln.Sdk` copies and packs `surfaces/**/*.spv` automatically and warns (`KILN045`) when a named `.spv` is missing. `kiln-vfxcook surface check <file>` runs the same verifier standalone.

Your function has the signature `void fn(inout KilnSolid s, KilnSolidContext c)` and is registered with `#define KILN_SOLID fn` followed by `#include "kiln_solid_main.hlsl"`.

`KilnSolid` starts with the material's own sampled values and holds what your hook may modify:

| Field | Type | Meaning and sanitization |
|---|---|---|
| `color` | `float3` | Linear RGB albedo (clamped to `0..1`, non-finite becomes `0`) |
| `normal` | `float3` | World-space unit normal (re-normalised; falls back to the pre-hook normal if zero or non-finite) |
| `roughness` | `float` | Perceptual roughness (`0..1`) |
| `metallic` | `float` | Metalness (`0..1`) |
| `emissive` | `float3` | Linear HDR glow (`0..65408`, non-finite becomes `0`) |
| `ao` | `float` | Ambient occlusion (`0..1`) |
| `reflectance` | `float` | Non-metal specular reflectance (`0..1`, default `0.503`) |

`KilnSolidContext` is read-only and gives your hook the pixel's geometry, material parameters and time:

| Field | Type | Meaning |
|---|---|---|
| `uv`, `uvFootprint` | `float2`, `float2` | Texture coordinates and `fwidth(uv)` for anti-aliased UV patterns |
| `worldPosition`, `worldFootprint` | `float3`, `float` | World-space position in metres and pixel footprint (`length(fwidth(worldPosition))`) |
| `modelPosition`, `modelFootprint` | `float3`, `float` | Local/bind-pose model position in metres (stays anchored as characters, armour or weapons move and bend) and its pixel footprint |
| `viewDirection` | `float3` | Unit vector from the surface towards the camera (world space) |
| `vertexNormal`, `tangent`, `bitangent` | `float3` | Unit vectors in world space: the model's own normal without the normal map (flipped on back faces when `flipBackNormals` is true), and the directions of `+U` and `+V` |
| `vertexColor` | `float4` | Model vertex colour (`RGBA`) |
| `coverage` | `float` | Layer-0 albedo alpha (read-only: holes are cut earlier, in the depth pass, by this alpha and by [`KILN_CUT`](#cutting-holes)) |
| `time`, `exposure` | `float`, `float` | Game time in seconds and camera exposure factor (`lerp(1.0, c.exposure, 0.75)` matches the game's own emissive scaling) |
| `frontFacing` | `float` | `+1` on front faces, `-1` on back faces |
| `tint` | `float3` | The material's `tint` in linear RGB |
| `c0`, `c1`, `c2`, `c3` | `float4` | `shaderConstants[0..15]`, padded with `0` past the end of the list |

Helpers in `kiln_solid.hlsl`: `kiln_constant(c, i)`, `kiln_line(x, spacing, width, footprint)`, `kiln_fade(size, footprint)` (takes `modelFootprint`, `worldFootprint` or `uvFootprint`), `kiln_hash2`, `kiln_noise2`, `kiln_hash3`, `kiln_noise3`, `kiln_fresnel(normal, viewDir, power)`, `kiln_tangent_normal(c, tn)` and `kiln_srgb(rgb)`. Since 1.1.1 also `kiln_picture(slot, uv)`, `kiln_picture(slot, uv, footprint)` and `kiln_flipbook(uv, columns, rows, frame)`: [Pictures of its own](#pictures-of-its-own), and `kiln_cut_context(c)`: [Cutting holes](#cutting-holes).

### Ready-to-copy solid shaders

**1. Glowing lava cracks** in the material's `tint`, for a dark stone picture (`shaderConstants`: `[scale, flowSpeed, glowStrength]`, for example `[3.5, 0.25, 6]`):
```hlsl
#include "kiln_solid.hlsl"
void lava_cracks(inout KilnSolid s, KilnSolidContext c)
{
    float scale = max(c.c0.x, 0.1f);
    float speed = c.c0.y;
    float glow = c.c0.z;
    float3 p = c.modelPosition * scale + float3(0.0f, c.time * speed, 0.0f);
    float n = abs(kiln_noise3(p));
    float crack = smoothstep(0.18f, 0.02f, n) * kiln_fade(0.25f / scale, c.modelFootprint);
    float pulse = 0.75f + 0.25f * sin(c.time * 3.0f + kiln_noise3(p * 0.5f) * 6.0f);
    float expScale = lerp(1.0f, c.exposure, 0.75f);
    s.color = lerp(s.color, float3(0.05f, 0.02f, 0.01f), crack * 0.7f);
    s.roughness = lerp(s.roughness, 0.2f, crack);
    s.emissive += c.tint * (crack * pulse * glow * expScale);
}
#define KILN_SOLID lava_cracks
#include "kiln_solid_main.hlsl"
```

**2. Creeping frost** (`shaderConstants`: `[amount, scale, rimStrength]`, for example `[0.5, 3, 1]`):
```hlsl
#include "kiln_solid.hlsl"
void creeping_frost(inout KilnSolid s, KilnSolidContext c)
{
    float amount = saturate(c.c0.x);
    float scale = max(c.c0.y, 0.1f);
    float rim = c.c0.z;
    float n = 0.5f + 0.5f * kiln_noise3(c.modelPosition * scale);
    float edge = saturate((n - (1.0f - amount)) * 6.0f);
    float fresnel = kiln_fresnel(s.normal, c.viewDirection, 3.0f);
    float3 iceColor = kiln_srgb(float3(0.75f, 0.90f, 1.0f));
    s.color = lerp(s.color, iceColor, edge * 0.85f);
    s.roughness = lerp(s.roughness, 0.12f, edge);
    s.metallic = lerp(s.metallic, 0.0f, edge);
    s.reflectance = lerp(s.reflectance, 0.8f, edge);
    s.emissive += iceColor * (edge * fresnel * rim * lerp(1.0f, c.exposure, 0.75f));
}
#define KILN_SOLID creeping_frost
#include "kiln_solid_main.hlsl"
```

**3. Glowing bands that move along a blade** (`shaderConstants`: `[speed, glowStrength, bandSpacing]`, for example `[1, 4, 0.2]`):
```hlsl
#include "kiln_solid.hlsl"
void moving_bands(inout KilnSolid s, KilnSolidContext c)
{
    float speed = c.c0.x;
    float strength = c.c0.y;
    float spacing = max(c.c0.z, 0.05f);
    float wave = 0.5f + 0.5f * sin(c.modelPosition.y * 12.0f - c.time * speed * 6.2831853f);
    float glyph = kiln_line(c.uv.y - c.time * speed * 0.15f, spacing, spacing * 0.22f, c.uvFootprint.y);
    float mask = glyph * smoothstep(0.35f, 0.95f, wave) * kiln_fade(spacing * 0.3f, c.uvFootprint);
    float expScale = lerp(1.0f, c.exposure, 0.75f);
    s.emissive += c.tint * (mask * strength * expScale);
    s.roughness = lerp(s.roughness, 0.15f, mask);
}
#define KILN_SOLID moving_bands
#include "kiln_solid_main.hlsl"
```

### Pictures of its own
Since 1.1.1. A material can bring up to four more PNGs that only its shader reads, at any place, size and speed your code works out: rust or frost that you painted, noise that drifts, a strip of flame frames.

```jsonc
{ "format": 1,
  "materials": {
    "rusty_plate": {
      "kind": "metal",
      "albedo": "textures/plate.png",
      "shader": "surfaces/build/painted_rust.spv",
      "shaderConstants": [2, 0.5],
      "pictures": ["textures/rust.png", { "map": "textures/noise.png", "color": false }]
    } } }
```
```csharp
var plate = Blocks.Define("rusty_plate", new MaterialBlock
{
    Kind = MaterialKind.Metal,
    Albedo = "textures/plate.png",
    Shader = "surfaces/build/painted_rust.spv",
    ShaderConstants = [2f, 0.5f],
    Pictures = ["textures/rust.png", new MaterialPicture("textures/noise.png", Color: false)],
});
```

The first picture in the list is slot 0. This shader reads both (`shaderConstants`: `[repeats, amount]`):
```hlsl
#include "kiln_solid.hlsl"
void painted_rust(inout KilnSolid s, KilnSolidContext c)
{
    float4 rust = kiln_picture(0, c.uv * c.c0.x);                                   // slot 0: your painted rust, repeated
    float noise = kiln_picture(1, c.uv * 3.0f + float2(c.time * 0.02f, 0.0f)).r;    // slot 1: noise that drifts slowly
    float amount = smoothstep(0.45f, 0.55f, noise + c.c0.y - 0.5f) * rust.a;
    s.color = lerp(s.color, rust.rgb, amount);
    s.metallic *= 1.0f - amount;
    s.roughness = lerp(s.roughness, 0.9f, amount);
}
#define KILN_SOLID painted_rust
#include "kiln_solid_main.hlsl"
```

And this one plays a picture of 4 by 4 flames as a loop that glows (`shaderConstants`: `[frames a second, strength]`, for example `[12, 6]`):
```hlsl
#include "kiln_solid.hlsl"
void flame_loop(inout KilnSolid s, KilnSolidContext c)
{
    float2 uv = kiln_flipbook(c.uv, 4, 4, c.time * c.c0.x);
    float4 flame = kiln_picture(0, uv, c.uvFootprint / 4.0f);     // a frame is a quarter of the picture in each direction
    s.emissive += flame.rgb * (flame.a * c.c0.y * lerp(1.0f, c.exposure, 0.75f));
}
#define KILN_SOLID flame_loop
#include "kiln_solid_main.hlsl"
```

| Function | What it gives |
|---|---|
| `kiln_picture(slot, uv)` | All four channels of the picture at `uv`, filtered. Use it **outside** of an `if` and a loop |
| `kiln_picture(slot, uv, footprint)` | The same, with how much of the picture one pixel covers in u and in v: `c.uvFootprint`, times what you scaled `c.uv` by. Works anywhere |
| `kiln_flipbook(uv, columns, rows, frame)` | The place of one frame in a picture of many, counted from the top left along the rows. Past the last it starts again. Takes a `frame` with a fraction |

- **`"color": true` (the default) is for pictures of colours:** your shader gets linear RGB, as in `s.color`. Give `"color": false` to a picture whose numbers mean something, such as a mask, noise or a height: they arrive as they stand in the PNG, 0 to 1. Alpha is the same in both.
- **Pictures always repeat.** `uv` may be below 0 or above 1. `c.uv` is the model's own UV: the material's `uvScale` doesn't change it.
- **Which of the two to call.** A picture that is far away has to be read from a smaller copy, or it flickers. The short form works out how small from the neighbouring pixels. Inside an `if` or a loop it can only guess, and where `uv` jumps (`frac`, a flipbook) it draws a line. `kiln-vfxcook surface build` prints a note that names the function when it finds such a guess.
- **A slot the material leaves out reads 0** in all four channels. A slot above 3 reads the last. Slots can be worked out by your code, also a different one in every pixel.
- **Give the frames of a flipbook a small empty edge.** Filtering mixes in a little of the next frame there.
- **The same rules as for every PNG of a material:** a power of two on both sides, 4 to 16384, packed by the build from any folder. Each picture is one streamed texture ([limits](#limits)). Seen from close up it takes about 1.3 bytes of graphics memory a pixel. Two materials that name the same PNG in the same way share it.
- **Not with `secondLayer`:** the pictures lie where the second layer's maps would. The game start, C# and `kiln lint` refuse a material with both. `detail` and `subsurface` go with pictures. A `transparent` material takes none for now: a mod's own pictures work on solid surfaces only.
- **What a read costs**, measured on an RTX 3080 Ti for a whole 2560×1440 screen: one or two are next to nothing (under 30 µs), four about 50 µs, eight about 120 µs. A material without a shader pays up to 16 µs more while a mod with pictures is installed. For Kiln's limit on the length of a shader one read counts as 64 instructions.
- **Your manifest needs `"kiln": ">=1.1.1"`** under `dependencies`. An older Kiln refuses the material.
- In C# `handle.Block.Pictures` gives the list back.

**Status:** tested in the game's own shaders on an NVIDIA card and two AMD chips, offscreen (`tools/vfxcook/tests/picture_gpu.py`): every picture is where the shader puts it, in the right size and in every slot, and materials without a shader stay bit for bit as they were. Not yet seen in the game.

### Cutting holes
Since 1.1.1. A shader can also say where there is nothing: a blade that burns away, a cloak full of holes, a creature that crumbles. You see through the hole, and the thing's shadow has the same hole.

You write one more function. It gets a point of the surface and gives back a number: **below 0 there is nothing at this point**, 0 and above the surface stays. This one cuts round holes (`shaderConstants`: `[holes in a row, size]`, where a size of 0.5 is as wide as they get before they touch):
```hlsl
#include "kiln_solid.hlsl"
float round_holes(KilnCutContext c)
{
    float2 p = frac(c.uv * c.c0.x) - 0.5f;      // where in its square this point is, seen from the middle
    return length(p) - c.c0.y;                  // how far outside the circle it is: below 0 inside
}
#define KILN_CUT round_holes
#include "kiln_solid_main.hlsl"
```
```json
{ "materials": { "sieve": { "kind": "metal", "tint": "#8c9096", "alphaTest": true, "shader": "surfaces/build/round_holes.spv", "shaderConstants": [6, 0.3] } } }
```

**The material needs `"alphaTest": true`** (or the kind `cutout`, `foliage` or `dithered`). It tells the game that this thing can have holes at all. Without it the game draws the thing whole, and `kiln.log` and `kiln lint` ([KL337](lint.md#kl337-material-cut)) say so. The model carries that mark too: after you add it, run the model's cook once more ([On a model](#on-a-model)).

#### A burning blade
A hole looks burnt when its edge glows. So the function that colours asks the one that cuts how far away the edge is. This is the blade of the sample's Burning Sword, step by step:

1. Save this as `surfaces/burning_blade.hlsl` in your mod's folder (`shaderConstants`: `[length of the blade in metres, speed, strength of the runes, strength of the edge]`):
```hlsl
#include "kiln_solid.hlsl"

// How much of the blade is left at this point, in metres. Below 0 there is nothing here.
float blade_left(KilnCutContext c)
{
    float burnt = 0.55f - 0.65f * cos(c.time * c.c0.y);                 // from -0.1 (whole) to 1.2 (all of it and a bit more), and back
    float ragged = kiln_picture(1, c.uv * float2(1.0f, 3.0f)).r;        // picture 1 is noise: it makes the edge ragged
    return c.c0.x * (1.0f - burnt) - c.modelPosition.y + 0.15f * ragged;
}

// What the rest of it looks like.
void burning_blade(inout KilnSolid s, KilnSolidContext c)
{
    float left = blade_left(kiln_cut_context(c));                       // the same number again: 0 at the edge of the hole
    float rim = 1.0f - smoothstep(0.0f, 0.06f, left);                   // 1 at the edge, 0 from 6 cm away on
    float rune = kiln_picture(0, c.uv + float2(0.0f, c.time * 0.1f)).r; // picture 0: runes, moving along the blade
    float3 glow = c.tint * (rune * c.c0.z) + float3(1.0f, 0.35f, 0.05f) * (rim * c.c0.w);
    s.emissive += glow * lerp(1.0f, c.exposure, 0.75f);
    s.color *= smoothstep(0.0f, 0.1f, left);                            // black where it is about to burn
}

#define KILN_SOLID burning_blade
#define KILN_CUT blade_left
#include "kiln_solid_main.hlsl"
```
2. Take the pictures from the sample `mods/samples/MaterialSample/textures`: `steel.png`, `steel_n.png`, `steel_mr.png`, `runes.png` and `burn_noise.png`. Put them in your mod's `textures/`.
3. Run `kiln-vfxcook surface build --mod <your mod>`. It writes `surfaces/build/burning_blade.spv`.
4. Put this in `blocks/materials.json`, with `"kiln": ">=1.1.1"` under `dependencies` in your manifest:
```json
{ "format": 1,
  "materials": {
    "burning_blade": {
      "kind": "metal",
      "albedo": "textures/steel.png",
      "normal": "textures/steel_n.png",
      "metallicRoughness": "textures/steel_mr.png",
      "tint": "#9fdcff",
      "alphaTest": true,
      "shader": "surfaces/build/burning_blade.spv",
      "shaderConstants": [1.05, 0.8, 4, 12],
      "pictures": ["textures/runes.png", { "map": "textures/burn_noise.png", "color": false }]
    } } }
```
5. Give the material to a blade that points along +Y with its grip at 0, as [models.md](models.md) says ([On a model](#on-a-model)), run the model's cook and start the game. `kiln.log` says why if the shader isn't used.

In C#:
```csharp
Blocks.Define("burning_blade", new MaterialBlock
{
    Kind = MaterialKind.Metal,
    Albedo = "textures/steel.png",
    Normal = "textures/steel_n.png",
    MetallicRoughness = "textures/steel_mr.png",
    Tint = "#9fdcff",
    AlphaTest = true,
    Shader = "surfaces/build/burning_blade.spv",
    ShaderConstants = [1.05f, 0.8f, 4f, 12f],
    Pictures = ["textures/runes.png", new MaterialPicture("textures/burn_noise.png", Color: false)],
});
```

#### What the function gets
`#define KILN_CUT <your function>` names it, before `#include "kiln_solid_main.hlsl"`. A shader may have `KILN_CUT`, `KILN_SOLID` or both.

| `KilnCutContext` | Type | What it is |
|---|---|---|
| `uv` | `float2` | The model's own UV |
| `modelPosition` | `float3` | The place on the model in metres, before anything bends it: a hole stays where it is on a creature that moves |
| `time` | `float` | Game time in seconds |
| `tint`, `c0` to `c3` | `float3`, `float4` | The material's `tint` and `shaderConstants`, as in `KilnSolidContext` |

`kiln_cut_context(c)` makes one from a `KilnSolidContext`, as the burning blade does. `kiln_picture`, `kiln_flipbook`, `kiln_constant` and the noise functions work here too.

- **Why it gets so little.** The function runs once for the screen and once for each shadow, and only what is the same in all of them makes the same hole. So there is no vertex colour, no camera and no place in the world.
- **The hole follows time, place, pictures and numbers.** All things that wear the material burn at the same moment. Something that happens to one sword only, such as burning when it hits, can't be said here.
- **The albedo's alpha still cuts.** A point is gone when the picture or your function says so.
- **Read pictures outside of an `if`**, with `kiln_picture(slot, uv)`: there is no footprint here to hand over. A shadow reads the picture at another size than the screen does, so the edge of a hole made from a picture can be slightly different there.
- **A number that isn't one** (0 divided by 0) leaves the surface where it is.
- **With `replaces`** only a material that the game itself cuts can get holes: the game's models carry the mark, not your material.
- **Shadows.** A shadow far away can be up to three frames behind, like that of anything that moves. Lamps that trace their light through the world don't see holes, neither yours nor those in the game's own leaves.
- **A `transparent` material** can't cut. Give it an opacity of 0 there instead ([Its shader](#its-shader)).
- **An older Kiln** draws the thing whole: 1.1.0 knows the shader, but not `KILN_CUT`.
- **What it costs**, measured on an RTX 3080 Ti for a whole 2560×1440 screen full of such a thing: about 10 µs for the depth and one shadow together, about 25 µs when the function reads a picture. Nothing else gets slower, and without a cutting material the game's depth and shadow shaders stay untouched.

**If it can't be used,** the thing is drawn whole, with its own pictures and the rest of its shader, and `kiln.log` says why once. A hole needs up to eight of the game's shaders changed, for the screen and for shadows. If one of them can't take the change, or the graphics driver refuses it, Kiln leaves all eight alone: at once for those the game has yet to make, and all of them from the next start on, so that no shadow has a hole its thing doesn't have. Only until that restart can a hole and its shadow differ. `Capabilities.Get("vfx.surface_cut")` tells your code ([below](#rules-limits-and-fallbacks)).

**Status:** tested offscreen with the game's own depth and shadow shaders on an NVIDIA card and two AMD chips, one of them a Radeon RX 6900 XT with AMD's driver for Windows (`tools/vfxcook/tests/cut_gpu.py`): the hole is where the function says, the same pixels in the depth and in the shadow, and every material that isn't a mod's stays bit for bit as it was. How Kiln hands these shaders to the graphics driver is tested without a graphics card so far. Not yet seen in the game.

**An open question on one AMD chip:** the small graphics chip inside a Ryzen 7 7800X3D, with the Linux driver, now and then drew a few pixels at the edge of a hole in the shadow wrong, for one picture. It did so with the game's unchanged shaders too, in 0.8 % of the pictures, and in 1.3 % with a mod's hole. Why isn't known, nor whether it happens in the game. The Radeon RX 6900 XT never did in 6,400 pictures, nor did the NVIDIA card.

### Rules, limits and fallbacks
- **Arithmetic and your own pictures.** Like transparent hooks, a solid hook may not bind textures or buffers itself, use derivatives (`ddx`/`fwidth` — use the footprints in `KilnSolidContext`) or call `discard`. It works with what the material's own PNG maps supply in `KilnSolid` and, since 1.1.1, with its [`pictures`](#pictures-of-its-own). Every loop is capped and every array index is clamped at boot. The game's own [room for materials](#limits) is the limit on how many can carry a shader.
- **Holes have a function of their own.** The game cuts in its depth and shadow passes, before the pass your `KILN_SOLID` function runs in (`EarlyFragmentTests`). So that function can't cut, and `c.coverage` is read-only. Since 1.1.1 [`KILN_CUT`](#cutting-holes) does.
- **Always falls back to stock PBR.** A missing, unreadable, invalid or disabled solid shader leaves the material served with its own textures on the game's own shaders, logging one warning that names the mod, file and reason. Mods' shaders can be turned off in `kiln/config/vfx.json` (`"shaders": false`, or `"skipShaderMods"`).
- **4-layer Vulkan safety and composition.** At boot kiln.vfx links every valid solid hook into one module and tags each hooked material's `PbrRfxRenderMaterial.flags` bits 18..30 (which stock shaders never read). When the game creates a `Model_GBuffer_*GpuCulling2*` fragment shader, kiln.ui composes the graft on top of held-weapon glow, light under the skin and character overlays with its own independent crash guard (`kiln/state/solid-surface-patch.trying`) and refusal list (`kiln/state/solid-surface-patch.off`, keyed by original shader + grafted module hash so a changed hook set retries automatically). Since 1.1.1 the functions that cut are a second module, which goes into the game's depth and shadow shaders under the same switch, guard and list. The two never turn each other off: if the game ends while the driver has shaders of both, Kiln leaves out the holes first, and the rest only if it happens again without them. A solid-shader refusal falls back to the inner layers (or stock) in the same Vulkan call without turning off glow, overlays or subsurface lighting. Players can disable the solid patch alone with `"ui": {"solidSurfacePatch": false}` in `kiln.json` or `KILN_SOLID_SURFACE_PATCH=0` (`1` overrides `kiln.json`).
- **Cost.** When no material has a solid shader, the game's shaders are untouched and nothing is slower. With at least one, every material without a shader draws bit for bit as before. Measured on an RTX 3080 Ti, with one shader installed, for a whole 2560×1440 screen:
  - ordinary materials: at most 7 µs more;
  - materials with a second layer (22 of the game's 3,471): from 165 µs less to 30 µs more, and up to 200 µs more with many shaders. The driver gives the game's shader another number of registers then, as it can for held-weapon glow and light under the skin;
  - a material with a shader: about 40 to 60 µs, plus what your function does. The sample's blade costs 70 to 80 µs in all.

Capability `vfx.surface_solid` describes the client's Model_GBuffer solid-hook pass, and since 1.1.1 `vfx.surface_cut` the depth and shadow passes that cut. The reasons are the same:

| Unavailable reason | When it applies |
|---|---|
| `policy` | The solid patch is off (`ui.solidSurfacePatch` / `KILN_SOLID_SURFACE_PATCH=0`), shaders are off (`vfx.json "shaders": false`), or `skipShaderMods` covers every solid material with a shader. |
| `service-missing` | Kiln lacks `kiln.ui` or `kiln.vfx`. Dedicated servers check the definitions without a renderer and report the row off. |
| `service-older` | An older `kiln-vfx.dll` lacks solid surface shader support. |
| `faulted` | No enabled solid hook passed and linked, the build or graft failed, the driver refused one of the pass's shaders, or a crash marker matched the same hooks. |

Defining a solid material with a `shader` from code reports `"shader": "linked"`, `"stock"`, or `"pending"` (with a warning if the hook changed after boot and will update at the next start).

**Status:** tested offline:
- All four reachable game `Model_GBuffer_*GpuCulling2*` fragment shader variants (Instanced and Meshlet, both build variants) take the graft cleanly (alone and composed over held-weapon glow, subsurface mark and character overlays) and pass `spirv-val` (`tools/vfxcook/tests/test_solid_surface.py`).
- On a real GPU, headless (`tools/vfxcook/tests/solid_gpu.py`), hooked solid materials produce their shader output across G-buffer targets, hostile hooks (endless loop, NaN, Inf, huge/zero normals) terminate and clamp cleanly, and every non-mod material comes out bit-for-bit identical across all six G-buffer targets to the unchanged game shader.
- `kiln.ui`'s patch layer is tested over a fake driver for refusals, crash marker, switches, lost device, and independent fallback with held-weapon glow and light under the skin (`native/services/ui/tests/solid_shader_test.cpp`).

None of it has been seen in a live game client yet, so `vfx.surface_solid` has not been verified in-game.

## On a particle
A sprite draws with the game's transparent shaders, not a surface's, so a particle takes what fits: `"material": "frost_steel"` gives it the albedo as its texture, the tint in its colour, and `lit`. What the particle says itself wins. It names a material of its own mod.

## In place of one of the game's materials
`"replaces": "<GUID>"` draws the block wherever the game draws that material: every item, prop or creature model that uses it, with no model
cooked. The block gets the game material's id, so it takes no new material slot (its textures still count).
```jsonc
"materials": { "workbench_frost": { "replaces": "39745562-5d58-4749-bc64-582e5630324a", "kind": "opaque",
                                    "albedo": "textures/steel.png", "tint": "#bfe0ff", "normal": "textures/steel_n.png" } }
```
- Find a GUID with `kfc.py decode <model GUID> keen::RenderModel` (its `materials[].material`) or `kfc.py list --type keen::RenderMaterialResource`;
  the material's `debugName` says what it is (`npc_props_workbench00` above).
- **Keep the original's kind.** Models carry their materials' cutout, double-sided and shadow flags, so a replacement that changes them is drawn
  by the wrong shader variant: never fatal, but holes may fill or the back faces vanish.
- **Without a `tintMask` the colours end there.** If the original takes dyes or a skin colour, your material needs a [`tintMask`](#skin-and-dyes) to take them too (since 0.2.0-dev.33.42). With one, the colours stay as they are chosen. In place of a hair or beard material it needs [`gradient`](#hair).
- It is a client-side look: a mod that only replaces materials may be `"side": "client"`.
- `"was"` has no meaning on a replacement (its id is the game's), and one mod can replace a material once.

### It belongs to your mod
The replacement is built at start, like every material, and kiln.assets serves it as an override owned by **your mod** (an owner named
`vfx-reskin:<mod>`), never by kiln.vfx. When Kiln.Blocks compiles the block as your mod loads, kiln.vfx ties the override to your mod's own
lifetime:

| What happens | What Kiln does | In kiln.log |
|---|---|---|
| The game starts | Serves the override | `vfx: <mod>: material <name> draws in place of the game material <GUID>` |
| Your mod unloads (`kiln mods unload`, a failed reload, a dependency unloading) | Takes the override off within a second. If another mod replaces the same material, the next one in the load order is served | `vfx: <mod>: material <name> no longer replaces <GUID> (the mod unloaded): the game draws its own material again from the next start` |
| Your mod loads again | Serves it again (the first in the load order wins back its place) | `vfx: <mod>: material <name> replaces <GUID> again (the mod loaded again)` |
| Two mods replace one material | The first in the load order draws; the second stands by and draws if the first unloads | `vfx: <second>: material <name>: another mod earlier in the load order replaces <GUID> already: that one draws (this one stands by, ...)` |
| A mod replaces the same material whole in its `assets.json` or with `Assets.Override` | Kiln serves one of the two, by the rule for two mods' copies: a mod built for the Gate over one that is not, else the later one (before 0.2.0-dev.33.33 the reskin always lost to a mod built for the Gate) | `assets: two mods replace the whole resource ...` |
| The GUID is not a material of this game | Refused against the original game material keys; mod-defined targets are also refused | `materials.<name>.replaces: not a material of this game build (mod-defined materials cannot be replaced)` |

**What only changes at the next start.** The game reads every material once, when it starts, and keeps it. Taking the override off means
kiln.assets no longer serves it, so the next start (with your mod disabled) draws the game's own material; models already on screen keep the
replaced look until then. Kiln does not change any of the game's material state at run time, so there is nothing else to restore. A replacement
that is new or changed since the start (from code, or an edited file) is kept for the next start, like any new material.

Once Kiln.Blocks' data pass is running, data-only mods and mods that fail before their blocks compile are released explicitly when their state becomes unloaded, disabled, failed or skipped. Pending mods keep their boot replacements while waiting to load. Reload clears the old data cache and recompiles once; a revoked code owner is not reused by that data pass.

The data pass currently starts only when some loaded mod has a `blocks/` folder (or code calls `Blocks.Define`). If no mod starts it, a boot replacement from a mod that fails before attaching its owner has no unload watcher and stays served until restart. This startup limitation remains; the normal attached-owner watcher is independent of the data pass.

## Limits

[Texture shapes](textures.md#streamed-material-textures) have their own count.
Kiln expands the original 128 shape rows on supported clients. The texture
slots below still count different content hashes.

| What | Room | Over it |
|---|---|---|
| Pbr materials | 4,096 alive at once, and the game has 3,471: 625 for all mods | A warning, and the mod loads. Once the table is full, models that need another material do not draw, whichever mod or game model it is |
| Streamed textures | 16,384 slots (16,383 usable), and the game uses 14,169: 2,214 for all mods. A texture shared by materials counts once | The whole mod is refused, by name |

For example, `vfx: built 5 Kiln material(s): Pbr 3471+4 of 4096, Grid 1 (shared pool of 128), streamed textures 14169+12 of 16383` counts four new Pbr materials and one transparent material. The log names a refused mod with `vfx: <mod>: over the game's limits, ...`. Without the refusal the textures would stop the game at boot. A game update that changes a material's layout turns new materials off with a line naming the type, and models that name one don't draw until Kiln is updated.

**Walls, floors and terrain aren't materials like these.** They are slots in tables of their own, drawn by other shaders (`docs/re/building.md`). A `MaterialBlock` draws on models: items, props, creatures.

## Not yet
- Transparent and solid material hooks seen in a game client: both grafts run on the game's own shaders on a headless GPU, not yet in a running game. The same goes for [holes](#cutting-holes) and [a mod's own pictures](#pictures-of-its-own).
- Pictures of its own on a see-through (`transparent`) material.
- A particle that draws a model with a material needs a particle module of its own.

The sample is `mods/samples/MaterialSample`. Format research: `docs/re/vfx.md` section 5.
