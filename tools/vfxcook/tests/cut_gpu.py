#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""A material's KILN_CUT function cuts the same hole in the game's depth, G-buffer and shadow passes, on a real GPU, headless. The shaders are built,
cooked, linked and grafted by Kiln's own tools (docs/re/shader-cut-and-pictures.md).

    python3 tools/vfxcook/tests/cut_gpu.py [--device NAME] [--part own|holes|bent|eye ...] [--pass 0..4] [--cost | --flicker [--rounds N]]

Needs the game installed (KILN_GAME, read only), glslangValidator, glslc, spirv-val, numpy and a Vulkan device. Everything that draws is the game's own:
vertex shader, fragment shader, pipeline layout and record formats; the mesh (a sheet of 32 x 32 squares, straight or bent by two bones) is made here.
  1. The game's own materials that cut (a sample, with their real albedo), dissolving, half transparent and with vertex alpha: the grafted shaders draw
     them bit for bit as the unchanged ones, in all four depth shaders and the shadow shader.
  2. A cut by UV, by model position and by a picture of the material's own, at several times: the hole is where the function says (worked out again on
     the CPU), and the depth and the shadow pass agree on every pixel, on the straight and on the bent sheet. A material's uvScale changes nothing.
     A cut without an end ends, and one that answers with no number cuts nothing.
  3. The shadow pass's own vertex shader hands on the posed position: without the change to it, a hole by position is somewhere else on a bent model.
  4. The G-buffer pass after it (depth test Equal), the game's own shader and the one with Kiln's graft, draws the sheet up to the hole's edge and
     the wall behind it in the hole. With the graft the game hears that a picture is wanted which only the cut reads.
A picture is what most of its draws agree on (settled()).
  --part does only the parts named, so that several short runs can share the work: own (1), holes (2), bent (3), eye (4). --pass N takes only the Nth of
  the five fragment shaders in part 1 and in --cost: the four of the depth pass, then the shadow's.
  --cost draws no checks: it times the unchanged and the grafted shaders in turns.
  --flicker draws no checks either: it counts how often the shadow pass doesn't draw the same picture three times in a row, with the game's shader and
  the grafted one, each without a colour target (as in the game) and with one. AMD's chip in the test PC (RADV), with one: 0.8 % and 1.3 %. An RX 6900 XT
  under Windows: none, both ways.
Exit code 0 means every check held.
"""
import argparse
import ctypes
import json
import math
import os
import statistics
import struct
import subprocess
import sys
import tempfile
from pathlib import Path
from time import monotonic

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
SHADERS = ROOT / "native" / "services" / "vfx" / "shaders"
sys.path[:0] = [str(HERE), str(SHADERS / "test")]
ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument("--device", default="NVIDIA")
ap.add_argument("--part", action="append", choices=("own", "holes", "bent", "eye"))
ap.add_argument("--pass", dest="only", type=int, choices=range(5))
ap.add_argument("--cost", action="store_true")
ap.add_argument("--flicker", action="store_true")
ap.add_argument("--rounds", type=int, default=2)
args = ap.parse_args()
parts = () if args.cost or args.flicker else tuple(args.part or ("own", "holes", "bent", "eye"))
started = monotonic()
KILN_OUT = Path(os.environ.get("KILN_OUT", Path(tempfile.gettempdir()) / "kiln-vfx-gpu"))
import hosts  # noqa: E402

hosts.build("vfxgpu", KILN_OUT)

import numpy as np  # noqa: E402

import gpu  # noqa: E402
from kfc import material as checks  # noqa: E402
from test_vfxcook import Mod, cook, png, run  # noqa: E402

SIZE = 512
D32, R32, BC = 126, 98, {"BC1_RGB_unorm_block": (131, 8), "BC1_RGB_srgb_block": (132, 8), "BC4_unorm_block": (139, 8), "BC5_unorm_block": (141, 16),
                         "BC7_unorm_block": (145, 16), "BC7_srgb_block": (146, 16)}
GBUFFER = [(43, 4), (64, 4), (41, 4), (98, 4), (78, 4), (9, 1)]
RENDERER = "renderer/renderer.gpc"
SHADER = """#include "kiln_solid.hlsl"
float cut(KilnCutContext c) { %s }
#define KILN_CUT cut
#include "kiln_solid_main.hlsl"
"""
SHADERS_OF = {   # below 0 there is nothing
    "burn": "return 1.0f - c.c0.x * c.time + 0.05f * sin(c.uv.x * 25.0f) - c.uv.y;",
    "rings": "return frac(length(c.modelPosition - 0.5f) * c.c0.x - c.time * 0.5f) - 0.4f;",
    "picture": "return 0.5f - kiln_picture(2u, c.uv * 2.0f + float2(0.0f, c.time * 0.25f)).r;",
    "no_end": "float x = 0.0f; [loop] while (x > -1.0f) { x += 1.0f; } return -x;",
    "no_number": "return asfloat(0x7fc00000u + uint(c.time)) - c.uv.y;",
}
SHOW_VS = """#version 450
void main() { gl_Position = vec4(gl_VertexIndex == 1 ? 3.0 : -1.0, gl_VertexIndex == 2 ? 3.0 : -1.0, 0.0, 1.0); }"""
SHOW_FS = """#version 450
layout(set = 0, binding = 0) uniform texture2D t;
layout(set = 0, binding = 1) uniform sampler s;
layout(location = 0) out uint o;
void main() { o = floatBitsToUint(texelFetch(sampler2D(t, s), ivec2(gl_FragCoord.xy), 0).r); }"""
failures = 0


def check(what, ok, detail=""):
    global failures
    print(f"{'PASS' if ok else 'FAIL'} {what}" + (f": {detail}" if detail else ""), flush=True)
    failures += not ok


tmp = Path(tempfile.mkdtemp(prefix="kiln-cut-gpu-"))


def glsl(text, stage):
    (tmp / "s.glsl").write_text(text)
    subprocess.run(["glslc", "--target-env=vulkan1.2", f"-fshader-stage={stage}", str(tmp / "s.glsl"), "-o", str(tmp / "s.spv")], check=True)
    return (tmp / "s.spv").read_bytes()


def cooked():
    """The shaders through Kiln's build and cook: ({material: its 244 bytes}, linked cut module, linked look module)."""
    mod = tmp / "hooks"
    (mod / "surfaces").mkdir(parents=True)
    for n, body in SHADERS_OF.items():
        (mod / "surfaces" / f"{n}.hlsl").write_text(SHADER % body)
    built = json.loads(run("surface", "build", "--mod", str(mod), ok=(0,)).stdout)
    check("Kiln's own check takes the shaders", all(r["ok"] and r["cuts"] for r in built), str([r.get("problem") for r in built if not r["ok"]]))
    files = {f"s/{n}.spv": (mod / "surfaces" / "build" / f"{n}.spv").read_bytes() for n in SHADERS_OF} | {"p.png": png(8, 8)}
    kind = {"kind": "cutout", "tint": "#ffffff"}
    own = {n: {**kind, "shader": f"s/{n}.spv", "shaderConstants": [{"burn": 0.2, "rings": 4.0}.get(n, 0.0)], **({"pictures": ["p.png"] * 3} if n == "picture" else {})}
           for n in SHADERS_OF}
    doc = {"whole": kind, **own, "burn scaled": {**own["burn"], "uvScale": [3.0, 0.7]}, "picture scaled": {**own["picture"], "uvScale": [0.3, 5.0]}}
    (tmp / "gen").mkdir()
    c = cook(Mod(str(tmp / "gen"), "cut-gpu", None, raw_doc=json.dumps({"format": 1, "materials": {k.replace(" ", "_"): v for k, v in doc.items()}}), files=files), tmp=str(tmp / "gen"))
    check("Kiln's cook takes the materials", not c.report["errors"] and not c.report["warnings"], str(c.report["errors"] + c.report["warnings"]))
    records = {m["name"].replace("_", " ") if m["name"].endswith("scaled") else m["name"]: bytes(checks.block_bytes(c.decoded(m["guid"], "keen::RenderMaterialResource")))
               for m in c.report["materials"]}
    return records, c.out / "cooked" / "solid_cut.spv", c.out / "cooked" / "solid_surface.spv"


