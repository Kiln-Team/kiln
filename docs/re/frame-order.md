# How the client builds a frame, and where Kiln can stand in it

Client Steam build **27410447** (`enshrouded.exe` sha256 `189a2b13…`, game data 1326332), read offline: the program with pefile and capstone, the
shaders with `spirv-dis` out of the installed archives (nothing of the game is kept in the repository). Addresses are RVAs of that build. Written for
Kiln 1.1: screen effects under the UI and by distance, and pictures in the right order with flames, water and labels.

Marks as in [vfx.md](vfx.md): **[dis]** the program's code, **[spv]** a shader's code, **[data]** counted over the game's files, **[gpu]** run on a
graphics card without the game, **[rt]** seen in a running game (quoted from an older page), **[hyp]** not verified. Nothing on this page was
looked at in a running game.

## Short answers
- **There is one place where the world is finished and the UI isn't on it yet:** right after `PostUpscale` (`0xa62d60`, called once, at `0x13f252`). It
  is the same place for DLSS, FSR 3, XeSS, TAA, FXAA and none, in SDR and in HDR. **[dis]**
- The picture there has the output size and is already through exposure, glow, colour table and tone curve. **[dis] [spv] [gpu]**
- In SDR the world and the UI share one image, the swapchain's own. A pass that comes later than the UI can't take the two apart again. **[dis]**
- The scene's depth is still there, at render size. Water is in it as its surface; smoke, flames, glass and the sky are not. **[dis] [spv]**
- Floating names, health bars, damage numbers and markers are UI: drawn after that place and never tested against depth. **[dis] [data]**
- See-through effects aren't sorted from back to front. They are weighted and added up, and tested against the depth of solid things. **[dis] [data] [spv]**

