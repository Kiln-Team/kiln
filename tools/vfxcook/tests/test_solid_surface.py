#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Solid materials' surface hooks: built with kiln-vfxcook surface build, verified and linked by the cook into Kiln's solid surface
module (cook/spvlink.cpp), evaluated on the CPU through spvsim at cs_main, and grafted into all four reachable Model_GBuffer_*GpuCulling2*
fragment shaders (cook/solid_graft.cpp).

    python3 tools/vfxcook/tests/test_solid_surface.py -v

Needs glslangValidator (skipped without it); spirv-val checks linked and grafted modules when installed (KILN_REQUIRE_SPIRV_VAL=1 makes it
required). With KILN_GAME (read only), grafts all 4 unique real game Model_GBuffer_*GpuCulling2* shaders, verifies composition with
mesh_glow + subsurface_mark + overlay_patch, verifies spirv-val on every variant, and verifies structural refusals (reserved tag bit read,
older SPIR-V). What it can't show: a GPU running the grafted shaders (solid_gpu.py does), or in-game rendering.
"""
import hashlib
import json
import math
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
REPO = HERE.parents[2]
sys.path.insert(0, str(REPO / "native" / "services" / "vfx" / "shaders" / "test"))

from spvsim import Buffer, Sim, f2u, u2f  # noqa: E402
from test_material import MatMod, block_fields, decoded  # noqa: E402
from test_vfxcook import Mod, cook, png, run  # noqa: E402

HAVE_GLSLANG = shutil.which("glslangValidator") is not None
HAVE_SPIRV_VAL = shutil.which("spirv-val") is not None
SAMPLE = REPO / "mods" / "samples" / "MaterialSample"
ABI = 1  # KILN_SOLID_ABI
PROBE = 256  # bytes per probe of kiln_solid_linkable.hlsl::cs_main
CUT_PROBE = 32  # and of kiln_cut_linkable.hlsl::cs_main
TAG_SHIFT = 18
TAG_MASK = 0x1FFF << TAG_SHIFT

KIT = '#include "kiln_solid.hlsl"\n'
MAIN = '#include "kiln_solid_main.hlsl"\n'

# Shared hook reading tint and all 16 constants (c0..c3).
TINT_GLOW = KIT + """
void tint_glow(inout KilnSolid s, KilnSolidContext c)
{
    s.color = c.tint * c.c0.x;
    s.roughness = c.c0.y;
    s.metallic = c.c0.z;
    s.reflectance = c.c0.w;
    s.ao = c.c1.x;
    s.emissive = float3(c.c1.y + c.c2.x, c.c2.y + c.c2.z, c.c3.x + c.c3.w);
}
#define KILN_SOLID tint_glow
""" + MAIN

# Reads every KilnSolidContext field and writes all 7 KilnSolid outputs.
FULL_PROBE = KIT + """
void full_probe(inout KilnSolid s, KilnSolidContext c)
{
    s.color = float3(c.uv.x, c.worldPosition.y * 0.1f, c.modelPosition.z);
    s.ao = c.coverage * (c.frontFacing > 0.0f ? 0.8f : 0.4f);
    s.normal = normalize(c.vertexNormal + c.tangent * 0.5f + c.bitangent * 0.25f);
    s.roughness = saturate(c.uvFootprint.x + c.worldFootprint + c.modelFootprint);
    s.metallic = saturate(c.vertexColor.r * c.exposure);
    s.reflectance = saturate(abs(c.viewDirection.z));
    s.emissive = c.tint * (1.0f + c.time) + float3(c.c0.x, c.c1.w, c.c3.z);
}
#define KILN_SOLID full_probe
""" + MAIN

# The lengths of the three basis vectors, and kiln_fade over each kind of footprint.
BASIS = KIT + """
void basis(inout KilnSolid s, KilnSolidContext c)
{
    s.color = 0.5f * float3(length(c.vertexNormal), length(c.tangent), length(c.bitangent));
    s.normal = kiln_tangent_normal(c, float3(0.6f, 0.0f, 0.8f));
    s.roughness = kiln_fade(0.1f, c.uvFootprint);
    s.metallic = kiln_fade(0.1f, c.worldFootprint);
}
#define KILN_SOLID basis
""" + MAIN

# Hostile behaviors selected by c0.x:
#   1 = endless loop, 2 = NaN in all 7 outputs, 3 = Inf/huge/negative values, 4 = zero normal, else = OOB array index c0.y
HOSTILE = KIT + """
void hostile(inout KilnSolid s, KilnSolidContext c)
{
    if (c.c0.x == 1.0f) {
        float x = 0.0f;
        [loop] while (x > -1.0f) { x += 1.0f; }
        s.emissive = float3(x, 0.0f, 0.0f);
        return;
    }
    if (c.c0.x == 2.0f) {
        float nanv = asfloat(0x7fc00000u);
        s.color = float3(nanv, nanv, nanv);
        s.normal = float3(nanv, 0.0f, 1.0f);
        s.roughness = nanv;
        s.metallic = nanv;
        s.emissive = float3(nanv, nanv, nanv);
        s.ao = nanv;
        s.reflectance = nanv;
        return;
    }
    if (c.c0.x == 3.0f) {
        s.color = float3(-2.0f, 5.0f, 0.25f);
        s.normal = float3(1e30f, 0.0f, 0.0f);
        s.roughness = -1.0f;
        s.metallic = 9.0f;
        s.emissive = float3(-5.0f, 1e30f, 42.0f);
        s.ao = 4.0f;
        s.reflectance = -0.5f;
        return;
    }
    if (c.c0.x == 4.0f) {
        s.normal = float3(0.0f, 0.0f, 0.0f);
        s.color = float3(0.25f, 0.5f, 0.75f);
        return;
    }
    float a[4] = {0.1f, 0.2f, 0.3f, 0.4f};
    int i = (int)c.c0.y;
    s.roughness = a[i];
}
#define KILN_SOLID hostile
""" + MAIN

# A blade that ends where its left distance falls below 0, with a rim that glows by the same number (KILN_SOLID and KILN_CUT in one file).
CUT_BLADE = KIT + """
float blade_left(KilnCutContext c)
{
    return c.c0.x - c.modelPosition.y + c.uv.x * kiln_constant(c, 13u) - c.time * c.tint.r;
}
void blade_glow(inout KilnSolid s, KilnSolidContext c)
{
    s.emissive = c.tint * saturate(1.0f - blade_left(kiln_cut_context(c)));
}
#define KILN_SOLID blade_glow
#define KILN_CUT blade_left
""" + MAIN

# Only a cut: nothing about the look changes.
CUT_ONLY = KIT + """
float half_of_it(KilnCutContext c) { return c.uv.y - 0.5f; }
#define KILN_CUT half_of_it
""" + MAIN

# A cut by the material's third picture, which its look doesn't read.
CUT_PICTURE = KIT + """
float worn(KilnCutContext c) { return kiln_picture(2u, c.uv * 2.0f).r - c.c0.x; }
#define KILN_CUT worn
""" + MAIN

# What c0.x picks: 1 an endless loop that counts up, 100 + n the bits BITS[n], else an index far out of its array.
CUT_BITS = (0x7FC00000, 0xFFC00000, 0xFF800001, 0xFF800000, 0x7F800000, 0x80000000, 0x00000000, 0x80000001, 0xBF800000, 0x3F800000)
CUT_HOSTILE = KIT + """
float hostile_cut(KilnCutContext c)
{
    if (c.c0.x == 1.0f) {
        float x = 0.0f;
        [loop] while (x > -1.0f) { x += 1.0f; }
        return -x;
    }
    uint bits[%d] = {%s};
    if (c.c0.x >= 100.0f) return asfloat(bits[(uint)(c.c0.x - 100.0f)]);
    float a[4] = {1.0f, 1.0f, 1.0f, -1.0f};
    return a[(int)c.c0.y];
}
#define KILN_CUT hostile_cut
""" % (len(CUT_BITS), ", ".join(f"{b}u" for b in CUT_BITS)) + MAIN

# A solid shader as 1.1.0-beta.1's kit made it: its structs written out, so a change to the kit's can't hide here.
FROZEN_110 = """
struct KilnSolid { float3 color; float3 normal; float roughness; float metallic; float3 emissive; float ao; float reflectance; };
struct KilnSolidContext {
    float2 uv; float2 uvFootprint; float3 worldPosition; float worldFootprint; float3 modelPosition; float modelFootprint; float3 viewDirection;
    float3 vertexNormal; float3 tangent; float3 bitangent; float4 vertexColor; float coverage; float time; float exposure; float frontFacing;
    float3 tint; float4 c0; float4 c1; float4 c2; float4 c3;
};
void kiln_solid_hook(inout KilnSolid s, KilnSolidContext c) { s.roughness = c.c3.w; s.color = c.tint; }
[numthreads(32, 1, 1)] void cs_main() { KilnSolid s = (KilnSolid)0; KilnSolidContext c = (KilnSolidContext)0; kiln_solid_hook(s, c); }
"""


def build(sources):
    """{name: HLSL} -> {name: (bytes or None, report)}, through kiln-vfxcook surface build in a temp mod."""
    with tempfile.TemporaryDirectory() as d:
        src = Path(d) / "surfaces"
        src.mkdir()
        for name, text in sources.items():
            (src / f"{name}.hlsl").write_text(text)
        p = run("surface", "build", "--mod", d, ok=(0, 1))
        got = {}
        for r in json.loads(p.stdout):
            name = Path(r["source"]).stem
            spv = src / "build" / f"{name}.spv"
            got[name] = (spv.read_bytes() if spv.exists() and r.get("ok") else None, r)
        return got


def check(path, kind="surface"):
    p = run(kind, "check", path, ok=(0, 1))
    return json.loads(p.stdout)[0]


def without_stamp(code, replace=None):
    """The module with its Kiln solid stamp dropped, or replaced with another string."""
    w = list(struct.unpack(f"<{len(code) // 4}I", code))
    out, i = w[:5], 5
    while i < len(w):
        op, wc = w[i] & 0xFFFF, w[i] >> 16
        text = struct.pack(f"<{wc - 1}I", *w[i + 1:i + wc]).split(b"\0")[0] if op == 4 else b""
        if op == 4 and text.startswith(b"kiln-vfx-solid-"):
            if replace is not None:
                b = replace.encode() + b"\0"
                b += b"\0" * (-len(b) % 4)
                out += [(1 + len(b) // 4) << 16 | 4, *struct.unpack(f"<{len(b) // 4}I", b)]
        else:
            out += w[i:i + wc]
        i += wc
    return struct.pack(f"<{len(out)}I", *out)


def graft(fs, solid_mod):
    with tempfile.TemporaryDirectory() as d:
        a, b, out = Path(d) / "fs.spv", Path(d) / "solid.spv", Path(d) / "grafted.spv"
        a.write_bytes(fs)
        b.write_bytes(solid_mod)
        p = run("surface", "graft", a, b, "--out", out, ok=(0, 1))
        r = json.loads(p.stdout)
        r["rc"] = p.returncode
        return r, (out.read_bytes() if out.exists() else None)


def build_composer(exe):
    """solid_compose.cpp: the older patches of the G-buffer shader and the solid graft, in the order kiln.ui applies them."""
    ui, cook_dir = REPO / "native" / "services" / "ui", REPO / "native" / "services" / "vfx" / "cook"
    subprocess.run(["g++", "-std=c++20", "-O1", f"-I{ui}", f"-I{cook_dir}", f"-I{REPO / 'native' / 'third_party'}",
                    str(Path(__file__).resolve().parent / "solid_compose.cpp"), str(ui / "mesh_glow_patch.cpp"), str(ui / "subsurface_mark.cpp"),
                    str(ui / "overlay_patch.cpp"), str(cook_dir / "solid_graft.cpp"), "-o", str(exe)], check=True)
    return exe


_GAME_GBUFFER = None
_GAME_OTHERS = None


def game_shaders():
    """({label: bytes} for all unique Model_GBuffer_*GpuCulling2* FS variants, {name: bytes} non-gbuffer) from KILN_GAME."""
    global _GAME_GBUFFER, _GAME_OTHERS
    if not os.environ.get("KILN_GAME"):
        return None, None
    if _GAME_GBUFFER is None:
        import gpu  # reads renderer.gpc through tools/kfc (read only)
        g = gpu.GpcLayouts()
        r = g.gpc["renderer/renderer.gpc"]
        blob = g.code_blob("renderer/renderer.gpc")
        gb = {}
        seen = set()
        for pipe in r["rasterPipelines"]:
            name = pipe["name"]
            if not (name.startswith("Model_GBuffer_") and "GpuCulling2" in name):
                continue
            fs = pipe.get("fsShaderCode") or {}
            for vi, var in enumerate(fs.get("variants") or []):
                rng = var["strippedCode"]["range"]
                code = blob[rng["start"]:rng["start"] + rng["count"]]
                h = hashlib.sha256(code).hexdigest()[:12]
                if h not in seen:
                    seen.add(h)
                    gb[f"{name}[v{vi}]"] = code
        others = {}
        for target in ("GridRfx_Transparent_GpuCulling2_Instanced", "Model_Visibility_Discard_GpuCulling2_Instanced"):
            pipe = next(x for x in r["rasterPipelines"] if x["name"] == target)
            others[target] = g.module("renderer/renderer.gpc", pipe["fsShaderCode"])
        _GAME_GBUFFER, _GAME_OTHERS = gb, others
    return _GAME_GBUFFER, _GAME_OTHERS


_GAME_MODELS = None


def game_model_shaders():
    """{"pipeline.stage": bytes}: every distinct shader of the pipelines that draw models and building chunks, from KILN_GAME."""
    global _GAME_MODELS
    if _GAME_MODELS is None:
        import gpu
        g = gpu.GpcLayouts()
        blob, seen = g.code_blob("renderer/renderer.gpc"), {}
        for pipe in g.gpc["renderer/renderer.gpc"]["rasterPipelines"]:
            if not pipe["name"].startswith(("Model_", "PbrModelChunk_")):
                continue
            for stage, code in pipe.items():
                for var in code["variants"] if stage.endswith("ShaderCode") and code else ():
                    at = var["strippedCode"]["range"]
                    seen.setdefault(bytes(blob[at["start"]:at["start"] + at["count"]]), f"{pipe['name']}.{stage[:2]}")
        _GAME_MODELS = {}
        for code, name in seen.items():
            _GAME_MODELS[name if name not in _GAME_MODELS else f"{name}.{len(_GAME_MODELS)}"] = code
    return _GAME_MODELS


class SolidProbe:
    """Evaluates cooked/solid_surface.spv at cs_main through spvsim (256-byte probe buffer)."""

    def __init__(self, code):
        self.sim = Sim(code)

    def __call__(self, tag, *,
                 uv=(0.25, 0.75), uv_fp=(0.01, 0.02),
                 world=(1.0, 2.0, 3.0), world_fp=0.05,
                 model=(0.1, 0.2, 0.3), model_fp=0.04,
                 view=(0.0, 0.0, 1.0), time=0.0,
                 geom_n=(0.0, 0.0, 1.0), exposure=1.0,
                 tangent=(1.0, 0.0, 0.0), coverage=1.0,
                 bitangent=(0.0, 1.0, 0.0), front=1.0,
                 vcol=(1.0, 1.0, 1.0, 1.0),
                 color=(0.5, 0.4, 0.3), ao=0.9,
                 normal=(0.0, 0.0, 1.0), roughness=0.5,
                 emissive=(0.0, 0.0, 0.0), metallic=0.1,
                 reflectance=0.5):
        buf = Buffer("kiln_solid_probes", PROBE)
        buf.put_u32(0, tag)
        floats_in = [
            *uv, *uv_fp,
            *world, world_fp,
            *model, model_fp,
            *view, time,
            *geom_n, exposure,
            *tangent, coverage,
            *bitangent, front,
            *vcol,
            *color, ao,
            *normal, roughness,
            *emissive, metallic,
            reflectance,
        ]
        for i, val in enumerate(floats_in):
            buf.put_f32(16 + 4 * i, val)
        self.sim.run({(0, 0): buf}, Buffer("pc", 16), 0)
        out = [buf.f32(196 + 4 * i) for i in range(13)]
        return {
            "color": out[0:3],
            "ao": out[3],
            "normal": out[4:7],
            "roughness": out[7],
            "emissive": out[8:11],
            "metallic": out[11],
            "reflectance": out[12],
            "raw": out,
        }


class CutProbe:
    """Evaluates cooked/solid_cut.spv at cs_main through spvsim: whether the pixel is left out."""

    def __init__(self, code):
        self.sim = Sim(code)

    def __call__(self, tag, uv=(0.25, 0.75), position=(0.0, 0.0, 0.0), time=0.0):
        buf = Buffer("kiln_cut_probes", CUT_PROBE)
        buf.put_u32(0, tag)
        for i, val in enumerate((*uv, *position, time)):
            buf.put_f32(4 + 4 * i, val)
        self.sim.run({(0, 0): buf}, Buffer("pc", 16), 0)
        return {0: False, 1: True}[buf.u32(28)]


def material_tag(c, mod, name):
    entry = next(m for m in c.report["materials"] if m["mod"] == mod and m["name"] == name)
    v = c.decoded(entry["guid"], "keen::RenderMaterialResource")
    _, _, u = block_fields(v)
    flags = u(0xF0)
    return (flags & TAG_MASK) >> TAG_SHIFT


@unittest.skipUnless(HAVE_GLSLANG, "needs glslangValidator")
class Kit(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.built = build({"tint_glow": TINT_GLOW, "full_probe": FULL_PROBE, "hostile": HOSTILE})

    def test_solid_hook_module_is_stamped_and_links(self):
        for name in ("tint_glow", "full_probe", "hostile"):
            code, r = self.built[name]
            self.assertTrue(r["ok"], r)
            self.assertIn(b"kiln-vfx-solid-%d" % ABI, code)
            self.assertEqual(r["abi"], str(ABI))
            self.assertEqual(r.get("kind"), "solid", r)
            self.assertGreater(r["linkedBytes"], len(code) // 4)
            if HAVE_SPIRV_VAL or os.environ.get("KILN_REQUIRE_SPIRV_VAL") == "1":
                self.assertEqual(r.get("validated"), "spirv-val passed", r)

    def test_loops_and_indices_are_counted(self):
        _, r = self.built["hostile"]
        self.assertEqual(r["loops"], 1)
        self.assertGreater(r["loopCap"], 0)
        self.assertGreaterEqual(r["clampedIndices"], 1)
        self.assertLessEqual(r["cost"] * r["loopCap"], r["budget"])

    def test_doc_and_sample_solid_shaders_build(self):
        doc = (REPO / "docs" / "kiln" / "modding" / "materials.md").read_text()
        blocks = re.findall(r"```hlsl\n(.*?)```", doc, flags=re.S)
        # First block is transparent's veil; blocks 1..3 are the three ready-to-copy solid examples.
        self.assertGreaterEqual(len(blocks), 4)
        sample = {f"sample_{n}": (SAMPLE / "surfaces" / f"{n}.hlsl").read_text() for n in ("blade_runes", "burning_blade")}
        built = build({
            "doc_lava": blocks[1],
            "doc_frost": blocks[2],
            "doc_blade": blocks[3],
            "doc_rust": blocks[4],
            "doc_flames": blocks[5],
            "doc_holes": blocks[6],
            "doc_burning": blocks[7],
        } | sample)
        for name, (code, r) in built.items():
            self.assertTrue(r["ok"], (name, r))
            self.assertEqual(r.get("kind"), "solid", (name, r))
            self.assertIn(b"kiln-vfx-solid-%d" % ABI, code)
            if HAVE_SPIRV_VAL or os.environ.get("KILN_REQUIRE_SPIRV_VAL") == "1":
                self.assertEqual(r.get("validated"), "spirv-val passed", (name, r))
            self.assertEqual(r["pictures"], {"doc_rust": 2, "doc_flames": 1, "doc_burning": 2, "sample_burning_blade": 2}.get(name, 0), name)
            self.assertEqual(r["cuts"], name in ("doc_holes", "doc_burning", "sample_burning_blade"), name)
            self.assertNotIn("note", r, name)   # the page shows no read that guesses

    def test_the_pages_first_shader_works_as_written(self):
        """docs/kiln/modding/materials.md, "Solid surface shaders": its steps 1 to 3, with nothing added."""
        page = (REPO / "docs" / "kiln" / "modding" / "materials.md").read_text(encoding="utf-8").split("\n## Solid surface shaders\n")[1].split("\n## ")[0]
        block = json.loads(re.search(r"```json\n(.*?)```", page, flags=re.S)[1])
        (name, material), = block["materials"].items()
        shader = Path(material["shader"]).stem
        source = next(h for h in re.findall(r"```hlsl\n(.*?)```", page, flags=re.S) if f"void {shader}(" in h)
        with tempfile.TemporaryDirectory() as t:
            m = Mod(t, "beginner", None, raw_doc=json.dumps({"format": 1, **block}))
            (m.dir / "surfaces").mkdir()
            (m.dir / "surfaces" / f"{shader}.hlsl").write_text(source)
            built = json.loads(run("surface", "build", "--mod", str(m.dir), ok=(0,)).stdout)
            self.assertTrue((m.dir / material["shader"]).is_file(), built)
            c = cook(m, tmp=t)
            self.assertEqual((c.report["errors"], c.report["warnings"]), ([], []))
            got, = c.report["materials"]
            self.assertEqual((got["name"], got["shader"], got["shaderConstants"], got["hook"]), (name, material["shader"], material["shaderConstants"], True))

    def test_the_pages_shaders_that_cut_work_as_written(self):
        """docs/kiln/modding/materials.md, "Cutting holes": the round holes and the steps of the burning blade, with the sample's pictures."""
        page = (REPO / "docs" / "kiln" / "modding" / "materials.md").read_text(encoding="utf-8").split("\n### Cutting holes\n")[1].split("\n### ")[0]
        sources = re.findall(r"```hlsl\n(.*?)```", page, flags=re.S)
        blocks = [json.loads(j)["materials"] for j in re.findall(r"```json\n(.*?)```", page, flags=re.S)]
        self.assertEqual((len(sources), len(blocks)), (2, 2))
        for source, block in zip(sources, blocks):
            (name, material), = block.items()
            with self.subTest(name), tempfile.TemporaryDirectory() as t:
                m = Mod(t, "beginner", None, raw_doc=json.dumps({"format": 1, "materials": block}),
                        files={f"surfaces/{Path(material['shader']).stem}.hlsl": source.encode()})
                shutil.copytree(SAMPLE / "textures", m.dir / "textures")
                built, = json.loads(run("surface", "build", "--mod", str(m.dir), ok=(0,)).stdout)
                self.assertTrue(built["cuts"] and (m.dir / material["shader"]).is_file(), built)
                c = cook(m, tmp=t)
                self.assertEqual((c.report["errors"], c.report["warnings"]), ([], []))
                got, = c.report["materials"]
                self.assertEqual((got["name"], got["shader"], got["hook"], got["cuts"]), (name, material["shader"], True, True))
                self.assertEqual(got["shaderConstants"], [struct.unpack("f", struct.pack("f", k))[0] for k in material["shaderConstants"]])
        # and the blade is the sample's own, word for word
        self.assertEqual(blocks[1]["burning_blade"], json.loads((SAMPLE / "blocks" / "materials.json").read_text())["materials"]["burning_blade"])
        kept = (SAMPLE / "surfaces" / "burning_blade.hlsl").read_text(encoding="utf-8")
        self.assertEqual(sources[1], kept[kept.index("#include"):])

    def test_the_samples_blade_burns_away_and_comes_back(self):
        """mods/samples/MaterialSample as it is packed: its blocks, its pictures and its built shaders. On the CPU a picture reads 0."""
        with tempfile.TemporaryDirectory() as t:
            m = Mod(t, "sample", None, raw_doc=(SAMPLE / "blocks" / "materials.json").read_text())
            shutil.copytree(SAMPLE / "textures", m.dir / "textures")
            shutil.copytree(SAMPLE / "surfaces" / "build", m.dir / "surfaces" / "build")
            c = cook(m, tmp=t)
            self.assertEqual((c.report["errors"], c.report["warnings"]), ([], []))
            self.assertTrue(all(x["hook"] for x in c.report["materials"] if x.get("shader")))
            self.assertEqual([x["name"] for x in c.report["materials"] if x.get("cuts")], ["burning_blade"])
            cut, tag = CutProbe((c.out / "cooked" / "solid_cut.spv").read_bytes()), material_tag(c, "sample", "burning_blade")
            blade = [0.05 + 0.1 * n for n in range(11)]   # the sword's blade: 5 cm to 1.05 m above its grip
            half = math.pi / 0.8                          # shaderConstants[1]: 0.8

            def gone(time, noise=0.0):                    # what the noise would add to the length, taken off the place
                return [cut(tag, (0.5, 0.5), (0.0, y - 0.15 * noise, 0.0), time) for y in blade]
            self.assertEqual([gone(0.0), gone(2 * half)], [[False] * 11] * 2)        # whole
            self.assertEqual([gone(half), gone(half, 1.0)], [[True] * 11] * 2)       # nothing left, however bright the noise
            now = gone(half / 2)
            self.assertEqual(now, sorted(now))                                       # between the two it burns from the tip
            self.assertTrue(any(now) and not all(now), now)

    def test_refused(self):
        bad = build({
            "buffer": "RWByteAddressBuffer leak : register(u0);\n" + KIT +
                      "void f(inout KilnSolid s, KilnSolidContext c) { leak.Store(0, 1u); s.color = c.tint; }\n#define KILN_SOLID f\n" + MAIN,
            "texture": "Texture2D<float4> tex : register(t0); SamplerState smp : register(s0);\n" + KIT +
                       "void f(inout KilnSolid s, KilnSolidContext c) { s.color = tex.SampleLevel(smp, c.uv, 0).rgb; }\n#define KILN_SOLID f\n" + MAIN,
            "deriv": KIT + "void f(inout KilnSolid s, KilnSolidContext c) { s.roughness = ddx(c.uv.x); }\n#define KILN_SOLID f\n" + MAIN,
            "discard": KIT + "void f(inout KilnSolid s, KilnSolidContext c) { if (c.uv.x < 0.5f) discard; }\n#define KILN_SOLID f\n" + MAIN,
            "signature": "void kiln_solid_hook(float4 v) {}\n[numthreads(32,1,1)] void cs_main() { kiln_solid_hook(float4(0,0,0,0)); }\n",
            "nohook": "[numthreads(32,1,1)] void cs_main() { }\n",
            "recursion": KIT + "float g(float x);\nfloat h(float x) { return x > 1.0f ? g(x - 1.0f) : x; }\nfloat g(float x) { return h(x); }\n"
                         "void f(inout KilnSolid s, KilnSolidContext c) { s.roughness = h(c.c0.x); }\n#define KILN_SOLID f\n" + MAIN,
        })
        for name, (_, r) in bad.items():
            self.assertFalse(r["ok"], (name, r))
        self.assertIn("outside what a hook module may use", bad["buffer"][1]["problem"])
        self.assertIn("kiln_solid_hook() has another signature", bad["signature"][1]["problem"])
        self.assertIn("defines no kiln_surface_hook", bad["nohook"][1]["problem"])

    def test_stamps_and_cross_kind(self):
        code, _ = self.built["tint_glow"]
        with tempfile.TemporaryDirectory() as d:
            for name, data, want in (
                ("none.spv", without_stamp(code), "has no Kiln solid surface stamp: build it with kiln-vfxcook surface build"),
                ("old.spv", without_stamp(code, "kiln-vfx-solid-9"), f"was built for solid surface ABI 9, and this Kiln has solid surface ABI {ABI}"),
                ("particle.spv", without_stamp(code, "kiln-vfx-hooks-1"), "is a particle hook module"),
            ):
                (Path(d) / name).write_bytes(data)
                self.assertIn(want, check(Path(d) / name)["problem"])
            (Path(d) / "solid.spv").write_bytes(code)
            self.assertIn("solid material's surface hook", check(Path(d) / "solid.spv", "shader")["problem"])


