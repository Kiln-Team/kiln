# The client's upscalers: DLSS (NGX), FSR 3 and what Kiln hooks

Static reading of `enshrouded.exe` (client build of 2026-11-04, sha256 `5d9ef2f1…`, image base `0x140000000`; RVAs
below) and of the `nvngx_dlss.dll` it ships (310.9.1.0, sha256 `3975567b…`, image base `0x180000000`), with Python, pefile and capstone
(scripts in the wave's out folder, not in the tree). No game was started for this. Used by
`native/services/ui/graphics.cpp` ([graphics.md](../kiln/graphics.md)).

## What the game ships
- **DLSS super resolution** through NVIDIA's NGX SDK on Vulkan, **linked statically** (the SDK's source paths are in
  the exe: `NGX/core/rel_310_9/source/lib/nvsdk_ngx_vulkan_lib.cpp`). `nvngx_dlss.dll` 310.9.1 in the game folder is
  the DLSS model ("snippet"); NGX's core (`_nvngx.dll`) is NVIDIA's driver component (Proton ships it with its NVAPI).
- A compiled-in **FSR 3 upscaler** (`Fsr3Upscaler`, `Fsr3UpscalerRcasConstants`, `rcasConfig`), and XeSS as a menu
  choice (`antialiasingXess`; no libxess DLL ships).
- Settings in the machine settings (kiln.log of the game: `[g38_options] machine settings`): `render.antiAliasing`
  (`Dlss`, ...), `render.dlss` / `fsr3` / `xess` (the quality mode), `renderScale`, `automaticRenderScale`, `vsync`,
  `tripleBuffering`, `fpsCap` (the game's own frame limit; 0 off), `nvidiaReflex`, `amdAntiLag`,
  `renderPreferences.sharpness`. The types `keen::pc::RenderDlssPresetSetting` / `RenderFsr3PresetSetting` exist.
- **No frame generation** of any kind.
- **No Reflex and no Anti-Lag code** in the PC client: no `nvapi64.dll` or `nvapi_QueryInterface` string, none of NVAPI's
  interface ids as immediates, no `VK_NV_low_latency2` and no `VK_AMD_anti_lag`. `nvidiaReflex` and `amdAntiLag` exist
  only as option and UI data (shared with the console builds). Its one latency control is `vkWaitForPresent2KHR`
  (at most one present in flight, with V-Sync on).

## How the game reaches NGX
- The static SDK loads the core with `LoadLibraryExW` (import call at `0x12f8375`), trying `\_nvngx.dll` then
  `\nvngx.dll` (wide strings at `0x1e5adb0` / `0x1e5adc8`, list built at `0x12f50eb`) next to the game first ("NGXCore
  not found next to the application"), then in the folder from the registry (`NGXCore\NGXPath`) or the display
  driver's query (`NGXGetPathUsingQAI`). A core next to the game is taken first, but only when NVIDIA signed it: the
  library checks the file's signature there (`0x12f8260` with verify on, WinVerifyTrust at `0x12f8f00`, a signer name
  starting "NVIDIA " at `0x12f4400`). The driver's and the registry's folders are loaded without that check. So an
  unsigned `nvngx.dll` in the game folder is refused unless the system's signature override for NGX is set, which
  is what DLSS replacements ask their users to do.
- It takes the core's functions with `GetProcAddress` (wrapper `0x12f4b30`, the table filled at `0x12f0708..0x12f084c`:
  `NVSDK_NGX_VULKAN_CreateFeature` at `0x12f074f` -> global `0x2846c38`, `CreateFeature1` at `0x12f0769`,
  `EvaluateFeature` `0x12f0783`, `ReleaseFeature` `0x12f079d`, `AllocateParameters` `0x12f0805`,
  `GetCapabilityParameters` `0x12f081f`, ...). Every NGX call of the game goes through these pointers: an inline hook on
  the core's export sees all of them, wherever the game got the pointer. This is what Kiln hooks; no game code.
- **The parameter object** (`NVSDK_NGX_Parameter`) lives in the core. The SDK's C helpers in the exe call its virtual
  functions; their table offsets give the layout (MSVC puts overloads in reverse order of declaration):
  `SetVoidPointer` +0x00 (helper `0x12efc70`), `SetI` +0x18 (`0x12efb50`), `SetUI` +0x20 (`0x12efbb0`), `SetF` +0x30
  (`0x12efb00`), `SetULL` +0x38 (`0x12efc10`), `GetVoidPointer` +0x40 (`0x12ef990`), `GetI` +0x58, `GetUI` +0x60
  (`0x12ef8d0`), `GetD` +0x68, `GetF` +0x70 (`0x12ef810`), `GetULL` +0x78 (found by listing every `mov rbx,[rax+X]`
  in `0x12ee000..0x12f3000`). Kiln calls the same slots (`native/services/ui/ngx_param.h`).