def grafted(code, module, what):
    (tmp / "g.spv").write_bytes(code)
    r = json.loads(run("surface", "graft", str(tmp / "g.spv"), str(module), "--out", str(tmp / "g.out.spv"), ok=(0, 1)).stdout)
    check(f"{what}: Kiln's graft", r["verdict"] == "grafted" and "noPictures" not in r, r["why"])
    return validated((tmp / "g.out.spv").read_bytes(), what)


def validated(code, what):
    (tmp / "v.spv").write_bytes(code)
    p = subprocess.run(["spirv-val", "--target-env", "vulkan1.3", "--scalar-block-layout", str(tmp / "v.spv")], capture_output=True, text=True)
    check(f"{what}: spirv-val", p.returncode == 0, p.stderr.strip()[:300])
    return code


# ---- the mesh and the view, in the game's formats --------------------------------------------------------------------------------------------------
N = 33
VERTICES = N * N


def mesh_blob():
    """Position 3 x 21 bits, normal, tangent, colour, UV, each in its own run (docs/re/models.md), then bones: 4 bytes of index, 4 of weight."""
    y, x = np.mgrid[0:N, 0:N].reshape(2, -1) / (N - 1.0)
    q = [np.round(v * 2097151).astype(np.uint64) for v in (x, y, 0.5 + 0.0 * x)]
    p0, p1 = (q[0] << 11 | q[1] >> 10) & 0xFFFFFFFF, ((q[1] & 0x3FF) << 21 | q[2]) & 0xFFFFFFFF
    pos = np.stack([p0, p1], 1).astype("<u4")
    normal = np.full(VERTICES, (-511 & 0x3FF) << 20, "<u4")            # (0, 0, -1), 10 bits each
    tangent = np.full(VERTICES, 511, "<u4")
    colour = np.full(VERTICES, 0xC0FFFFFF, "<u4")                      # alpha 0.75
    uv = np.stack([x, y], 1).astype("<f2")
    weight = np.round(np.clip(y * 1.6 - 0.3, 0, 1) * 255).astype(np.uint32)
    bones = np.stack([np.full(VERTICES, 0x0100, "<u4"), (255 - weight) | weight << 8], 1).astype("<u4")
    blob = b"".join(a.tobytes() for a in (pos, normal, tangent, colour, uv))
    assert len(blob) == VERTICES * 24
    a = (np.arange(N - 1)[:, None] * N + np.arange(N - 1)[None]).ravel()
    index = np.stack([a, a + 1, a + N, a + 1, a + N + 1, a + N], 1).astype("<u4")
    return blob, bones.tobytes(), index.tobytes()


CAMERA = (10, 20, 30)


