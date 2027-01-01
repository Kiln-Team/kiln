# A mod's shader that cuts holes, and one that reads pictures of its own

Research for Kiln 1.1, 2026-12-31. It goes on where [shaders.md](shaders.md) section 8 stops (8.4 left cutting out, 8.2 left pictures out). Kiln
1.1.1 is built on it: `KILN_CUT` and `pictures` in [materials.md](../kiln/modding/materials.md#cutting-holes). Nothing has been seen in a running game.

**Client build 27410447** (KFC `1326332|^/game38/branches/release_1.0|2026-12-15T11:32:45.315061Z`, image base `0x140000000`) for every fact below.
Tags as in shaders.md: **[data]** counted or read in the game's files, **[refl]** its type reflection, **[spv]** a shader's code, **[dis]** the program's code,
**[gpu]** run headless on a graphics card with the game's own shaders, **[hyp]** not checked. Shaders are named by the first 12 digits of their SHA-256.

Proof tests: `tools/vfxcook/tests/cut_gpu.py` (holes) and `picture_gpu.py` (pictures). Both use Kiln's own cook and graft (`native/services/vfx/cook/cut_graft.cpp`, `solid_graft.cpp`).

## Short answer

- **Holes: yes.** One function in the depth pass and in the shadow pass cuts the same hole in both, to the pixel, at the same moment. The G-buffer pass needs no
  cut of its own: it draws only where the depth pass left its depth. Every material that isn't a mod's comes out bit for bit as before.
- **Pictures: yes, four a material.** The record's four places for the second layer's pictures are read by nothing on a material without a second layer. A function of
  Kiln's own reads them by a slot number, at any UV, with the right size step, and asks the game to load that step.

## 1. Which shaders cut **[data] [spv]**

| Pass | Fragment shader | Pipelines |
|---|---|---|
| `Model_Visibility_Discard_*`, Instanced / Meshlet and MeshletEmulation | `b12e889a90be` / `7b8f92fad3eb` | also `_DoubleSided` |
| `Model_Visibility_HashedAlpha_*`, the same two | `366c9f4d7099` / `1996ce6de185` | also `_DoubleSided` |
| `Model_Shadow_Discard_*` and `Model_Shadow_HashedAlpha_*` | `70ecc0782131`, one for all 13 | |
| `Model_Visibility_*` without either word | `ccffc4db0966` / `bea26f459fd0` | reads no material |
| `Model_Shadow_*` without either word | none | |

So a hole needs five fragment shaders. `Model_GBuffer_*` has no variant that discards: it runs with `EarlyFragmentTests`, depth test Equal and no depth write, so
it draws a pixel only where the depth pass left exactly that depth. A hole in the depth is a hole in the picture.

Which pipeline a mesh takes comes from its own `RenderModelMaterial` flags (`AlphaTested`, `HashedAlpha`), LOD by LOD. Kiln's cook sets them today for the kinds
`cutout`, `foliage` and `dithered` and for `alphaTest` on any other solid kind (`flags_of` in `tools/modelcook/cook/material.py`, `material_flags` in
`native/services/vfx/cook/material.cpp`). A cutting material needs no new routing. An opaque material never reaches a shader that could cut it.

## 2. What the function can know in both passes **[spv]**

| Value | Depth | Shadow | Same number? |
|---|---|---|---|
| Material record, with Kiln's tag in `flags` | whole record, from location 0 | whole record, from location 0 | yes |
| UV | location 2, times `texCoordScaling[0]` in the fragment shader | location 1, already multiplied: Kiln's graft divides it again, so a mod's function gets the model's own UV in every pass | yes |
| Model position | location 3, the bind position | location 3, **the position after blend shapes and bones** | only on models that don't bend, see below |
| Vertex color | location 1 | not there | no |
| Alpha of the albedo picture | sampled | sampled, at the shadow map's own size step | no, each pass has its own |
| Footprints (`fwidth`) | the screen's | the shadow map's | no |
| Time | `g_constants` + `0x4c` | `g_constants` + `0x4c` | yes, see 3 |

**The shadow's position.** `Model_Shadow_{Discard,HashedAlpha}` hands the fragment shader the vertex after blend shapes and bones, before the world transform and the
wind. Depth and G-buffer hand over the vertex as the file has it. On a rigid model both are the same number. On a posed one a hole by position lands somewhere else in
the shadow: 1,237 of 45,818 pixels in the test **[gpu]**. The game's own `dissolve` reads the same input, so its edge in the shadow of a posed creature isn't the edge
the eye sees. The three shadow geometry shaders (`3530a327a4ab` vertex, `69c580de48e8` mesh, `104aa6880312` emulation) already load the whole material record and have
the bind position in their first block. One `OpSelect` on the tag before the store mends it, and other materials keep their number.

**Order in the shader.** Depth has one kill, at its end. Shadow kills on alpha under 0.5, then on dissolve under 0.01. What a function reads from a picture needs
derivatives, and those mean nothing in a quad that has lost pixels. So the function runs at the end of the first block, where every value is there and nothing has been
killed yet, and the kill itself goes before the one `OpReturn`.

## 3. The time is the same moment in all three **[dis] [data]**

`0x141850` fills the constants of the depth, the shadow and the G-buffer pass in one go. Each `time` is `float([r14 + 0x3a8]) * xmm13`, and neither register changes between the
three stores (`0x141ffb`, `0x1448d5`, `0x14502d`): depth `+0x4c`, shadow `+0x4c`, G-buffer `+0xbc`.

The block is really bound. The set layouts `DepthPrepassDescriptorSetLayout` and `ShadowPassDescriptorSetLayout` have `g_constants` at set 1 binding 4, visible to
the vertex, mesh **and fragment** stage, and `descriptorBindingUsageMasks` of the `_Discard` pipelines lists it for both passes (set 1 = 19 = bindings 0, 1, 4), because
their vertex shaders read it. The sampler array (binding 0), the material table (set 2 binding 0) and the bindless pictures (set 4) are visible to the fragment stage too.

## 4. Do holes that move stay right?

- **Things behind a hole are drawn. [spv]** `Culling2_Instanced` (`faee54b83da0`) draws early what was visible in the last frame, then tests the rest against the depth
  pyramid. Both the pyramid and the test take the smallest of four values, and with reverse Z the smallest is the farthest. So the pyramid keeps an open hole open. That the late
  test reads the depth of the same frame is an inference from the order of the passes **[hyp]**.
- **LODs. [data]** Every LOD's mesh carries its own material flags, and the function reads nothing that depends on the LOD but the UV and the position.
- **Shadows near the player are redrawn every frame. [dis]** `0x166020` skips a cascade whose update byte is 0, and `0x166200` sets it. It redraws at once
  when the light turned or the view left the cascade's bounds. Otherwise by a table of {every n frames, at frame k} for the number of cascades (`0x1683d0`):

  | Cascades | 1st | 2nd | 3rd | 4th | 5th | 6th |
  |---|---|---|---|---|---|---|
  | 1 | 1 | | | | | |
  | 2 | 1 | 1 | | | | |
  | 3 | 1 | 2 | 2 | | | |
  | 4 | 1 | 1 | 2 | 2 | | |
  | 5 | 1 | 2 | 2 | 2 | 2 | |
  | 6 | 1 | 1 | 2 | 2 | 4 | 4 |

  A hole in a shadow further away is at most 3 frames behind, as the shadow of anything that moves. Which graphics setting gives how many cascades wasn't read.
- **Lights that trace their shadows don't see holes. [spv]** `UpdateShadowAtlas*` (point lights), `SdfShadow*` and `GiShootShadowRays*` read the world's distance
  field, never a material. The game's own leaves don't show there either. `ContactShadow*` works from the scene's depth and sees them.

## 5. The cut, proved **[gpu]**

**Eight shaders and no other. [data] [spv]** Of the 556 raster shaders in the game's 74 containers, 12 different ones have both the material table and the instances: the eight, and the four of
`Model_GBuffer_*`. No fragment shader with both has between two and five outputs, so nothing lies between what the graft takes for the depth pass (one) and the G-buffer (six). The mesh shader and the emulation
shader take the same change as the vertex shader: one choice between the bind and the posed position, on the output alone. They are checked by `spirv-val` and by reading, not drawn.

`cut_gpu.py` draws a sheet of 32 × 32 squares with the game's own vertex shaders, layouts and record formats, straight and bent by two bones.

| Check | RTX 3080 Ti | Radeon in a Ryzen 7 7800X3D (RADV) | RX 6900 XT (AMD's driver for Windows, `0x800161`) |
|---|---|---|---|
| All five fragment shaders and the three shadow geometry shaders take the graft, `spirv-val` | yes | yes | yes |
| 40 of the game's cutting materials (13 kinds of flags and format) × 4 states of transparency, dissolve and pose: bit for bit in all four depth shaders | yes | yes | yes |
| The same in the shadow shader | yes | yes | yes |
| Hole by UV, by position and by a picture, at three moments and two angles: where the CPU says, and the same pixels in all five shaders | yes | yes | yes |
| Bent: depth and shadow agree on every pixel | yes | yes | yes |
| The game's unchanged G-buffer shaders behind it show the wall in the hole and the sheet around it | yes | yes | yes |

**Restless pixels on one AMD chip. [gpu]** On the Radeon in the Ryzen (RADV, driver `0x6803001`) the same draw of the shadow pass doesn't always give the same picture: now and then a small blob of pixels at a cut,
57 of 262,144 at most, is drawn where it should be cut or the other way round, and is right again in the next draw.

| Pictures that weren't the same three times in a row | The game's unchanged shaders | With the graft |
|---|---|---|
| Five full runs, the test's old way of reading back | 32 of 4,025 | 52 of 4,025 |
| One full run, the new way, no color target in the shadow pass | 3 of 931 | 2 of 970 |
| `cut_gpu.py --flicker --rounds 10`, the new way, without a color target | 0 of 1,600 | 0 of 1,600 |
| The same with one | 0 of 1,600 | 0 of 1,600 |
| RX 6900 XT under Windows, `--flicker`, with and without | 0 of 3,200 | 0 of 3,200 |
| RTX 3080 Ti, one full run, the new way | 0 of 931 | 0 of 970 |

**It isn't Kiln's.** The game's unchanged shader has it as well, in the last full run no less than the graft, and what the graft adds reads the pixel's own inputs, constants and pictures and writes nothing **[spv]**. The color
target isn't why either: the last full run had none.

**The old way of reading back is a part of it at most.** The test read pictures straight out of the chip's own memory, now through cached memory. In lane `bend`'s test that was the cause: 5, 8 and 45 of 1,000 with the old way, 0, 0 and 0
with the new one, the same shaders. Here some are left in a full run with the new way, and in the old runs the depth pass, read back alike, had none in 14,724 draws. **The rest is open:** the chip, its driver or something in the
order of a full run, and whether it happens in the game. The checks compare the picture that most of up to 15 draws agree on, and a full run prints how many didn't repeat.

**One material to a draw. [spv] [gpu]** The picture index in `Model_GBuffer_*` carries no `NonUniform` mark (depth and shadow have it). Two materials in one draw gave 5 to 37 pixels with the other one's
color on the AMD chip, in separate draws none. Something that draws with this shader has to keep to that.

**Cost** (`--cost`, RTX 3080 Ti, 1,074 million pixels a sample, each shader compiled twice). Only materials that cut use these shaders. µs for a whole 2560×1440 screen
full of such pixels, on top of the 24 to 60 the game's own shader takes:

| | The game's material | Mod's, no hole | Burning edge | Rings | One picture |
|---|---|---|---|---|---|
| Depth `_Discard` | +7 | +6 | +6 | +4 to +5 | +13 |
| Depth `_HashedAlpha` | 0 to +1 | +1 | −2 | −7 | −2 |
| Shadow | +2 | +3 | +2 | +2 | +10 |

A second run on the joined code (December 31, 2026, the same card, c154e1ed6e) came out higher, most of all in the shadow. The modding page goes by this one:

| | The game's material | Mod's, no hole | Burning edge | Rings | One picture |
|---|---|---|---|---|---|
| Depth `_Discard` | +7 to +8 | +8 to +9 | +9 | +9 | +17 to +18 |
| Depth `_HashedAlpha` | +1 | 0 | 0 to +1 | −4 | +1 to +2 |
| Shadow | +6 | +7 | +9 | +8 | +17 |

Opaque things pay nothing, and nobody pays anything as long as no mod's shader cuts: then these shaders stay the game's own.

## 6. Where a mod's pictures can sit

**The record [refl] [spv].** `PbrRfxRenderMaterial` has each picture twice, for two layers. The second layer's are albedo `+0x18`, normal `+0x20`, emissive `+0x28`, params
`+0x30`, height `+0x38`, anisotropy `+0x50` and tint masks `+0x80` to `+0x88`, with a feedback list of their own, `layerTextureFeedback[1]` at `+0x68`. The G-buffer shader reads
them only when `layerParameters & 1` ([vfx.md](vfx.md) section 5). Depth and shadow read no picture but `albedoMap[0]`.

**They are free on every material without a second layer [gpu].** Five kinds of material (plain, metal, five pictures, dithered, skin) with four pictures put into `+0x18`,
`+0x20`, `+0x28` and `+0x30`: all six G-buffer targets are bit for bit the same, in the game's own four shaders and in the grafted ones, on both cards. The second feedback list
stays quiet.

**They are raw pictures.** The loader writes each image's bindless index at the `dataOffset` its image names (vfx.md 5.1). The format, the size and what the numbers mean is up
to whoever reads it. It waits for the smallest sizes of every image before the material draws, so an index is never 0 because of loading.

**Limits.** At most 8 pictures a feedback list (the game ends itself above that), so 4 more could follow. 2,214 texture slots are left in the game for all mods together. A material with a second layer
uses the places itself.

**Sampler.** `g_rfxSamplers[0]`, in all three passes, as the game's own maps. It always wraps.

## 7. The size steps **[spv] [gpu]**

The game loads only the small sizes of a picture until a shader asks for more. `Model_GBuffer_*` asks for each group of pictures with one store:

```
level = clamp(0.5 * log2(dot(ddx(uv), ddx(uv))) + g_textureFeedbackConstants.mipLevelBias, 0, 15)
g_textureFeedbackBuffer[handle + uint(level)] = 0xFFFFFFFF
```

The level depends on the UV alone, not on the picture's size, and many pixels store many levels into one list. So a list takes several wishes at once, and Kiln's reads can add theirs to the
list at `+0x68` with the same two lines. Without a wish a picture stays at its smallest sizes, about 32 × 32.

The buffer (set 0 bindings 0 and 1) is in the usage mask of the G-buffer pipelines only (107; depth and shadow have 40). A picture that only the cut
reads therefore has to be asked for in the G-buffer pass, by running the cut function there once more.

## 8. Reading a picture from a mod's function, proved **[gpu]**

`picture_gpu.py` uses Kiln's own `surface build`, checker, cook and graft. In the mod's file a picture is a small function that returns a constant, and Kiln's checker takes it as any
other. The graft gives that function a body: the slot (never above 3), the material's own index for it, a size step, one `OpImageSampleExplicitLod` with
gradients, and the wish from section 7. The mod's code never names a picture, a sampler or a buffer.

All checks hold in all four G-buffer shaders on the RTX 3080 Ti and on the Radeon in the Ryzen, and in the game's two release shaders on the RX 6900 XT. AMD's driver for Windows refuses the other two, the ones the game's file marks
`Debug`, as the game has them (`VkResult -13`, also without anything of Kiln's in them). Whether the game ever uses those isn't known.

| Check | Result |
|---|---|
| Materials without a shader | bit for bit as the game's own shader draws them |
| A picture turned, scaled by 1.7 and scrolled, at three moments | 0 of about 32,000 pixels wrong against the CPU |
| Size step for a UV scaled by 0.5 to 1000, straight and turned | off by 0.033 of a step at most |
| With a footprint handed over: in a branch, six times in a loop | the right step |
| Across the seam of `frac(uv)` | without a footprint a line of the wrong size (step 8 instead of 2), with one the right step everywhere |
| The step asked for in the game's list | the one the game's own rule gives, 0 to 9 |
| Slot 4,000,000,000 | reads the last picture |
| An empty slot | reads 0 |
| A loop without end around a read | ends by Kiln's cap: 0.1 ms for 256 × 256 pixels on the RTX 3080 Ti, 0.4 to 0.9 ms on the AMD chip |

**Derivatives.** Kiln's tag comes from a flat input, so all four pixels of a quad take the same side of `if (tag != 0)`, and a derivative inside it is sound (as in shaders.md 8.2). Inside an author's own `if`
or loop it isn't. There the function has to hand over how large a pixel is.

**Cost** (`--cost`, RTX 3080 Ti, one run). µs for a whole 2560×1440 screen in the G-buffer pass; two compilations of the same shader differ by up to 6. The ranges are over the four shaders.

| What is drawn | The game's shader | Kiln's graft today | With the picture functions, against today |
|---|---|---|---|
| Plain material, no shader of a mod's | 159 to 204 | 160 to 207 | +1 to +14 |
| Five pictures | 162 to 222 | 166 to 220 | +5 to +16 |
| Two layers | 253 to 324 | 251 to 322 | −37 to +11 |

| Reads in a mod's shader | 1 | 2 | 4 | 8 | 16 | 32 | 64 | Loop without end |
|---|---|---|---|---|---|---|---|---|
| Against the same shader without | −4 to +12 | +6 to +29 | +41 to +59 | +106 to +130 | +248 to +315 | +479 to +661 | +925 to +1,203 | +1,504 to +1,869 |
| Second run, c154e1ed6e | −4 to +23 | +9 to +40 | +30 to +83 | +92 to +128 | +195 to +245 | +313 to +389 | +290 to +380 | +516 to +1,275 |

Up to 8 reads the two runs agree. From 16 on the second is cheaper, and 64 reads cost no more than 32 there; why is open, so don't build on the numbers above 8.

## 9. See-through surfaces **[data] [spv]**

The record of a see-through surface (`GridRfxRenderMaterial`, 40 B) is two sizes and two colors, no pictures. Kiln draws its own color there, so the colors matter only when the graft didn't take. An index
from 1 to 16,383 read as a float is a number near 0, so four indices in `color1` (`+0x18`) would only make the wide lines of that fallback grid invisible **[hyp: the loader writes indices for
this effect as for the others; nothing in 5.1 depends on the effect]**.

- Its pipeline layout has the bindless pictures (`useBindlessDescriptors`), and its set 1 has the same sampler array (binding 9). But `descriptorBindingUsageMasks` of the pipeline is 8, 2048, 15: neither the sampler
  nor the feedback buffer is in it. Lane `bend` read that the game writes a set from the full list it is given, without that mask (`see-through-bent.md` section 2 on `dev33/v1-1-bend`) **[dis]**, so the sampler is
  very likely bound at that draw **[hyp]**.
- Without the feedback buffer a picture has to be loaded whole from the start. A texture without mip ranges is that (vfx.md 5.2), and the game has such ones.

## 10. What isn't known

- Everything the pipelines need but a headless test makes itself: the game's own descriptor sets, streaming in a running game, how it looks.
- What picks the number of shadow cascades.
- Whether the late occlusion test reads the depth of the same frame.
- Whether the sampler is really bound in the see-through pass (section 9).
- Why a few cut pixels in the shadow are restless on the Radeon in the Ryzen (section 5), with the game's own shader too, and whether they are in the game.
- How the driver takes the changed shaders from Kiln in a running game: so far a test with a driver of its own making (`native/services/ui/tests/solid_shader_test.cpp`).
- Intel cards.