## The frame, pass by pass
`SceneRender` (`0x12dd40`) draws the player's view, and by the same code Kiln's second views and the previews. "Render size" is the size the upscaler
starts from (without one the window's, unless the render scale says otherwise **[hyp]**), "output size" the window's. Scene colour is `R16G16B16A16_sfloat`,
linear light, up to the tone curve. Depth is `D32_sfloat`, reversed: 1 near, 0 at the far plane and for the sky. **[dis] [data]**

| # | Where | Pass | Draws on | Reads | Kiln today |
|---|---|---|---|---|---|
| 1 | before `0x13b1ba` | solid things: visibility, G-buffer, lighting, fog | scene colour, depth; render size | | a mod's solid shader, held-weapon glow, **character overlay** (all inside the G-buffer shaders, so they are solid things to all that follows) |
| 2 | `0x13b1ba` | `forward_unlit_geometry`, then models of effects (`0x13b482`) | scene colour, depth | | |
| 3 | `0x13c9cc` | `PreWater` (`0x74ef0`): `depth_downsample`, the half-size depth **from the full one** | view `+0x220` | depth `rbp+0x50` | stage `BEFORE_WATER` (1), just before |
| 4 | after 3 | water: its own D32 depth, filled from the scene's, then the surface where it is nearer | water depth, `A2B10G10R10` | depth | |
| 5 | `0x13d919` | `0x1eca60`, water composition, early part **[hyp: the name]** | scene colour | scene colour, depths | |
| 6 | `0x13da59` | `VfxPass` 1: effects **behind** the water's surface | weighted sums `+0x1b0`, `+0x1c0`; render size; laid onto the picture right after | depth | stage `BEFORE_EFFECTS` (2) |
| 7 | `0x13e022` | `0x1ed350`, water composition, late part **[hyp: the name]** | scene colour | depth, water depth | |
| 8 | `0x13e127` | `0xa5fd40`: measures the brightness for the exposure | histogram | depth, scene colour | |
| 9 | `0x13e252` | `VfxPass` 2, only when half-size effects are on | weighted sums `+0x1d0`, `+0x1e0`; half size | half-size depth | stage 2 again |
| 10 | `0x13e3df` | `VfxPass` 3: `forward_transparent_rfx` (see-through materials), then `forward_transparent_vfx` (effects) | scene colour, weighted sums | depth | stage 2 again |
| 11 | `0x13ea74`…`0x13eca9` | the weighted sums go onto the picture (`WeightedBlendedOITResolve`, `…ResolveUpsample`) | scene colour | sums, depths | |
| 12 | `0x13ed88` | `GlowPre` (`0xa63d00`): glow, and exposure by area (`PreUpscale`) | scene colour | | stage `BEFORE_GLOW` (4) |
| 13 | `0x13eef9` | `PassRecord` (`0x11bf60`): DLSS, FSR 3, XeSS or TAA; with none it is called and does nothing | scene colour, now **output size** | scene colour, depth, motion | stages `BEFORE_AA` (8), `AFTER_SCENE` (16); depth and world captures |
| 14 | `0x13f098` | depth of field (`0x6ef00`), when on | scene colour, output size | **depth, render size** | |
| 15 | `0x13f252` | **`PostUpscale`** (`0xa62d60`): glow, colour table, tone curve, encoding, vignette, flash; then FXAA and sharpening when on | **the target**, output size | scene colour | |
| | `0x13f257` | **here: world finished, no UI** | | | **the new place** |
| 16 | `0x13f2b1` | the frosted glass behind menus (`0x81060`), when a menu asks for it | its own small images | the target | |
| 17 | `0x13f2eb` | `final_blit`, only when target and view differ | the target | | |
| 18 | `0x867e2e` | the UI (`0xa57810`; passes `UiRenderPass#n`) | SDR: **the same target**. HDR: an image of its own | its fonts and pictures, the frosted glass | |
| 19 | `0x90b215` | `CompositeFrame` (`0x90a2f0`), **HDR only** | swapchain | world image, UI image | |
| 20 | present | | | | today's screen effects, world faces, `DrawSurface`, Kiln's windows |

1 to 17 are inside `RecordFrame` (`0x868410`, called at `0x867d2c`), 18 follows in the same function (`GraphFrameView`, `0x867a90`). **[dis]**
`native/services/screen/tests/frame_spot_test.py` reads this order out of a client again: the one call of `PostUpscale`, the frosted glass after it in the
same function, and that only calls before the UI's lead to the world.

## The target: SDR and HDR
`PrepareFrameCompositing` (`0x912f70`) chooses the images before the frame is drawn, by the swapchain's colour space (byte `+0xdd8`): **[dis]**

| | SDR | HDR10, Dolby Vision |
|---|---|---|
| World drawn to | the swapchain image | an image of its own, `R16G16B16A16_sfloat`, output size |
| UI drawn to | **the same image** | an image of its own, `R8G8B8A8_unorm`, cleared first |
| At the end | nothing: `CompositeFrame` is left out when the images are the same | `CompositeFrame`: `ui + world × (1 − ui alpha)`, then PQ |
| What the world image holds at the new place | sRGB curve, Rec.709, 0 to 1 | sRGB curve, **Rec.2020**, above 1 for what is brighter than white; 1 is 250 cd/m² |

- `PostUpscale` ends in: Rec.2020 to Rec.709 (flag 4096, SDR only), a power for the gamma setting, the sRGB curve without an end at 1, vignette, flash,
  dither. **[spv]** With the game's own shader on a graphics card: SDR within 1/255 of the sRGB curve, HDR within 0.1 %, a sun of 6 comes out
  as 2.1. **[gpu]** So Kiln decodes the sRGB curve, goes from Rec.2020 to Rec.709 in HDR, and keeps what is above 1, and the alpha.
- The exposure lies far before (12), the tone curve just before (15). An effect at the new place gets the colours the player sees, as today's effect does;
  one at `AFTER_SCENE` gets linear light that glow, colour table and tone curve still change.
- The images of an HDR frame may be made anew: the check in `0x915d80` compares the world image's format with the swapchain's, which differ in HDR. **[hyp]**
  Kiln must take the view from the game's texture object each frame and never keep one.
- All three uses exist in the game's own frame, so the image allows them: storage write (`PostUpscale`: kind 1, use `0x20000000`), sampled read (frosted
  glass: kind 7, use `0x8000`), colour attachment (UI). Copying from it as a transfer is not among them (the HDR image has no transfer source
  usage). **[dis]**

