#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""A solid material's shader reads the mod's own pictures (pictures, kiln_picture) at places it works out itself, on a real GPU, headless.
The findings behind it: docs/re/shader-cut-and-pictures.md.

    python3 tools/vfxcook/tests/picture_gpu.py [--device NAME] [--variant 0..3] [--cost]

Needs the game installed (KILN_GAME, read only), glslangValidator, glslc, spirv-val, numpy and a Vulkan device. The cook, the check of the mod's shader, the
link and the graft into the game's four G-buffer shaders are Kiln's own. The pictures sit in the record's four map places of the second layer.
  1. Filled places and the functions that read them change no pixel of a material without a shader.
  2. A picture at a UV the shader made up (turned, scaled, scrolled) is where the CPU says.
  3. The size step is right for that UV, at every scale; with a footprint handed over also inside a branch, in a loop and across a seam.
  4. The game's list of wanted size steps gets the same step for that UV, by the game's own rule.
  5. A slot past the end, an empty slot and a loop without end stay inside the four pictures and come back.
  6. A slot that is another one in every pixel, and a material's own PNGs as the cook wrote them: all four channels, colours and numbers.
  --variant N does only the Nth of the four shaders, so that four short runs can share the work.
  --cost times a material without a shader with and without the picture functions, and a shader by its number of reads.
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

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
SHADERS = ROOT / "native" / "services" / "vfx" / "shaders"
sys.path[:0] = [str(HERE), str(SHADERS / "test")]
ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument("--device", default="NVIDIA")
ap.add_argument("--variant", type=int, choices=range(4))
ap.add_argument("--cost", action="store_true")
args = ap.parse_args()
KILN_OUT = Path(os.environ.get("KILN_OUT", Path(tempfile.gettempdir()) / "kiln-vfx-gpu"))
subprocess.run([str(SHADERS / "gpu" / "build.sh")], check=True, capture_output=True, env={**os.environ, "KILN_OUT": str(KILN_OUT)})

import numpy as np  # noqa: E402

import gpu  # noqa: E402
from kfc import material as checks  # noqa: E402
from test_vfxcook import Mod, cook, run  # noqa: E402

SIZE = 256
D32, R32 = 126, 98
BC = {"BC1_RGB_unorm_block": (131, 8), "BC4_unorm_block": (139, 8), "BC5_unorm_block": (141, 16), "BC7_unorm_block": (145, 16), "BC7_srgb_block": (146, 16)}
GBUFFER = [(43, 4), (64, 4), (41, 4), (98, 4), (78, 4), (9, 1)]
RENDERER = "renderer/renderer.gpc"
PLACES, WANTED, FLAGS = (0x18, 0x20, 0x28, 0x30), 0x68, 0xF0   # albedo, normal, emissive, params of the second layer; its list of wanted size steps
HOOK = """#include "kiln_solid.hlsl"
void pictures(inout KilnSolid s, KilnSolidContext c)
{
    float turn = c.c0.z;
    float2x2 r = float2x2(cos(turn), -sin(turn), sin(turn), cos(turn));
    float2 uv = mul(r, c.uv) * c.c0.y + float2(0.0f, c.time * c.c0.w);
    uint slot = (uint)c.c1.x;
    float4 v = kiln_picture(slot, uv);
    float2 size = float2(length(c.uvFootprint.xx), length(c.uvFootprint.yy)) * 0.70710678f * c.c0.y;
    if (c.c0.x == 1.0f) {                           // inside a branch, with the size handed over
        v = 0.0f;
        if (c.uv.x > 0.5f) v = kiln_picture(slot, uv, size);
    }
    if (c.c0.x == 2.0f) v = kiln_picture(slot, frac(uv), size);
    if (c.c0.x == 3.0f) v = kiln_picture(slot, frac(uv));
    if (c.c0.x == 4.0f) {                           // as many reads as c1.y says
        v = 0.0f;
        for (int i = 0; i < (int)c.c1.y; i++) v += kiln_picture(slot, uv + i * 0.37f, size);
        v /= max(c.c1.y, 1.0f);
    }
    if (c.c0.x == 5.0f) {                           // no end
        float x = 0.0f;
        [loop] while (x > -1.0f) { x += kiln_picture(slot, uv + x, size).r + 1.0f; }
        v = x > 0.0f ? 7.0f : 0.0f;
    }
    if (c.c0.x == 6.0f) v = kiln_picture((uint)(c.uv.x * 256.0f) & 3u, uv);   // four neighbours, four pictures
    s.color = 0.0f;
    s.emissive = c.c1.z == 1.0f ? v.aaa : v.rgb;
}
#define KILN_SOLID pictures
#include "kiln_solid_main.hlsl"
"""
PLAIN_HOOK = """#include "kiln_solid.hlsl"
void still(inout KilnSolid s, KilnSolidContext c) { s.emissive += c.c0.x; }
#define KILN_SOLID still
#include "kiln_solid_main.hlsl"
"""
OWN = [(200, 100, 50, 25), (30, 60, 120, 240)]   # the colours of the two PNGs a material brings itself
failures = 0


