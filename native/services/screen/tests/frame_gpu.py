#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""kiln.screen's effects between the finished world and the game's UI, on a real graphics card and headless (docs/re/frame-order.md).

    python3 native/services/screen/tests/frame_gpu.py [--device NAME] [--part picture|distance] [--validate] [--cost] [--picture DIR]

Needs glslc, g++, numpy and a Vulkan device. It plays the game around the code Kiln ships (world_pass.cpp, core.cpp, shaders/build/world_*.spv,
through worldgpu.cpp). With KILN_GAME (read only) the game's own two last steps run around Kiln's: PostUpscale before it and, in HDR,
CompositeFrame after it. Without it a plain picture stands in for them and those checks are left out.
What it shows:
  1. How the picture is encoded where Kiln draws: SDR and HDR, from the game's own shader.
  2. The order works out: PostUpscale, Kiln's two steps, then the UI. The world has the effect, an opaque pixel of the UI is the same to the bit
     with and without it, in SDR and in HDR, and nothing changes while nothing plays, while Kiln still builds and after the end.
  3. The distance meets the bigger picture: depth at 1/1, 1/1.5, 1/1.72, 1/2 and 1/3 of the output size, sampled with a jitter that changes
     every frame. Against 64 rays per pixel, once it has settled: how much a pixel's amount moves from frame to frame, how far it is off at
     edges, and that while the view turns no pixel has an amount that isn't there within 2.5 depth texels (a trail). The plain ways
     (nearest texel, filters without a memory) are measured beside it, and one that does trail, to see that it is noticed.
  --validate runs the shipped steps alone under Khronos' validation layer with its synchronization checks. --cost times the steps at 3840x2160
  instead. --picture writes the synthetic scene with and without the effect as PNG.