## Each graphics setting
| Setting | What changes | The new place |
|---|---|---|
| DLSS, FSR 3, XeSS | which branch `PassRecord` takes; FXAA and TAA are off | same |
| TAA | in `PassRecord`; the frame is jittered too | same |
| FXAA, sharpening | the last steps inside `PostUpscale`; the last one always writes the target | same: after both |
| none | `PassRecord` is called and does nothing | same |
| HDR | target and encoding, table above | same place, other encoding |
| Frame generation | the game has none ([client-upscale.md](client-upscale.md)) | a driver's own works on the finished frame, effect included |
| Hide HUD | the UI's parts get opacity 0, or its draw is left out | same: before the UI either way |
| Menus that blur the world | 16 reads the target after the new place | the effect is in the blurred picture |
| Photo mode | the game has none, only a screenshot tool | Kiln's own photo is another view ([frame stages](../kiln/render.md)): left out by its kind |
| Title, loading | no view of the player is drawn; a preview may be, by the same code | left out: only the player's own view counts |

**[dis]** for all rows but the driver's frame generation **[hyp]**.

## The scene's depth
- `PassRecord`'s depth input is the scene depth, or, when the world has water, a full-size `R32_sfloat` copy of the water's depth (`WaterCopyDepthFullRes`; the
  object `0x1f1e30` returns). That one starts as a copy of the scene's (`WaterBrickTreeInitDepth`, compare `Always`) and gets the water's surface where
  it is nearer (`Greater`). **[dis] [data]** In a running game it was `R32_sfloat` from the second frame on. **[rt]** (client-upscale.md)
- What things count as, in that depth: solid things, characters and **water** as themselves. The **sky** is 0, infinitely far. **Smoke, flames,
  glass and every other see-through thing** count as what is behind them: all their pipelines test `Greater` and none writes. **[data]**
- It outlives the upscaler: depth of field (14) reads it after, at render size, against the picture at output size. **[dis]** Kiln's own copy of it
  (`faces_depth.cpp`, recorded at 13 with size, planes and jitter) is made earlier in the same command buffer, so the new place can read that copy and
  needs no word about the lifetime of the game's image.

### Distance on the bigger picture **[gpu]**
`native/services/screen/tests/frame_gpu.py` puts today's screen effect (its code unchanged) on a picture at output size, by distance, from a depth at render
size. With `KILN_GAME` the game's own `PostUpscale` runs before it and, in HDR, its `CompositeFrame` after it. RTX 3080 Ti and the Radeon in a Ryzen 7
7800X3D (RADV), 38 checks each, all held on 2026-12-31. The same day an RX 6900 XT with AMD's own driver on Windows: all held, the table below to the digit:

- Nearer than `from`, the picture stays the game's to the bit; from `full` on and in the sky the effect is whole; an opaque pixel of the UI is the same to
  the bit with and without the effect. SDR and HDR.
- **The depth is sampled a little to the side in every frame** (the upscaler's or TAA's jitter), so at the edge of a post the amount would flicker. How
  much one pixel's amount (0 to 1) changes from one frame to the next, at the worst pixel and in brackets for 99 of 100 pixels at edges, picture
  640×360:

| Depth size | nearest texel | filter of 1 texel | filter of 3 texels | **1 texel, remembers the last frame** |
|---|---|---|---|---|
| 1/1 (TAA) | 1.00 (1.00) | 0.79 (0.51) | 0.29 (0.26) | **0.05 (0.04)** |
| 1/1.5 (Quality) | 1.00 (1.00) | 0.88 (0.71) | 0.42 (0.28) | **0.06 (0.05)** |
| 1/1.72 (Balanced) | 1.00 (1.00) | 0.91 (0.71) | 0.41 (0.30) | **0.06 (0.05)** |
| 1/2 (Performance) | 1.00 (1.00) | 0.82 (0.72) | 0.41 (0.30) | **0.06 (0.05)** |
| 1/3 (Ultra Performance) | 1.00 (1.00) | 0.97 (0.82) | 0.44 (0.33) | 0.41 (**0.11**) |

- So the way is: distance to amount per depth texel, a filter one texel wide with the jitter taken out, then 9 parts of the last frame's amount and 1 of the
  new one, **with the old amount held between the lowest and the highest of the 4×4 texels around**. That limit is what keeps things from trailing: turning
  by 3.6 pixels a frame, no pixel had an amount that wasn't there within 2.5 texels. Without the limit the same test finds amounts 0.8 off.
- It is also nearer to the truth at edges (64 rays per pixel): off by 0.007 to 0.026 on average, against 0.036 to 0.067 for the wide filter that
  `scene_surface.frag` uses.