def check(what, ok, detail=""):
    global failures
    print(f"{'PASS' if ok else 'FAIL'} {what}" + (f": {detail}" if detail else ""), flush=True)
    failures += not ok


tmp = Path(tempfile.mkdtemp(prefix="kiln-picture-gpu-"))


def screen(debug):
    """A triangle over the whole target: UV 0..1, normals towards the camera. The debug shaders take a second number before the rest."""
    k = 2 if debug else 1
    out = "\n".join(f"layout(location = {n}) {'flat ' if n < k else ''}out {t} o{n};" for n, t in enumerate(
        ["uint"] * k + ["vec3", "vec3", "vec4", "vec4", "vec2", "vec4", "vec2", "vec3", "float"]))
    zero = "\n".join(f"o{n} = 0u;" for n in range(k))
    return f"""#version 450
{out}
void main() {{
    vec2 uv = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    gl_Position = vec4(uv * 2.0 - 1.0, 0.5, 1.0);
    {zero}
    o{k} = vec3(uv * 4.0 - 2.0, -3.0); o{k + 1} = vec3(0.0, 0.0, 1.0); o{k + 2} = vec4(1.0, 0.0, 0.0, 1.0); o{k + 3} = vec4(uv.x, 1.0, 1.0, 1.0);
    o{k + 4} = uv; o{k + 5} = vec4(uv * 2.0, 0.25, 1.0); o{k + 6} = vec2(0.0); o{k + 7} = vec3(0.0); o{k + 8} = 0.0;
}}"""


def glsl(text):
    (tmp / "s.vert").write_text(text)
    subprocess.run(["glslc", "--target-env=vulkan1.2", str(tmp / "s.vert"), "-o", str(tmp / "s.spv")], check=True)
    return (tmp / "s.spv").read_bytes()


def flat(level, blocks):
    """BC1 blocks of one colour: red says which size step it is, 3/31 for each."""
    return struct.pack("<HHI", level * 3 << 11, level * 3 << 11, 0) * blocks