@unittest.skipUnless(HAVE_GLSLANG, "needs glslangValidator")
class Cooked(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = Path(tempfile.mkdtemp(prefix="kiln-solid-"))
        built = build({
            "tint_glow": TINT_GLOW,
            "full_probe": FULL_PROBE,
            "hostile": HOSTILE,
            "basis": BASIS,
            "trans": '#include "kiln_surface.hlsl"\nfloat4 t(KilnSurface s){return float4(s.tint,1.0f);}\n#define KILN_SURFACE t\n#include "kiln_surface_main.hlsl"\n',
        })
        cls.hooks = {k: v[0] for k, v in built.items()}
        c16_warm = [0.5, 0.2, 0.8, 0.6, 0.9, 1.0, 0.0, 0.0, 2.0, 3.0, 4.0, 0.0, 5.0, 0.0, 0.0, 6.0]
        c16_cold = [1.0, 0.7, 0.1, 0.3, 0.4, 0.5, 0.0, 0.0, 0.25, 1.5, 2.5, 0.0, 0.75, 0.0, 0.0, 1.25]
        mods = [
            MatMod(cls.tmp, "a", {
                "warm": {"kind": "opaque", "tint": "#ff8040", "shader": "surfaces/build/tint_glow.spv", "shaderConstants": c16_warm},
                "cold": {"kind": "metal", "tint": "#2080ff", "shader": "surfaces/build/tint_glow.spv", "shaderConstants": c16_cold},
            }, files={"surfaces/build/tint_glow.spv": cls.hooks["tint_glow"]}),
            MatMod(cls.tmp, "b", {
                "probe": {"kind": "cutout", "tint": "#80ff80", "shader": "surfaces/build/full_probe.spv",
                          "shaderConstants": [0.1, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.2, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.3, 0.0]},
                "plain": {"kind": "opaque", "tint": "#ffffff"},
                "rep": {"replaces": "01234567-89ab-cdef-0123-456789abcdef", "kind": "opaque", "tint": "#ff4080",
                        "shader": "surfaces/build/tint_glow.spv", "shaderConstants": [1.0, 0.3, 0.4, 0.5]},
            }, files={"surfaces/build/full_probe.spv": cls.hooks["full_probe"], "surfaces/build/tint_glow.spv": cls.hooks["tint_glow"]}),
            MatMod(cls.tmp, "c", {
                "bad": {"kind": "opaque", "tint": "#ffffff", "shader": "surfaces/build/bad.spv"},
                "wrong_kind": {"kind": "opaque", "tint": "#ffffff", "shader": "surfaces/build/trans.spv"},
            }, files={
                "surfaces/build/bad.spv": without_stamp(cls.hooks["tint_glow"]),
                "surfaces/build/trans.spv": cls.hooks["trans"],
            }),
            MatMod(cls.tmp, "d", {
                f"h{k}": {"kind": "opaque", "tint": "#ffffff", "shader": "surfaces/build/hostile.spv", "shaderConstants": [float(k), arg]}
                for k, arg in ((1, 0.0), (2, 0.0), (3, 0.0), (4, 0.0), (5, 1e9), (6, -5.0))
            }, files={"surfaces/build/hostile.spv": cls.hooks["hostile"]}),
            MatMod(cls.tmp, "e", {"basis": {"kind": "opaque", "shader": "surfaces/build/basis.spv"}},
                   files={"surfaces/build/basis.spv": cls.hooks["basis"]}),
        ]
        cls.c = cook(*mods, tmp=cls.tmp)
        cls.mats = {(m["mod"], m["name"]): m for m in cls.c.report["materials"]}
        cls.code = (cls.c.out / "cooked" / "solid_surface.spv").read_bytes()
        cls.probe = SolidProbe(cls.code)

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.tmp, ignore_errors=True)

    def test_one_module_one_copy_per_hook_and_flags_tags(self):
        s = self.c.report["solidSurfaceModule"]
        self.assertEqual(s["cases"], 11)  # warm, cold, probe, rep, h1..h6, basis
        self.assertEqual(len(s["hooks"]), 4)  # tint_glow (3 mats), full_probe (1), hostile (6), basis (1)
        self.assertEqual(s["file"], "cooked/solid_surface.spv")
        self.assertEqual(s["bytes"], len(self.code))
        tags = {}
        for k in (("a", "warm"), ("a", "cold"), ("b", "probe"), ("b", "rep")):
            self.assertTrue(self.mats[k]["hook"], k)
            t = material_tag(self.c, *k)
            self.assertGreater(t, 0, k)
            self.assertLessEqual(t, 8191, k)
            tags[k] = t
        self.assertEqual(len(set(tags.values())), len(tags))
        for k in (("b", "plain"), ("c", "bad"), ("c", "wrong_kind")):
            self.assertFalse(self.mats[k].get("hook", False), k)
            self.assertEqual(material_tag(self.c, *k), 0, k)
        self.assertTrue(any("bad.spv" in w and "has no Kiln solid surface stamp" in w for w in self.c.report["warnings"]), self.c.report["warnings"])
        self.assertTrue(any("trans.spv" in w and "transparent" in w for w in self.c.report["warnings"]), self.c.report["warnings"])
        self.assertNotIn("solid_surface", json.dumps(self.c.manifest))

    @unittest.skipUnless(HAVE_SPIRV_VAL or os.environ.get("KILN_REQUIRE_SPIRV_VAL") == "1", "needs spirv-val")
    def test_linked_module_passes_spirv_val(self):
        p = subprocess.run(["spirv-val", "--target-env", "vulkan1.2", "--scalar-block-layout",
                            str(self.c.out / "cooked" / "solid_surface.spv")], capture_output=True, text=True)
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)

    def test_shared_hook_uses_each_materials_tint_and_16_constants(self):
        tw = material_tag(self.c, "a", "warm")
        tc = material_tag(self.c, "a", "cold")
        rw = self.probe(tw)
        rc = self.probe(tc)
        # Verify c0..c3 all arrived accurately
        self.assertAlmostEqual(rw["roughness"], 0.2, places=5)
        self.assertAlmostEqual(rw["metallic"], 0.8, places=5)
        self.assertAlmostEqual(rw["reflectance"], 0.6, places=5)
        self.assertAlmostEqual(rw["ao"], 0.9, places=5)
        self.assertAlmostEqual(rw["emissive"][0], 3.0, places=5)   # c1.y(1) + c2.x(2)
        self.assertAlmostEqual(rw["emissive"][1], 7.0, places=5)   # c2.y(3) + c2.z(4)
        self.assertAlmostEqual(rw["emissive"][2], 11.0, places=5)  # c3.x(5) + c3.w(6)
        self.assertAlmostEqual(rc["roughness"], 0.7, places=5)
        self.assertAlmostEqual(rc["metallic"], 0.1, places=5)
        self.assertAlmostEqual(rc["reflectance"], 0.3, places=5)
        self.assertAlmostEqual(rc["ao"], 0.4, places=5)
        self.assertAlmostEqual(rc["emissive"][0], 0.75, places=5)
        self.assertAlmostEqual(rc["emissive"][1], 4.0, places=5)
        self.assertAlmostEqual(rc["emissive"][2], 2.0, places=5)
        # Tint channels differ cleanly (warm is orange-red, cold is blue)
        self.assertGreater(rw["color"][0], rw["color"][2])
        self.assertGreater(rc["color"][2], rc["color"][0])

    def test_all_context_and_seven_outputs_roundtrip(self):
        tp = material_tag(self.c, "b", "probe")
        r = self.probe(tp, uv=(0.3, 0.7), uv_fp=(0.1, 0.0), world=(1.0, 5.0, 2.0), world_fp=0.15,
                       model=(0.2, 0.3, 0.6), model_fp=0.05, view=(0.0, 0.0, -0.75), time=2.0,
                       geom_n=(0.0, 0.0, 1.0), exposure=0.5, tangent=(1.0, 0.0, 0.0), coverage=0.5,
                       bitangent=(0.0, 1.0, 0.0), front=1.0, vcol=(0.8, 0.4, 0.2, 1.0))
        self.assertAlmostEqual(r["color"][0], 0.3, places=5)
        self.assertAlmostEqual(r["color"][1], 0.5, places=5)
        self.assertAlmostEqual(r["color"][2], 0.6, places=5)
        self.assertAlmostEqual(r["ao"], 0.4, places=5)  # 0.5 * 0.8
        nlen = math.sqrt(0.5**2 + 0.25**2 + 1.0**2)
        self.assertAlmostEqual(r["normal"][0], 0.5 / nlen, places=4)
        self.assertAlmostEqual(r["normal"][1], 0.25 / nlen, places=4)
        self.assertAlmostEqual(r["normal"][2], 1.0 / nlen, places=4)
        self.assertAlmostEqual(r["roughness"], 0.3, places=5)
        self.assertAlmostEqual(r["metallic"], 0.4, places=5)
        self.assertAlmostEqual(r["reflectance"], 0.75, places=5)
        # emissive = tint * 3.0 + (0.1, 0.2, 0.3)
        self.assertGreater(r["emissive"][1], r["emissive"][0])
        self.assertAlmostEqual(r["emissive"][2] - r["emissive"][0], 0.2, places=4)

    def test_basis_vectors_are_unit_and_fade_takes_both_footprints(self):
        tag = material_tag(self.c, "e", "basis")
        # What the game hands over between vertices is shorter than 1 (and a model without tangents has none).
        r = self.probe(tag, geom_n=(0.0, 0.0, 0.8), tangent=(0.7, 0.0, 0.0), bitangent=(0.0, 0.5, 0.0), uv_fp=(0.01, 0.0375), world_fp=0.03125)
        for v in r["color"]:
            self.assertAlmostEqual(v, 0.5, places=5)
        for got, want in zip(r["normal"], (0.6, 0.0, 0.8)):
            self.assertAlmostEqual(got, want, places=5)
        self.assertAlmostEqual(r["roughness"], 0.5, places=4)   # the larger of the two axes
        self.assertAlmostEqual(r["metallic"], 0.75, places=4)
        r = self.probe(tag, tangent=(0.0, 0.0, 0.0), bitangent=(0.0, 0.0, 0.0))
        self.assertEqual(r["color"][1:], [0.0, 0.0])
        self.assertTrue(all(math.isfinite(x) for x in r["raw"]), r)

    def test_zero_and_unknown_tag_leaves_all_seven_fields_bit_identical(self):
        kwargs = dict(color=(0.123, 0.456, 0.789), ao=0.321, normal=(0.0, 0.6, 0.8),
                      roughness=0.654, emissive=(1.25, 2.5, 3.75), metallic=0.875, reflectance=0.425)
        want = [0.123, 0.456, 0.789, 0.321, 0.0, 0.6, 0.8, 0.654, 1.25, 2.5, 3.75, 0.875, 0.425]
        for bad_tag in (0, 8191, 999):
            got = self.probe(bad_tag, **kwargs)["raw"]
            self.assertEqual([f2u(x) for x in got], [f2u(x) for x in want], bad_tag)

    def test_hostile_hooks_end_and_clamp(self):
        loop_cap = self.c.report["solidSurfaceModule"]["hooks"][2]["loopCap"]
        self.probe.sim.steps = 0
        r1 = self.probe(material_tag(self.c, "d", "h1"))
        self.assertTrue(0.0 < r1["emissive"][0] <= loop_cap, r1["emissive"])
        self.assertLess(self.probe.sim.steps, 20 * self.c.report["solidSurfaceModule"]["hooks"][2]["cost"] * loop_cap + 15000)

        pre_n = (0.0, 0.6, 0.8)
        r2 = self.probe(material_tag(self.c, "d", "h2"), normal=pre_n)
        self.assertEqual(r2["color"], [0.0, 0.0, 0.0])
        self.assertEqual(r2["ao"], 0.0)
        self.assertEqual(r2["roughness"], 0.0)
        self.assertEqual(r2["metallic"], 0.0)
        self.assertEqual(r2["reflectance"], 0.0)
        self.assertEqual(r2["emissive"], [0.0, 0.0, 0.0])
        for g, w in zip(r2["normal"], pre_n):
            self.assertAlmostEqual(g, w, places=5)

        r3 = self.probe(material_tag(self.c, "d", "h3"))
        self.assertEqual(r3["color"], [0.0, 1.0, 0.25])
        self.assertEqual(r3["normal"], [1.0, 0.0, 0.0])
        self.assertEqual(r3["roughness"], 0.0)
        self.assertEqual(r3["metallic"], 1.0)
        self.assertEqual(r3["emissive"], [0.0, 65408.0, 42.0])
        self.assertEqual(r3["ao"], 1.0)
        self.assertEqual(r3["reflectance"], 0.0)

        r4 = self.probe(material_tag(self.c, "d", "h4"), normal=pre_n)
        for g, w in zip(r4["normal"], pre_n):
            self.assertAlmostEqual(g, w, places=5)

        r5 = self.probe(material_tag(self.c, "d", "h5"))  # 1e9 unsigned-clamped to a[3] = 0.4
        r6 = self.probe(material_tag(self.c, "d", "h6"))  # -5 unsigned-clamped to a[3] = 0.4 (OpUMin)
        self.assertAlmostEqual(r5["roughness"], 0.4, places=5)
        self.assertAlmostEqual(r6["roughness"], 0.4, places=5)
        for k in range(1, 7):
            self.assertTrue(all(math.isfinite(x) for x in self.probe(material_tag(self.c, "d", f"h{k}"))["raw"]))

    def test_solid_module_is_not_gbuffer(self):
        r, out = graft(self.code, self.code)
        self.assertEqual((r["verdict"], r["rc"], out), ("not_gbuffer", 1, None), r)

    @unittest.skipUnless(os.environ.get("KILN_GAME"), "needs KILN_GAME (a game folder, read only)")
    def test_all_four_game_gbuffer_variants_graft_and_validate(self):
        gb, others = game_shaders()
        self.assertEqual(len(gb), 4, f"expected 4 unique Model_GBuffer_*GpuCulling2* variants, got {list(gb)}")
        for name, fs in gb.items():
            with self.subTest(name):
                r, out = graft(fs, self.code)
                self.assertEqual((r["verdict"], r["rc"]), ("grafted", 0), (name, r))
                self.assertGreater(r["functions"], 1)
                self.assertGreaterEqual(r["privates"], 1)  # hostile's Private lookup array carried into OpEntryPoint
                if HAVE_SPIRV_VAL or os.environ.get("KILN_REQUIRE_SPIRV_VAL") == "1":
                    self.assertEqual(r.get("validated"), "spirv-val passed", (name, r))
                # Verify DontInline (FunctionControl bit 1) was stripped from every grafted function.
                w = struct.unpack(f"<{len(out) // 4}I", out)
                i, fn_count = 5, 0
                while i < len(w):
                    op, wc = w[i] & 0xFFFF, w[i] >> 16
                    if op == 54:  # OpFunction
                        fn_count += 1
                        self.assertEqual(w[i + 3] & 2, 0, f"DontInline left on function #{fn_count} in {name}")
                    i += wc
                self.assertGreater(fn_count, 1)
        for name, fs in others.items():
            with self.subTest(name):
                r, out = graft(fs, self.code)
                self.assertEqual((r["verdict"], r["rc"], out), ("not_gbuffer", 1, None), (name, r))

    @unittest.skipUnless(os.environ.get("KILN_GAME"), "needs KILN_GAME (a game folder, read only)")
    def test_values_the_hook_reads_must_be_there(self):
        """A game version that makes the tangent, exposure or first picture only in a branch, or after the hook's place: refused, on all four."""
        gb, _ = game_shaders()
        for name, fs in gb.items():
            w = struct.unpack(f"<{len(fs) // 4}I", fs)
            insts, i = [], 5
            while i < len(w):
                insts.append(list(w[i : i + (w[i] >> 16)]))
                i += w[i] >> 16
            op = lambda x: x[0] & 0xFFFF  # noqa: E731
            defs = {x[2]: x for x in insts if op(x) in (43, 61, 65, 81, 86)}

            records = {x[1] for x in insts if op(x) == 71 and x[2:] == [6, 244]}                        # the materials' array, by its stride
            record = next(x[2] for x in insts if op(x) == 29 and x[1] in records)
            albedo = next(x[2] for x in insts if op(x) == 72 and x[1] == record and x[3:] == [35, 0x14])

            def first_layer(x):
                """A sample of the picture at material.albedo[0]."""
                image = defs.get(defs[x[3]][3]) if op(defs.get(x[3], [0])) == 86 else None
                chain = defs.get(image[3]) if image and op(image) == 61 else None
                handle = defs.get(chain[-1]) if chain else None
                layer = defs.get(handle[3]) if handle and op(handle) == 81 else None
                maps = defs.get(layer[3]) if layer and op(layer) == 81 else None
                return bool(maps) and op(maps) == 81 and maps[4:] == [albedo] and handle[4:] == [0] and layer[4:] == [0]

            floats = {x[1] for x in insts if op(x) == 22}
            label = {x[1]: n for n, x in enumerate(insts) if op(x) == 248}
            v255 = {x[2] for x in insts if op(x) == 43 and x[3] == 255 and x[1] not in floats}
            site = next(n for n, x in enumerate(insts) if op(x) == 199 and (x[3] in v255 or x[4] in v255) and op(insts[n + 1]) == 171
                        and op(insts[n + 2]) == 247 and op(insts[n + 3]) == 250)  # the highlight's test, where the hook goes in
            found = {
                "tangent": next(n for n, x in enumerate(insts) if op(x) == 79 and len(x) == 8 and x[3] == x[4] and x[5:] == [0, 1, 2]
                                and any(op(y) == 12 and y[4] == 68 and y[6] == x[2] for y in insts)),
                "exposure": next(n for n, x in enumerate(insts) if op(x) == 61 and x[1] in floats and op(defs.get(x[3], [0])) == 65 and len(defs[x[3]]) == 6
                                 and [defs[k][3] for k in defs[x[3]][4:] if k in defs] == [18, 5]),
                "first picture": next(n for n, x in enumerate(insts) if op(x) == 87 and first_layer(x)),
            }
            branch = next(n for n in range(max(found.values()) + 1, site) if op(insts[n]) == 250)   # one before the hook's place
            places = {"in a branch before it": label[insts[branch][2]], "after it": label[insts[site + 3][2]]}
            for what, n in found.items():
                self.assertLess(n, site, what)
                for where, at in places.items():
                    with self.subTest(shader=name, value=what, where=where):
                        moved = insts[:n] + insts[n + 1 : at + 1] + [insts[n]] + insts[at + 1 :]
                        flat = [*w[:5], *(v for x in moved for v in x)]
                        r, out = graft(struct.pack(f"<{len(flat)}I", *flat), self.code)
                        self.assertEqual(r["verdict"], "refused", r)
                        self.assertRegex(r["why"], "not defined before insertion site|could not match tangent frame")
                        self.assertIsNone(out)

    @unittest.skipUnless(os.environ.get("KILN_GAME"), "needs KILN_GAME (a game folder, read only)")
    def test_mutated_gbuffer_flags_read_and_old_version_are_refused(self):
        gb, _ = game_shaders()
        fs = next(iter(gb.values()))
        w = list(struct.unpack(f"<{len(fs) // 4}I", fs))
        # Downgrade SPIR-V version to 1.0 -> refused (not_gbuffer because version outside 1.4..1.6)
        older = [w[0], 0x00010000, *w[2:]]
        r, out = graft(struct.pack(f"<{len(older)}I", *older), self.code)
        self.assertNotEqual(r["verdict"], "grafted", r)
        self.assertIsNone(out)
        # Mutate the bitmask constant used on material.flags (e.g. mask 0x10 -> 0x40010 reading bit 18) -> refused!
        # Find an OpConstant %u32 == 16 (or 1) that is referenced by an OpBitwiseAnd with material.flags; even simpler:
        # locate OpBitwiseAnd whose constant operand is a single flag bit (e.g. 16 = 0x10, double-sided / translucency flag),
        # and OR bit 18 (1 << 18) into that constant!
        u32_types = set()
        consts = {}  # id -> word_offset
        i = 5
        while i < len(w):
            op, wc = w[i] & 0xFFFF, w[i] >> 16
            if op == 21 and wc == 4 and w[i + 2] == 32 and w[i + 3] == 0:
                u32_types.add(w[i + 1])
            elif op == 43 and wc == 4 and w[i + 1] in u32_types:
                consts[w[i + 2]] = i + 3
            i += wc
        # Find the material.flags CompositeExtract (member with offset 0xf0) and any OpBitwiseAnd using it
        mat_struct = None
        flags_member = None
        m_off = {}
        i = 5
        while i < len(w):
            op, wc = w[i] & 0xFFFF, w[i] >> 16
            if op == 71 and wc == 4 and w[i + 2] == 6 and w[i + 3] == 244:
                rta_id = w[i + 1]
            elif op == 72 and wc == 5 and w[i + 3] == 35:
                m_off[(w[i + 1], w[i + 2])] = w[i + 4]
            i += wc
        i = 5
        while i < len(w):
            op, wc = w[i] & 0xFFFF, w[i] >> 16
            if op == 29 and wc == 3 and w[i + 1] == rta_id:
                mat_struct = w[i + 2]
            i += wc
        flags_member = next(m for (st, m), off in m_off.items() if st == mat_struct and off == 0xF0)
        flags_ids = set()
        i = 5
        while i < len(w):
            op, wc = w[i] & 0xFFFF, w[i] >> 16
            if op == 81 and wc == 5 and w[i + 4] == flags_member:
                # Could match another struct's member index, so verify it's used in OpBitwiseAnd with a low constant
                flags_ids.add(w[i + 2])
            i += wc
        mutated = list(w)
        patched_any = False
        i = 5
        while i < len(w):
            op, wc = w[i] & 0xFFFF, w[i] >> 16
            if op == 199 and wc == 5:  # OpBitwiseAnd
                if w[i + 3] in flags_ids and w[i + 4] in consts:
                    mutated[consts[w[i + 4]]] |= (1 << 18)
                    patched_any = True
                elif w[i + 4] in flags_ids and w[i + 3] in consts:
                    mutated[consts[w[i + 3]]] |= (1 << 18)
                    patched_any = True
            i += wc
        self.assertTrue(patched_any)
        r, out = graft(struct.pack(f"<{len(mutated)}I", *mutated), self.code)
        self.assertEqual((r["verdict"], out), ("refused", None), r)
        self.assertIn("reserved solid tag bits", r["why"])

    @unittest.skipUnless(os.environ.get("KILN_GAME") and shutil.which("g++"), "needs KILN_GAME and g++")
    def test_composed_glow_mark_overlay_solid_validates_on_all_four_variants(self):
        """Run mesh_glow::patch -> subsurface::patch_mark -> overlay_patch::link -> graft_solid_surface on all 4 real game shaders."""
        gb, _ = game_shaders()
        with tempfile.TemporaryDirectory() as d:
            d = Path(d)
            exe = build_composer(d / "compose")
            sm_path = self.c.out / "cooked" / "solid_surface.spv"
            for name, fs in gb.items():
                with self.subTest(name):
                    in_p, out_p = d / "in.spv", d / "out.spv"
                    in_p.write_bytes(fs)
                    p = subprocess.run([str(exe), str(in_p), str(sm_path), str(out_p), "gmos"], capture_output=True, text=True)
                    self.assertEqual(p.returncode, 0, f"{name}: {p.stdout}{p.stderr}")
                    if HAVE_SPIRV_VAL or os.environ.get("KILN_REQUIRE_SPIRV_VAL") == "1":
                        v = subprocess.run(["spirv-val", "--target-env", "vulkan1.3", "--scalar-block-layout", str(out_p)],
                                           capture_output=True, text=True)
                        self.assertEqual(v.returncode, 0, f"{name} spirv-val: {v.stdout}{v.stderr}")