## DLSS set-up, step by step
1. **Init** (graphics system start, about 0.4 s into the game): `NVSDK_NGX_VULKAN_Init*`, then
   `GetCapabilityParameters(&gfx+0x5d0)` (`0xfd930d` in `0xfd5670`, the only call of the SDK's wrapper `0x12f0e90` in
   game code; the `GetParameters` / `AllocateParameters` wrappers `0x12f10b0` / `0x12f0c10` are never called from game
   code; log "NVSDK_NGX_GetCapabilityParameters failed" at `0xfd9339`).
   The capability parameters hold DLSS's callbacks `DLSSOptimalSettingsCallback` and `DLSSGetStatsCallback`.
2. **Optimal settings** (function `0xfefb80`, each time the render size is set up): `GetVoidPointer(caps,
   "DLSSOptimalSettingsCallback")`, then `SetUI Width`, `SetUI Height` (the output), `SetI PerfQualityValue`, `SetI
   RTXValue 0`, calls the callback with the capability parameters, and reads `OutWidth`, `OutHeight` (the render size
   the game then uses: "[render] upscaled size: (1920, 1080) render size:(960, 540)"), `DLSS.Get.Dynamic.Max/Min.Render.
   Width/Height`, and `Sharpness`. So whatever the callback leaves in `OutWidth/OutHeight` is the game's render size.
   The callback is read from the parameter object at every query, so a pointer set there once holds for the session;
   but it has to be set before the query that sets DLSS up, which is why Kiln hooks DLSS only when a setting asks for
   it at the game's start.
   **Kiln:** in its `GetCapabilityParameters` hook it reads the callback and sets its own in its place
   (`SetVoidPointer`, the documented name); its own calls DLSS's, then sets `OutWidth/OutHeight` from the player's
   render scale, within DLSS's min/max.
3. **Creation** (around `0x1020fed`, "DLSS Initialize"): `SetUI DLSS.Hint.Render.Preset.{DLAA, Quality, Balanced,
   Performance, UltraPerformance}` all to the game's own value (`[obj+0xd4]`), releases the old feature
   (`0x12f14b0`), then `SetUI CreationNodeMask/VisibilityNodeMask 1`, `Width/Height` (render), `OutWidth/OutHeight`
   (output), `SetI PerfQualityValue`, `DLSS.Feature.Create.Flags 0xb` (HDR, low-res motion vectors, inverted depth),
   `DLSS.Enable.Output.Subrects`, and calls `CreateFeature(cmd, 1 = SuperSampling, params, &handle)` through
   `0x12f0c70` (the variant without a device). Logs "Successfully created DLSS features" (`0x10212d4`).
   The game sets these five hints before **every** creation, and never `DLSS.Hint.Render.Preset.UltraQuality` (nor does
   it offer Ultra Quality). **Kiln:** in its `CreateFeature` hook, before the call, it sets the four the game also sets
   besides DLAA's (Quality, Balanced, Performance, Ultra Performance) to the player's preset, after the game's own. So
   going back to "default" gives the game's own value at the next creation; DLAA's hint is left as the game set it.
4. **Each frame** (`0xfc5600..`): `SetUI DLSS.Render.Subrect.Dimensions.Width/Height` (this frame's render size;
   dynamic resolution may lower it), `DLSS.Output.Subrect.Base.*`, `SetF DLSS.Pre.Exposure`, ..., then
   `EvaluateFeature` ("DLSS Execute", error log at `0x1021737`). **Kiln:** reads the two subrect values for the
   readout while it is on.
5. A world unload releases the feature ("Successfully destroyed DLSS context", `0xfe9103`); a new world, a DLSS mode or
   a resolution change sets DLSS up again (steps 2 and 3), so Kiln's settings follow there.

## Presets in nvngx_dlss.dll 310.9.1
- The preset name of a value is `'A' + value - 1` (`0x3adf0`: values below 14 are a letter, else a number).
- Whether a preset exists: `0xb5d60` checks a table of 256 model pointers (vector at `0x3840038`). Its only filler,
  the static initializer `0x10db0`, sets entries **5 (E), 6 (F), 10 (J), 11 (K), 12 (L) and 13 (M)**; A to D are gone.
  Callers only read it (`0x49547`, `0x559d7`, `0x6df89`, `0x85448`). An app hint for a missing preset falls back to
  the title default ("App hint Preset %s is not available, using title default Preset %s").