def cooked():
    mod = tmp / "hook"
    (mod / "surfaces").mkdir(parents=True)
    (mod / "surfaces" / "pictures.hlsl").write_text(HOOK)
    (mod / "surfaces" / "still.hlsl").write_text(PLAIN_HOOK)
    built = json.loads(run("surface", "build", "--mod", str(mod), ok=(0,)).stdout)
    check("Kiln's own check takes the shader", all(r["ok"] for r in built), str([r.get("error") for r in built if not r["ok"]]))
    rng = np.random.default_rng(3)
    grain = rng.integers(0, 256, (64, 64, 4), np.uint8)
    (tmp / "gen").mkdir()
    files = {f"surfaces/build/{n}.spv": (mod / "surfaces" / "build" / f"{n}.spv").read_bytes() for n in ("pictures", "still")}
    files |= {f"own{n}.png": png(np.full((8, 8, 4), rgba, np.uint8)) for n, rgba in enumerate(OWN)}
    for name in ("albedo", "mr", "ao", "normal", "emissive"):
        files[f"{name}.png"] = png(np.where(np.arange(4) == 3, 255, grain // (1 if name != "normal" else 4) + (96 if name == "normal" else 0)).astype(np.uint8))
        grain = np.roll(grain, 5, 0)
    maps = {"albedo": "albedo.png", "metallicRoughness": "mr.png", "occlusion": "ao.png", "normal": "normal.png",
            "emissive": {"map": "emissive.png", "color": "#7fd4ff", "strength": 8, "exposure": 0.5}}
    plain = {"opaque": {"tint": "#336699", "roughness": 0.25, "metallic": 0.75}, "metal": {"kind": "metal", "tint": "#c0c0c0"}, "maps": maps,
             "dithered": {"kind": "dithered", "tint": "#994466"}, "skin": {"albedo": "albedo.png", "normal": "normal.png", "subsurface": True}}
    doc = {**plain, "layered": {**maps, "secondLayer": {"blend": "r", "tint": "#2050e0", "roughness": 0.25}},
           **{f"own{slot}{'a' * a}": {"tint": "#ffffff", "shader": "surfaces/build/pictures.spv", "shaderConstants": [0, 1, 0, 0, slot, 0, a],
                                            "pictures": ["own0.png", {"map": "own0.png", "color": False}, "own1.png", {"map": "own1.png", "color": False}]}
              for slot in range(4) for a in (0, 1)}}
    c = cook(Mod(str(tmp / "gen"), "picture-gpu", None, raw_doc=json.dumps({"format": 1, "materials": doc}), files=files), tmp=str(tmp / "gen"))
    assert not c.report["errors"], c.report["errors"]
    (tmp / "still").mkdir()
    still = cook(Mod(str(tmp / "still"), "picture-still", None, raw_doc=json.dumps({"format": 1, "materials": {"x": {"shader": "surfaces/build/still.spv"}}}),
                     files={"surfaces/build/still.spv": files["surfaces/build/still.spv"]}), tmp=str(tmp / "still"))
    return c, list(plain), list(doc), still.out / "cooked" / "solid_surface.spv"


def png(a):
    import zlib

    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d))
    h, w = a.shape[:2]
    rows = b"".join(b"\0" + a[y].tobytes() for y in range(h))
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b"")


c, PLAIN, names_of, STILL = cooked()
dev = gpu.Gpu(args.device)
lib = dev.lib
I, D, F, P = ctypes.c_int, ctypes.c_double, ctypes.c_float, ctypes.POINTER
lib.vg_graphics_pipeline.argtypes = [I, ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p, ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p, I, P(I), P(I), I, I, I, I, I, P(D)]
lib.vg_image_bc.argtypes = [ctypes.c_uint32, ctypes.c_uint32, I, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_char_p, ctypes.c_uint64]
lib.vg_image.argtypes = [ctypes.c_uint32, ctypes.c_uint32, ctypes.c_uint32, I, ctypes.c_uint32, I, ctypes.c_char_p]
lib.vg_cmd_render.argtypes = [I, P(I), I, I, I, I, I, ctypes.c_uint32, ctypes.c_uint32, P(F)]
gpc = gpu.GpcLayouts()
blob = gpc.code_blob(RENDERER)
layout, names, _, _ = gpc.build(dev, RENDERER, "PbrModelRfxGBufferPipelineLayout", 0)
view = {}
SLOTS = 64
for nm, size in (("g_textureFeedbackConstants", 256), ("g_textureFeedbackBuffer", 1 << 16), ("g_rfxMaterials", 244 * SLOTS), ("g_meshDrawData", 80 * SLOTS),
                 ("g_instanceData", 128), ("g_culledInstanceData", 8), ("g_culledMeshlets", 8), ("g_constants", 2048)):
    if nm in names:
        bid, view[nm] = dev.buffer(size)
        dev.ok(lib.vg_bind_buffer(layout, names[nm][0], names[nm][1], bid), nm)
struct.pack_into("<I", view["g_instanceData"], 0x20, 0xFFFFFFFF)
struct.pack_into("<I", view["g_instanceData"], 0x2C, 0xFFFFFF00)
struct.pack_into("<I", view["g_instanceData"], 0x44, 0xFF)
struct.pack_into("<f", view["g_constants"], 0x240 + 20, 1.0)
struct.pack_into("<f", view["g_textureFeedbackConstants"], 0, 8.0)   # mipLevelBias: with it, step 0 is a picture of 256 pixels
s, b, _, count, _ = names["g_rfxSamplers"]
for e in range(max(count, 1)):
    dev.ok(lib.vg_bind_sampler_repeat(layout, s, b, e), "sampler")