@unittest.skipUnless(HAVE_GLSLANG, "needs glslangValidator")
class Cuts(unittest.TestCase):
    """KILN_CUT (since 1.1.1): a second function in the same file, linked into a module of its own, cooked/solid_cut.spv."""

    @classmethod
    def setUpClass(cls):
        cls.tmp = Path(tempfile.mkdtemp(prefix="kiln-cut-"))
        cls.built = build({"blade": CUT_BLADE, "only": CUT_ONLY, "hostile": CUT_HOSTILE, "plain": TINT_GLOW, "frozen": FROZEN_110})
        hooks = {k: v[0] for k, v in cls.built.items()}
        files = {f"s/{k}.spv": v for k, v in hooks.items()}
        blade = {"shader": "s/blade.spv", "shaderConstants": [0.5] + [0.0] * 12 + [2.0]}
        numbers = {f"b{n}": [100.0 + n] for n in range(len(CUT_BITS))} | {"endless": [1.0], "far": [0.0, 1e9], "under": [0.0, -5.0], "inside": [0.0, 2.0]}
        cls.c = cook(
            MatMod(cls.tmp, "a", {
                "short": {"kind": "cutout", "tint": "#ff0000", **blade},
                "long": {"kind": "foliage", "tint": "#000000", "shader": "s/blade.spv", "shaderConstants": [1.5]},
                "dither": {"kind": "dithered", "shader": "s/only.spv"},
                "number": {"kind": "opaque", "alphaTest": 0.25, "shader": "s/only.spv"},
                "whole": {"kind": "opaque", "tint": "#ff0000", **blade},
                "metal": {"kind": "metal", "shader": "s/only.spv"},
                "plain": {"kind": "cutout", "shader": "s/plain.spv", "shaderConstants": [0.5]},
                "frozen": {"kind": "cutout", "tint": "#ffffff", "shader": "s/frozen.spv", "shaderConstants": [0.0] * 15 + [0.75]},
            }, files=files),
            MatMod(cls.tmp, "d", {name: {"kind": "cutout", "shader": "s/hostile.spv", "shaderConstants": k} for name, k in numbers.items()}, files=files),
            tmp=cls.tmp)
        cls.mats = {(m["mod"], m["name"]): m for m in cls.c.report["materials"]}
        cls.path = cls.c.out / "cooked" / "solid_cut.spv"
        cls.cut = CutProbe(cls.path.read_bytes())
        cls.look = SolidProbe((cls.c.out / "cooked" / "solid_surface.spv").read_bytes())

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.tmp, ignore_errors=True)

    def test_the_report_says_whether_a_file_cuts(self):
        for name, cuts in (("blade", True), ("only", True), ("hostile", True), ("plain", False), ("frozen", False)):
            code, r = self.built[name]
            self.assertTrue(r["ok"], (name, r))
            self.assertEqual((r["kind"], r["abi"], r["cuts"], "cut" in r), ("solid", str(ABI), cuts, cuts), (name, r))
            self.assertIn(b"kiln-vfx-solid-%d" % ABI, code)
        cut = self.built["hostile"][1]["cut"]
        self.assertEqual((cut["loops"], cut["clampedIndices"]), (1, 2), cut)
        self.assertLessEqual(cut["cost"] * cut["loopCap"], self.built["hostile"][1]["budget"])
        self.assertEqual(self.built["hostile"][1]["loops"], 0)   # its look is empty

    def test_only_materials_that_can_have_holes_are_in_the_cut_module(self):
        warnings = self.c.report["warnings"]
        self.assertEqual((self.c.report["errors"], len(warnings)), ([], 2), warnings)   # the two the game draws whole, each with what to add
        for name in ("whole", "metal"):
            self.assertTrue(any(f"{name}.shader: " in w and 'it cuts holes (KILN_CUT), and the game draws this material whole: it needs "alphaTest": true' in w
                                for w in warnings), warnings)
        s = self.c.report["solidCutModule"]
        self.assertEqual((s["file"], s["bytes"]), ("cooked/solid_cut.spv", self.path.stat().st_size))
        cutting = {k for k, m in self.mats.items() if m.get("cuts")}
        self.assertEqual({k for k in cutting if k[0] == "a"}, {("a", "short"), ("a", "long"), ("a", "dither"), ("a", "number")})
        self.assertEqual((s["cases"], len(s["hooks"])), (len(cutting), 3))
        self.assertEqual(self.c.report["solidSurfaceModule"]["cases"], len(self.mats))   # all of them keep their look
        self.assertTrue(all(m["hook"] for m in self.mats.values()))
        self.assertNotIn("solid_cut", json.dumps(self.c.manifest))

    def test_the_cut_reads_the_materials_own_numbers(self):
        short, long, whole = (material_tag(self.c, "a", n) for n in ("short", "long", "whole"))
        at = lambda y: (0.3, y, -0.2)  # noqa: E731
        # short: 0.5 - y + 2 * uv.x - time (its red tint)
        self.assertEqual([self.cut(short, (0.0, 0.0), at(y)) for y in (0.4, 0.6)], [False, True])
        self.assertEqual([self.cut(short, (0.25, 0.0), at(y)) for y in (0.9, 1.1)], [False, True])
        self.assertEqual([self.cut(short, (0.0, 0.0), at(0.0), time) for time in (0.4, 0.6)], [False, True])
        # long: 1.5 - y, with no use for the time (its tint is black)
        self.assertEqual([self.cut(long, (0.5, 0.0), at(y), 9.0) for y in (1.4, 1.6)], [False, True])
        for tag in (0, whole, 8191, 0xFFFFFFFE):   # nobody's, one that can't have holes, unknown ones
            self.assertFalse(self.cut(tag, (0.0, 0.0), at(50.0), 50.0), tag)
        for name in ("dither", "number"):
            self.assertEqual([self.cut(material_tag(self.c, "a", name), (0.0, v)) for v in (0.4, 0.6)], [True, False])

    def test_the_look_can_ask_for_the_same_number(self):
        r = self.look(material_tag(self.c, "a", "short"), uv=(0.0, 0.0), model=(0.0, 0.25, 0.0), time=0.0)
        self.assertAlmostEqual(r["emissive"][0], 0.75, places=5)   # 1 - (0.5 - 0.25)
        # a file with a cut alone changes nothing about the look
        kept = dict(color=(0.1, 0.2, 0.3), ao=0.5, normal=(0.0, 0.0, 1.0), roughness=0.25, emissive=(1.0, 2.0, 3.0), metallic=0.75, reflectance=0.5)
        got = self.look(material_tag(self.c, "a", "dither"), **kept)
        for k, want in kept.items():
            for g, w in zip(got[k] if isinstance(want, tuple) else [got[k]], want if isinstance(want, tuple) else [want]):
                self.assertAlmostEqual(g, w, places=6, msg=k)

    def test_a_shader_of_1_1_0_beta_1_still_links(self):
        r = self.look(material_tag(self.c, "a", "frozen"))
        self.assertAlmostEqual(r["roughness"], 0.75, places=6)
        self.assertEqual(r["color"], [1.0, 1.0, 1.0])

    def test_only_a_number_below_0_cuts(self):
        for n, bits in enumerate(CUT_BITS):
            v = u2f(bits)
            self.assertEqual(self.cut(material_tag(self.c, "d", f"b{n}")), v < 0.0, f"{bits:#x}: {v}")   # a NaN, 0 and -0 keep the surface

    def test_hostile_cuts_end_and_stay_inside_their_arrays(self):
        hostile = next(h for h in self.c.report["solidCutModule"]["hooks"] if h["loops"])
        self.cut.sim.steps = 0
        self.assertTrue(self.cut(material_tag(self.c, "d", "endless")))
        self.assertLess(self.cut.sim.steps, 20 * hostile["cost"] * hostile["loopCap"] + 15000)
        self.assertEqual([self.cut(material_tag(self.c, "d", n)) for n in ("far", "under", "inside")], [True, True, False])

    @unittest.skipUnless(HAVE_SPIRV_VAL or os.environ.get("KILN_REQUIRE_SPIRV_VAL") == "1", "needs spirv-val")
    def test_the_linked_cut_module_passes_spirv_val(self):
        p = subprocess.run(["spirv-val", "--target-env", "vulkan1.2", "--scalar-block-layout", str(self.path)], capture_output=True, text=True)
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)

    @unittest.skipUnless(os.environ.get("KILN_GAME"), "needs KILN_GAME (a game folder, read only)")
    def test_the_graft_goes_into_the_eight_shaders_that_need_it_and_no_other(self):
        code, got = self.path.read_bytes(), {}
        look = (self.c.out / "cooked" / "solid_surface.spv").read_bytes()
        for name, shader in game_model_shaders().items():
            r, out = graft(shader, code)
            self.assertEqual(r["kind"], "cut", (name, r))
            if r["verdict"] == "another":   # the other passes, and those of the ground's plants and the building chunks
                self.assertEqual((r["rc"], out), (1, None), name)
                continue
            self.assertEqual((r["verdict"], r["rc"], r["why"]), ("grafted", 0, ""), (name, r))
            if HAVE_SPIRV_VAL or os.environ.get("KILN_REQUIRE_SPIRV_VAL") == "1":
                self.assertEqual(r.get("validated"), "spirv-val passed", (name, r))
            got[name] = r["pass"]
            r, none = graft(shader, look)   # kiln.vfx asks for the look first: these shaders are none of its own
            self.assertEqual((r["verdict"], none), ("not_gbuffer", None), (name, r))
            was, now = instructions(shader), instructions(out)
            count = lambda code, op: sum(o == op for o, _ in code)  # noqa: E731
            fragment = got[name] != "shadow geometry"
            self.assertEqual(count(now, 252) - count(was, 252), fragment, name)                      # one OpKill more, before the one return
            self.assertEqual({w for o, w in now if o == 17}, {w for o, w in was if o == 17}, name)   # no capability a card might not have
            self.assertEqual(count(now, 54) > 1, fragment, name)                                     # only those get the cut's functions
            self.assertFalse(any(w[2] & 2 for o, w in now if o == 54), name)                         # DontInline
            if not fragment:
                self.assertEqual(count(now, 169) - count(was, 169), 1, name)
                self.assertLess(len(now) - len(was), 10, name)                                       # one choice between two positions, nothing else
        self.assertEqual(sorted(got.values()), ["depth"] * 4 + ["shadow"] + ["shadow geometry"] * 3, got)
        self.assertTrue(all(("Shadow" in k) == v.startswith("shadow") and ("Discard_GpuCulling2" in k or "HashedAlpha_GpuCulling2" in k) for k, v in got.items()), got)

    @unittest.skipUnless(os.environ.get("KILN_GAME"), "needs KILN_GAME (a game folder, read only)")
    def test_a_shader_of_another_shape_keeps_the_games_own_and_says_why(self):
        code = self.path.read_bytes()
        shaders = game_model_shaders()
        depth, hashed = (shaders[f"Model_Visibility_{k}_GpuCulling2_Instanced.fs"] for k in ("Discard", "HashedAlpha"))
        shadow = next(v for k, v in shaders.items() if k.startswith("Model_Shadow_Discard_GpuCulling2") and ".fs" in k)
        posed = next(v for k, v in shaders.items() if k.startswith("Model_Shadow_Discard_GpuCulling2_Instanced.vs"))

        def edited(shader, change):
            w = list(struct.unpack(f"<{len(shader) // 4}I", shader))
            out, i, done = w[:5], 5, 0
            while i < len(w):
                n = w[i] >> 16
                new = change(w[i] & 0xFFFF, w[i + 1 : i + n])
                done += new is not None
                for op, words in new if new is not None else [(w[i] & 0xFFFF, w[i + 1 : i + n])]:
                    out += [(len(words) + 1) << 16 | op, *words]
                i += n
            self.assertGreater(done, 0)
            return struct.pack(f"<{len(out)}I", *out)

        moved = lambda op, x: [(op, [x[0], 30, 7])] if op == 71 and x[1:] == [30, 2] else None  # noqa: E731  Location 2 -> 7
        offset = lambda a, b: lambda op, x: [(op, [*x[:3], b])] if op == 72 and x[2:] == [35, a] else None  # noqa: E731
        early = lambda op, x: [(op, x), (op, [x[0], 9])] if op == 16 and x[1] == 7 else None  # noqa: E731  EarlyFragmentTests beside OriginUpperLeft
        for what, shader, change, why in (
            ("an input elsewhere", depth, moved, "its inputs aren't the ones it had"),
            ("an input elsewhere, shadow", shadow, moved, "its inputs aren't the ones it had"),
            ("early depth", depth, early, "it writes its depth before it runs"),
            ("no time", hashed, offset(0x4C, 0x48), "the pass's constants have no time where it was"),
            ("no time, shadow", posed, offset(0x4C, 0x48), "the pass's constants have no time where it was"),
            ("another record", depth, offset(0x3C, 0x38), "the material's record has another layout"),
            ("another record, shadow", posed, offset(0xF0, 0xEC), "the material's record has another layout"),
            ("another mesh", posed, offset(0x10, 0x14), "the position from the mesh isn't made as it was"),
        ):
            with self.subTest(what):
                r, out = graft(edited(shader, change), code)
                self.assertEqual((r["verdict"], r["why"], out, r["rc"]), ("refused", why, None, 1), r)
        old = struct.pack("<I", 0x00010000)
        r, out = graft(depth[:4] + old + depth[8:], code)
        self.assertEqual((r["verdict"], out), ("another", None), r)

    @unittest.skipUnless(os.environ.get("KILN_GAME"), "needs KILN_GAME (a game folder, read only)")
    def test_a_picture_only_the_cut_reads_is_asked_for_by_the_look(self):
        """The game loads a picture as fine as its G-buffer pass asks for, so the look runs a cut that reads one, and no other cut."""
        made = build({"worn": CUT_PICTURE})["worn"]
        self.assertTrue(made[1]["ok"], made[1])
        with tempfile.TemporaryDirectory() as t:
            c = cook(MatMod(t, "pic", {"worn": {"kind": "cutout", "shader": "s.spv", "pictures": ["p.png"] * 3}}, files={"s.spv": made[0], "p.png": png(64, 64)}), tmp=t)
            self.assertEqual((c.report["errors"], c.report["warnings"]), ([], []))
            look, cut = ((c.out / "cooked" / n).read_bytes() for n in ("solid_surface.spv", "solid_cut.spv"))
        shaders = game_model_shaders()
        gbuffer = next(iter(game_shaders()[0].values()))
        r, out = graft(gbuffer, look)
        self.assertEqual((r["verdict"], r["pictures"]), ("grafted", 1), r)
        r, out = graft(gbuffer, (self.c.out / "cooked" / "solid_surface.spv").read_bytes())
        self.assertEqual((r["verdict"], r["pictures"]), ("grafted", 0), r)
        for name in ("Model_Visibility_Discard_GpuCulling2_Instanced.fs", "Model_Visibility_HashedAlpha_GpuCulling2_Meshlet.fs"):
            r, out = graft(shaders[name], cut)
            self.assertEqual((r["verdict"], r["pictures"], r.get("noPictures")), ("grafted", 1, None), r)

    def test_no_cut_no_module(self):
        with tempfile.TemporaryDirectory() as t:
            c = cook(MatMod(t, "none", {"x": {"kind": "cutout", "shader": "s.spv"}}, files={"s.spv": self.built["plain"][0]}), tmp=t)
            self.assertIn("solidSurfaceModule", c.report)
            self.assertNotIn("solidCutModule", c.report)
            self.assertFalse((c.out / "cooked" / "solid_cut.spv").exists())
            self.assertNotIn("cuts", c.report["materials"][0])

    def test_refused(self):
        bad = build({
            "deriv": KIT + "float f(KilnCutContext c) { return ddx(c.uv.x); }\n#define KILN_CUT f\n" + MAIN,
            "discard": KIT + "float f(KilnCutContext c) { if (c.uv.x < 0.5f) discard; return 1.0f; }\n#define KILN_CUT f\n" + MAIN,
            "long": KIT + "float g(float3 p) { float n = 0.0f; " + "".join(f"n += kiln_noise3(p * {k + 1}.0f); " for k in range(16)) + "return n; }\n"
                    "float f(KilnCutContext c) { return " + " + ".join(f"g(c.modelPosition + {k}.0f)" for k in range(16)) + "; }\n#define KILN_CUT f\n" + MAIN,
            "signature": KIT + "void look(inout KilnSolid s, KilnSolidContext c) {}\nvoid kiln_solid_hook(inout KilnSolid s, KilnSolidContext c) { look(s, c); }\n"
                         "float kiln_solid_cut(float2 uv) { return uv.x; }\n[numthreads(32, 1, 1)] void cs_main() { KilnSolid s = (KilnSolid)0; "
                         "KilnSolidContext c = (KilnSolidContext)0; kiln_solid_hook(s, c); s.ao = kiln_solid_cut(float2(0.0f, 0.0f)); }\n",
            "neither": KIT + MAIN,
        })
        for name, (_, r) in bad.items():
            self.assertFalse(r["ok"], (name, r))
        self.assertIn("instructions long", bad["long"][1]["problem"])
        self.assertIn("kiln_solid_cut() has another signature than Kiln's", bad["signature"][1]["problem"])

    def test_a_refused_cut_refuses_the_file(self):
        """A file is taken whole or not at all: no rim that glows along an edge nobody cut."""
        code = self.built["blade"][0]
        w = list(struct.unpack(f"<{len(code) // 4}I", code))
        names, i = {}, 5
        while i < len(w):
            if w[i] & 0xFFFF == 5:
                names[struct.pack(f"<{(w[i] >> 16) - 2}I", *w[i + 2:i + (w[i] >> 16)]).split(b"\0")[0].decode()] = i
            i += w[i] >> 16
        # the cut's name moves to the look's function: a cut of another signature
        cut, look = (next(at for n, at in names.items() if n.startswith(prefix)) for prefix in ("kiln_solid_cut(", "blade_glow("))
        w[cut + 1] = w[look + 1]
        with tempfile.TemporaryDirectory() as t:
            c = cook(MatMod(t, "whole", {"x": {"kind": "cutout", "shader": "s.spv"}}, files={"s.spv": struct.pack(f"<{len(w)}I", *w)}), tmp=t)
        self.assertEqual((c.report["materials"][0]["hook"], c.report["materials"][0]["tag"]), (False, 0))
        self.assertTrue(any("kiln_solid_cut() has another signature" in x and "the game's own shaders" in x for x in c.report["warnings"]), c.report["warnings"])
        self.assertNotIn("solidSurfaceModule", c.report)