What it can't show: the steps inside the game's frame, the game's jitter and depth, or how it looks there. Exit code 0: every check held.
"""
import argparse
import ctypes
import math
import os
import statistics
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
VFX = HERE.parents[1] / "vfx" / "shaders"
sys.path.insert(0, str(VFX / "test"))
ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument("--device", default="NVIDIA")
ap.add_argument("--cost", action="store_true")
ap.add_argument("--validate", action="store_true")
ap.add_argument("--part", choices=("picture", "distance"), help="1 and 2, or 3, alone")
ap.add_argument("--picture")
args = ap.parse_args()
OUT = Path(os.environ.setdefault("KILN_OUT", str(Path(tempfile.gettempdir()) / "kiln-vfx-gpu")))
OUT.mkdir(parents=True, exist_ok=True)
for script in (VFX / "gpu" / "build.sh", HERE / "build.sh"):
    subprocess.run([str(script)], check=True, stdout=subprocess.DEVNULL)

import gpu  # noqa: E402

RGBA8, BGRA8, A2R10G10B10, A2B10G10R10, RGBA16F, R32F, R16F = 37, 44, 58, 64, 97, 100, 76
BYTES = {RGBA8: 4, BGRA8: 4, A2R10G10B10: 4, A2B10G10R10: 4, RGBA16F: 8, R32F: 4, R16F: 2}
W, H = 640, 360
NEAR, FAR, FOV = 0.1, 4000.0, math.radians(60.0)
FROM, FULL = 20.0, 40.0
DEV = gpu.Gpu(args.device, 1 if args.validate else 0)
LIB = DEV.lib
LIB.vg_graphics_pipeline.argtypes = [ctypes.c_int, ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p, ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p,
                                     ctypes.c_int, ctypes.POINTER(ctypes.c_int), ctypes.POINTER(ctypes.c_int), ctypes.c_int, ctypes.c_int, ctypes.c_int,
                                     ctypes.c_int, ctypes.c_int, ctypes.POINTER(ctypes.c_double)]
failures = []


def check(what, held, detail=""):
    print(f"  {'ok  ' if held else 'FAIL'} {what}{': ' + detail if detail else ''}", flush=True)
    if not held:
        failures.append(what)


# ---- the scene: distances along the view, for places on the screen in units of half its height (x right, y up) -----------------------------
POSTS = [(-1.2, 0.18, 0.045, -1.0, 0.62, 4.0), (-0.75, -0.1, 0.012, -0.8, 0.5, 8.0), (-0.45, 0.0, 0.006, -0.7, 0.55, 9.0), (0.2, 0.3, 0.02, -0.9, 0.8, 5.0),
         (0.75, 0.0, 0.09, -0.9, 0.35, 6.0)] + [(-1.7 + 0.11 * i, 0.25 * math.sin(i * 2.1), 0.005, -0.75, -0.25 + 0.1 * math.sin(i * 1.7), 7.0 + 0.2 * i) for i in range(30)]


def distances(x, y):
    """Along the view; inf is the sky."""
    t = math.tan(FOV / 2)
    with np.errstate(divide="ignore"):
        z = np.where(y < -1e-3, 1.7 / np.maximum(-y * t, 1e-9), np.inf)
    z = np.where((np.abs(x + 0.3) < 0.55) & (y < 0.3) & (y > -0.1), np.minimum(z, 45.0), z)          # a wall behind everything near
    z = np.where((x - 1.25) ** 2 + (y - 0.1) ** 2 < 0.1, np.minimum(z, 25.0), z)                    # a ball half inside the haze
    for x0, slant, half, low, top, at in POSTS:
        z = np.where((np.abs(x - x0 - slant * y) < half) & (y > low) & (y < top), np.minimum(z, at), z)
    return z


def places(w, h, dx=0.0, dy=0.0):
    """Screen places of a w x h grid whose samples sit dx, dy texels beside the centres."""
    u = (np.arange(w) + 0.5 + dx) / w * 2 - 1
    v = (np.arange(h) + 0.5 + dy) / h * 2 - 1
    return np.meshgrid(u * W / H, -v)


def amount(z, x, y):
    t = math.tan(FOV / 2)
    far = np.where(np.isinf(z), 1e9, z) * np.sqrt((x * t) ** 2 + (y * t) ** 2 + 1)
    s = np.clip((far - FROM) / (FULL - FROM), 0, 1)
    return s * s * (3 - 2 * s)


def reverse_z(z):
    with np.errstate(divide="ignore", invalid="ignore"):
        d = (NEAR * FAR / z - NEAR) / (FAR - NEAR)
    return np.where(np.isinf(z), 0.0, np.clip(d, 0, 1)).astype(np.float32)


def seen(x, y, turn):
    """The scene with the view turned by turn[0] output pixels to the side and turn[1] down."""
    return distances(x + turn[0] * 2 / H, y - turn[1] * 2 / H)


def depth_at(w, h, jitter, turn=(0, 0)):
    x, y = places(w, h, -jitter[0], -jitter[1])
    return reverse_z(seen(x, y, turn))


def truth(turn=(0, 0), rays=8):
    """Per pixel over rays x rays rays: the mean, the lowest and the highest amount."""
    total, low, high = np.zeros((H, W)), np.ones((H, W)), np.zeros((H, W))
    for j in range(rays):
        for i in range(rays):
            x, y = places(W, H, (i + 0.5) / rays - 0.5, (j + 0.5) / rays - 0.5)
            one = amount(seen(x, y, turn), x, y)
            total, low, high = total + one, np.minimum(low, one), np.maximum(high, one)
    return total / rays ** 2, low, high


def within(low, high, reach):
    """The lowest and highest amount up to `reach` pixels away."""
    for axis in (0, 1):
        a, b = low.copy(), high.copy()
        for s in range(-reach, reach + 1):
            a, b = np.minimum(a, np.roll(low, s, axis)), np.maximum(b, np.roll(high, s, axis))
        low, high = a, b
    return low, high


def halton(i, base):
    f, r = 1.0, 0.0
    while i:
        f /= base
        r += f * (i % base)
        i //= base
    return r


def jitters(ratio):
    return [(halton(i + 1, 2) - 0.5, halton(i + 1, 3) - 0.5) for i in range(max(8, math.ceil(8 * ratio * ratio)))]


# ---- the steps --------------------------------------------------------------------------------------------------------
def compiled(stage, entry):
    spv = OUT / f"frame_{entry}.spv"
    subprocess.run(["glslc", "--target-env=vulkan1.2", "-O", "-x", "hlsl", "-I", str(HERE.parent / "shaders"), f"-fshader-stage={stage}",
                    f"-fentry-point={entry}", str(HERE / "frame_world.hlsl"), "-o", str(spv)], check=True)
    return spv.read_bytes()


def image(w, h, fmt, kind, pixels=None):
    return DEV.ok(LIB.vg_image(w, h, 1, fmt, BYTES[fmt], kind, None if pixels is None else np.ascontiguousarray(pixels).tobytes()), "image")


def read(img, w, h, fmt):
    raw = ctypes.create_string_buffer(w * h * BYTES[fmt])
    DEV.ok(LIB.vg_read_image(img, raw), "read")
    kind = {RGBA8: np.uint8, BGRA8: np.uint8, RGBA16F: np.float16, R16F: np.float16}.get(fmt, np.uint32)
    a = np.frombuffer(raw, kind)
    return a.reshape(h, w) if a.size == w * h else a.reshape(h, w, 4)


def without_format(code):
    """The result image without a format (glslc gives HLSL's RWTexture2D<float4> Rgba32f), and the capability that writing such an image needs."""
    words = list(struct.unpack(f"<{len(code) // 4}I", code))
    out, at = words[:5], 5
    while at < len(words):
        op, n = words[at] & 0xFFFF, words[at] >> 16
        one = words[at:at + n]
        if op == 25 and one[7] == 2 and one[8] == 1:     # OpTypeImage, a storage image, Rgba32f
            one[8] = 0
        out += one
        if op == 17 and one[1] == 1:                     # after OpCapability Shader: StorageImageWriteWithoutFormat
            out += [2 << 16 | 17, 56]
        at += n
    return struct.pack(f"<{len(out)}I", *out)


VS, PS = compiled("vertex", "vs_main"), compiled("fragment", "ps_copy")
CS = {e: without_format(compiled("compute", e)) for e in ("cs_copy", "cs_world")} | {"cs_amount": compiled("compute", "cs_amount")}
SETS = [[(6, 1, 0), (2, 1, 0), (2, 1, 0), (3, 1, 0), (6, 1, 0), (0, 1, 0), (3, 1, 0)]]


class Steps:
    """Kiln's two dispatches on a picture of one size and format: copy it, then work out the amounts and write what changes."""

    def __init__(self, w, h, fmt, target=None):
        self.w, self.h, self.fmt, self.target = w, h, fmt, target
        self.copy = image(w, h, fmt, 6)
        self.kept = image(w, h, R16F, 5)
        self.frame, self.frame_map = DEV.buffer(16 + 8 * 96)
        self.view, self.view_map = DEV.buffer(64)
        self.copying, self.world = self.layout(target, self.copy), self.layout(self.copy, target)
        self.pipes = {e: DEV.compute(self.world, code, e.encode(), e) for e, code in CS.items()}

    def layout(self, source, result=None):
        lay = DEV.layout(SETS, 0)
        DEV.ok(LIB.vg_bind_buffer(lay, 0, 0, self.frame), "frame")
        DEV.ok(LIB.vg_bind_buffer(lay, 0, 4, self.view), "view")
        DEV.ok(LIB.vg_bind_sampler(lay, 0, 5, 0), "sampler")
        DEV.ok(LIB.vg_bind_image(lay, 0, 3, 0, self.kept), "kept")
        if source is not None:
            DEV.ok(LIB.vg_bind_image(lay, 0, 1, 0, source), "source")
        if result is not None:
            DEV.ok(LIB.vg_bind_image(lay, 0, 6, 0, result), "result")
        return lay

    def draws(self, layout, blend):
        ms = ctypes.c_double()
        return DEV.ok(LIB.vg_graphics_pipeline(layout, VS, len(VS), b"vs_main", PS, len(PS), b"ps_copy", 1, (ctypes.c_int * 1)(self.fmt),
                                               (ctypes.c_int * 5)(*blend), 0, 7, 0, 0, 0, ctypes.byref(ms)), "ps_copy")

    def effect(self, exposure=1.0, saturation=1.0, tint=(1, 1, 1, 0), fill=(0, 0, 0, 0), strength=1.0, count=1):
        one = struct.pack("<24f", exposure, 1, saturation, 1, 1, 1, 1, 1, *tint, 0, 0, 0, 0, 0, 1, 0, strength, *fill)
        self.frame_map[:16 + 96] = struct.pack("<2f2I", self.w, self.h, count, 1) + one

    def set_depth(self, img, w, h, jitter, width, keep, hdr=0.0, loose=0.0):
        t = math.tan(FOV / 2)
        DEV.ok(LIB.vg_bind_image(self.world, 0, 2, 0, img), "depth")
        self.view_map[:60] = struct.pack("<15f", w, h, *jitter, t * self.w / self.h, t, NEAR, FAR, FROM, FULL, 1.0, width, keep, hdr, loose)

    def dispatch(self, entry, layout):
        LIB.vg_cmd_bind_compute(self.pipes[entry], layout)
        LIB.vg_cmd_dispatch((self.w + 7) // 8, (self.h + 7) // 8, 1)
        LIB.vg_cmd_barrier()

    def draw(self, target, pipe, layout, keep=1):
        LIB.vg_cmd_pass_begin(1, (ctypes.c_int * 1)(target), -1, keep, (ctypes.c_float * 4)())
        LIB.vg_cmd_draw(pipe, layout, 3, 1, 0, 0)
        LIB.vg_cmd_pass_end()

    def record_copy(self):
        LIB.vg_cmd_sample(self.target)
        LIB.vg_cmd_storage(self.copy)
        self.dispatch("cs_copy", self.copying)

    def record_world(self):
        LIB.vg_cmd_sample(self.copy)
        LIB.vg_cmd_storage(self.target)
        self.dispatch("cs_world", self.world)


# ---- what Kiln ships ----------------------------------------------------------------------------------------------------
class Effect(ctypes.Structure):      # KilnScreenEffect
    _fields_ = [("size", ctypes.c_uint32), ("order", ctypes.c_int32)] + [(n, ctypes.c_float) for n in (
        "strength", "fade_in", "seconds", "fade_out", "exposure", "contrast", "saturation", "gamma", "temperature")] + [
        ("tint", ctypes.c_float * 4), ("vignette", ctypes.c_float * 4), ("vignette_radius", ctypes.c_float), ("vignette_softness", ctypes.c_float),
        ("fill", ctypes.c_float * 4), ("place", ctypes.c_uint32)]


class Picture(ctypes.Structure):     # KilnFinishedPicture
    _fields_ = [("size", ctypes.c_uint32), ("step", ctypes.c_uint32), ("frame", ctypes.c_uint64), ("completed", ctypes.c_uint64), ("cmd", ctypes.c_void_p),
                ("view", ctypes.c_void_p), ("width", ctypes.c_uint32), ("height", ctypes.c_uint32), ("format", ctypes.c_uint32), ("hdr", ctypes.c_uint32)]


READ, WRITE = 1, 2
LIB.vg_handles.argtypes = [ctypes.POINTER(ctypes.c_void_p)]
LIB.vg_image_view.restype = ctypes.c_void_p


class Kiln:
    """kiln.screen's list and world pass, called where kiln.ui calls them. LAG: how many frames the GPU is behind, as the game reports it."""

    LAG = 2

    def __init__(self):
        self.lib = lib = ctypes.CDLL(str(OUT / "libworldgpu.so"))
        lib.wg_open.argtypes = [ctypes.POINTER(ctypes.c_void_p), ctypes.c_uint32]
        lib.wg_play.argtypes = [ctypes.POINTER(Effect)]
        lib.wg_clock.argtypes = [ctypes.c_double]
        lib.wg_picture.argtypes = [ctypes.POINTER(Picture)]
        lib.wg_release.argtypes = [ctypes.c_uint64]
        lib.wg_log.restype = ctypes.c_char_p
        if lib.wg_effect_size() != ctypes.sizeof(Effect):
            sys.exit("KilnScreenEffect has another size than this test's")
        self.handles = (ctypes.c_void_p * 4)()
        lib.wg_open(self.handles, LIB.vg_handles(self.handles))
        self.number = 0
        self.now = 10.0

    def play(self, **fields):
        e = Effect()
        self.lib.wg_defaults(ctypes.byref(e))
        e.place = 1
        for name, value in fields.items():
            setattr(e, name, type(getattr(e, name))(*value) if isinstance(value, tuple) else value)
        return self.lib.wg_play(ctypes.byref(e))

    def stop(self, handle):
        self.lib.wg_stop(handle, 1)

    def record(self, target, w, h, fmt, hdr=False, lag=None):
        """Both steps of a frame, the target's layouts moved as the game does it."""
        self.number += 1
        self.now += 1 / 60
        self.lib.wg_clock(self.now)
        done = max(0, self.number - 1 - (self.LAG if lag is None else lag))
        for step in (READ, WRITE):
            LIB.vg_cmd_sample(target) if step == READ else LIB.vg_cmd_storage(target)
            self.lib.wg_picture(ctypes.byref(Picture(ctypes.sizeof(Picture), step, self.number, done, self.handles[3], LIB.vg_image_view(target), w, h, fmt, hdr)))
        LIB.vg_cmd_storage(target)

    def ready(self):
        if not self.lib.wg_present(1):
            sys.exit("Kiln's steps don't get ready:\n" + self.lib.wg_log().decode())

    def status(self):
        frames, skipped, ms, off = ctypes.c_uint64(), ctypes.c_uint64(), ctypes.c_float(), ctypes.c_int()
        self.lib.wg_status(*(ctypes.byref(v) for v in (frames, skipped, ms, off)))
        return frames.value, skipped.value, ms.value, off.value


def srgb(c):
    c = np.maximum(c, 0)
    return np.where(c <= 0.0031308, c * 12.92, 1.055 * np.power(c, 1 / 2.4) - 0.055)


def from_srgb(v):
    return np.where(v <= 0.04045, v / 12.92, np.power((np.maximum(v, 0) + 0.055) / 1.055, 2.4))


TO_2020 = np.array([[0.627404, 0.329282, 0.0433136], [0.069097, 0.91954, 0.0113612], [0.0163916, 0.0880132, 0.895595]])


# ---- 1 and 2: the order, with the game's own shaders ------------------------------------------------------------------
def png(path, rgb):
    h, w, _ = rgb.shape
    raw = b"".join(b"\0" + rgb[y].tobytes() for y in range(h))
    part = lambda t, d: struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d))
    Path(path).write_bytes(b"\x89PNG\r\n\x1a\n" + part(b"IHDR", struct.pack(">2I5B", w, h, 8, 2, 0, 0, 0)) + part(b"IDAT", zlib.compress(raw, 6)) + part(b"IEND", b""))