next_texture = 1


def bind_texture(t):
    global next_texture
    dev.ok(lib.vg_bind_image(layout, 4, 0, next_texture, dev.ok(t, "texture")), "bindless")
    next_texture += 1
    return next_texture - 1


def picture(levels, w=256):
    data = b"".join(levels)
    return bind_texture(lib.vg_image_bc(w, w, 131, len(levels), 8, data, len(data)))


STEPS = picture([flat(n, max(1, (256 >> n) // 4) ** 2) for n in range(9)])
CELLS = np.random.default_rng(11).integers(0, 2, (64, 64))   # 4 x 4 pixels each, black or white
CONTENT = picture([b"".join(struct.pack("<HHI", 0xFFFF * int(v), 0xFFFF * int(v), 0) for v in CELLS.ravel())])
FLAT = [picture([struct.pack("<HHI", c, c, 0) * 4096]) for c in (31 << 11, 63 << 5, 31, 0xFFFF)]   # red, green, blue, white
blocks, where = {}, {}


def add(name, block):
    k = where.setdefault(name, len(where))
    blocks[name] = bytes(block)
    view["g_rfxMaterials"][244 * k:244 * (k + 1)] = bytes(block)
    struct.pack_into("<I", view["g_meshDrawData"], 80 * k + 0xC, k)


def filled(block, *handles, wanted=1000):
    block = bytearray(block)
    for at, h in zip(PLACES, handles):
        struct.pack_into("<I", block, at, h)
    struct.pack_into("<I", block, WANTED, wanted)
    return block


for k, nm in enumerate(names_of):
    v = c.decoded(c.report["materials"][k]["guid"], "keen::RenderMaterialResource")
    block = bytearray(checks.block_bytes(v))
    for image in v["images"]:
        t = image["texture"]
        data = c.blob(t["content"]["hash"])
        fmt, size = BC[t["format"]]
        struct.pack_into("<I", block, image["dataOffset"], bind_texture(lib.vg_image_bc(t["width"], t["height"], fmt, t["levelCount"], size, data, len(data))))
    add(nm, block)
    if nm in PLAIN:
        assert all(struct.unpack_from("<I", block, at)[0] == 0 for at in (*PLACES, WANTED)), nm
        add(f"{nm} filled", filled(block, STEPS, CONTENT, STEPS, CONTENT))

index_id, index = dev.buffer(16)
index[:6] = struct.pack("<3H", 0, 1, 2)
indirect_id, indirect = dev.buffer(20)
targets = [dev.ok(lib.vg_image(SIZE, SIZE, 1, f, b, 1, None), "target") for f, b in GBUFFER]
depth = dev.ok(lib.vg_image(SIZE, SIZE, 1, D32, 4, 2, None), "depth")


def pipeline(vs, fs):
    n = len(GBUFFER)
    return dev.ok(lib.vg_graphics_pipeline(layout, vs, len(vs), b"main", fs, len(fs), b"fs_main", n, (I * n)(*[f for f, _ in GBUFFER]), (I * (5 * n))(), D32, 7, 0, 0, 1,
                                           ctypes.byref(D())), "pipeline")


def draw(pipe, name, to=None, layers=1):
    to = to or (targets, depth)
    for nm in ("g_culledInstanceData", "g_culledMeshlets"):
        if nm in view:
            struct.pack_into("<II", view[nm], 0, where[name], 0)
    indirect[:20] = struct.pack("<5I", 3, layers, 0, 0, 0)
    dev.begin()
    dev.ok(lib.vg_cmd_render(len(GBUFFER), (I * len(GBUFFER))(*to[0]), to[1], pipe, layout, index_id, indirect_id, 1, 20, (F * 4)()), "render")
    return dev.submit()


def pixels(pipe, name):
    draw(pipe, name)
    out = []
    for image, (_, size) in zip(targets, GBUFFER):
        a = (ctypes.c_uint8 * (SIZE * SIZE * size))()
        dev.ok(lib.vg_read_image(image, a), "read")
        out.append(bytes(a))
    return out


def glow(pipe, name):
    v = np.frombuffer(pixels(pipe, name)[3], "<u4").reshape(SIZE, SIZE)
    return np.stack([(v >> s & 511) * 2.0 ** ((v >> 27).astype(int) - 24) for s in (0, 9, 18)], 2)


def set_time(t):
    struct.pack_into("<f", view["g_constants"], 0xBC, t)


# ---- the shader's sixteen numbers live in the linked module: one material for each set of them ------------------------------------------------------
CASES = {"content": (0, 1.7, 0.6, 0.25, 1), "branch": (1, 4.0, 0.0, 0.0, 0), "seam sized": (2, 4.3, 0.0, 0.0, 0), "seam": (3, 4.3, 0.0, 0.0, 0),
         "loop": (4, 4.0, 0.0, 0.0, 0, 6), "no end": (5, 1.0, 0.0, 0.0, 0), "past the end": (0, 1.0, 0.0, 0.0, 4e9), "last": (0, 1.0, 0.0, 0.0, 3), "empty": (0, 1.0, 0.0, 0.0, 2), "mixed": (6, 1.0, 0.0, 0.0, 0),
         **{f"scale {k:g} turned {t:g}": (0, k, t, 0.0, 0) for k in (0.5, 1, 1.5, 2, 3, 4, 8, 16, 32, 100, 1000) for t in (0.0, 0.7)},
         **{f"{n} reads": (4, 1.0, 0.0, 0.0, 0, n) for n in (0, 1, 2, 4, 8, 16, 32, 64)}}
(tmp / "cases").mkdir()
base = {"tint": "#ffffff", "shader": "surfaces/build/pictures.spv"}
c2 = cook(Mod(str(tmp / "cases"), "picture-cases", None, raw_doc=json.dumps({"format": 1, "materials": {
    f"m{k}": {**base, "shaderConstants": [*v, *[0] * (8 - len(v))]} for k, v in enumerate(CASES.values())}}),
    files={"surfaces/build/pictures.spv": (tmp / "hook" / "surfaces" / "build" / "pictures.spv").read_bytes()}), tmp=str(tmp / "cases"))
assert not c2.report["errors"], c2.report["errors"]
for k, nm in enumerate(CASES):
    block = checks.block_bytes(c2.decoded(c2.report["materials"][k]["guid"], "keen::RenderMaterialResource"))
    add(nm, filled(block, *(FLAT if nm == "mixed" else (STEPS, CONTENT, 0, CONTENT))))
module = c2.out / "cooked" / "solid_surface.spv"

shaders = {}
for p in gpc.gpc[RENDERER]["rasterPipelines"]:
    if p["name"].startswith("Model_GBuffer_") and "GpuCulling2" in p["name"]:
        for n, variant in enumerate(p["fsShaderCode"]["variants"]):
            r = variant["strippedCode"]["range"]
            shaders.setdefault(blob[r["start"]:r["start"] + r["count"]], f"{p['name']}[v{n}]")
check("the game has its four G-buffer shaders", len(shaders) == 4)
VS = [glsl(screen(debug)) for debug in (0, 1)]


def debug_kind(code):
    """Whether its second input is a whole number as well (Flat): the debug kind."""
    w, i, marks = struct.unpack(f"<{len(code) // 4}I", code), 5, {}
    inputs = set()
    while i < len(w):
        n = w[i] >> 16
        if w[i] & 0xFFFF == 71:                                # OpDecorate
            marks.setdefault(w[i + 1], {})[w[i + 2]] = w[i + 3 : i + n]
        elif w[i] & 0xFFFF == 59 and w[i + 3] == 1:            # OpVariable, Input
            inputs.add(w[i + 2])
        i += n
    return any(14 in marks.get(v, {}) for v in inputs if marks.get(v, {}).get(30) == (1,))


def analytic(k):
    return max(0.0, min(8.0, math.log2(k)))


for stock, name in list(shaders.items())[slice(args.variant, None if args.variant is None else args.variant + 1)]:
    (tmp / "fs.spv").write_bytes(stock)
    grafts = []
    for what, mod, reads in (("without pictures", STILL, 0), ("with the pictures", module, 2), ("with the pictures of a second mod", c.out / "cooked" / "solid_surface.spv", 2)):
        report = json.loads(run("surface", "graft", str(tmp / "fs.spv"), str(mod), "--out", str(tmp / "grafted.spv"), ok=(0,)).stdout)
        check(f"{name}: Kiln's graft {what}", report["verdict"] == "grafted" and report["pictures"] == reads and "noPictures" not in report, str(report))
        grafts.append((tmp / "grafted.spv").read_bytes())
        p = subprocess.run(["spirv-val", "--target-env", "vulkan1.3", "--scalar-block-layout", str(tmp / "grafted.spv")], capture_output=True, text=True)
        check(f"{name}: spirv-val {what}", p.returncode == 0, p.stderr.strip()[:300])
    today, code, own = grafts
    vs = VS[debug_kind(stock)]
    game, kiln, full = (pipeline(vs, x) for x in (stock, today, code))
    set_time(0.0)

    if args.cost:
        big = 2048
        room = ([dev.ok(lib.vg_image(big, big, 1, f, b, 1, None), "target") for f, b in GBUFFER], dev.ok(lib.vg_image(big, big, 1, D32, 4, 2, None), "depth"))
        kiln2, full2 = pipeline(vs, today), pipeline(vs, code)

        def timed(pipes, nm, layers=64, rounds=6):
            t = [[] for _ in pipes]
            for r in range(rounds + 1):
                for k in range(len(pipes)) if r % 2 else reversed(range(len(pipes))):
                    ms = draw(pipes[k], nm, room, layers)
                    if r:
                        t[k].append(ms)
            return [statistics.median(x) * 1e3 / (big * big * layers) * 2560 * 1440 for x in t]   # us for a full 2560 x 1440 screen
        for nm in ("opaque", "maps", "layered"):
            t = timed([game, kiln, full, kiln2, full2], nm)
            print(f"COST {name} {nm}, us per 2560x1440 screen: game {t[0]:.1f}, Kiln's graft without pictures {t[1]:.1f} {t[3]:.1f}, with them {t[2]:.1f} {t[4]:.1f}", flush=True)
        t = [timed([full], f"{n} reads", 16, 4)[0] for n in (0, 1, 2, 4, 8, 16, 32, 64)]
        print(f"COST {name} a shader with 0, 1, 2, 4, 8, 16, 32, 64 reads, us: {' '.join(f'{x:.0f}' for x in t)}", flush=True)
        print(f"COST {name} a shader that loops without end, us: {timed([full], 'no end', 1, 3)[0]:.0f}", flush=True)
        continue

    # 1. Nothing changes without a shader
    for nm in (*PLAIN, "layered"):
        want = pixels(game, nm)
        check(f"{name}: '{nm}' bit for bit", want == pixels(full, nm))
        if nm in PLAIN:
            check(f"{name}: '{nm}' with four pictures in the free places, bit for bit in the game's own shader and the grafted one",
                  want == pixels(game, f"{nm} filled") == pixels(full, f"{nm} filled"))

    # 2. The picture is where the CPU says
    y, x = (np.mgrid[0:SIZE, 0:SIZE] + 0.5) / SIZE
    for t in (0.0, 1.3, 40.0):
        set_time(t)
        got = glow(full, "content")[..., 0]
        u, v = (math.cos(0.6) * x - math.sin(0.6) * y) * 1.7, (math.sin(0.6) * x + math.cos(0.6) * y) * 1.7 + t * 0.25
        cu, cv = (u % 1) * 64, (v % 1) * 64
        inside = (abs(cu % 1 - 0.5) < 0.35) & (abs(cv % 1 - 0.5) < 0.35)   # clear of the cells' blurred edges
        want = CELLS[cv.astype(int) % 64, cu.astype(int) % 64]
        wrong = int((abs(got - want) > 0.02)[inside].sum())
        check(f"{name}: a turned, scaled and scrolled picture at t = {t}", wrong == 0, f"{wrong} wrong of {int(inside.sum())} pixels")
    set_time(0.0)

    # 3. The size step
    middle = (slice(16, -16), slice(16, -16))
    for turned, room_for in ((0, 0.06), (0.7, 0.2)):   # how finely a card works the step out, and how it measures a slanted footprint, is its own
        worst, table = 0.0, []
        for k in (0.5, 1, 1.5, 2, 3, 4, 8, 16, 32, 100, 1000):
            got = glow(full, f"scale {k:g} turned {turned:g}")[..., 0][middle] * 31 / 3
            worst = max(worst, float(abs(got - analytic(k)).max()))
            table.append(f"{k:g}: {got.mean():.2f}")
        check(f"{name}: the right size step for a UV {'turned and ' if turned else ''}scaled by", worst <= room_for, f"off by {worst:.3f} at most; " + "; ".join(table))
    got = glow(full, "branch")[..., 0] * 31 / 3
    check(f"{name}: inside a branch with a footprint", abs(got[:, 129:] - 2).max() <= 0.02 and got[:, :127].max() == 0, f"{got[:, 129:].min():.2f}..{got[:, 129:].max():.2f}")
    got = glow(full, "loop")[..., 0] * 31 / 3
    check(f"{name}: six reads in a loop", abs(got - 2).max() <= 0.05, f"{got.min():.2f}..{got.max():.2f}")
    a, b = (glow(full, k)[..., 0] * 31 / 3 for k in ("seam", "seam sized"))
    check(f"{name}: across the seam of frac()", abs(b - analytic(4.3)).max() <= 0.06 and a.max() > 4, f"with a footprint {b.min():.2f}..{b.max():.2f}, without {a.min():.2f}..{a.max():.2f}")

    # 4. The game hears which size step is wanted
    wishes = view["g_textureFeedbackBuffer"]
    ok, seen = True, []
    for k in (0.5, 1, 2, 4, 16, 100, 1000):
        wishes[:] = bytes(len(wishes))
        pixels(full, f"scale {k:g} turned 0")
        marked = [n - 1000 for n, w in enumerate(struct.unpack(f"<{len(wishes) // 4}I", bytes(wishes))) if w and n >= 32]
        level = int(max(0.0, min(15.0, math.log2(k / 256) + 8)))
        ok &= marked in ([level], [level - 1, level], [level, level + 1], [level - 1])
        seen.append(f"{k:g}: {marked}")
    check(f"{name}: the wanted size steps", ok, "; ".join(seen))
    wishes[:] = bytes(len(wishes))
    pixels(full, "maps filled")
    pixels(game, "maps filled")
    check(f"{name}: without a shader the second list stays quiet", not any(bytes(wishes)[4000:4064]))

    # 5. Bad input
    check(f"{name}: a slot past the end is the last one", pixels(full, "past the end") == pixels(full, "last") and glow(full, "last").max() == 1)
    check(f"{name}: an empty slot reads 0", glow(full, "empty").max() == 0)
    got = glow(full, "no end")
    check(f"{name}: a loop without end comes back", np.isfinite(got).all() and got.max() == 7, f"{draw(full, 'no end'):.3f} ms for 256 x 256")

    # 6. Any slot in any pixel, and the material's own PNGs
    got = glow(full, "mixed")
    want = np.array([[1, 0, 0], [0, 1, 0], [0, 0, 1], [1, 1, 1]], float)[np.arange(SIZE) & 3]
    check(f"{name}: another slot in every pixel", abs(got - want).max() <= 0.01, f"{int((abs(got - want) > 0.01).any(2).sum())} wrong pixels")
    brought, worst = pipeline(vs, own), 0.0
    for slot in range(4):
        rgba = np.array(OWN[slot // 2]) / 255
        rgb = rgba[:3] if slot % 2 else np.where(rgba[:3] <= 0.04045, rgba[:3] / 12.92, ((rgba[:3] + 0.055) / 1.055) ** 2.4)   # colours arrive in linear light
        for a, want in ((0, rgb), (1, rgba[3])):
            worst = max(worst, float(abs(glow(brought, f"own{slot}{'a' * a}") - want).max()))
    check(f"{name}: a material's own PNGs, colours and numbers, all four channels", worst <= 0.01, f"off by {worst:.4f} at most")

print("all checks held" if not failures else f"{failures} CHECKS FAILED", flush=True)
sys.exit(1 if failures else 0)