- The NVIDIA driver's override (DRS `NGX_OVERRIDE_RENDER_PRESET_SELECTION`, "Using DRS Overridden Preset") wins over
  an app hint. There is no parameter to read back which preset runs. Kiln offers default, J, K, L, M.
- **The SDK fills in NVIDIA's defaults with bit 31 set.** The NGX SDK code linked into the game, `0x12f0100`, runs in
  both `CreateFeature` wrappers (`0x12f0c70`, `0x12f0cf0`) right before NGX's core is called. It reads each preset
  hint and, where it is missing or 0, sets NVIDIA's default for that mode with bit 31 set:
  `DLSS.Hint.Render.Preset.{DLAA, Quality, Balanced, UltraQuality}` 0x8000000B (K), `.Performance` 0x8000000D (M),
  `.UltraPerformance` 0x8000000C (L); the six `RayReconstruction.Hint.Render.Preset.*` 0x80000006 (F) and
  `DLSSNR.Hint.Render.Preset` 0x80000001. With the game's own value (`[obj+0xd4]`) at 0, Kiln's `CreateFeature` hook
  (on the core) reads 0x8000000B for Quality: the preset is the bits below bit 31. The bit most likely tells DLSS the
  value is the SDK's default, not the app's choice (not checked in `nvngx_dlss.dll`). Kiln shows the letter and puts
  the raw value only in kiln.log (`render preset K (the game's default; raw 0x8000000B)`); its own preset goes in
  without the bit.