# Reads of the material's own pictures (kiln_picture, since 1.1.1): plain ones where every pixel runs them, and ones with a footprint anywhere.
PICTURES = KIT + """
void pictured(inout KilnSolid s, KilnSolidContext c)
{
    float4 rust = kiln_picture(0u, c.uv * c.c0.x);
    if (rust.a > 0.5f) s.color = kiln_picture(1u, c.uv, c.uvFootprint).rgb;
    s.emissive += kiln_picture(uint(c.c0.y), kiln_flipbook(c.uv, 4, 2, c.time * 12.0f), c.uvFootprint / float2(4.0f, 2.0f)).rgb;
    s.roughness = rust.r;
}
#define KILN_SOLID pictured
""" + MAIN

# Plain reads whose size step is a guess: in an if, after an early way out, in a loop, and in a function called from an if. `fine` has none.
GUESSED = KIT + """
float4 steady(KilnSolidContext c) { return kiln_picture(0u, c.uv); }
float4 branchy(KilnSolidContext c) { if (c.uv.x > 0.5f) return kiln_picture(0u, c.uv); return float4(0.0f, 0.0f, 0.0f, 1.0f); }
float4 late(KilnSolidContext c) { if (c.uv.x > 0.5f) return float4(1.0f, 1.0f, 1.0f, 1.0f); return kiln_picture(1u, c.uv); }
float4 looped(KilnSolidContext c)
{
    float4 sum = float4(0.0f, 0.0f, 0.0f, 0.0f);
    [loop] for (int k = 0; k < 4; ++k) sum += kiln_picture(2u, c.uv * float(k));
    return sum;
}
float4 called(KilnSolidContext c) { return kiln_picture(3u, c.uv); }
void guessed(inout KilnSolid s, KilnSolidContext c)
{
    s.color = steady(c).rgb;
    s.ao = c.uv.y > 0.5f ? 1.0f : 0.5f;
    [branch] if (c.uv.y > 0.5f) s.metallic = 0.5f;
    s.color += kiln_picture(1u, c.uv + s.metallic).rgb;
    s.emissive = BODY;
}
#define KILN_SOLID guessed
""" + MAIN

