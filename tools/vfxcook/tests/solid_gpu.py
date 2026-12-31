#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Solid surface shaders through all four real game Model_GBuffer_*GpuCulling2* shaders on a real GPU, headless.

    python3 tools/vfxcook/tests/solid_gpu.py [--device NAME] [--cost] [--variant N]

Needs the game installed (KILN_GAME, read only), glslangValidator, glslc and a Vulkan device.
What it proves on a real graphics card:
  1. All 4 unique Model_GBuffer_*GpuCulling2* variants (Instanced & Meshlet, release v0 & debug v1) take the graft, pass spirv-val,
     and compile into real Vulkan graphics pipelines.
  2. Every non-mod solid material (plain opaque, metal, textured PBR maps, dithered, and a refused hook falling back to stock) comes
     out BIT-FOR-BIT IDENTICAL across all 6 G-buffer targets between the unchanged game shader and the grafted shader.
  3. Tagged mod materials run unchanged on the stock game shader (bit-for-bit identical to tag 0: the game ignores bits 18..30).
  4. Hooked materials (synthetic all-7-field probe, doc lava_cracks, doc creeping_frost, sample blade_runes) write the expected
     albedo, AO, normal, roughness, metallic, reflectance, emissive, respond to time and frontFacing, and run through the game's
     own G-buffer packing.
  5. Hostile hooks (endless loop, NaN in all 7 outputs, huge/negative values + zero normal) terminate cleanly and clamp/restore.
  6. A hook that changes nothing changes nothing, on every kind of material (also one with a second layer and detail): the graft reads and
     writes back the right seven values.
  7. Every field of KilnSolidContext is what its name says, on bent normals and with the camera far out and at negative coordinates.
  8. Over each older patch (held-weapon glow, skin mark, character overlays), alone and together and with those patches at work, the graft
     changes no pixel of a material without a shader, and a hook draws the same.
  9. One material with detail, a second layer and a shader: the hook sees the blended surface, and nothing else of it changes.
  --variant N does only the Nth of the four shaders (0..3), so four runs can share the work. --cost draws no checks: it times the game's
  shader and the grafted one in turns, 268 million pixels each, on materials without a shader and on two with one.