## FSR 3
The FSR 3 upscaler is compiled into the game: no DLL, no export to hook. It is the studio's own port of FSR 3's
passes, not AMD's SDK: context creation at `0x805d0`, dispatch at `0x81900`. The function that records the upscaler
pass, `0x11a870` (called at `0x13d5ab`), holds every input of both upscalers in one struct: jitter, the colour, depth
and motion-vector textures, render and output size, frame time, camera near and far, the vertical field of view and
pre-exposure. `0xfa440` is likely the preset-to-ratio function (3.0, 2.0, 1.7, 1.5, 1.0 as a switch, not a float
table). The RCAS sharpness is computed into `Fsr3UpscalerRcasConstants` in game code, and the game's own
`renderScale` / `sharpness` settings already change the render size and sharpening. Changing FSR 3's ratio or RCAS
sharpness needs a hook in game code (a sigdb pattern per game build), found and tested per build. Not done in
phase A. More in the phase B and C client dossier (the wave's `out/upscale-bc/client/DOSSIER.md`).

What phase B's swap relies on (sigdb `client.d/upscale.json`, proven on 26430625 by spike B0, the wave's
`out/upscale-b0/REPORT.md`):
- `0x81900` (Fsr3Dispatch) does not call Vulkan: it writes FSR's seven compute passes as render commands into the pass
  context's writer (`ctx+0x10`; current chunk at `writer+0x28`; chunks `{next, write, end, count}`; a command is
  `{u16 size, u8 type, ...}`). The executor `0x101f9e0` (CmdExecute) runs them on the main thread with the frame's
  VkCommandBuffer; it ignores types above `0x2e` (the switch's bound, captured), so a command of type `0xF0` is Kiln's.
- The DLSS branch of `0x11a870` is the template: `0x47a70(ctx, 0x7ffffffff)` flushes the pending barriers, then the
  command goes into the chunk (`0xfc6190` gives a new chunk when it is full). After the flush the six textures are in
  SHADER_READ_ONLY_OPTIMAL (colour, depth, motion vectors, two masks) and GENERAL (output); the game's next barrier
  takes the output from GENERAL.
- The description (Fsr3Dispatch's r8), captured: jitter `+0x128`, previous render size `+0x118`, render size `+0x110`,
  upscale size `+0x120`, reset `+0x138` (always 0), FOV `+0x100`, the two planes `+0xF8`/`+0xFC` (min and max taken),
  pre-exposure `+0x13C`, MV scale `+0x130`, frame time ns `+0x108`, sharpness `+0x140`. The resources sit at `+0x00`,
  `+0x28`, `+0x50`, `+0x78`, `+0xA0`, `+0xC8` (a kind byte, the 16-byte handle at `+8`), the same handles as the input
  struct's `+0x10`..`+0x60` (Kiln checks that every frame).
- A texture object (`[[handle.owner + 0x178] + index * 8]`): VkImage `+0x30`, VkImageView `+0x38`, width/height
  `+0x10`/`+0x14`, format byte `+0x21` (the VkFormat number). Formats on 26430625: colour R16G16B16A16_SFLOAT, depth
  R32_SFLOAT (D32_SFLOAT on the first frame), motion vectors R16G16_SNORM, masks R8_UNORM, output R16G16B16A16_SFLOAT.
  Since 27054636 the motion vectors are R16G16_SFLOAT (83; made at 27410447 `0x14bb89`, the view's `+0x5b0`, usage bits
  2, 4, 8 and `0x40`). The FSR branch still scales them by the render size (`0x11c641`), so they stay in UV units.
- `0x805d0` (Fsr3Create, from `0x105d3d`) runs at each FSR set-up; its params hold the max render size at `+4` and the
  output size at `+0xC`. It often gives back the same pointer.
- The game's DLSS execute (command `0x2c`) already has NVIDIA's library record its compute work into the same command
  buffer in the middle of the stream, so foreign compute state there is something the game's later commands live with.

Client 27054636 (`9dc2f50d`, 0.2.0-dev.32.6; static, nothing run): PassRecord (`0x11c020`) gained a third upscaler kind
(state 3: its own branch, the state's `+0x18` context and `+0x2a` flag, command `0x2e`); FSR 3 stays state 1 and DLSS
state 2, and the input struct and the upscaler state swapped registers (r15 / r13). The FSR branch is the same 151
instructions but for that swap (the same input offsets `+0x10`..`+0xA0`, the same description stores); Fsr3Dispatch
(`0x83710`), Fsr3Create (`0x823e0`), FlushBarriers (`0x49940`), ResolveHandle (`0x1056d40`) are the same code; the
chunk allocator (`0xfe8b40`) differs only in its own allocator field. The executor's bound is `0x30` (two command types
more), still below Kiln's `0xF0`. Every captured layout value is the same. sigport's client port had cut PassRecord's
pattern to 12 bytes and pinned the DLSS anchors to the third upscaler's branch (command `0x2e`; the same writer code):
`client.d/upscale.json` now has one strategy per code shape for PassRecord and the DLSS flush, write and resolve
anchors (the DLSS branch, command `0x2c`), and one common pattern for the format byte.

World faces' depth tap (kiln.render v7, 0.2.0-dev.32.16; sigdb `client.d/world-faces.json`, feature
`ui.world_faces.depth`; static reads of all four client builds, nothing run). After PassRecord's own work, Kiln reads the
depth the way the FSR 3 branch hands it to its passes:
- The FSR branch declares each input with `DeclareUse(ctx, &handle16, kind, &use)` (`0x4cf00` on 26430625, `0x4edd0` on
  the newer three): for the depth, kind `7` and use `0x8490` (`FsrDepthUseCall`, the call at `0x11abc3` / `0x11c519` /
  `0x11c519` / `0x11c409`). Kiln makes the same call on the inputs' depth handle, so the game's barrier tracker moves the
  texture to SHADER_READ_ONLY_OPTIMAL and the game's next use declares its own state.
- The input struct (PassRecord's third argument): the depth handle at `+0x20` (16 bytes), the render size at `+0x70`
  (two u32), the planes at `+0x90` / `+0x94` (min and max taken, as FSR's port does). The texture object comes from
  ResolveHandle as for the swap (view `+0x38`, size `+0x10`/`+0x14`, format byte `+0x21`: R32_SFLOAT; D32_SFLOAT on the
  first frame after upscaler set-up, which Kiln skips). Reverse Z with finite planes: 1 at the near plane, 0 at the far one and
  the sky.
- The DLSS branch's flush mask (`0x7ffffffff`, two 32-bit halves captured), and its chunk code: the writer's current
  chunk `{next +0x00, write +0x08, end +0x10, count +0x18}`, a new chunk from CmdChunkAlloc on the writer's allocator
  (`+0x00`) when 32 bytes do not fit (`DlssChunkAdvance`: one strategy for 26430625's interleaved code, one for the newer
  builds). The command header's type byte at `+2` (`cmd.header` in CmdExecute and the chunk code agree). Kiln's command
  is type `0xF1` (below `cmd.last` on no build: `0x2e`, then `0x30`), apart from the swap's `0xF0`.
- State byte 0 skips the upscaler dispatch. The caller still supplies the scene inputs (below).
Every value is the same on the four builds; `tools/sigport/tests/test_world_faces_depth.py` checks the addresses and that
the depth use is the call of DeclareUse with the depth's handle.

### Kept pictures of the world (1.0, client 27410447, static, nothing run)
What `native/services/ui/faces_depth.cpp` and `scene_picture.cpp` rely on (sigdb `client.d/scene-picture.json`, checked by
`native/services/ui/tests/scene_picture_sigdb_test.py`):
- `DeclareUse(ctx, &handle16, kind u8, &use u64)`: kind `7` is SHADER_READ_ONLY_OPTIMAL, kind `1` GENERAL. The FSR 3 branch
  declares the image its compute passes write with kind `1` and use bit 29 (`0x20000000`, a compute shader's write;
  `0x11c4c5`). Kiln declares its image the same way before its own compute copy, so the game's tracker makes the barrier
  before the copy and the one before the next pass that samples it.
- An image of the graph is `preview/ImageAllocate` (`0x1054a10`): createTextureWithMemory (`0x100abe0`) and a handle. Each image
  has its own memory, so the planner's shared memory of a frame's transient images has no part in it. Usage bits of the
  description: 1 copy from, 2 copy to, 4 sampled, 8 colour attachment, `0x10` and `0x20` depth, `0x40` storage.
- PassRecord returns early for state 0 (no upscaler), after Kiln's own link has run: a second view needs no upscaler.
- The scene draw (`0x12dd40`) writes the view state's matrices as its last act. Read before that they are the frame before's.
  At `0x13f7ea` it copies the camera of its input (4th argument, `+0x38`) to `+0xfc0`, then the view to `+0x1000`, the view
  without its place to `+0x1040`, the projection to `+0x1080`, the one with the temporal offset to `+0x10c0` and that offset
  to `+0x1100`. Near its start (`0x12f19e`) it reads them as the last frame's. So a stage inside the draw has to make this
  frame's view from the input, as the game does (`0xf8d880`: the rotation turned round, one over the scale, minus the 32.32
  place): `native/services/ui/mesh_camera.h`. This frame's offset lies on the draw's stack until PassRecord's third argument
  carries it in pixels at `+0` (2x/width, -2y/height in the matrix); its index is
  `+0xf68`, 0 to 63 (`0x11cad0`; the first of the three upscalers makes its own).
  Where it lies on the stack: below.
- The game's own scene depth is described at `0x14b8b0` to `0x14b958`: format 126 (D32), usage bits 4 and 2, and the word
  `0x0104` at description `+0x2d` (sigdb `client.d/view-target.json`).

### This frame's offset inside the scene draw (client 27410447, static, nothing run)
What models drawn before the upscaler read (`native/services/ui/mesh_device.h` `frame_offset`). Sigdb `@stages/WaterCall`,
`@stages/Jitter`, `@stages/JitterAgain` and the constants `stages/scene.scope` and `stages/scene.jitter`
(`client.d/frame-stages.json`, record of 27410447).
- SceneRender (`0x12dd40`) keeps the pair at `rbp+0x260`: two floats in render pixels, x right and y down, then at `+8` a
  byte that says there is one. `0x11cad0` writes it (call at `0x12e726`); with temporal drawing and the byte still 0,
  `0x120bc0` does (call at `0x12e75a`). The function takes the slot's address at no other place.
- With the byte set and temporal drawing on, `0x12ed38..0x12ee4d` moves this frame's projection by the pair, `2x/width` and
  `-2y/height` in clip space.
- The calls of the stages Kiln hooks inside the draw all take the same pass scope, `rbp+0x84f0`: PreWater `0x13c9cc`, the
  three VfxPass calls `0x13da59`, `0x13e252` and `0x13e3df`, GlowPre `0x13ed88`, PassRecord `0x13eef9`. So the pair lies at
  the scope `- 0x84f0 + 0x260` at every one of them. `0x13edf0` and `0x13edfa` copy it into PassRecord's third argument.
- The patterns give the same two numbers in the five older archived clients, which were not traced. On every client Kiln
  compares the pair a frame drew with against PassRecord's at BeforeAA and stops using it for an upscaler setting where one
  differs.
- The size of the upscaler's output pixel reaches the model's shader as the draw's first instance. The game's command 13
  is `vkCmdDraw` (dispatch slot `0x3b0`) with the packet's `+4`, `+8`, `+0xc` and `+0x10` as vertex count, instance count,
  first vertex and first instance: read in the five archived clients from 27054636 to 27410447.

### The frame's time stamps (client 27410447)
Sigdb `client.d/frame-stamps.json`; read by `native/services/ui/work_time.cpp`; static, nothing run.
- One query pool for the device (`device+0xc38`), 512 stamps a frame slot: 256 pairs. A command list's first stamp
  (`0xfec7b0`) takes the pair `[frame+0x274]` and counts it up, on the thread that records. From 256 on a list gets none and the
  game logs `out of frame time query pairs`. So the lists a drawing began are the pairs numbered between its start and end.
- BeginFrame (`0xfed2e0`) takes the pairs of the frame that used the slot last, reads them with `vkGetQueryPoolResults`
  (`0xff32e0`: pool handle `pool+0x18`, device `backend+0x798`, times the float at `backend+0xd10`), adds them up into
  `device+0xc30` and clears the stamps through `0x1031590`, which has that one caller.
- **The game's own sum is wrong above 128 lists.** Its read takes at most 256 values, 128 pairs, but the loop adds up every pair
  of the frame, so the rest comes from uninitialised memory of its stack. `device+0xc30` feeds dynamic resolution. Kiln reads the
  stamps itself, before they are cleared, and has no such limit.

### TAA and no anti-aliasing (kiln#520)

Static reading, no game run. Each archived client calls PassRecord at the same point in renderView even with
upscaling off (26430625 at `0x13d5ab`, 27054636 and 27063612 at `0x13ef99`, 27093864 at `0x13eea9`, 27234833 and
27410447 at `0x13eef9`). RVAs below are for 27410447.

- `0x13edf0..0x13eef9` builds the same third argument for every setting. State zero branches at `0x11bf88` to
  the return at `0x11c36f`. Kiln's after-link still sees the live pass context and inputs before the next effect.
- The lit colour at input +0x10 is the view's +0x140 (RGBA16 float, allocated at `0x14bc19..0x14bc2b`).
  `0x13ef1a..0x13ef38` uses that same image for subsequent processing when the upscaler is off. Only an active
  upscaler selects the +0x180 output. This is the world before the HUD, without the final display transform.
- Depth at +0x20 is the current visibility depth (`0x1363ce`, `0x1278a0`, view +0x120 or +0x130, D32 float
  at `0x14b921..0x14b958`) or the renderer's chosen R32 float depth (selection at `0x13ed9b..0x13ee49`,
  getter `0x1f1e30`, allocation `0x1ef98e..0x1ef9c6`). Both have sampled views. The FSR declarations of these
  two inputs at `0x11c406` and `0x11c459` give kind 7, use `0x8490`. The barrier executor at `0x1046fc2`
  translates layout 7 via `0x101be08[7]` and `0x101bd7c` to Vulkan layout 5 (SHADER_READ_ONLY_OPTIMAL).
  Kiln makes those declarations and flushes even when the game's dispatch did nothing.
- The optional jitter at +0/+8 is the pair used by the projection (`0x12e726..0x12e75a`, `0x12ed38..0x12ee4d`).
  With no upscaler the renderer can still supply Halton jitter for TAA. An absent pair gives zero. The same
  render rectangle (+0x70) and reversed-Z planes (+0x90/+0x94) apply.

## Latency
The client has no Reflex or Anti-Lag code and sets no latency markers (see "What the game ships"), so there is
nothing honest to read. Kiln shows no latency number.

## NVIDIA's own files (the driver's Wine copies in /usr/lib/nvidia/wine/, read only)
`_nvngx.dll`'s five exports Kiln hooks start with ordinary prologues (no false "already patched"). `nvngx.dll` there is
a wrapper whose exports are NOP sleds and a stub jumping into `_nvngx.dll`: the game's order (`_nvngx.dll` first) and
Kiln's are the same. A jump at an export's entry into the core itself (a thunk) counts as NVIDIA's own code; one into
another module, or one Kiln cannot follow, as another tool's hook. `nvngx_dlssg.dll` (DLSS frame generation) ships
there too.

## Other NGX hookers
OptiScaler (as a proxy DLL), DLSSTweaks (`dlsstweaks.ini`), a DLSS frame generation mod with Streamline
(`EnshroudedVKFG.ini`, a `Streamline/` folder) or an `nvngx.dll` in the game folder all sit at these same points. Kiln
steps aside for them, and also when the core's exports are already patched when it loads (the first instruction a jump).