FLIPBOOK = KIT + """
void flip(inout KilnSolid s, KilnSolidContext c) { s.emissive.xy = kiln_flipbook(c.uv, uint(c.c0.x), uint(c.c0.y), c.time) + 1.0f; }
#define KILN_SOLID flip
""" + MAIN


def instructions(code):
    """[(opcode, operand words)] of a SPIR-V module."""
    w, i, out = struct.unpack(f"<{len(code) // 4}I", code), 5, []
    while i < len(w):
        out.append((w[i] & 0xFFFF, w[i + 1:i + (w[i] >> 16)]))
        i += w[i] >> 16
    return out


@unittest.skipUnless(HAVE_GLSLANG, "needs glslangValidator")
class Pictures(unittest.TestCase):
    """kiln_picture in a hook: checked, linked to Kiln's own functions, and given their bodies by the graft. picture_gpu.py draws them."""

    @classmethod
    def setUpClass(cls):
        cls.tmp = Path(tempfile.mkdtemp(prefix="kiln-pictures-"))
        guessed = {f"g_{n}": GUESSED.replace("BODY", f"{n}(c).rgb") for n in ("branchy", "late", "looped")}
        guessed["g_called"] = GUESSED.replace("s.emissive = BODY;", "if (c.uv.y > 0.5f) s.emissive = called(c).rgb;")
        guessed["g_fine"] = GUESSED.replace("BODY", "called(c).rgb")
        cls.built = build({"pictured": PICTURES, "flip": FLIPBOOK, "plain": TINT_GLOW, **guessed})
        png_ = png(8, 8, (255, 128, 0, 255))
        files = {f"s/{k}.spv": v[0] for k, v in cls.built.items()} | {f"t/{k}.png": png_ for k in "abcd"}
        cls.c = cook(MatMod(cls.tmp, "a", {
            "pictured": {"shader": "s/pictured.spv", "shaderConstants": [2.0, 3.0], "pictures": ["t/a.png", {"map": "t/b.png", "color": False}, "t/c.png", "t/d.png"]},
            "none": {"shader": "s/pictured.spv"},
            "unread": {"shader": "s/plain.spv", "pictures": ["t/a.png"]},
            "flip": {"shader": "s/flip.spv", "shaderConstants": [4.0, 2.0]},
            "layered": {"shader": "s/pictured.spv", "secondLayer": {"blend": "r"}},
        }, files=files), tmp=cls.tmp)
        cls.code = (cls.c.out / "cooked" / "solid_surface.spv").read_bytes()

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.tmp, ignore_errors=True)

    def test_the_report_counts_reads_and_says_which_guess_their_size_step(self):
        for name, (_, r) in self.built.items():
            self.assertTrue(r["ok"], (name, r))
        self.assertEqual({k: self.built[k][1]["pictures"] for k in ("pictured", "flip", "plain", "g_fine", "g_branchy")},
                         {"pictured": 3, "flip": 0, "plain": 0, "g_fine": 3, "g_branchy": 3})
        for name in ("pictured", "flip", "plain", "g_fine"):
            self.assertNotIn("note", self.built[name][1], name)
        for name in ("branchy", "late", "looped", "called"):
            self.assertIn(f"in {name}: kiln_picture(slot, uv) inside an if or a loop", self.built[f"g_{name}"][1]["note"])

    def test_a_read_counts_as_much_as_it_costs(self):
        self.assertGreater(self.built["pictured"][1]["cost"], 3 * 64)
        looped = self.built["g_looped"][1]
        self.assertLessEqual(looped["cost"] * looped["loopCap"], looped["budget"])
        many = "void f(inout KilnSolid s, KilnSolidContext c) { " + " ".join("s.color += kiln_picture(0u, c.uv).rgb;" for _ in range(260)) + " }\n#define KILN_SOLID f\n"
        r = build({"many": KIT + many + MAIN})["many"][1]
        self.assertFalse(r["ok"])
        self.assertIn("instructions long", r["problem"])

    def test_the_cook_says_when_pictures_and_reads_dont_meet(self):
        said = self.c.report["warnings"]
        self.assertEqual(self.c.report["errors"], [])
        self.assertEqual(len(said), 3, said)
        for name in ("none", "layered"):
            self.assertTrue(any(f"materials.{name}.shader: s/pictured.spv: reads the material's pictures (kiln_picture), and it gives none" in w for w in said), said)
        self.assertTrue(any("materials.unread.pictures: its shader never reads one" in w for w in said), said)

    def test_an_authors_own_function_of_that_name_stays_theirs(self):
        own = KIT + """
float4 kiln_picture(uint slot, float3 p) { return float4(p, float(slot)); }
void f(inout KilnSolid s, KilnSolidContext c) { s.emissive = kiln_picture(3u, c.modelPosition).xyz; s.ao = kiln_picture(1u, c.modelPosition).w; }
#define KILN_SOLID f
""" + MAIN
        code, r = build({"own": own})["own"]
        self.assertEqual((r["ok"], r["pictures"]), (True, 0), r)
        with tempfile.TemporaryDirectory() as t:
            c = cook(MatMod(t, "own", {"x": {"shader": "s.spv"}}, files={"s.spv": code}), tmp=t)
            got = SolidProbe((c.out / "cooked" / "solid_surface.spv").read_bytes())(material_tag(c, "own", "x"), model=(0.25, 0.5, 0.75))
        self.assertEqual(([round(x, 5) for x in got["emissive"]], got["ao"]), ([0.25, 0.5, 0.75], 1.0))

    def test_flipbook_counts_from_the_top_left_and_starts_again(self):
        probe, tag = SolidProbe(self.code), material_tag(self.c, "a", "flip")
        for frame, (col, row) in ((0.0, (0, 0)), (3.9, (3, 0)), (4.0, (0, 1)), (7.0, (3, 1)), (8.0, (0, 0)), (17.0, (1, 0)), (-1.0, (3, 1)), (-8.0, (0, 0))):
            for uv in ((0.25, 0.5), (1.25, -0.5)):   # a repeat shows the same picture
                x, y, _ = probe(tag, uv=uv, time=frame)["emissive"]
                self.assertAlmostEqual(x - 1.0, (col + 0.25) / 4, places=5, msg=(frame, uv))
                self.assertAlmostEqual(y - 1.0, (row + 0.5) / 2, places=5, msg=(frame, uv))

    @unittest.skipUnless(os.environ.get("KILN_GAME"), "needs KILN_GAME (a game folder, read only)")
    def test_the_graft_writes_the_reads_into_all_four_game_shaders(self):
        gb, _ = game_shaders()
        plain = (cook(MatMod(self.tmp, "b", {"x": {"shader": "p.spv"}}, files={"p.spv": self.built["plain"][0]}), tmp=self.tmp / "plain").out / "cooked" / "solid_surface.spv").read_bytes()
        for name, fs in gb.items():
            with self.subTest(name):
                r, out = graft(fs, self.code)
                self.assertEqual((r["verdict"], r["pictures"], "noPictures" in r), ("grafted", 2, False), r)
                if HAVE_SPIRV_VAL or os.environ.get("KILN_REQUIRE_SPIRV_VAL") == "1":
                    self.assertEqual(r.get("validated"), "spirv-val passed", r)
                before, after = instructions(fs), instructions(out)
                count = lambda code, op, *tail: sum(o == op and (not tail or x[-len(tail):] == tail) for o, x in code)  # noqa: E731
                self.assertEqual(count(after, 88) - count(before, 88), 2)          # the two reads, with gradients
                self.assertEqual(count(after, 71, 5300) - count(before, 71, 5300), 8)   # everything that depends on the slot is NonUniform
                self.assertEqual([x for o, x in after if o == 17], [x for o, x in before if o == 17])   # no capability the game's shader lacks
                r, out = graft(fs, plain)   # a start without pictures: nothing of them comes along
                self.assertEqual((r["verdict"], r["pictures"], "noPictures" in r), ("grafted", 0, False), r)
                self.assertEqual((count(instructions(out), 88), count(instructions(out), 71, 5300)), (count(before, 88), count(before, 71, 5300)))

    @unittest.skipUnless(os.environ.get("KILN_GAME"), "needs KILN_GAME (a game folder, read only)")
    def test_a_game_shader_that_reads_its_pictures_another_way_still_gets_the_hooks(self):
        gb, _ = game_shaders()
        fs = next(iter(gb.values()))
        w = list(struct.unpack(f"<{len(fs) // 4}I", fs))
        floats = {x[0] for o, x in instructions(fs) if o == 22}
        i, fifteen = 5, None
        while i < len(w):   # the size steps end at 14 instead of 15
            if w[i] & 0xFFFF == 43 and w[i + 1] in floats and w[i + 3] == f2u(15.0):
                fifteen = i + 3
            i += w[i] >> 16
        w[fifteen] = f2u(14.0)
        r, out = graft(struct.pack(f"<{len(w)}I", *w), self.code)
        self.assertEqual((r["verdict"], r["pictures"]), ("grafted", 0), r)
        self.assertIn("isn't asked for as it was", r["noPictures"])
        self.assertIsNotNone(out)