What it can't show: the game's own loader/vertex shaders/lighting pass, or in-game rendering. Exit code 0 means every check held.
"""
import argparse
import array
import ctypes
import hashlib
import json
import math
import os
import re
import statistics
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
ROOT = HERE.parents[2]
SHADERS = ROOT / "native" / "services" / "vfx" / "shaders"
sys.path.insert(0, str(SHADERS / "test"))

ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument("--device", default="NVIDIA")
ap.add_argument("--cost", action="store_true")
ap.add_argument("--variant", type=int, choices=range(4))
args = ap.parse_args()

KILN_OUT = Path(os.environ.get("KILN_OUT", Path(tempfile.gettempdir()) / "kiln-vfx-gpu"))
subprocess.run([str(SHADERS / "gpu" / "build.sh")], check=True, capture_output=True, env={**os.environ, "KILN_OUT": str(KILN_OUT)})

import gpu  # noqa: E402
from test_solid_surface import build_composer  # noqa: E402
from test_vfxcook import Mod, cook, run  # noqa: E402
from kfc import material as checks  # noqa: E402

MATERIAL = "keen::RenderMaterialResource"
SIZE = 256
FORMAT_NUMBERS = {"BC1_RGB_unorm_block": (131, 8), "BC4_unorm_block": (139, 8), "BC5_unorm_block": (141, 16), "BC7_unorm_block": (145, 16), "BC7_srgb_block": (146, 16)}
VK = {"R8G8B8A8_srgb": 43, "A2B10G10R10_unorm_pack32": 64, "R8G8B8A8_uint": 41, "R32_uint": 98, "R16G16_snorm": 78, "R8_unorm": 9, "D32_sfloat": 126}
GBUFFER = [("R8G8B8A8_srgb", 4), ("A2B10G10R10_unorm_pack32", 4), ("R8G8B8A8_uint", 4), ("R32_uint", 4), ("R16G16_snorm", 4), ("R8_unorm", 1)]

# v0 fragment inputs: loc 0 flat uint, loc 1..6 = camRel, vnorm, vtang, vcol, uv, bindPos
VS_V0 = """#version 450
layout(location = 0) flat out uint o0;
layout(location = 1) out vec3 o1;
layout(location = 2) out vec3 o2;
layout(location = 3) out vec4 o3;
layout(location = 4) out vec4 o4;
layout(location = 5) out vec2 o5;
layout(location = 6) out vec4 o6;
layout(location = 7) out vec2 o7;
layout(location = 8) out vec3 o8;
layout(location = 9) out float o9;
void main() {
    vec2 uv = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    gl_Position = vec4(uv * 2.0 - 1.0, 0.5, 1.0);
    o0 = 0u;
    o1 = vec3((uv.x - 0.5) * 4.0, (uv.y - 0.5) * 4.0, -3.0);  // camRel
    o2 = vec3(0.0, 0.0, 1.0);                                  // geometric normal
    o3 = vec4(1.0, 0.0, 0.0, 1.0);                             // tangent, handedness
    o4 = vec4(1.0, 0.5, 0.25, 1.0);                            // vertexColor
    o5 = uv;                                                   // uv
    o6 = vec4(uv.x * 2.0, uv.y * 2.0, 0.25, 1.0);              // modelPosition (bindPos)
    o7 = vec2(0.0);
    o8 = vec3(0.0);
    o9 = 0.0;
}
"""

# v1 Debug fragment inputs: loc 0 & 1 flat uint, loc 2..7 = camRel, vnorm, vtang, vcol, uv, bindPos
VS_V1 = """#version 450
layout(location = 0) flat out uint o0;
layout(location = 1) flat out uint o1_dbg;
layout(location = 2) out vec3 o2_cam;
layout(location = 3) out vec3 o3_norm;
layout(location = 4) out vec4 o4_tang;
layout(location = 5) out vec4 o5_col;
layout(location = 6) out vec2 o6_uv;
layout(location = 7) out vec4 o7_bind;
layout(location = 8) out vec2 o8_uv1;
layout(location = 9) out vec3 o9_ex;
layout(location = 10) out float o10_ex;
void main() {
    vec2 uv = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    gl_Position = vec4(uv * 2.0 - 1.0, 0.5, 1.0);
    o0 = 0u;
    o1_dbg = 0u;
    o2_cam = vec3((uv.x - 0.5) * 4.0, (uv.y - 0.5) * 4.0, -3.0);
    o3_norm = vec3(0.0, 0.0, 1.0);
    o4_tang = vec4(1.0, 0.0, 0.0, 1.0);
    o5_col = vec4(1.0, 0.5, 0.25, 1.0);
    o6_uv = uv;
    o7_bind = vec4(uv.x * 2.0, uv.y * 2.0, 0.25, 1.0);
    o8_uv1 = vec2(0.0);
    o9_ex = vec3(0.0);
    o10_ex = 0.0;
}
"""


# The same screen with normals and tangents that bend from vertex to vertex: between them they are shorter than 1, as on a real model.
def bent(vs, n, t):
    vs = vs.replace(f"{n} = vec3(0.0, 0.0, 1.0);", f"{n} = normalize(vec3(uv.x - 0.5, 0.75 * uv.y - 0.25, 1.0));")
    vs = vs.replace(f"{t} = vec4(1.0, 0.0, 0.0, 1.0);", f"{t} = vec4(normalize(vec3(1.0, 0.0, 0.5 - uv.x)), -1.0);")
    assert vs.count("normalize(") == 2
    return vs


VS_V0_BENT, VS_V1_BENT = bent(VS_V0, "o2", "o3"), bent(VS_V1, "o3_norm", "o4_tang")

KIT = '#include "kiln_solid.hlsl"\n'
MAIN = '#include "kiln_solid_main.hlsl"\n'

PROBE_HLSL = KIT + """
void probe(inout KilnSolid s, KilnSolidContext c)
{
    // Writes all 7 fields deterministically from tint, constants, time, frontFacing, worldPosition.
    s.color = c.tint;
    s.ao = c.frontFacing > 0.0f ? c.c0.x : c.c0.y;
    s.normal = normalize(float3(c.c0.z, 0.0f, 1.0f));
    s.roughness = c.c0.w;
    s.metallic = c.c1.x;
    s.reflectance = c.c1.y;
    float pulse = 1.0f + c.time * c.c1.z;
    s.emissive = float3(c.c1.w * pulse, clamp(c.worldPosition.x * 0.1f, 0.0f, 10.0f), c.c3.w);
}
#define KILN_SOLID probe
""" + MAIN

KEEP_HLSL = KIT + "void keep(inout KilnSolid s, KilnSolidContext c) {}\n#define KILN_SOLID keep\n" + MAIN

# The surface as the hook finds it, shown as a glow: its colour, or its normal.
SEEN_HLSL = KIT + """
void seen(inout KilnSolid s, KilnSolidContext c) { s.emissive = c.c0.x == 0.0f ? s.color : s.normal * 0.5f + 0.5f; }
#define KILN_SOLID seen
""" + MAIN

# One group of context fields at a time, as a glow that is never negative. c1.xyz: what is taken off the world position first.
CONTEXT_HLSL = KIT + """
void context(inout KilnSolid s, KilnSolidContext c)
{
    float3 v = 0.0f;
    int group = (int)c.c0.x;
    if (group == 0) v = float3(c.uv, c.coverage);
    else if (group == 1) v = float3(c.uvFootprint * 128.0f, c.exposure);
    else if (group == 2) v = c.worldPosition - c.c1.xyz + 4.0f;
    else if (group == 3) v = c.modelPosition + 1.0f;
    else if (group == 4) v = float3(c.worldFootprint, c.modelFootprint, 0.0f) * 32.0f;
    else if (group == 5) v = c.viewDirection * 0.5f + 0.5f;
    else if (group == 6) v = c.vertexNormal * 0.5f + 0.5f;
    else if (group == 7) v = c.tangent * 0.5f + 0.5f;
    else if (group == 8) v = c.bitangent * 0.5f + 0.5f;
    else if (group == 9) v = c.vertexColor.rgb;
    else if (group == 10) v = float3(c.vertexColor.a, c.time, c.frontFacing * 0.5f + 0.5f);
    else if (group == 11) v = c.tint;
    s.emissive = v;
}
#define KILN_SOLID context
""" + MAIN

HOSTILE_HLSL = KIT + """
void hostile(inout KilnSolid s, KilnSolidContext c)
{
    if (c.c0.x == 1.0f) {
        float x = 0.0f;
        [loop] while (x > -1.0f) { x += 1.0f; }
        s.emissive = float3(x, 1.0f, 0.0f);
        return;
    }
    if (c.c0.x == 2.0f) {
        float n = asfloat(0x7fc00000u);
        s.color = float3(n, n, n);
        s.normal = float3(n, 0.0f, 1.0f);
        s.roughness = n;
        s.metallic = n;
        s.emissive = float3(n, n, n);
        s.ao = n;
        s.reflectance = n;
        return;
    }
    s.color = float3(-5.0f, 9.0f, 0.5f);
    s.normal = float3(0.0f, 0.0f, 0.0f);
    s.roughness = 9.0f;
    s.metallic = 5.0f;
    s.reflectance = 4.0f;
    s.ao = 3.0f;
    s.emissive = float3(-1.0f, 1e30f, 512.0f);
}
#define KILN_SOLID hostile
""" + MAIN


def glsl(source, name):
    src, out = KILN_OUT / f"{name}.vert", KILN_OUT / f"{name}.spv"
    src.write_text(source)
    subprocess.run(["glslc", "--target-env=vulkan1.2", "-fshader-stage=vertex", str(src), "-o", str(out)], check=True)
    return out.read_bytes()


def png(w, h, fn):
    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d))
    rows = bytearray()
    for y in range(h):
        rows.append(0)
        for x in range(w):
            rows += bytes(fn(x, y))
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(bytes(rows))) + chunk(b"IEND", b"")


def rgb9e5(v):
    e = (v >> 27) - 15 - 9
    return tuple((v >> s & 511) * 2.0 ** e for s in (0, 9, 18))


def to_linear(v):
    return v / 12.92 if v <= 0.04045 else ((v + 0.055) / 1.055) ** 2.4


def is_v1_debug(fs_bytes):
    """True when location 1 is also a Flat uint input (v1 debug G-buffer variant)."""
    w = struct.unpack(f"<{len(fs_bytes) // 4}I", fs_bytes)
    locs, flats = {}, set()
    i = 5
    while i < len(w):
        op, wc = w[i] & 0xFFFF, w[i] >> 16
        if op == 54:
            break
        if op == 71 and wc >= 3:
            if w[i + 2] == 30 and wc == 4:
                locs[w[i + 1]] = w[i + 3]
            elif w[i + 2] == 14:
                flats.add(w[i + 1])
        i += wc
    return any(loc == 1 and vid in flats for vid, loc in locs.items())


def build_hooks(work_dir):
    doc = (ROOT / "docs" / "kiln" / "modding" / "materials.md").read_text()
    blocks = re.findall(r"```hlsl\n(.*?)```", doc, flags=re.S)
    src = work_dir / "surfaces"
    src.mkdir(parents=True, exist_ok=True)
    (src / "probe.hlsl").write_text(PROBE_HLSL)
    (src / "hostile.hlsl").write_text(HOSTILE_HLSL)
    (src / "keep.hlsl").write_text(KEEP_HLSL)
    (src / "seen.hlsl").write_text(SEEN_HLSL)
    (src / "context.hlsl").write_text(CONTEXT_HLSL)
    (src / "lava_cracks.hlsl").write_text(blocks[1])
    (src / "creeping_frost.hlsl").write_text(blocks[2])
    p = run("surface", "build", "--mod", str(work_dir), ok=(0,))
    reports = json.loads(p.stdout)
    assert all(r["ok"] for r in reports), reports
    out = {Path(r["source"]).stem: (src / "build" / f"{Path(r['source']).stem}.spv").read_bytes() for r in reports}
    out["blade_runes"] = (ROOT / "mods" / "samples" / "MaterialSample" / "surfaces" / "build" / "blade_runes.spv").read_bytes()
    return out


failures = 0


def check(what, ok, detail=""):
    global failures
    print(f"{'PASS' if ok else 'FAIL'} {what}" + (f": {detail}" if detail else ""), flush=True)
    if not ok:
        failures += 1


def close(what, got, want, tol):
    ok = all(abs(g - w) <= tol for g, w in zip(got, want)) if isinstance(want, (list, tuple)) else abs(got - want) <= tol
    check(what, ok, f"{got} (want {want} +/- {tol})")


tmp = Path(tempfile.mkdtemp(prefix="kiln-solid-gpu-"))
try:
    hooks = build_hooks(tmp / "hooks")
    files = {
        "albedo.png": png(64, 64, lambda x, y: (200, 60, 60, 255) if x < 32 else (60, 200, 90, 255)),
        "mr.png": png(64, 64, lambda x, y: (0, 64, 255, 255) if x < 32 else (0, 200, 0, 255)),
        "ao.png": png(64, 64, lambda x, y: (128, 0, 0, 255)),
        "normal.png": png(64, 64, lambda x, y: (128, 128, 0, 255) if x < 32 else (200, 128, 0, 255)),
        "emissive.png": png(64, 64, lambda x, y: (0, 0, 0, 255) if x < 32 else (255, 255, 255, 255)),
        "surfaces/build/probe.spv": hooks["probe"],
        "blend.png": png(64, 64, lambda x, y: ((0, 85, 170, 255)[x // 16],) * 3 + (255,)),
        "detail_n.png": png(64, 64, lambda x, y: (128, 128, 0, 255) if x < 32 else (192, 192, 0, 255)),
        "detail_ao.png": png(64, 64, lambda x, y: (255, 0, 0, 255) if x < 32 else (128, 0, 0, 255)),
        "surfaces/build/hostile.spv": hooks["hostile"],
        "surfaces/build/keep.spv": hooks["keep"],
        "surfaces/build/seen.spv": hooks["seen"],
        "surfaces/build/context.spv": hooks["context"],
        "surfaces/build/lava_cracks.spv": hooks["lava_cracks"],
        "surfaces/build/creeping_frost.spv": hooks["creeping_frost"],
        "surfaces/build/blade_runes.spv": hooks["blade_runes"],
        "surfaces/build/unstamped.spv": struct.pack("<5I", 0x07230203, 0x00010500, 0, 1, 0),
    }
    materials = {
        "plain_opaque": {"tint": "#336699", "roughness": 0.25, "metallic": 0.75, "reflectance": 0.4},
        "plain_metal": {"kind": "metal", "tint": "#c0c0c0"},
        "plain_maps": {"albedo": "albedo.png", "metallicRoughness": "mr.png", "occlusion": "ao.png", "normal": "normal.png",
                       "emissive": {"map": "emissive.png", "color": "#7fd4ff", "strength": 8, "exposure": 0.5}},
        "plain_dithered": {"kind": "dithered", "tint": "#994466"},
        "bad_hook": {"tint": "#4488cc", "shader": "surfaces/build/unstamped.spv"},
        "probe_mat": {
            "tint": "#40c080", "doubleSided": True, "shader": "surfaces/build/probe.spv",
            "shaderConstants": [0.75, 0.25, 0.5, 0.3, 0.85, 0.6, 2.0, 4.0, 0, 0, 0, 0, 0, 0, 0, 3.0],
        },
        "lava": {"tint": "#ff6010", "shader": "surfaces/build/lava_cracks.spv", "shaderConstants": [2.0, 0.2, 6.0, 0.6]},
        "frost": {"tint": "#9fdcff", "shader": "surfaces/build/creeping_frost.spv", "shaderConstants": [0.4, 2.0, 0.08, 1.0]},
        "blade": {"kind": "metal", "tint": "#9fdcff", "shader": "surfaces/build/blade_runes.spv", "shaderConstants": [4.0, 2.0, 6.0, 0.5]},
        "hostile_loop": {"tint": "#ffffff", "shader": "surfaces/build/hostile.spv", "shaderConstants": [1.0]},
        "hostile_nan": {"tint": "#ffffff", "shader": "surfaces/build/hostile.spv", "shaderConstants": [2.0]},
        "hostile_huge": {"tint": "#ffffff", "shader": "surfaces/build/hostile.spv", "shaderConstants": [3.0]},
    }
    layered = {
        "albedo": "albedo.png", "metallicRoughness": "mr.png", "occlusion": "ao.png", "normal": "normal.png",
        "emissive": {"map": "emissive.png", "color": "#ff8040", "strength": 4, "exposure": 1.0},
        "secondLayer": {"blend": "blend.png", "tint": "#2050e0", "roughness": 0.25, "metallic": 0.5, "reflectance": 0.8},
        "detail": {"normal": "detail_n.png", "occlusion": "detail_ao.png", "uvScale": 4},
    }
    materials["plain_layered"] = layered
    materials["plain_skin"] = {"albedo": "albedo.png", "normal": "normal.png", "subsurface": True}
    # A hook that changes nothing, on each of these.
    KEPT = ("plain_opaque", "plain_metal", "plain_maps", "plain_dithered", "plain_layered", "plain_skin")
    for nm in KEPT:
        materials[f"keep_{nm}"] = {**materials[nm], "shader": "surfaces/build/keep.spv"}
    materials["seen_color"] = {**layered, "shader": "surfaces/build/seen.spv"}
    materials["seen_normal"] = {**layered, "shader": "surfaces/build/seen.spv", "shaderConstants": [1]}
    CAMERA = (-1500.25, 812.5, 4321.125)
    for group in range(12):
        materials[f"context_{group}"] = {"tint": "#40c080", "shader": "surfaces/build/context.spv", "shaderConstants": [group, 0, 0, 0, *CAMERA]}
    NON_MOD = ("plain_opaque", "plain_metal", "plain_maps", "plain_dithered", "bad_hook", "plain_layered", "plain_skin")
    mat_names = list(materials.keys())
    c = cook(Mod(str(tmp), "solid-gpu", None, raw_doc=json.dumps({"format": 1, "materials": materials}), files=files), tmp=str(tmp))
    assert not c.report["errors"], c.report["errors"]
    solid_spv_path = c.out / "cooked" / "solid_surface.spv"
    assert solid_spv_path.exists()

    dev = gpu.Gpu(args.device)
    lib = dev.lib
    lib.vg_image_bc.argtypes = [ctypes.c_uint32, ctypes.c_uint32, ctypes.c_int, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_char_p, ctypes.c_uint64]
    lib.vg_graphics_pipeline.argtypes = [ctypes.c_int, ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p, ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p,
                                         ctypes.c_int, ctypes.POINTER(ctypes.c_int), ctypes.POINTER(ctypes.c_int), ctypes.c_int, ctypes.c_int, ctypes.c_int,
                                         ctypes.c_int, ctypes.c_int, ctypes.POINTER(ctypes.c_double)]
    lib.vg_image.argtypes = [ctypes.c_uint32, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_int, ctypes.c_uint32, ctypes.c_int, ctypes.c_char_p]
    lib.vg_cmd_render.argtypes = [ctypes.c_int, ctypes.POINTER(ctypes.c_int), ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_uint32, ctypes.c_uint32,
                                  ctypes.POINTER(ctypes.c_float)]

    gpc = gpu.GpcLayouts()
    renderer = "renderer/renderer.gpc"
    blob = gpc.code_blob(renderer)
    variants = []
    seen_hashes = set()
    for pipe in gpc.gpc[renderer]["rasterPipelines"]:
        pname = pipe["name"]
        if not (pname.startswith("Model_GBuffer_") and "GpuCulling2" in pname):
            continue
        fs_desc = pipe.get("fsShaderCode") or {}
        for vi, var in enumerate(fs_desc.get("variants") or []):
            rng = var["strippedCode"]["range"]
            code = blob[rng["start"]:rng["start"] + rng["count"]]
            h = hashlib.sha256(code).hexdigest()[:12]
            if h not in seen_hashes:
                seen_hashes.add(h)
                variants.append((f"{pname}[v{vi}]", code))
    check("found all 4 unique Model_GBuffer_*GpuCulling2* variants", len(variants) == 4, str([v[0] for v in variants]))

    layout, names, _, _ = gpc.build(dev, renderer, "PbrModelRfxGBufferPipelineLayout", 0)
    buffers = {}
    # +1 extra slot at end for untagged copy of probe_mat
    total_slots = len(mat_names) + 1
    for bname, size in (
        ("g_textureFeedbackConstants", 256), ("g_textureFeedbackBuffer", 1 << 16),
        ("g_rfxMaterials", 244 * total_slots), ("g_meshDrawData", 80 * total_slots),
        ("g_instanceData", 128), ("g_culledInstanceData", 8), ("g_culledMeshlets", 8), ("g_constants", 2048),
    ):
        if bname not in names:
            continue
        bid, view = dev.buffer(size)
        buffers[bname] = view
        dev.ok(lib.vg_bind_buffer(layout, names[bname][0], names[bname][1], bid), bname)
    struct.pack_into("<I", buffers["g_instanceData"], 0x20, 0xFFFFFFFF)
    struct.pack_into("<I", buffers["g_instanceData"], 0x2C, 0xFFFFFF00)
    struct.pack_into("<I", buffers["g_instanceData"], 0x44, 0xFF)
    struct.pack_into("<f", buffers["g_constants"], 0xBC, 0.0)                      # time = 0
    struct.pack_into("<f", buffers["g_constants"], 0x240 + 20, 1.0)                # exposure = 1
    struct.pack_into("<3i", buffers["g_constants"], 0x330, 10 * 131072, 20 * 131072, 30 * 131072)  # cameraPosition = (10,20,30)

    next_tex = 1
    slot_of = {}
    for i, mname in enumerate(mat_names):
        v = c.decoded(c.report["materials"][i]["guid"], MATERIAL)
        block = bytearray(checks.block_bytes(v))
        for image in v["images"]:
            t = image["texture"]
            data = c.blob(t["content"]["hash"])
            fmt, bbytes = FORMAT_NUMBERS[t["format"]]
            tex = dev.ok(lib.vg_image_bc(t["width"], t["height"], fmt, t["levelCount"], bbytes, data, len(data)), "texture")
            dev.ok(lib.vg_bind_image(layout, 4, 0, next_tex, tex), "bindless")
            struct.pack_into("<I", block, image["dataOffset"], next_tex)
            next_tex += 1
        buffers["g_rfxMaterials"][244 * i:244 * (i + 1)] = bytes(block)
        struct.pack_into("<I", buffers["g_meshDrawData"], 80 * i + 0xC, i)
        slot_of[mname] = i
        if mname == "probe_mat":
            # Untagged copy of probe_mat at the last slot (proves stock shader ignores bits 18..30)
            untagged = bytearray(block)
            flags = struct.unpack_from("<I", untagged, 0xF0)[0]
            assert (flags >> 18) & 0x1FFF != 0
            struct.pack_into("<I", untagged, 0xF0, flags & ~(0x1FFF << 18))
            idx = len(mat_names)
            buffers["g_rfxMaterials"][244 * idx:244 * (idx + 1)] = bytes(untagged)
            struct.pack_into("<I", buffers["g_meshDrawData"], 80 * idx + 0xC, idx)
            slot_of["probe_mat_untagged"] = idx

    index_id, index = dev.buffer(16)
    index[:6] = struct.pack("<3H", 0, 1, 2)
    indirect_id, indirect = dev.buffer(20)
    indirect[:20] = struct.pack("<5I", 3, 1, 0, 0, 0)
    colors = [dev.ok(lib.vg_image(SIZE, SIZE, 1, VK[f], b, 1, None), "target") for f, b in GBUFFER]
    depth = dev.ok(lib.vg_image(SIZE, SIZE, 1, VK["D32_sfloat"], 4, 2, None), "depth")
    vs_v0 = glsl(VS_V0, "solid_gbuffer_v0")
    vs_v1 = glsl(VS_V1, "solid_gbuffer_v1")
    vs_v0_bent = glsl(VS_V0_BENT, "solid_gbuffer_v0_bent")
    vs_v1_bent = glsl(VS_V1_BENT, "solid_gbuffer_v1_bent")
    composer = build_composer(tmp / "compose")
    if "g_rfxSamplers" in names:
        si, j, _, count, _ = names["g_rfxSamplers"]
        for e in range(max(count, 1)):
            dev.ok(lib.vg_bind_sampler_repeat(layout, si, j, e), "rfx sampler repeat")

    def make_pipe(vs, fs, front=0):
        fm = (ctypes.c_int * len(GBUFFER))(*[VK[t[0]] for t in GBUFFER])
        blend = (ctypes.c_int * (5 * len(GBUFFER)))(*([0, 0, 0, 0, 0] * len(GBUFFER)))
        ms = ctypes.c_double()
        p = lib.vg_graphics_pipeline(layout, bytes(vs), len(vs), b"main", bytes(fs), len(fs), b"fs_main",
                                     len(GBUFFER), fm, blend, VK["D32_sfloat"], 7, 0, 0, front, ctypes.byref(ms))
        return dev.ok(p, "pipeline"), ms.value

    def draw_one(pipe_id, mname):
        struct.pack_into("<II", buffers["g_culledInstanceData"], 0, slot_of[mname], 0)
        if "g_culledMeshlets" in buffers:
            struct.pack_into("<II", buffers["g_culledMeshlets"], 0, slot_of[mname], 0)
        cs = (ctypes.c_int * len(colors))(*colors)
        clear = (ctypes.c_float * 4)(0, 0, 0, 0)
        dev.begin()
        dev.ok(lib.vg_cmd_render(len(colors), cs, depth, pipe_id, layout, index_id, indirect_id, 1, 20, clear), "render")
        return dev.submit()

    def read_gbuffer(pipe_id, mname):
        draw_one(pipe_id, mname)
        out = []
        for img, (_, bpp) in zip(colors, GBUFFER):
            buf = (ctypes.c_uint8 * (SIZE * SIZE * bpp))()
            dev.ok(lib.vg_read_image(img, buf), "read")
            out.append(bytes(buf))
        return out

    def values(g, x, y):
        at4 = (y * SIZE + x) * 4
        a = g[0][at4:at4 + 4]
        n = struct.unpack_from("<I", g[1], at4)[0]
        m = g[2][at4:at4 + 4]
        e = struct.unpack_from("<I", g[3], at4)[0]
        return {
            "albedo": tuple(a[:3]),
            "ao": a[3],
            "nx": (n & 1023) / 1023,
            "ny": (n >> 10 & 1023) / 1023,
            "roughness": (n >> 20 & 1023) / 1023,
            "z_bit": n >> 30,
            "metallic": m[0],
            "reflectance": m[1],
            "emissive_raw": e,
            "emissive": rgb9e5(e),
        }

    def furthest(a, b):
        """The largest difference of any channel of two G-buffers, in steps of that channel."""
        worst = 0
        for k, (x, y) in enumerate(zip(a, b)):
            if x == y:
                continue
            if k in (1, 3):   # 10:10:10:2, and 9:9:9 with a shared exponent
                fields = ((0, 1023), (10, 1023), (20, 1023), (30, 3)) if k == 1 else ((0, 511), (9, 511), (18, 511), (27, 31))
                for p, q in zip(array.array("I", x), array.array("I", y)):
                    if p != q:
                        worst = max(worst, *(abs((p >> s & m) - (q >> s & m)) for s, m in fields))
            else:
                kind = "h" if k == 4 else "B"
                worst = max(worst, *(abs(p - q) for p, q in zip(array.array(kind, x), array.array(kind, y))))
        return worst

    def unit(v):
        n = math.sqrt(sum(x * x for x in v))
        return tuple(x / n for x in v)

    def expected_context(group, x, y, front):
        """What each group of CONTEXT_HLSL shows at a pixel of the bent screen: a triangle over (0,0), (2,0), (0,2)."""
        u, v = (x + 0.5) / SIZE, (y + 0.5) / SIZE
        corners, weights = ((0.0, 0.0), (2.0, 0.0), (0.0, 2.0)), (1 - u / 2 - v / 2, u / 2, v / 2)

        def between(f):
            return tuple(sum(w * f(*c)[k] for w, c in zip(weights, corners)) for k in range(3))

        def shown(q):
            return tuple(0.5 * k + 0.5 for k in unit(q))
        n = between(lambda a, b: unit((a - 0.5, 0.75 * b - 0.25, 1.0)))
        t = between(lambda a, b: unit((1.0, 0.0, 0.5 - a)))
        cam = ((u - 0.5) * 4, (v - 0.5) * 4, -3.0)
        cross = (n[1] * t[2] - n[2] * t[1], n[2] * t[0] - n[0] * t[2], n[0] * t[1] - n[1] * t[0])
        return {
            0: (u, v, 1.0), 1: (128 / SIZE, 128 / SIZE, 0.5), 2: tuple(k + 4 for k in cam), 3: (2 * u + 1, 2 * v + 1, 1.25),
            4: (32 * math.sqrt(2) * 4 / SIZE, 32 * math.sqrt(2) * 2 / SIZE, 0.0), 5: shown(tuple(-k for k in cam)), 6: shown(n), 7: shown(t),
            8: shown(tuple(-k for k in cross)),   # the tangent's w is -1
            9: (1.0, 0.5, 0.25), 10: (1.0, 2.5, 1.0 if front else 0.0), 11: (to_linear(0x40 / 255), to_linear(0xC0 / 255), to_linear(0x80 / 255)),
        }[group]

    def composed(fs, stages):
        a, b = tmp / "compose_in.spv", tmp / "compose_out.spv"
        a.write_bytes(fs)
        p = subprocess.run([str(composer), str(a), str(solid_spv_path), str(b), stages], capture_output=True, text=True)
        assert p.returncode == 0, (stages, p.stderr)
        subprocess.run(["spirv-val", "--target-env", "vulkan1.3", "--scalar-block-layout", str(b)], check=True)
        return b.read_bytes()

    def measure(vname, vs, stock_fs, grafted_fs, names):
        """Times both shaders in turns, each compiled twice over. A material with a second layer hangs on how many registers the driver gives
        the whole shader (RTX 3080 Ti: 80 is quick, 93 to 96 is slow, and one of the game's own four is slow): any patch can turn that, both ways."""
        big, layers, rounds, copies = 2048, 64, 6, 2
        pixels = big * big * layers
        if not BIG:
            BIG.extend(dev.ok(lib.vg_image(big, big, 1, VK[f], b, 1, None), "big target") for f, b in GBUFFER)
            BIG.append(dev.ok(lib.vg_image(big, big, 1, VK["D32_sfloat"], 4, 2, None), "big depth"))
        pipes = [(k % 2, make_pipe(vs, (stock_fs, grafted_fs)[k % 2], front=1)[0]) for k in range(2 * copies)]
        indirect[:20] = struct.pack("<5I", 3, layers, 0, 0, 0)

        def once(pipe, slot):
            for b in ("g_culledInstanceData", "g_culledMeshlets"):
                if b in buffers:
                    struct.pack_into("<II", buffers[b], 0, slot, 0)
            dev.begin()
            dev.ok(lib.vg_cmd_render(len(GBUFFER), (ctypes.c_int * len(GBUFFER))(*BIG[:-1]), BIG[-1], pipe, layout, index_id, indirect_id, 1, 20,
                                     (ctypes.c_float * 4)(0, 0, 0, 0)), "render")
            return dev.submit()
        for nm in names:
            times = [[] for _ in pipes]
            for r in range(rounds + 1):   # one round to warm up; the order turns round each time
                for k in range(len(pipes)) if r % 2 else reversed(range(len(pipes))):
                    ms = once(pipes[k][1], slot_of[nm])
                    if r:
                        times[k].append(ms)
            each = [statistics.median(t) for t in times]
            ma, mb = statistics.median(each[0::2]), statistics.median(each[1::2])
            print(f"COST {vname} {nm}: {ma:.2f} -> {mb:.2f} ms for {pixels / 1e6:.0f}M pixels ({(mb / ma - 1) * 100:+.1f} %, "
                  f"{(mb - ma) * 1e6 / pixels * 2560 * 1440 / 1e3:+.1f} us for a full 2560x1440 screen); the game's, compiled {copies} times: "
                  f"{' '.join(f'{x:.1f}' for x in each[0::2])}, with the graft: {' '.join(f'{x:.1f}' for x in each[1::2])}", flush=True)
        indirect[:20] = struct.pack("<5I", 3, 1, 0, 0, 0)

    BIG = []
    if args.variant is not None:
        variants = [variants[args.variant]]
    for vname, stock_fs in variants:
        fs_in = tmp / f"fs_{hashlib.sha256(stock_fs).hexdigest()[:8]}.spv"
        fs_out = tmp / f"graft_{hashlib.sha256(stock_fs).hexdigest()[:8]}.spv"
        fs_in.write_bytes(stock_fs)
        p = run("surface", "graft", str(fs_in), str(solid_spv_path), "--out", str(fs_out), ok=(0,))
        rep = json.loads(p.stdout)
        check(f"{vname}: graft + spirv-val", rep["verdict"] == "grafted" and rep.get("validated") == "spirv-val passed", str(rep))
        grafted_fs = fs_out.read_bytes()
        vs = vs_v1 if is_v1_debug(stock_fs) else vs_v0

        pipe_stock, ms_stock = make_pipe(vs, stock_fs, front=0)
        pipe_graft, ms_graft = make_pipe(vs, grafted_fs, front=0)
        pipe_graft_front, _ = make_pipe(vs, grafted_fs, front=1)
        pipe_stock_front, _ = make_pipe(vs, stock_fs, front=1)
        print(f"  {vname}: compile stock={ms_stock:.2f}ms grafted={ms_graft:.2f}ms", flush=True)

        if args.cost:
            one = tmp / "one"
            if not one.exists():   # what most players have: a single mod's shader
                one.mkdir()
                c1 = cook(Mod(str(one), "solid-one", None, raw_doc=json.dumps({"format": 1, "materials": {"blade": materials["blade"]}}), files=files), tmp=str(one))
                assert not c1.report["errors"], c1.report["errors"]
                (one / "solid.spv").write_bytes((c1.out / "cooked" / "solid_surface.spv").read_bytes())
            run("surface", "graft", str(fs_in), str(one / "solid.spv"), "--out", str(one / "fs.spv"), ok=(0,))
            measure(f"{vname}, 1 shader", vs, stock_fs, (one / "fs.spv").read_bytes(), ("plain_opaque", "plain_maps", "plain_layered"))
            measure(f"{vname}, {len(hooks)} shaders", vs, stock_fs, grafted_fs, ("plain_opaque", "plain_maps", "plain_layered", "keep_plain_maps", "blade"))
            continue

        # 1. Non-mod materials: bit-for-bit identical across all 6 G-buffer targets
        struct.pack_into("<f", buffers["g_constants"], 0xBC, 0.0)
        for nm in NON_MOD:
            g_s = read_gbuffer(pipe_stock, nm)
            g_g = read_gbuffer(pipe_graft, nm)
            same = all(a == b for a, b in zip(g_s, g_g))
            check(f"{vname}: non-mod '{nm}' bit-identical (6 targets)", same)

        # 2. Tagged material on UNCHANGED stock shader == untagged copy on stock shader
        g_tagged_stock = read_gbuffer(pipe_stock, "probe_mat")
        g_untagged_stock = read_gbuffer(pipe_stock, "probe_mat_untagged")
        check(f"{vname}: stock shader ignores bits 18..30 on 'probe_mat'",
              all(a == b for a, b in zip(g_tagged_stock, g_untagged_stock)))

        # 3. Hooked 'probe_mat' verifies all 7 outputs + time + frontFacing
        struct.pack_into("<f", buffers["g_constants"], 0xBC, 0.0)
        g_back = read_gbuffer(pipe_graft, "probe_mat")
        g_front = read_gbuffer(pipe_graft_front, "probe_mat")
        vb = values(g_back, 128, 128)
        vf = values(g_front, 128, 128)
        close(f"{vname}: probe albedo sRGB", vf["albedo"], (0x40, 0xC0, 0x80), 2)
        close(f"{vname}: probe ao frontFacing=+1", vf["ao"], 0.75 * 255, 2)
        close(f"{vname}: probe ao frontFacing=-1", vb["ao"], 0.25 * 255, 2)
        # normal = normalize(0.5, 0, 1) -> rotated octahedral diamond:
        #   oct_x = 0.5 + 0.5 * (nx + ny) / L1 = 0.5 + 0.5 * (1/3) = 2/3
        #   oct_y = 0.5 + 0.5 * (ny - nx) / L1 = 0.5 - 0.5 * (1/3) = 1/3
        close(f"{vname}: probe normal oct-x", vf["nx"], 0.5 + 0.5 * (0.5 / 1.5), 0.015)
        close(f"{vname}: probe normal oct-y", vf["ny"], 0.5 - 0.5 * (0.5 / 1.5), 0.015)
        close(f"{vname}: probe roughness", vf["roughness"], 0.3, 0.015)
        close(f"{vname}: probe metallic", vf["metallic"], 0.85 * 255, 2)
        close(f"{vname}: probe reflectance", vf["reflectance"], 0.6 * 255, 2)
        # worldPosition.x at center (uv=0.5) = cameraPosition.x(10) + camRel.x(0) = 10 -> *0.1 = 1.0; c1.w*(1+0)=4.0; c3.w=3.0
        close(f"{vname}: probe emissive t=0", vf["emissive"], (4.0, 1.0, 3.0), 0.15)
        struct.pack_into("<f", buffers["g_constants"], 0xBC, 1.5)
        vf_t = values(read_gbuffer(pipe_graft_front, "probe_mat"), 128, 128)
        # pulse = 1 + 1.5 * 2.0 = 4.0 -> emissive.r = 4.0 * 4.0 = 16.0
        close(f"{vname}: probe emissive t=1.5", vf_t["emissive"], (16.0, 1.0, 3.0), 0.35)

        # 4. Doc & sample real shaders (lava, frost, blade_runes)
        struct.pack_into("<f", buffers["g_constants"], 0xBC, 0.0)
        g_lava = read_gbuffer(pipe_graft_front, "lava")
        lava_em = [values(g_lava, x, y)["emissive_raw"] for y in range(16, 240, 16) for x in range(16, 240, 16)]
        check(f"{vname}: doc lava_cracks has glowing cracks and dark crust", max(lava_em) > 0 and min(lava_em) == 0,
              f"min={min(lava_em)} max={max(lava_em)}")

        g_frost = read_gbuffer(pipe_graft_front, "frost")
        frost_r = [values(g_frost, x, y)["roughness"] for y in range(16, 240, 16) for x in range(16, 240, 16)]
        check(f"{vname}: doc creeping_frost varies roughness across surface", max(frost_r) - min(frost_r) > 0.1,
              f"min={min(frost_r):.3f} max={max(frost_r):.3f}")

        g_blade0 = read_gbuffer(pipe_graft_front, "blade")
        struct.pack_into("<f", buffers["g_constants"], 0xBC, 1.5)
        g_blade1 = read_gbuffer(pipe_graft_front, "blade")
        blade_em0 = [values(g_blade0, x, y)["emissive_raw"] for y in range(16, 240, 16) for x in range(16, 240, 16)]
        check(f"{vname}: sample blade_runes glows and animates with time",
              max(blade_em0) > 0 and g_blade0[3] != g_blade1[3], f"max_em={max(blade_em0)}")

        # 5. Hostile hooks: endless loop, NaN, huge/negative + zero normal
        struct.pack_into("<f", buffers["g_constants"], 0xBC, 0.0)
        v_loop = values(read_gbuffer(pipe_graft_front, "hostile_loop"), 128, 128)
        check(f"{vname}: hostile endless loop terminates with finite clamped emissive",
              all(math.isfinite(x) for x in v_loop["emissive"]) and v_loop["emissive"][0] > 0.0 and v_loop["emissive"][0] <= 65408.0,
              str(v_loop["emissive"]))

        v_nan = values(read_gbuffer(pipe_graft_front, "hostile_nan"), 128, 128)
        check(f"{vname}: hostile NaN zeroed and pre-hook normal preserved",
              v_nan["albedo"] == (0, 0, 0) and v_nan["ao"] == 0 and v_nan["metallic"] == 0 and v_nan["reflectance"] == 0
              and v_nan["emissive_raw"] == 0 and v_nan["roughness"] <= 0.01
              and abs(v_nan["nx"] - 0.5) <= 0.015 and abs(v_nan["ny"] - 0.5) <= 0.015 and v_nan["z_bit"] == 2,
              str(v_nan))

        v_huge = values(read_gbuffer(pipe_graft_front, "hostile_huge"), 128, 128)
        check(f"{vname}: hostile huge/negative clamped and zero normal restored",
              v_huge["albedo"][0] == 0 and v_huge["albedo"][1] == 255 and abs(v_huge["albedo"][2] - 188) <= 3
              and v_huge["ao"] == 255 and v_huge["metallic"] == 255 and v_huge["reflectance"] == 255
              and v_huge["roughness"] >= 0.99 and all(math.isfinite(x) for x in v_huge["emissive"])
              and v_huge["emissive"][0] == 0.0 and v_huge["emissive"][1] == 65408.0 and abs(v_huge["emissive"][2] - 512.0) <= 128.0
              and abs(v_huge["nx"] - 0.5) <= 0.015 and abs(v_huge["ny"] - 0.5) <= 0.015 and v_huge["z_bit"] == 2,
              str(v_huge))

        # 6. A hook that changes nothing
        for nm in KEPT:
            far = furthest(read_gbuffer(pipe_graft_front, nm), read_gbuffer(pipe_graft_front, f"keep_{nm}"))
            check(f"{vname}: an empty hook leaves '{nm}' as it is", far <= 1, f"at most {far} step(s) of a channel")

        # 7. The context, field by field
        bent_vs = vs_v1_bent if is_v1_debug(stock_fs) else vs_v0_bent
        struct.pack_into("<3i", buffers["g_constants"], 0x330, *(round(k * 131072) for k in CAMERA))
        struct.pack_into("<f", buffers["g_constants"], 0xBC, 2.5)
        struct.pack_into("<f", buffers["g_constants"], 0x240 + 20, 0.5)
        for front in (1, 0):
            pipe_bent, _ = make_pipe(bent_vs, grafted_fs, front=front)
            for group in range(12):
                g = read_gbuffer(pipe_bent, f"context_{group}")
                worst = max(abs(a - b) for x, y in ((40, 60), (128, 128), (200, 90), (77, 201))
                            for a, b in zip(values(g, x, y)["emissive"], expected_context(group, x, y, front)))
                check(f"{vname}: context group {group}, {'front' if front else 'back'} face", worst <= 0.02, f"off by {worst:.4f}")
        struct.pack_into("<3i", buffers["g_constants"], 0x330, 10 * 131072, 20 * 131072, 30 * 131072)
        struct.pack_into("<f", buffers["g_constants"], 0xBC, 0.0)
        struct.pack_into("<f", buffers["g_constants"], 0x240 + 20, 1.0)

        # 8. Over the older patches, idle and at work: +40 of the instance holds the highlight and the glow, +44 the emissive factor and overlay
        INSTANCES = ((0, 0xFFFFFF00), (1, 0xFFFFFF00), (0x00FF8001, 0xFFFFFF00), (0xA5C3F102, 0x7F40FFFF), (0xFFFFFFFF, 0x12345678))
        stock_of = {}
        for stages in ("g", "m", "o", "gm", "go", "mo", "gmo"):
            before, _ = make_pipe(vs, composed(stock_fs, stages), front=1)
            after, _ = make_pipe(vs, composed(stock_fs, stages + "s"), front=1)
            same, kept, worked = True, True, set()
            for m3, m4 in INSTANCES if len(stages) != 2 else INSTANCES[-1:]:
                struct.pack_into("<II", buffers["g_instanceData"], 0x28, m3, m4)
                for nm in NON_MOD:
                    a = read_gbuffer(before, nm)
                    same = same and a == read_gbuffer(after, nm)
                    if (nm, m3) not in stock_of:
                        stock_of[nm, m3] = read_gbuffer(pipe_stock_front, nm)
                    if a != stock_of[nm, m3]:
                        worked.add(nm)
                kept = kept and furthest(read_gbuffer(before, "plain_maps"), read_gbuffer(after, "keep_plain_maps")) <= 1
            struct.pack_into("<II", buffers["g_instanceData"], 0x28, 0, 0xFFFFFF00)
            check(f"{vname}: over '{stages}' no pixel without a shader changes", same, f"the patches draw something on {sorted(worked)}")
            check(f"{vname}: over '{stages}' the patches still draw on a material with a hook", kept)
            check(f"{vname}: over '{stages}' a hook draws the same", read_gbuffer(after, "probe_mat") == read_gbuffer(pipe_graft_front, "probe_mat"))

        # 9. Detail, a second layer and a shader on one material
        plain = read_gbuffer(pipe_stock_front, "plain_layered")
        check(f"{vname}: the game's own shader draws the layered material the same with a tag", plain == read_gbuffer(pipe_stock_front, "seen_color"))
        color, normal = read_gbuffer(pipe_graft_front, "seen_color"), read_gbuffer(pipe_graft_front, "seen_normal")
        others = max(furthest([*plain[:3], b"", *plain[4:]], [*g[:3], b"", *g[4:]]) for g in (color, normal))
        check(f"{vname}: the shader on the layered material changes only what it writes", others <= 1, f"at most {others} step(s)")
        shown, blended = 0.0, set()
        for x in (16, 48, 80, 112, 144, 176, 208, 240):
            v = values(color, x, 128)
            blended.add(v["albedo"])
            shown = max(shown, *(abs(a - to_linear(b / 255)) for a, b in zip(v["emissive"], v["albedo"])))
        check(f"{vname}: the hook sees the blended colour of both layers", shown <= 0.02 and len(blended) >= 4, f"off by {shown:.4f}, {len(blended)} colours")
        normals = {tuple(round(k, 2) for k in values(normal, x, 128)["emissive"]) for x in range(4, 256, 8)}
        check(f"{vname}: the hook sees the normal with the detail in it", len(normals) >= 3, f"{len(normals)} normals")

        # 10. Quick non-mod draw timing check (stock vs grafted, 100 timed draws after 10 warmup)
        for _ in range(10):
            draw_one(pipe_stock, "plain_maps")
            draw_one(pipe_graft, "plain_maps")
        ts = [draw_one(pipe_stock, "plain_maps") for _ in range(40)]
        tg = [draw_one(pipe_graft, "plain_maps") for _ in range(40)]
        print(f"  {vname}: non-mod plain_maps median (256x256) stock={statistics.median(ts)*1e3:.1f}us grafted={statistics.median(tg)*1e3:.1f}us",
              flush=True)

    print(f"{'all checks held' if failures == 0 else str(failures) + ' checks failed'} on {dev.info}", flush=True)
    lib.vg_shutdown()
finally:
    import shutil
    shutil.rmtree(tmp, ignore_errors=True)
sys.exit(1 if failures else 0)