def synthetic_world():
    """Linear light, Rec.709: what the game's scene colour could hold after its exposure step."""
    x, y = places(W, H)
    z = distances(x, y)
    sky = np.isinf(z)
    t = math.tan(FOV / 2)
    wx, wz = np.where(sky, 0, x * t * np.where(sky, 0, z)), np.where(sky, 0, z)
    tiles = ((np.floor(wx / 2) + np.floor(wz / 2)) % 2)[..., None]
    ground = np.array([0.12, 0.22, 0.05]) * (0.6 + 0.8 * tiles)
    c = np.where((np.abs(z - 45) < 1e-6)[..., None], np.array([0.45, 0.3, 0.18]), ground)
    c = np.where((np.abs(z - 25) < 1e-6)[..., None], np.array([0.6, 0.12, 0.08]), c)
    for i, (*_, at) in enumerate(POSTS):
        c = np.where((np.abs(z - at) < 1e-6)[..., None], np.array([0.5, 0.42, 0.12]) if i < 5 else np.array([0.1, 0.35, 0.06]), c)
    c = np.where(sky[..., None], np.array([0.25, 0.45, 0.9]) * (1.3 - 0.5 * np.clip(y, 0, 1))[..., None], c)
    c = np.where((sky & ((x - 1.1) ** 2 + (y - 0.75) ** 2 < 0.008))[..., None], np.array([6.0, 5.0, 3.0]), c)      # a sun, far above 1
    return c, z