@unittest.skipUnless(HAVE_GLSLANG, "needs glslangValidator")
class ManyCases(unittest.TestCase):
    def test_forty_solid_materials_each_their_own_tint_and_constants(self):
        tmp = Path(tempfile.mkdtemp(prefix="kiln-solid-many-"))
        try:
            hook = build({"tint_glow": TINT_GLOW})["tint_glow"][0]
            mods = [MatMod(tmp, f"m{i}", {
                f"x{j}": {
                    "kind": "opaque",
                    "tint": "#%02x%02x40" % (i * 50, j * 30),
                    "shader": "s.spv",
                    "shaderConstants": [1.0, 0.1 + j * 0.1, 0.2 * i, 0.5],
                }
                for j in range(8)
            }, files={"s.spv": hook}) for i in range(5)]
            c = cook(*mods, tmp=tmp)
            self.assertEqual(c.report["solidSurfaceModule"]["cases"], 40)
            self.assertEqual(len(c.report["solidSurfaceModule"]["hooks"]), 1)
            probe = SolidProbe((c.out / "cooked" / "solid_surface.spv").read_bytes())
            seen = set()
            for m in c.report["materials"]:
                tag = material_tag(c, m["mod"], m["name"])
                self.assertNotIn(tag, seen)
                seen.add(tag)
                i = int(m["mod"][1:])
                j = int(m["name"][1:])
                r = probe(tag)
                self.assertAlmostEqual(r["roughness"], 0.1 + j * 0.1, places=5)
                self.assertAlmostEqual(r["metallic"], 0.2 * i, places=5)
                self.assertAlmostEqual(r["reflectance"], 0.5, places=5)
        finally:
            shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    unittest.main()