- What stays: at 1/3, something thinner than one depth texel (a blade of grass) is in one frame's depth and gone from the next, and its pixel can still jump.
- Time at 3840×2160, copy and effect together: RTX 3080 Ti 0.42 to 0.50 ms, of it about 0.27 ms for the distance. The two-unit Radeon in the processor:
  18 ms (the distance 14), about 1/8 of that at 1280×800 by the number of pixels.
- An amount too small for the 16-bit memory must count as none: written again, such a pixel is rounded in HDR and is no longer the game's to the bit.

## Labels
Names over heads, health bars, damage numbers, map markers in the world and the stamina ring are drawn by the UI: `SpatialElementsWindow`,
`DoAllDamagePoints` and others put a place in the world on the screen with `worldToUi` (`0xa52450`) and draw there ([game-ui.md](game-ui.md)). **[dis]** All 34
pipelines of `ui/ui.gpc` have no depth target and compare `Always`; their targets are `R8G8B8A8` and `B8G8R8A8`. **[data]** So:
- no label is ever hidden by a wall through depth; what hides one is the game's own decision not to draw it;
- everything drawn before 18 is under every label, and everything drawn at 20 is over them: that is why today's `DrawSurface` covers a name in front of it.

## Order among see-through things
- **Effects:** each `VfxPass` draws see-through materials first (`forward_transparent_rfx`, plain alpha over what is there: the building grid, the terrain cursor,
  a mod's `transparent` material), then effects (`forward_transparent_vfx`). Most effects use the pipelines `Transparent_Forward_*_Oit_*`: colour times a weight is
  added up (`One`, `One`) and coverage kept in `R16_unorm`, and pass 11 lays the sum onto the picture. Nothing sorts them; the weight favours what is
  near. **[data] [spv]**
- **Water** lies between the first effects pass (behind its surface) and the other two (in front of it). **[dis]**
- **What stands in this order by itself:** a thing that writes depth at place 3 or earlier. The half-size depth is made from the full one just after 3, and water
  and all three effects passes test against one of the two. **[dis]** So a mod's picture drawn there, with depth, has flames and smoke in front of it drawn over
  it and those behind it hidden, at full and at half size, and labels on top, without anything more.
- A mod's see-through part has no depth and lies under everything drawn later, also under a flame behind it. That is true for the game's own
  glass as well.

## Finding the place in another build
Bytes that hit exactly once in all six archived clients (26430625, 27054636, 27063612, 27093864, 27234833, 27410447); the call's target is the entry each
time. **[dis]** The patterns are in `frame_spot_test.py`.

| Build | `PostUpscale` | its call | the UI's call |
|---|---|---|---|
| 26430625 | `0xa5bea0` | `0x13d904` | `0x8613ae` |
| 27054636 | `0xa62560` | `0x13f2f2` | `0x8678ee` |
| 27063612 | `0xa624d0` | `0x13f2f2` | `0x8678ae` |
| 27093864 | `0xa62a20` | `0x13f202` | `0x8679ae` |
| 27234833 | `0xa62c90` | `0x13f252` | `0x867d9e` |
| 27410447 | `0xa62d60` | `0x13f252` | `0x867e2e` |

`PostUpscale(scope, post, params)`: `params+0x00` the target, `+0x10` its second image, `+0x20` the scene colour, `+0x50` the output format (0 SDR, 1 HDR10,
2 Dolby Vision), `+0x5c` FXAA, `+0x5d` and `+0x60` sharpening, `+0x78` vignette colour, `+0x88` flash colour. **[dis]**

`CmdExecute` (`0x1047260`) hands every "bind pipeline" command to Vulkan and compares with nothing before (it keeps the pipeline only for the commands that
follow), so a command of Kiln's between two passes leaves no wrong idea of what is bound. **[dis]** A compute command of Kiln's at place 13 has run in the game
since 0.2.0-dev.32.16. **[rt]** A drawing one between passes 2 and 3 hasn't yet.

## Not settled
- The names of the two water steps (5, 7): inferred from their place, arguments and the shader's name.
- Whether the HDR images really are made anew each frame. Kiln's code must hold for both.
- Which tone curve and which numbers the game sets in SDR and HDR: they are values of the settings and the world, not of the program.