def ui_picture():
    ui = np.zeros((H, W, 4))
    ui[H - 40:H - 16, 30:230] = (0.75 * 0, 0, 0, 0.5)
    ui[H - 36:H - 20, 34:180] = (0.8, 0.1, 0.1, 1.0)
    ui[16:56, W - 200:W - 20] = (0.9, 0.85, 0.7, 1.0)
    ui[60:70, W - 200:W - 20] = (0.1, 0.1, 0.12, 0.6)
    return np.round(ui * 255).astype(np.uint8)


class Game:
    """The game's last steps in one frame of W x H: the finished picture, then the UI. Kiln's are recorded between them."""

    def __init__(self, hdr):
        self.hdr = hdr
        self.fmt = RGBA16F if hdr else RGBA8
        world, self.z = synthetic_world()
        scene = np.concatenate([world, np.ones((H, W, 1))], 2)
        self.target = target = image(W, H, self.fmt, 6)
        self.steps = steps = Steps(W, H, self.fmt, target)
        expected = srgb(world @ TO_2020.T if hdr else world)
        self.expected = expected = expected if hdr else np.clip(expected, 0, 1)
        self.fill = self.composite = self.post = None
        if gpu.have_game():
            glob = gpu.GPC or gpu.GpcLayouts()
            gpu.GPC = glob
            name = "renderer/post/post_processing.gpc"
            post, names, _, g = glob.build(DEV, name, "PostProcessing_Composite_PostUpscaleLayout", 0)
            shader = [p for p in g["computePipelines"] if "PostUpscale" in p["name"]][0]["computeShader"]
            self.post = DEV.compute(post, glob.module(name, shader), shader_entry(glob.module(name, shader)), "PostUpscale"), post
            constants, m = DEV.buffer(336)
            m[:] = bytes(336)
            # exposure 1; flags: take alpha as 1, in SDR go back to Rec.709; the size; no bloom; gamma 1. No colour table and no tone curve: they
            # come before the encoding this checks.
            struct.pack_into("<3fI2I2f", m, 0, 1, 1, 1, 256 | (0 if hdr else 4096), W, H, 1 / W, 1 / H)
            struct.pack_into("<f", m, 56, 1.0)
            DEV.ok(LIB.vg_bind_buffer(post, *names["g_constants"][:2], constants), "constants")
            DEV.ok(LIB.vg_bind_image(post, *names["g_sceneColor"][:2], 0, image(W, H, RGBA16F, 0, scene.astype(np.float16))), "scene")
            DEV.ok(LIB.vg_bind_image(post, *names["g_result"][:2], 0, target), "result")
        else:
            filling = steps.layout(image(W, H, self.fmt, 0, self.encoded(expected)))
            self.fill = steps.draws(filling, [0, 0, 0, 0, 0]), filling
        self.ui = ui_picture()
        ui_image = image(W, H, RGBA8, 0, self.ui)
        over = steps.layout(ui_image)
        self.over = steps.draws(over, [1, 1, 7, 1, 7]), over   # its colour is multiplied by its alpha already
        if hdr and gpu.have_game():
            name = "composite_frame.gpc"
            comp, names, _, g = gpu.GPC.build(DEV, name, "CompositeFrameLayout", 0)
            shader = g["computePipelines"][0]["computeShader"]
            pipe = DEV.compute(comp, gpu.GPC.module(name, shader), shader_entry(gpu.GPC.module(name, shader)), "CompositeFrame")
            constants, m = DEV.buffer(48)
            struct.pack_into("<2I2f2I2fI", m, 0, 1, 2, 250.0, 0.6, W, H, 1 / W, 1 / H, 3)   # as the game fills them (0x90a2f0): Rec.2020, PQ
            screen = image(W, H, RGBA16F, 5)
            DEV.ok(LIB.vg_bind_buffer(comp, *names["g_constants"][:2], constants), "constants")
            DEV.ok(LIB.vg_bind_image(comp, *names["g_scene"][:2], 0, target), "scene")
            DEV.ok(LIB.vg_bind_image(comp, *names["g_ui"][:2], 0, ui_image), "ui")
            DEV.ok(LIB.vg_bind_image(comp, *names["g_result"][:2], 0, screen), "screen")
            self.composite = pipe, comp, screen
        self.shows_ui = not hdr or self.composite is not None

    def encoded(self, rgb):
        a = np.concatenate([rgb, np.ones((H, W, 1))], 2)
        return a.astype(np.float16) if self.hdr else np.round(a * 255).astype(np.uint8)

    def frame(self, between=None, ui=False, wanted=True):
        """One frame; `between` records what Kiln does. What the player would see, or the finished picture without the UI."""
        DEV.begin()
        if self.post:
            LIB.vg_cmd_storage(self.target)
            LIB.vg_cmd_bind_compute(*self.post)
            LIB.vg_cmd_dispatch((W + 7) // 8, (H + 7) // 8, 1)
            LIB.vg_cmd_barrier()
        else:
            self.steps.draw(self.target, *self.fill, 0)
        if between:
            between()
        shown = self.target
        if ui and not self.hdr:
            self.steps.draw(self.target, *self.over)
        LIB.vg_cmd_storage(self.target)
        if ui and self.composite:
            LIB.vg_cmd_sample(self.target)
            LIB.vg_cmd_bind_compute(*self.composite[:2])
            LIB.vg_cmd_dispatch((W + 7) // 8, (H + 7) // 8, 1)
            LIB.vg_cmd_storage(self.target)
            shown = self.composite[2]
        DEV.submit()
        return read(shown, W, H, self.fmt) if wanted else None

    def linear(self, picture):
        c = from_srgb(picture[..., :3].astype(float) / (1 if self.hdr else 255))
        return c @ np.linalg.inv(TO_2020).T if self.hdr else c

    def off_by(self, picture, linear):
        """How far a picture is from linear light, in the picture's own encoding."""
        wanted = srgb(linear @ TO_2020.T if self.hdr else linear)
        return np.abs(picture[..., :3].astype(float) / (1 if self.hdr else 255) - (wanted if self.hdr else np.clip(wanted, 0, 1)))


HAZE = dict(exposure=math.log2(0.8), saturation=0.35, tint=(srgb(0.7), srgb(0.85), 1.0, 1.0), fill=(srgb(0.5), srgb(0.6), srgb(0.75), 0.55))


def hazed(c):
    """HAZE worked out here: linear light in and out."""
    c = c * 0.8
    grey = (c @ np.array([0.2126, 0.7152, 0.0722]))[..., None]
    c = (grey + (c - grey) * 0.35) * np.array([0.7, 0.85, 1.0])
    return c + (np.array([0.5, 0.6, 0.75]) - c) * 0.55


def whole(game, kiln):
    """An effect on all of the world, under the UI."""
    print(f"{'HDR' if game.hdr else 'SDR'}: the finished picture, Kiln's effect, the UI", flush=True)
    same = np.array_equal
    draw = lambda: kiln.record(game.target, W, H, game.fmt, game.hdr)
    plain, plain_ui = game.frame(), game.frame(ui=True)
    if game.post:
        got = plain[..., :3].astype(float) / (1 if game.hdr else 255)
        off = np.abs(got - game.expected) / np.maximum(game.expected, 1)
        check(f"the game's shader leaves the sRGB curve on {'Rec.2020' if game.hdr else 'Rec.709'}, 1 is white" + (", brighter stays above 1" if game.hdr else ""),
              off.max() < (0.004 if game.hdr else 1.01 / 255), f"largest difference {off.max():.5f}, brightest value {got.max():.3f}")
    check("nothing plays: the game's picture to the bit", same(game.frame(draw), plain))
    h = kiln.play(**HAZE)
    before = kiln.status()[0]
    first = game.frame(draw)
    check("a frame Kiln isn't ready for is the game's", kiln.status()[0] > before or same(first, plain))
    kiln.ready()
    changed = game.frame(draw)
    off = game.off_by(changed, hazed(game.linear(plain)))
    check("all of the world has the effect", kiln.status()[0] > before and off.max() < 0.006 and not same(changed, plain), f"largest difference {off.max():.5f}")
    if game.hdr:
        sun = plain[..., :3].max(2) > 2
        check("the sun stays brighter than white under it", changed[sun][:, :3].max() > 1.05, f"{changed[sun][:, :3].max():.2f}")
    check("alpha is untouched", same(changed[..., 3], plain[..., 3]))
    if game.shows_ui:
        b = game.frame(draw, ui=True)
        solid, clear = game.ui[..., 3] == 255, game.ui[..., 3] == 0
        check("an opaque pixel of the UI is the same to the bit with the effect", same(plain_ui[solid], b[solid]), f"{solid.sum()} pixels")
        world = np.any(plain_ui[..., :3] != b[..., :3], 2)[clear].mean()
        check("and the world around it has it", world > 0.99, f"{100 * world:.1f} % of its pixels changed")
        if args.picture and not game.hdr:
            Path(args.picture).mkdir(parents=True, exist_ok=True)
            png(Path(args.picture) / "frame-without.png", np.ascontiguousarray(plain_ui[..., :3]))
            png(Path(args.picture) / "frame-whole.png", np.ascontiguousarray(b[..., :3]))
    kiln.stop(h)
    check("stopped: the game's picture to the bit", same(game.frame(draw), plain))
    # a second effect after the first, and darker corners: their place on the screen
    a, b = kiln.play(exposure=1.0, order=1), kiln.play(vignette=(0, 0, 0, 1), vignette_radius=0.4, vignette_softness=0.5)
    x, y = np.meshgrid((np.arange(W) + 0.5) / W - 0.5, (np.arange(H) + 0.5) / H - 0.5)
    away = np.hypot(x * W / H, y) / (0.5 * math.hypot(W / H, 1))
    s = np.clip((away - 0.4) / 0.5, 0, 1)
    off = game.off_by(game.frame(draw), game.linear(plain) * (1 - s * s * (3 - 2 * s))[..., None] * 2)
    check("two effects in their order, one with dark corners", off.max() < (0.012 if game.hdr else 0.006), f"largest difference {off.max():.5f}")
    kiln.stop(a)
    kiln.stop(b)


def formats(kiln):
    """Every format the game's picture can have: an effect that changes nothing leaves all its values, and one that does arrives in the right channels."""
    rng = np.random.default_rng(1)
    for fmt, name in ((RGBA8, "RGBA8"), (BGRA8, "BGRA8"), (A2B10G10R10, "A2B10G10R10"), (A2R10G10B10, "A2R10G10B10"), (RGBA16F, "RGBA16F")):
        if not LIB.vg_can_store(fmt):   # then the game, which writes it the same way, can't have it here either
            print(f"  --   {name}: no compute shader can write it on this device", flush=True)
            continue
        w, h = 200, 120
        given = rng.integers(0, 2 ** 32, (h, w), np.uint32) if fmt != RGBA16F else rng.random((h, w, 4)).astype(np.float16)
        source, target = image(w, h, fmt, 0, given), image(w, h, fmt, 6)
        steps = Steps(w, h, fmt, target)
        layout = steps.layout(source)
        pipe = steps.draws(layout, [0, 0, 0, 0, 0])

        def frame():
            DEV.begin()
            steps.draw(target, pipe, layout, 0)
            kiln.record(target, w, h, fmt, fmt == RGBA16F)
            DEV.submit()
            return read(target, w, h, fmt)
        one = kiln.play()
        frame()
        kiln.ready()
        got = frame()
        same = np.abs(got - given.reshape(got.shape)).max() < 0.002 if fmt == RGBA16F else np.array_equal(got.view(np.uint32).reshape(h, w), given)
        check(f"{name}: an effect that changes nothing changes nothing", same)
        kiln.stop(one)
        one = kiln.play(fill=(1, 0, 0, 1))
        got = frame()[0, 0]
        value = {RGBA8: lambda v: tuple(v[:3] / 255), BGRA8: lambda v: tuple(v[2::-1] / 255), A2B10G10R10: lambda v: tuple((int(v) >> s & 1023) / 1023 for s in (0, 10, 20)),
                 A2R10G10B10: lambda v: tuple((int(v) >> s & 1023) / 1023 for s in (20, 10, 0)), RGBA16F: lambda v: tuple(v[:3] / srgb(TO_2020[:, 0]))}[fmt](got)
        check(f"{name}: red is red", np.allclose(value, (1, 0, 0) if fmt != RGBA16F else (1, 1, 1), atol=0.005), str(tuple(round(float(v), 3) for v in value)))
        kiln.stop(one)


def in_flight(game, kiln):
    """The GPU some frames behind, the images on their way out, another size."""
    draw = lambda lag=None: kiln.record(game.target, W, H, game.fmt, game.hdr, lag)
    plain = game.frame()
    one = kiln.play(**HAZE)
    game.frame(draw)
    kiln.ready()
    drawn, skipped, *_ = kiln.status()
    for _ in range(12):
        game.frame(lambda: draw(4), wanted=False)
    a, b, *_ = kiln.status()
    check("the GPU 4 frames behind: every frame is drawn in", (a - drawn, b - skipped) == (12, 0), f"{a - drawn} drawn, {b - skipped} left alone")
    kept = kiln.number
    for _ in range(8):
        last = game.frame(lambda: draw(kiln.number - kept))
    c, d, ms, _ = kiln.status()
    check("nothing of what the GPU still uses is touched: such a frame is the game's", d - b >= 2 and np.array_equal(last, plain), f"{c - a} drawn, {d - b} left alone")
    check("the GPU time is measured", 0 < ms < 20, f"{ms:.3f} ms")
    kiln.stop(one)
    check("the images are kept while a frame may use them", not kiln.lib.wg_release(kept - 1))
    check("and go once it is through", kiln.lib.wg_release(kiln.number) == 1)
    one = kiln.play(**HAZE)
    game.frame(draw)
    kiln.ready()
    check("the next effect has them again", not np.array_equal(game.frame(draw), plain) and not kiln.status()[3])
    kiln.stop(one)


def shader_entry(code):
    from kfc.spirv import Module  # noqa: F401  (the path is set up by gpu.py)
    words = struct.unpack(f"<{len(code) // 4}I", code)
    at = 5
    while at < len(words):
        op, n = words[at] & 0xFFFF, words[at] >> 16
        if op == 15:
            return code[4 * (at + 3):4 * (at + n)].split(b"\0")[0]
        at += n
    raise SystemExit("no entry point")


# ---- 3: distance against the bigger picture ----------------------------------------------------------------------------
WAYS = [("nearest texel", 0.0, 0.0, 0), ("filter 1 texel", 1.0, 0.0, 0), ("filter 3 texels", 3.0, 0.0, 0), ("remembers freely", 1.0, 0.9, 1), ("1 texel, remembers", 1.0, 0.9, 0)]


def distance():
    print(f"distance from {FROM:g} to {FULL:g} m at {W}x{H}, against 64 rays per pixel", flush=True)
    print(f"  {'depth size':16} {'way':20} {'a pixel moves by':>26} {'off at edges':>13} {'off elsewhere':>14} {'turning: stray':>15}")
    steps = Steps(W, H, RGBA8)
    steps.effect()
    still, low, high = truth()
    TURN, FRAMES = (3.0, 2.0), 24     # output pixels per frame: a slow turn, where something left behind would be seen best
    _, turned_low, turned_high = truth((TURN[0] * FRAMES, TURN[1] * FRAMES))
    for ratio in (1.0, 1.5, 1.72, 2.0, 3.0):
        dw, dh = round(W / ratio), round(H / ratio)
        js = jitters(ratio)
        depths = [image(dw, dh, R32F, 0, depth_at(dw, dh, j)) for j in js]
        moving = [image(dw, dh, R32F, 0, depth_at(dw, dh, js[k % len(js)], (TURN[0] * (k + 1), TURN[1] * (k + 1)))) for k in range(FRAMES)]
        reach = math.ceil(2.5 * ratio)
        a, b = within(low, high, reach)
        edges = b - a > 0.15
        a, b = within(turned_low, turned_high, reach)
        for name, width, keep, loose in WAYS:
            def frame(img, j, want=True):
                steps.set_depth(img, dw, dh, j, width, keep, loose=loose)
                DEV.begin()
                steps.dispatch("cs_amount", steps.world)
                DEV.submit()
                return read(steps.kept, W, H, R16F).astype(np.float32) if want else None
            settle = (math.ceil(60 / len(js)) if keep else 0) * len(js)
            for i in range(settle):
                frame(depths[i % len(js)], js[i % len(js)], False)
            cycle = np.stack([frame(depths[i], j) for i, j in enumerate(js)])
            swing = np.abs(np.diff(cycle, axis=0)).max(0)
            off = np.abs(cycle.mean(0) - still)
            for k in range(FRAMES):
                last = frame(moving[k], js[k % len(js)], k == FRAMES - 1)
            # How far an amount is outside of everything there is within 2.5 depth texels: more than nothing would be a trail.
            stray = np.maximum(np.maximum(a - last, last - b), 0).max()
            largest, most = swing.max(), np.percentile(swing[edges], 99)
            print(f"  {f'{dw}x{dh} (1/{ratio:g})':16} {name:20} {f'{largest:.3f} (99 %: {most:.3f})':>26} {off[edges].mean():13.3f} {off[~edges].max():14.4f} {stray:15.4f}", flush=True)
            if loose:
                check(f"1/{ratio:g}: a trail would be noticed", stray > 0.1, f"{stray:.4f} when last frame's value isn't held within this frame's texels")
            elif keep:
                if ratio < 3:
                    check(f"1/{ratio:g}: no pixel's amount jumps between frames", largest < 0.1, f"{largest:.3f}")
                else:   # a blade thinner than one depth texel is in one frame's depth and gone from the next: nothing here can know better
                    check(f"1/{ratio:g}: 99 of 100 pixels at edges don't jump between frames", most < 0.12, f"{most:.3f}, the worst {largest:.3f}")
                check(f"1/{ratio:g}: right away from edges", off[~edges].max() < 0.02, f"{off[~edges].max():.4f}")
                check(f"1/{ratio:g}: nothing trails when the view turns", stray < 0.01, f"{stray:.4f}")
                check(f"1/{ratio:g}: closer to the truth at edges than the wide filter", off[edges].mean() < wide, f"{off[edges].mean():.3f} against {wide:.3f}")
            elif width == 3.0:
                wide = off[edges].mean()


# ---- --cost ------------------------------------------------------------------------------------------------------------
def cost():
    w, h = 3840, 2160
    print(f"cost at {w}x{h}, median of 60 submits (a submit that does nothing is taken off)", flush=True)
    global W, H
    for fmt, label in ((RGBA8, "SDR"), (RGBA16F, "HDR")):
        steps = Steps(w, h, fmt, image(w, h, fmt, 6))
        steps.effect(exposure=0.8, saturation=0.35, tint=(0.7, 0.85, 1, 1), fill=(0.5, 0.6, 0.75, 0.55))
        for ratio in (1.5, 2.0):
            dw, dh = round(w / ratio), round(h / ratio)
            small, (W, H) = (W, H), (w, h)
            depth = image(dw, dh, R32F, 0, depth_at(dw, dh, (0.2, -0.1)))
            W, H = small
            steps.set_depth(depth, dw, dh, (0.2, -0.1), 1.0, 0.9, float(fmt == RGBA16F))

            def timed(record):
                ms = []
                for _ in range(70):
                    DEV.begin()
                    record()
                    ms.append(DEV.submit())
                return statistics.median(ms[10:])

            idle = timed(lambda: None)
            both = lambda: (steps.record_copy(), steps.record_world())
            parts = [("copy", steps.record_copy), ("distance and effect", steps.record_world), ("both", both),
                     ("distance alone", lambda: steps.dispatch("cs_amount", steps.world))]
            print(f"  {label}, depth {dw}x{dh}: " + ", ".join(f"{n} {timed(f) - idle:.3f} ms" for n, f in parts), flush=True)


if args.cost:
    cost()
elif args.validate:
    missed = DEV.control("sync")
    check("the layer notices what it should", not missed, ", ".join(missed))
    kiln = Kiln()
    for hdr in (False, True):
        game = Game(hdr)
        whole(game, kiln)
        in_flight(game, kiln)
    formats(kiln)
    kiln.lib.wg_close()
    found = [f for f in DEV.validation() if f["severity"] == "error"]
    for f in found:
        print(f"  {f['count']} x {f['id']}: {f['message'][:600]}", flush=True)
    check("it has nothing to say about Kiln's steps", not found)
else:
    if not gpu.have_game():
        print("KILN_GAME isn't set: the game's own steps are left out", flush=True)
    kiln = Kiln()
    if args.part != "distance":
        for hdr in (False, True):
            whole(Game(hdr), kiln)
        in_flight(Game(False), kiln)
        formats(kiln)
    if args.part != "picture":
        distance()
    kiln.lib.wg_close()
print("FAILED: " + "; ".join(failures) if failures else "all held", flush=True)
sys.exit(1 if failures else 0)