def ortho(yaw=0.0, half=0.75):
    """Rows of the matrix a pass turns camera-centred metres into clip space with: looking along +z at (0.5, 0.5, 2), reverse Z."""
    c, s = math.cos(yaw), math.sin(yaw)
    right, ahead = (c, 0.0, -s), (s, 0.0, c)
    centre = (0.5, 0.5, 2.0)

    def row(d, k, add):
        return (*(x * k for x in d), add - k * sum(a * b for a, b in zip(d, centre)))
    return row(right, 1 / half, 0.0), row((0, 1, 0), 1 / half, 0.0), row(ahead, -0.25, 0.5), (0.0, 0.0, 0.0, 1.0)


def perspective(yaw):
    a, b, c, _ = ortho(yaw)
    ahead = tuple(-4 * k for k in c[:3])
    w = (*ahead, 2.5 - sum(p * q for p, q in zip(ahead, (0.5, 0.5, 2.0))))
    return tuple(2.2 * k for k in a), tuple(2.2 * k for k in b), (0.0, 0.0, 0.0, 0.1), w


# ---- the device ------------------------------------------------------------------------------------------------------------------------------------
dev = gpu.Gpu(args.device)
lib = dev.lib
I, D, F, P = ctypes.c_int, ctypes.c_double, ctypes.c_float, ctypes.POINTER
lib.vg_graphics_pipeline.argtypes = [I, ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p, ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p, I, P(I), P(I), I, I, I, I, I, P(D)]
lib.vg_image_bc.argtypes = [ctypes.c_uint32, ctypes.c_uint32, I, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_char_p, ctypes.c_uint64]
lib.vg_image.argtypes = [ctypes.c_uint32, ctypes.c_uint32, ctypes.c_uint32, I, ctypes.c_uint32, I, ctypes.c_char_p]
lib.vg_cmd_pass_begin.argtypes = [I, P(I), I, I, P(F)]
lib.vg_cmd_draw_indexed.argtypes = [I, I, I, ctypes.c_uint32, ctypes.c_uint32]
lib.vg_cmd_draw_indexed_from.argtypes = [I, I, I, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_uint32]
gpc = gpu.GpcLayouts()
blob = gpc.code_blob(RENDERER)
raster = {p["name"]: p for p in gpc.gpc[RENDERER]["rasterPipelines"]}


def game_shader(pipeline, stage, variant=0):
    r = raster[pipeline][stage]["variants"][variant]["strippedCode"]["range"]
    return blob[r["start"]:r["start"] + r["count"]]


VERT, FRAG = "vsShaderCode", "fsShaderCode"
layouts = {k: gpc.build(dev, RENDERER, n, 0)[:2] for k, n in
           (("depth", "PbrModelRfxDepthPrepassPipelineLayout"), ("shadow", "PbrModelRfxShadowPassPipelineLayout"), ("gbuffer", "PbrModelRfxGBufferPipelineLayout"))}
show_layout = dev.layout([[(2, 1, 1), (0, 1, 1)]], 0)
dev.ok(lib.vg_bind_sampler(show_layout, 0, 1, 0), "sampler")

# ---- buffers: one of each, bound in all three passes ------------------------------------------------------------------------------------------------
MAX_MATERIALS, MAX_INSTANCES = 128, 32
view = {}


def buffer(name, size, only=None):
    bid, v = dev.buffer(size)
    for k, (lid, names) in layouts.items():
        if name in names and only in (None, k):
            dev.ok(lib.vg_bind_buffer(lid, names[name][0], names[name][1], bid), name)
    view[only or name] = v
    return v


vertex, bones, index = mesh_blob()
buffer("g_modelMeshData", len(vertex) + len(bones))[:] = vertex + bones
for nm, sz in (("g_rfxMaterials", 244 * MAX_MATERIALS), ("g_meshDrawData", 80 * 2 * MAX_MATERIALS), ("g_instanceData", 128 * MAX_INSTANCES), ("g_prevInstanceData", 128 * MAX_INSTANCES),
               ("g_culledInstanceData", 8 * MAX_INSTANCES), ("g_culledMeshlets", 8 * MAX_INSTANCES), ("g_skinMatrixBuffer", 48 * 4), ("g_prevSkinMatrixBuffer", 48 * 4),
               ("g_foliageAnimationShaderParameters", 24), ("g_textureFeedbackConstants", 256), ("g_textureFeedbackBuffer", 1 << 16), ("g_dynamicWetnessData", 256)):
    buffer(nm, sz)
for k in layouts:
    buffer("g_constants", 1024, only=k)
index_id, v = dev.buffer(len(index))
v[:] = index
for lid, names in layouts.values():
    s, b, _, count, _ = names["g_rfxSamplers"]
    for e in range(max(count, 1)):
        dev.ok(lib.vg_bind_sampler_repeat(lid, s, b, e), "sampler")

# two bones: the first at rest, the second turns the upper part about x at y = 0.5
a = math.radians(55)
rows = [(1, 0, 0, 0), (0, 1, 0, 0), (0, 0, 1, 0), (1, 0, 0, 0), (0, math.cos(a), -math.sin(a), 0.5 - 0.5 * math.cos(a) + 0.5 * math.sin(a)),
        (0, math.sin(a), math.cos(a), 0.5 - 0.5 * math.sin(a) - 0.5 * math.cos(a))]
for nm in ("g_skinMatrixBuffer", "g_prevSkinMatrixBuffer"):
    view[nm][48:48 * 3] = struct.pack("<24f", *(k for r in rows for k in r))   # skinMatrixOffset 0 means none, so they start at 1

next_texture = 1


def bind_texture(t):
    global next_texture
    for lid, _ in layouts.values():
        dev.ok(lib.vg_bind_image(lid, 4, 0, next_texture, t), "bindless")
    next_texture += 1
    return next_texture - 1


def noise_picture():
    """64 x 64 grey blocks, a full chain; the CPU's copy of level 0."""
    rng = np.random.default_rng(7)
    small = rng.integers(0, 2, (8, 8)).repeat(8, 0).repeat(8, 1).astype(np.uint8) * 255
    return dev.ok(lib.vg_image(64, 64, 1, 37, 4, 0, np.stack([small] * 4, 2).tobytes()), "noise"), small


materials = {}


def add_material(name, block):
    k = len(materials)
    materials[name] = k
    view["g_rfxMaterials"][244 * k:244 * (k + 1)] = bytes(block)
    for bent in (0, 1):   # mesh 2k: straight, 2k + 1: with bones
        view["g_meshDrawData"][80 * (2 * k + bent):80 * (2 * k + bent + 1)] = struct.pack(
            "<3fI3f13I", *(1 / 2097151,) * 3, k, 0.0, 0.0, 0.0, 0, 0, len(index) // 4, 0, VERTICES, len(vertex) if bent else 0xFFFFFFFF, 0, 0, 0, 0, 0, 0, 0)
    return k


def place(slot, name, bent=False, at=(0.0, 0.0, 2.0), scale=1.0, transparency=0.0, dissolve=1.0, sphere=(0.5, 0.5, 0.0, 0.0)):
    position = [round((c + k) * 131072) & 0xFFFFFFFF for c, k in zip(CAMERA, at)]
    data = struct.pack("<3If4f4I4f2I2I4I3I5I", *position, scale, 0.0, 0.0, 0.0, 1.0, 0xFFFFFFFF, 0, round(transparency * 255) << 24, 0xFFFFFF00, *sphere, 0, round(dissolve * 255),
                       0, 0, 0, 0, 0, 0, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 1 if bent else 0, 0, 0, 0, 0x5A)
    for b in ("g_instanceData", "g_prevInstanceData"):
        view[b][128 * slot:128 * (slot + 1)] = data
    for b in ("g_culledInstanceData", "g_culledMeshlets"):
        view[b][8 * slot:8 * (slot + 1)] = struct.pack("<2I", 2 * materials[name] + bent, slot)


def camera(kind, matrix, time):
    v = view[kind]
    v[:] = bytes(len(v))
    where = {"depth": (0x4C, 0x130, 0x150), "shadow": (0x4C, 0x100, 0x110), "gbuffer": (0xBC, 0x330, 0x350)}[kind]
    struct.pack_into("<f", v, where[0], time)
    struct.pack_into("<3i", v, where[1], *(c * 131072 for c in CAMERA))
    struct.pack_into("<16f", v, where[2], *(k for r in matrix for k in r))
    if kind == "gbuffer":
        struct.pack_into("<f", v, 0x240 + 20, 1.0)
        struct.pack_into("<3i", v, 0x340, *(c * 131072 for c in CAMERA))


def pipeline(kind, vs, fs, depth_compare=4, write=1, target=False):
    # The shadow pass has no colour target, in the game's own data too. target: with one that its shader never writes, as this test had it at first. Then
    # AMD's chip in the test PC drew a few pixels at a cut wrong in one picture of a hundred, with the game's unchanged shader as well. Whether the
    # target is why isn't known: --flicker counts both.
    formats = {"gbuffer": [f for f, _ in GBUFFER], "shadow": [R32] if target else []}.get(kind, [R32])
    ms = D()
    lid = show_layout if kind == "show" else layouts[kind][0]
    entry = (b"main", b"main") if kind == "show" else (b"vs_main", b"fs_main")
    return dev.ok(lib.vg_graphics_pipeline(lid, bytes(vs), len(vs), entry[0], bytes(fs), len(fs), entry[1], len(formats), (I * len(formats))(*formats),
                                           (I * (5 * len(formats)))(), 0 if kind == "show" else D32, depth_compare, write, 0, 0, ctypes.byref(ms)), f"{kind} pipeline")


mask, bits = (dev.ok(lib.vg_image(SIZE, SIZE, 1, R32, 4, 1, None), "target") for _ in range(2))
depth = dev.ok(lib.vg_image(SIZE, SIZE, 1, D32, 4, 4, None), "depth")
targets = [dev.ok(lib.vg_image(SIZE, SIZE, 1, f, b, 1, None), "target") for f, b in GBUFFER]


def read_buffer(size):
    i = dev.ok(lib.vg_buffer_readback(ctypes.c_uint64(size)), "buffer")
    return i, memoryview((ctypes.c_char * size).from_address(lib.vg_buffer_map(i))).cast("B")


back = [read_buffer(SIZE * SIZE * 4) for _ in range(3)]
dev.ok(lib.vg_bind_image(show_layout, 0, 0, 0, depth), "show")
show = pipeline("show", glsl(SHOW_VS, "vertex"), glsl(SHOW_FS, "fragment"))
ZERO = (F * 4)(0, 0, 0, 0)


def one(*x):
    return (I * len(x))(*x)


def draw(kind, pipe, instances, after=None, target=False):
    """The pass alone, or with the game's G-buffer pass behind it. Returns (group mask, depth bits[, albedo]). One draw for each instance:
    the picture index in the game's G-buffer shader isn't marked NonUniform, so two materials in one draw give wrong pixels on AMD."""
    dev.begin()
    if after:
        lib.vg_cmd_pass_begin(len(targets), one(*targets), -1, 0, ZERO)
        lib.vg_cmd_pass_end()
    lib.vg_cmd_pass_begin(0 if kind == "shadow" and not target else 1, one(mask), depth, 0, ZERO)
    for n in range(instances):
        lib.vg_cmd_draw_indexed_from(pipe, layouts[kind][0], index_id, len(index) // 4, 1, n)
    lib.vg_cmd_pass_end()
    if after:
        lib.vg_cmd_pass_begin(len(targets), one(*targets), depth, 1, ZERO)
        for n in range(instances):
            lib.vg_cmd_draw_indexed_from(after, layouts["gbuffer"][0], index_id, len(index) // 4, 1, n)
        lib.vg_cmd_pass_end()
        lib.vg_cmd_copy_image(targets[0], back[2][0])
    lib.vg_cmd_sample(depth)
    lib.vg_cmd_pass_begin(1, one(bits), -1, 0, ZERO)
    lib.vg_cmd_draw(show, show_layout, 3, 1, 0, 0)
    lib.vg_cmd_pass_end()
    lib.vg_cmd_copy_image(mask, back[0][0])
    lib.vg_cmd_copy_image(bits, back[1][0])
    dev.submit()
    out = [np.frombuffer(bytes(b[1]), "<u4").reshape(SIZE, SIZE) for b in back[:3 if after else 2]]
    if kind == "shadow":
        out[0] = np.zeros_like(out[0])   # that pass writes no colour
    return out


def same(a, b):
    return all(np.array_equal(x, y) for x, y in zip(a, b))


RESTLESS = {}   # (part, unchanged / grafted) -> [pictures, pictures that didn't repeat, most pixels that changed]
part = "part 1, the same pictures for both"


def settled(kind, pipe, instances, after=None):
    """The picture most draws agree on, pixel by pixel. AMD's chip in the test PC now and then draws a small blob of cut pixels wrong, with the game's
    unchanged shaders too: the last lines of the output count it."""
    runs = [draw(kind, pipe, instances, after) for _ in range(3)]
    count = RESTLESS.setdefault((part, "unchanged" if pipe in stock.values() else "grafted"), [0, 0, 0])
    count[0] += 1
    if same(runs[0], runs[1]) and same(runs[0], runs[2]):
        return runs[0]
    runs += [draw(kind, pipe, instances, after) for _ in range(12)]
    usual = [np.sort(np.stack(layer), 0)[7] for layer in zip(*runs)]
    count[1] += 1
    count[2] = max(count[2], *(int((r[1] != usual[1]).sum()) for r in runs))
    return usual


# ---- the shaders -----------------------------------------------------------------------------------------------------------------------------------
records, CUT, LOOK = cooked()
passes = []   # name, kind, vertex shader, vertex shader with the bind position, fragment shader, grafted
depth_vs = game_shader("Model_Visibility_Discard_GpuCulling2_Instanced", VERT)
for cut in ("Discard", "HashedAlpha"):
    for route in ("Instanced", "Meshlet"):
        fs = game_shader(f"Model_Visibility_{cut}_GpuCulling2_{route}", FRAG)
        passes.append((f"depth {cut} {route}", "depth", depth_vs, depth_vs, fs, grafted(fs, CUT, f"depth {cut} {route}")))
shadow_vs, shadow_fs = (game_shader("Model_Shadow_Discard_GpuCulling2_Instanced", s) for s in (VERT, FRAG))
fixed_vs = grafted(shadow_vs, CUT, "shadow vertex shader")
for route, stage in (("Meshlet", "msShaderCode"), ("MeshletEmulation_Instanced", VERT)):
    grafted(game_shader(f"Model_Shadow_Discard_GpuCulling2_{route}", stage), CUT, f"shadow {route} geometry shader")
passes.append(("shadow", "shadow", shadow_vs, fixed_vs, shadow_fs, grafted(shadow_fs, CUT, "shadow")))
stock = {n: pipeline(k, vs, fs) for n, k, vs, _, fs, _ in passes}
graft = {n: pipeline(k, vs2, g) for n, k, _, vs2, _, g in passes}
posed_shadow = pipeline("shadow", shadow_vs, passes[-1][5])
gbuffer_vs, gbuffer_fs = (game_shader("Model_GBuffer_GpuCulling2_Instanced", s) for s in (VERT, FRAG))
gbuffers = {"the game's": pipeline("gbuffer", gbuffer_vs, gbuffer_fs, 2, 0), "Kiln's": pipeline("gbuffer", gbuffer_vs, grafted(gbuffer_fs, LOOK, "G-buffer"), 2, 0)}

# ---- materials: the game's own that cut, then ours ----------------------------------------------------------------------------------------------------
MATERIAL = gpc.types.get("keen::RenderMaterialResource")["hash"]
own, per_kind = [], {}
for key in sorted(gpc.kfc.resources_of_type(MATERIAL), key=str):
    v = gpc.dec.decode(MATERIAL, gpc.kfc.read(key))
    albedo = next((i["texture"] for i in v["images"] if i["dataOffset"] == 0x14), None)
    if v["effectId"] != "Pbr" or "AlphaTested" not in v["flags"] or not albedo or albedo["width"] > 1024 or albedo["format"] not in BC:
        continue
    kind = (tuple(sorted(v["flags"])), albedo["format"])
    per_kind[kind] = per_kind.get(kind, 0) + 1
    if per_kind[kind] <= 5 and len(own) < 40:
        own.append((v["debugName"], v, albedo, kind))
print(f"{len(own)} of the game's materials: {len({k for *_, k in own})} kinds of flags and format", flush=True)
for name, v, albedo, _ in own:
    h = albedo["content"]["hash"]
    data = gpc.kfc.read_content(gpc.CH(h["size"], h["hash0"], h["hash1"], h["hash2"]))
    fmt, unit = BC[albedo["format"]]
    t = dev.ok(lib.vg_image_bc(albedo["width"], albedo["height"], fmt, albedo["levelCount"], unit, data, len(data)), "albedo")
    block = bytearray(checks.block_bytes(v))
    assert len(block) == 244
    struct.pack_into("<I", block, 0x14, bind_texture(t))
    add_material(name, block)
noise3 = np.random.default_rng(3).integers(0, 256, (16, 16, 16), np.uint8)
volume = dev.ok(lib.vg_image(16, 16, 16, 9, 1, 0, noise3.tobytes()), "noise volume")
for lid, names in layouts.values():
    for e in range(names["g_renderNoiseMaps"][3]):
        dev.ok(lib.vg_bind_image(lid, *names["g_renderNoiseMaps"][:2], e, volume), "noise volume")
noise_id, noise = noise_picture()
noise_slot = bind_texture(noise_id)
colours = {}
for name, rgb in (("blue", (40, 90, 220)), ("wall", (230, 200, 60))):
    t = dev.ok(lib.vg_image(4, 4, 1, 43, 4, 0, bytes((*rgb, 255)) * 16), name)
    colours[name] = bind_texture(t)


WISHES = 1000   # where the picture material's list of wanted size steps begins


def our_record(name, colour="blue", tag=None):
    """The cooked record with this harness's own pictures in it."""
    b = bytearray(records[name])
    struct.pack_into("<I", b, 0x14, colours[colour])
    if name.startswith("picture"):
        assert struct.unpack_from("<I", b, 0x28)[0] == 0   # picture 2: the second layer's emissive map
        struct.pack_into("<I", b, 0x28, noise_slot)
        struct.pack_into("<I", b, 0x68, WISHES)
    if tag is not None:
        flags, = struct.unpack_from("<I", b, 0xF0)
        struct.pack_into("<I", b, 0xF0, flags & ~(0x1FFF << 18) | tag << 18)
    return b


CUTS = ("burn", "rings", "picture")
add_material("wall", our_record("whole", "wall"))
add_material("unknown tag", our_record("whole", tag=77))
for n in records:
    add_material(n, our_record(n))

# ---- 1. what isn't ours ---------------------------------------------------------------------------------------------------------------------------
some = [p for n, p in enumerate(passes) if args.only in (None, n)]
states = [dict(), dict(transparency=0.3), dict(dissolve=0.6, sphere=(0.5, 0.5, 0.0, 1.2)), dict(dissolve=0.35, transparency=0.2, sphere=(0.2, 0.1, 0.0, 0.8))]
if "own" in parts:
    for name, kind, *_ in some:
        equal, drawn = True, 0
        for k, (material, *_) in enumerate(own):
            for s, state in enumerate(states):
                place(0, material, bent=bool((k + s) & 1), **state)
                camera(kind, (ortho(0.4), perspective(-0.3))[s & 1], 1.7)
                a, b = settled(kind, stock[name], 1), settled(kind, graft[name], 1)
                equal &= same(a, b)
                drawn += int((a[1] != 0).any())
        check(f"{name}: {len(own)} of the game's materials x {len(states)} states come out bit for bit", equal, f"{drawn} pictures with something in them")
        place(0, "unknown tag")
        camera(kind, ortho(), 0.0)
        check(f"{name}: a tag nobody owns cuts nothing", same(settled(kind, stock[name], 1), settled(kind, graft[name], 1)))

# ---- 2. the hole ----------------------------------------------------------------------------------------------------------------------------------


def expected(cut, time, x, y):
    """The function again, in double precision: (hole?, how far from its edge)."""
    cut = cut.split()[0]
    if cut == "burn":
        d = y - (1.0 - 0.2 * time + 0.05 * np.sin(x * 25.0))
        return d > 0, np.abs(d)
    if cut == "rings":
        v = np.sqrt((x - 0.5) ** 2 + (y - 0.5) ** 2) * 4.0 - time * 0.5
        f = v - np.floor(v)
        return f < 0.4, np.minimum(np.abs(f - 0.4), np.minimum(f, 1 - f)) / 4.0
    u, w = (x * 2.0) % 1.0, (y * 2.0 + time * 0.25) % 1.0
    cell = noise[np.minimum((w * 64).astype(int), 63), np.minimum((u * 64).astype(int), 63)]
    near = np.minimum(*(np.abs(k * 8 - np.round(k * 8)) for k in (u, w))) / 16.0
    return cell > 127, near


def sheet_xy(yaw, half=0.75):
    """Where on the straight sheet each pixel of an ortho view lands."""
    c, s = math.cos(yaw), math.sin(yaw)
    px = (np.arange(SIZE) + 0.5) / SIZE * 2 - 1
    x = px[None, :] * half
    y = px[:, None] * half
    # the sheet lies in the plane z = SHEET_Z; along the view (s, 0, c) from the point centre + x * right
    ex = 0.5 + (x * c) + s * ((x * s) + (SHEET_Z - 2.0)) / c
    return np.broadcast_to(ex, (SIZE, SIZE)), np.broadcast_to(0.5 + y, (SIZE, SIZE))


SHEET_Z = 2.0 + 0.5
part = "the holes"
if "holes" in parts:
    for cut in (*CUTS, "burn scaled", "picture scaled"):
        for time in (0.0, 1.3, 2.9) if cut in CUTS else (1.3,):
            place(0, cut)
            reference = {}
            for yaw in (0.0, 0.6):
                for name, kind, *_ in passes:
                    camera(kind, ortho(yaw), time)
                    got = settled(kind, graft[name], 1)[1]
                    full = None
                    place(0, "whole")
                    full = settled(kind, stock[name], 1)[1]
                    place(0, cut)
                    solid = full != 0
                    hole = solid & (got == 0)
                    kept = np.array_equal(got[solid & ~hole], full[solid & ~hole])
                    x, y = sheet_xy(yaw)
                    best = None
                    for flip in (False, True):   # the harness's viewport is upside down for these shaders or not
                        want, near = expected(cut, time, x, y[::-1] if flip else y)
                        clear = solid & (near > 0.006)
                        wrong = int((want != hole)[clear].sum())
                        best = min(best or (1 << 30, 0), (wrong, int(clear.sum())))
                    if name in ("depth Discard Instanced", "shadow") or best[0]:
                        check(f"{name}: '{cut}' at t={time}, turned {yaw}: the hole is where the function says", best[0] == 0 and kept,
                              f"{best[0]} wrong of {best[1]} pixels, {int(hole.sum())} in the hole")
                    reference.setdefault(yaw, []).append(hole)
                off = [int((reference[yaw][0] != h).sum()) for h in reference[yaw]]
                # the shadow pass gets a scaled UV scaled already and divides again: at the very edge the last bit may fall the other way
                check(f"'{cut}' at t={time}, turned {yaw}: all five shaders agree on every pixel{' but a few at the edge in the shadow' if 'scaled' in cut else ''}",
                      not any(off[:4]) and off[4] <= (8 if "scaled" in cut else 0), str(off))
    for cut, nothing in (("no_end", True), ("no_number", False)):
        place(0, cut)
        for name, kind, *_ in passes:
            camera(kind, ortho(), 1.3)
            got = settled(kind, graft[name], 1)[1]
            place(0, "whole")
            full = settled(kind, stock[name], 1)[1]
            place(0, cut)
            check(f"{name}: '{cut}' {'ends and leaves nothing' if nothing else 'cuts nothing'}", bool((full != 0).any()) and (not got.any() if nothing else np.array_equal(got, full)))

# ---- 3. the bent sheet, and what the shadow pass sees without the change
if "bent" in parts:
    for cut in CUTS:
        place(0, cut, bent=True)
        for kind in ("depth", "shadow"):
            camera(kind, perspective(0.35), 1.3)
        a = settled("depth", graft["depth Discard Instanced"], 1)[1]
        b = settled("shadow", graft["shadow"], 1)[1]
        c = settled("shadow", posed_shadow, 1)[1]
        place(0, "whole", bent=True)
        whole = [settled(k, stock[n], 1)[1] for k, n in (("depth", "depth Discard Instanced"), ("shadow", "shadow"))]
        solid = whole[0] != 0
        agree = np.array_equal(whole[0], whole[1])
        ha, hb, hc = (solid & (k == 0) for k in (a, b, c))
        check(f"bent, '{cut}': depth and shadow agree on every pixel", agree and np.array_equal(a, b), f"{int(ha.sum())} of {int(solid.sum())} pixels in the hole")
        print(f"  bent, '{cut}': with the shadow pass's own vertex shader {int((ha != hc).sum())} pixels differ", flush=True)
        if cut == "rings":
            check("bent, by position: the unchanged shadow vertex shader puts the hole elsewhere", int((ha != hc).sum()) > 1000)

# ---- 4. what the eye sees
if "eye" in parts:
    for (whose, gbuffer), cut in ((g, c) for g in gbuffers.items() for c in CUTS):
        for bent in (False, True):
            place(0, "wall", at=(-1.5, -1.5, 3.0), scale=4.0)
            place(1, cut, bent=bent)
            for kind in ("depth", "gbuffer"):
                camera(kind, perspective(0.35), 1.3)
            _, near, albedo = settled("depth", graft["depth Discard Instanced"], 2, after=gbuffer)
            place(1, "whole", bent=bent)
            _, before, solid_albedo = settled("depth", graft["depth Discard Instanced"], 2, after=gbuffer)
            place(1, "wall", at=(-1.5, -1.5, 3.0), scale=4.0)
            _, behind, _ = settled("depth", graft["depth Discard Instanced"], 1, after=gbuffer)
            sheet = before != behind
            hole = sheet & (near == behind)
            seen_colours = {int(k) & 0xFFFFFF for k in np.unique(albedo)}
            is_wall = (albedo & 0xFFFFFF) == (230 | 200 << 8 | 60 << 16)
            is_sheet = (albedo & 0xFFFFFF) == (40 | 90 << 8 | 220 << 16)
            check(f"'{cut}'{', bent' if bent else ''}: {whose} G-buffer shader shows the wall in the hole and the sheet around it",
                  bool(hole.any()) and is_wall[hole].all() and is_sheet[sheet & ~hole].all() and is_wall[~sheet & (behind != 0)].all(),
                  f"{int(hole.sum())} pixels of the hole, {int((sheet & ~hole).sum())} of the sheet, {len(seen_colours)} colours")
    wishes = view["g_textureFeedbackBuffer"]
    for whose, gbuffer in gbuffers.items():
        for cut in ("picture", "burn"):
            wishes[:] = bytes(len(wishes))
            place(0, cut)
            for kind in ("depth", "gbuffer"):
                camera(kind, ortho(), 1.3)
            draw("depth", graft["depth Discard Instanced"], 1, after=gbuffer)
            asked = any(bytes(wishes)[4 * WISHES : 4 * WISHES + 64])
            check(f"'{cut}', {whose} G-buffer shader: the picture only the cut reads is {'' if whose != "the game's" and cut == 'picture' else 'not '}asked for",
                  asked == (whose != "the game's" and cut == "picture"))

# ---- cost ---------------------------------------------------------------------------------------------------------------------------------------------
if args.cost:
    big, rounds, layers, draws = 2048, 9, MAX_INSTANCES, 8
    big_mask = dev.ok(lib.vg_image(big, big, 1, R32, 4, 1, None), "big")
    big_depth = dev.ok(lib.vg_image(big, big, 1, D32, 4, 4, None), "big depth")

    def full_screen():
        a, b, c, d = ortho(0.0, 0.5)
        return a, b, c, d

    def time_of(kind, pipe):
        dev.begin()
        lib.vg_cmd_pass_begin(0 if kind == "shadow" else 1, one(big_mask), big_depth, 0, ZERO)
        for _ in range(draws):
            lib.vg_cmd_draw_indexed(pipe, layouts[kind][0], index_id, len(index) // 4, layers)
        lib.vg_cmd_pass_end()
        return dev.submit()
    pixels = big * big * layers * draws
    for name, kind, vs, vs2, fs, g in some:
        pipes = [pipeline(kind, vs, fs, 7), pipeline(kind, vs2, g, 7), pipeline(kind, vs, fs, 7), pipeline(kind, vs2, g, 7)]   # depth test always: every layer is shaded
        for material in (own[0][0], "whole", "burn", "rings", "picture"):
            for k in range(layers):
                place(k, material, at=(0.0, 0.0, 2.0 - 0.01 * k))
            camera(kind, full_screen(), 1.3)
            t = [[] for _ in pipes]
            for r in range(rounds + 1):
                for k in range(len(pipes)) if r & 1 else reversed(range(len(pipes))):
                    ms = time_of(kind, pipes[k])
                    if r:
                        t[k].append(ms)
            before, after = (statistics.median(t[k] + t[k + 2]) for k in (0, 1))
            print(f"COST {name}, {'a game material' if material == own[0][0] else material}: {before:.2f} -> {after:.2f} ms for {pixels / 1e6:.0f}M pixels (each pipeline compiled twice: {' '.join(f'{statistics.median(x):.2f}' for x in t)}), "
                  f"{(after - before) * 1e6 / pixels * 2560 * 1440 / 1e3:+.1f} us for a full 2560x1440 screen", flush=True)

# ---- the shadow's restless pixels -----------------------------------------------------------------------------------------------------------------------
if args.flicker:
    _, _, vs, vs2, fs, g = passes[-1]
    ways = {(who, target): pipeline("shadow", v, f, target=target) for target in (False, True) for who, v, f in (("the game's shader", vs, fs), ("Kiln's graft", vs2, g))}
    count, cut_away = {w: [0, 0, 0] for w in ways}, 0
    for r in range(args.rounds):
        for k, (material, *_) in enumerate(own):
            for s, state in enumerate(states):
                camera("shadow", (ortho(0.4), perspective(-0.3))[s & 1], 1.7)
                place(0, "whole", bent=bool((k + s) & 1))
                whole = draw("shadow", ways[("the game's shader", False)], 1)[1]
                place(0, material, bent=bool((k + s) & 1), **state)
                if not r:   # a picture without a cut in it couldn't be restless
                    seen = draw("shadow", ways[("the game's shader", False)], 1)[1]
                    cut_away += bool(seen.any() and ((whole != 0) & (seen == 0)).any())
                for w in sorted(ways, key=str, reverse=bool((r + s) & 1)):
                    first, *more = (draw("shadow", ways[w], 1, target=w[1])[1] for _ in range(3))
                    off = max(int((first != m).sum()) for m in more)
                    count[w] = [count[w][0] + 1, count[w][1] + (off > 0), max(count[w][2], off)]
        print(f"FLICKER {cut_away} of the {len(own) * len(states)} pictures of a round show a surface with something cut out of it", flush=True)
        for (who, target), (pictures, restless, most) in count.items():   # after every round, for a run that is ended early
            print(f"FLICKER after round {r + 1}, shadow pass {'with' if target else 'without'} a colour target, {who}: {restless} of {pictures} pictures weren't the same "
                  f"three times in a row; the most pixels that changed: {most} of {SIZE * SIZE} ({monotonic() - started:.0f} s)", flush=True)

for (where, who), (pictures, restless, most) in RESTLESS.items():
    print(f"{where}, {who} shaders: {restless} of {pictures} pictures weren't the same three times in a row; the most pixels that changed: {most} of {SIZE * SIZE}", flush=True)
print(f"{'all checks held' if not failures else str(failures) + ' checks failed'} on {dev.info}, {monotonic() - started:.0f} s", flush=True)
lib.vg_shutdown()
import shutil  # noqa: E402

shutil.rmtree(tmp, ignore_errors=True)
sys.exit(1 if failures else 0)
