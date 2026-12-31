#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""kiln.screen's effects between the finished world and the game's UI, on a real graphics card and headless (docs/re/frame-order.md).

    python3 native/services/screen/tests/frame_gpu.py [--device NAME] [--part picture|far|distance|short] [--ratio N] [--validate] [--cost] [--picture DIR]

Needs glslc, g++, numpy and a Vulkan device; on Windows vfx/shaders/gpu/windows.py starts it and brings what is missing. It plays the game
around the code Kiln ships (world_pass.cpp, core.cpp, shaders/build/world_*.spv, through worldgpu.cpp). With KILN_GAME (read only) the game's
own two last steps run around Kiln's: PostUpscale before it and, in HDR, CompositeFrame after it. Without it a plain picture stands in for them
and those checks are left out.
What it shows:
  1. How the picture is encoded where Kiln draws: SDR and HDR, from the game's own shader.
  2. The order works out: PostUpscale, Kiln's two steps, then the UI. The world has the effect, an opaque pixel of the UI is the same to the bit
     with and without it, in SDR and in HDR, and nothing changes while nothing plays, while Kiln still builds and after the end.
  3. An effect with a distance: what is near keeps the game's bits, what is far and the sky have all of it, and between it is as much as the
     formula says; the near side alone, the sky left out, from the player, several distances at once, and a frame without a depth.
  4. The distance meets the bigger picture: depth at 1/1, 1/1.5, 1/1.72, 1/2 and 1/3 of the output size, sampled with a jitter that changes
     every frame. Against 64 rays per pixel, once it has settled: how much a pixel's amount moves from frame to frame, how far it is off at
     edges, and that while the view turns no pixel has an amount that isn't there within 2.5 depth texels (a trail). The plain ways
     (nearest texel, filters without a memory) are measured beside it, and one that does trail, to see that it is noticed. --ratio takes one
     of the sizes (1, 1.5, 1.72, 2, 3).
  5. Graphics memory for some of the distances only: that many are drawn, the others wait, end in time and give their place back; nothing goes off.
  --validate runs the shipped steps alone under Khronos' validation layer with its synchronization checks. --cost times the steps at 3840x2160
  instead. --picture writes the synthetic scene with and without the effect as PNG.
What it can't show: the steps inside the game's frame, the game's jitter and depth, or how it looks there. Exit code 0: every check held.
"""
import argparse
import ctypes
import math
import os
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
ap.add_argument("--part", choices=("picture", "far", "distance", "short"), help="1 and 2, 3, 4 or 5 alone")
ap.add_argument("--ratio", type=float, choices=(1.0, 1.5, 1.72, 2.0, 3.0), help="4 at this depth size alone")
ap.add_argument("--picture")
args = ap.parse_args()
OUT = Path(os.environ.setdefault("KILN_OUT", str(Path(tempfile.gettempdir()) / "kiln-vfx-gpu")))
OUT.mkdir(parents=True, exist_ok=True)
import hosts  # noqa: E402
hosts.build("vfxgpu", OUT)
WORLD = hosts.build("worldgpu", OUT)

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


def amount(z, x, y, begin=FROM, full=FULL, centre=(0, 0, 0)):
    """How much, by the distance from a place `centre` metres beside the camera (right, up, forward)."""
    t = math.tan(FOV / 2)
    z = np.where(np.isinf(z), 1e9, z)
    far = np.sqrt((z * x * t - centre[0]) ** 2 + (z * y * t - centre[1]) ** 2 + (z - centre[2]) ** 2)
    s = np.clip((far - begin) / (full - begin), 0, 1)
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


def truth(turn=(0, 0), rays=8, **how):
    """Per pixel over rays x rays rays: the mean, the lowest and the highest amount."""
    total, low, high = np.zeros((H, W)), np.ones((H, W)), np.zeros((H, W))
    for j in range(rays):
        for i in range(rays):
            x, y = places(W, H, (i + 0.5) / rays - 0.5, (j + 0.5) / rays - 0.5)
            one = amount(seen(x, y, turn), x, y, **how)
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


VS, PS, AMOUNT = compiled("vertex", "vs_main"), compiled("fragment", "ps_copy"), compiled("compute", "cs_amount")
SETS = [[(6, 1, 0), (2, 1, 0), (2, 1, 0), (3, 1, 0), (6, 1, 0), (0, 1, 0)]]


class Steps:
    """The test's own: a picture drawn onto one of a size and format, and the other ways to an amount."""

    def __init__(self, w, h, fmt):
        self.w, self.h, self.fmt = w, h, fmt
        self.kept = image(w, h, R16F, 5)
        self.frame, self.frame_map = DEV.buffer(16 + 8 * 96)
        self.view, self.view_map = DEV.buffer(64)
        self.frame_map[:16] = struct.pack("<2f2I", w, h, 0, 1)

    def layout(self, source=None):
        lay = DEV.layout(SETS, 0)
        DEV.ok(LIB.vg_bind_buffer(lay, 0, 0, self.frame), "frame")
        DEV.ok(LIB.vg_bind_buffer(lay, 0, 4, self.view), "view")
        DEV.ok(LIB.vg_bind_sampler(lay, 0, 5, 0), "sampler")
        DEV.ok(LIB.vg_bind_image(lay, 0, 3, 0, self.kept), "kept")
        if source is not None:
            DEV.ok(LIB.vg_bind_image(lay, 0, 1, 0, source), "source")
        return lay

    def draws(self, layout, blend):
        ms = ctypes.c_double()
        return DEV.ok(LIB.vg_graphics_pipeline(layout, VS, len(VS), b"vs_main", PS, len(PS), b"ps_copy", 1, (ctypes.c_int * 1)(self.fmt),
                                               (ctypes.c_int * 5)(*blend), 0, 7, 0, 0, 0, ctypes.byref(ms)), "ps_copy")

    def draw(self, target, pipe, layout, keep=1):
        LIB.vg_cmd_pass_begin(1, (ctypes.c_int * 1)(target), -1, keep, (ctypes.c_float * 4)())
        LIB.vg_cmd_draw(pipe, layout, 3, 1, 0, 0)
        LIB.vg_cmd_pass_end()


# ---- what Kiln ships ----------------------------------------------------------------------------------------------------
class Effect(ctypes.Structure):      # KilnScreenEffect
    _fields_ = [("size", ctypes.c_uint32), ("order", ctypes.c_int32)] + [(n, ctypes.c_float) for n in (
        "strength", "fade_in", "seconds", "fade_out", "exposure", "contrast", "saturation", "gamma", "temperature")] + [
        ("tint", ctypes.c_float * 4), ("vignette", ctypes.c_float * 4), ("vignette_radius", ctypes.c_float), ("vignette_softness", ctypes.c_float),
        ("fill", ctypes.c_float * 4), ("place", ctypes.c_uint32), ("distance_from", ctypes.c_float), ("distance_full", ctypes.c_float),
        ("distance_sky", ctypes.c_float), ("distance_around", ctypes.c_uint32)]


class Picture(ctypes.Structure):     # KilnFinishedPicture
    _fields_ = [("size", ctypes.c_uint32), ("step", ctypes.c_uint32), ("frame", ctypes.c_uint64), ("completed", ctypes.c_uint64), ("cmd", ctypes.c_void_p),
                ("view", ctypes.c_void_p), ("width", ctypes.c_uint32), ("height", ctypes.c_uint32), ("format", ctypes.c_uint32), ("hdr", ctypes.c_uint32)]


class Depth(ctypes.Structure):       # KilnFinishedDepth
    _fields_ = [("size", ctypes.c_uint32), ("player", ctypes.c_uint32), ("frame", ctypes.c_uint64), ("completed", ctypes.c_uint64), ("cmd", ctypes.c_void_p),
                ("view", ctypes.c_void_p), ("width", ctypes.c_uint32), ("height", ctypes.c_uint32), ("tex_width", ctypes.c_uint32), ("tex_height", ctypes.c_uint32),
                ("near_plane", ctypes.c_float), ("far_plane", ctypes.c_float), ("jitter", ctypes.c_float * 2), ("tan_x", ctypes.c_float), ("tan_y", ctypes.c_float),
                ("centre", ctypes.c_float * 3), ("reserved", ctypes.c_uint32)]


PLAYER, CAMERA = 0, 1
READ, WRITE = 1, 2


class Seen:
    """The scene's depth as the game has it: a part of an image, and beyond that part what an earlier frame left there."""

    def __init__(self, w, h, jitter, turn=(0, 0), room=0, player=None):
        d = np.full((h + room, w + room), reverse_z(np.float64(1.0)), np.float32)
        d[:h, :w] = depth_at(w, h, jitter, turn)
        self.w, self.h, self.tw, self.th, self.jitter, self.player = w, h, w + room, h + room, jitter, player
        self.image = image(self.tw, self.th, R32F, 0, d)

    def record(self, call, number, done, cmd):
        t = math.tan(FOV / 2)
        LIB.vg_cmd_sample(self.image)
        call(ctypes.byref(Depth(ctypes.sizeof(Depth), self.player is not None, number, done, cmd, LIB.vg_image_view(self.image), self.w, self.h, self.tw, self.th,
                                NEAR, FAR, self.jitter, t * W / H, t, self.player or (0, 0, 0))))


LIB.vg_handles.argtypes = [ctypes.POINTER(ctypes.c_void_p)]
LIB.vg_image_view.restype = ctypes.c_void_p


class Kiln:
    """kiln.screen's list and world pass, called where kiln.ui calls them. LAG: how many frames the GPU is behind, as the game reports it."""

    LAG = 2

    def __init__(self):
        self.lib = lib = ctypes.CDLL(str(WORLD))
        lib.wg_open.argtypes = [ctypes.POINTER(ctypes.c_void_p), ctypes.c_uint32]
        lib.wg_play.argtypes = [ctypes.POINTER(Effect)]
        lib.wg_clock.argtypes = [ctypes.c_double]
        lib.wg_picture.argtypes = [ctypes.POINTER(Picture)]
        lib.wg_depth.argtypes = [ctypes.POINTER(Depth)]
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

    def record(self, target, w, h, fmt, hdr=False, lag=None, depth=None):
        """Kiln's steps of a frame, the target's layouts moved as the game does it. Without a depth: a frame whose depth Kiln couldn't read."""
        self.number += 1
        self.now += 1 / 60
        self.lib.wg_clock(self.now)
        done = max(0, self.number - 1 - (self.LAG if lag is None else lag))
        if depth:
            depth.record(self.lib.wg_depth, self.number, done, self.handles[3])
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
        self.steps = steps = Steps(W, H, self.fmt)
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
        steps = Steps(w, h, fmt)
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


# ---- 3: an effect with a distance ---------------------------------------------------------------------------------------
def far(game, kiln):
    print(f"{'HDR' if game.hdr else 'SDR'}: from {FROM:g} m on, all of it from {FULL:g} m", flush=True)
    same = np.array_equal
    kiln.lib.wg_release(kiln.number)     # it starts with images for one distance
    ratio, me = 1.5, (0.6, -0.7, 5.0)    # where the player stands
    dw, dh = round(W / ratio), round(H / ratio)
    eye = Seen(dw, dh, (0.31, -0.22), room=40, player=me)
    draw = lambda: kiln.record(game.target, W, H, game.fmt, game.hdr, depth=eye)
    plain, plain_ui = game.frame(), game.frame(ui=True)
    light = game.linear(plain)
    sky = np.isinf(game.z)
    reach = math.ceil(2.5 * ratio)

    def around(**how):
        """Amounts per pixel; where they are 0 and 1 all around; where they hardly change, so that the filter doesn't matter."""
        mean, low, high = truth(**how)
        low, high = within(low, high, reach)
        return mean, high == 0, low == 1, high - low < 0.12

    def play(**fields):
        h = kiln.play(**fields)
        game.frame(draw)
        kiln.ready()
        return h

    whole_sky = within(sky, sky, reach)[0] == 1
    much, none, everything, even = around()
    h = play(**HAZE, distance_from=FROM, distance_full=FULL, distance_around=CAMERA)
    for _ in range(3):
        got = game.frame(draw)
    check("what is near keeps the game's bits", same(got[none], plain[none]), f"{none.sum()} pixels")
    off = game.off_by(got, hazed(light))[everything]
    check("what is far and the sky have all of it", off.max() < 0.006, f"{everything.sum()} pixels, largest difference {off.max():.5f}")
    mixed = lambda c, to, a: c + (to - c) * a[..., None]
    between = even & ~none & ~everything
    off = game.off_by(got, mixed(light, hazed(light), much))[between]
    check("between it is as much as the formula says", off.max() < 0.03 and between.sum() > 5000, f"{between.sum()} pixels, largest difference {off.max():.5f}")
    if game.shows_ui:
        b = game.frame(draw, ui=True)
        solid = game.ui[..., 3] == 255
        check("an opaque pixel of the UI is the same to the bit", same(plain_ui[solid], b[solid]))
        if args.picture and not game.hdr:
            Path(args.picture).mkdir(parents=True, exist_ok=True)
            png(Path(args.picture) / "frame-far.png", np.ascontiguousarray(b[..., :3]))
    check("a frame without a depth is the game's", same(game.frame(lambda: kiln.record(game.target, W, H, game.fmt, game.hdr)), plain) and kiln.lib.wg_playing(h))
    check("and the next one has it again", same(game.frame(draw)[none], plain[none]) and not same(game.frame(draw), plain))
    kiln.stop(h)

    h = play(**HAZE, distance_from=FROM, distance_full=FULL, distance_around=CAMERA, distance_sky=0.0)
    got = game.frame(draw)
    check("the sky left out: its bits stay, the far ground has all of it", same(got[whole_sky], plain[whole_sky]) and whole_sky.sum() > 5000 and
          game.off_by(got, hazed(light))[everything & within(~sky, ~sky, reach)[0]].max() < 0.006)
    kiln.stop(h)

    h = play(**HAZE, distance_from=FULL, distance_full=FROM, distance_around=CAMERA, distance_sky=0.0)
    got = game.frame(draw)
    off = game.off_by(got, hazed(light))[none]
    check("the near side alone: what is near has all of it, what is far keeps its bits", off.max() < 0.006 and same(got[everything], plain[everything]), f"largest difference {off.max():.5f}")
    kiln.stop(h)

    h = play(**HAZE, distance_from=12.0, distance_full=12.0, distance_around=CAMERA)
    got = game.frame(draw)
    _, none12, all12, _ = around(begin=12.0, full=12.001)
    check("a hard edge", same(got[none12], plain[none12]) and game.off_by(got, hazed(light))[all12].max() < 0.006 and none12.sum() > 5000)
    kiln.stop(h)

    near_me, none_me, all_me, even_me = around(begin=2.0, full=6.0, centre=me)
    h = play(**HAZE, distance_from=2.0, distance_full=6.0)
    got = game.frame(draw)
    off = game.off_by(got, mixed(light, hazed(light), near_me))[even_me]
    check("from the player", same(got[none_me], plain[none_me]) and none_me.sum() > 1000 and off.max() < 0.03, f"{none_me.sum()} pixels near the player, largest difference {off.max():.5f}")
    eye.player = None
    _, none_eye, all_eye, _ = around(begin=2.0, full=6.0)
    got = [game.frame(draw) for _ in range(2)][1]
    check("no player there: from the camera", same(got[none_eye], plain[none_eye]) and game.off_by(got, hazed(light))[all_eye].max() < 0.006)
    eye.player = me
    # a second distance beside it, and one effect everywhere
    grey = kiln.play(saturation=0.0, order=-1)
    red = kiln.play(fill=(1, 0, 0, 0.5), distance_from=FROM, distance_full=FULL, distance_around=CAMERA, order=1)
    lum = np.repeat((light @ np.array([0.2126, 0.7152, 0.0722]))[..., None], 3, 2)
    first = mixed(lum, hazed(lum), near_me)
    got = [game.frame(draw) for _ in range(2)][1]
    off = game.off_by(got, first)[even_me]
    check("a new distance waits for its images, the others go on", off.max() < 0.03 and kiln.lib.wg_playing(red), f"largest difference {off.max():.5f}")
    kiln.ready()
    got = [game.frame(draw) for _ in range(2)][1]
    off = game.off_by(got, mixed(first, first + (np.array([1.0, 0, 0]) - first) * 0.5, much))[even_me & even]
    check("two distances and one everywhere, in their order", off.max() < 0.04, f"largest difference {off.max():.5f}")
    for one in (h, grey, red):
        kiln.stop(one)
    check("stopped: the game's picture to the bit", same(game.frame(draw), plain))


def memory(kiln):
    """What is kept from frame to frame belongs to one distance: a new one starts without it, and one that stays isn't disturbed."""
    print("what is kept from frame to frame", flush=True)
    dw, dh = round(W / 2), round(H / 2)
    views = [Seen(dw, dh, j) for j in jitters(2.0)[:6]]
    scope = Amounts(kiln)
    here = dict(distance_from=FROM, distance_full=FULL)
    other = dict(distance_from=3.0, distance_full=8.0)

    def run(before, then, beside=None):
        """The amounts of `then` in its first and its sixth frame, after `before` has played."""
        scope.play(**before)
        if beside:      # changes nothing, but has its distance
            kiln.play(distance_around=CAMERA, **beside)
        scope.frame(views[0], False)
        kiln.ready()
        for v in views:
            scope.frame(v, False)
        scope.play(**then)
        got = [scope.frame(v) for v in views[::-1]]
        kiln.lib.wg_stop_all()
        return got
    a, b = run(other, here), run(dict(distance_from=60.0, distance_full=90.0), here)
    check("a new distance takes nothing over", all(np.array_equal(x, y) for x, y in zip(a, b)))
    c = run(other, here, beside=here)
    check("one that plays on keeps its own", not np.array_equal(a[0], c[0]) and np.abs(a[0] - c[0]).max() > 0.02, f"{np.abs(a[0] - c[0]).max():.3f} where it remembers")


# ---- 4: distance against the bigger picture ----------------------------------------------------------------------------
class Amounts:
    """What amount each pixel gets from Kiln: white over black in light above 1's encoding, read back."""

    def __init__(self, kiln):
        self.kiln, self.target, self.handle = kiln, image(W, H, RGBA16F, 6), 0

    def play(self, **fields):
        if self.handle:
            self.kiln.stop(self.handle)
        self.handle = self.kiln.play(fill=(1, 1, 1, 1), distance_around=CAMERA, **fields)

    def frame(self, seen, want=True):
        DEV.begin()
        LIB.vg_cmd_pass_begin(1, (ctypes.c_int * 1)(self.target), -1, 0, (ctypes.c_float * 4)(0, 0, 0, 1))
        LIB.vg_cmd_pass_end()
        self.kiln.record(self.target, W, H, RGBA16F, True, depth=seen)
        DEV.submit()
        return from_srgb(read(self.target, W, H, RGBA16F)[..., 1].astype(float)) if want else None


WAYS = [("nearest texel", 0.0, 0.0), ("filter 1 texel", 1.0, 0.0), ("filter 3 texels", 3.0, 0.0), ("remembers freely", 1.0, 0.9), ("Kiln", None, None)]


def distance(kiln):
    print(f"distance from {FROM:g} to {FULL:g} m at {W}x{H}, against 64 rays per pixel", flush=True)
    print(f"  {'depth size':16} {'way':17} {'a pixel moves by':>26} {'off at edges':>13} {'off elsewhere':>14} {'turning: stray':>15}")
    steps = Steps(W, H, RGBA8)
    layout = steps.layout()
    pipe = DEV.compute(layout, AMOUNT, b"cs_amount", "cs_amount")
    scope = Amounts(kiln)
    still, low, high = truth()
    TURN, FRAMES = (3.0, 2.0), 24     # output pixels per frame: a slow turn, where something left behind would be seen best
    _, turned_low, turned_high = truth((TURN[0] * FRAMES, TURN[1] * FRAMES))
    for ratio in (args.ratio,) if args.ratio else (1.0, 1.5, 1.72, 2.0, 3.0):
        dw, dh = round(W / ratio), round(H / ratio)
        js = jitters(ratio)
        depths = [Seen(dw, dh, j) for j in js]
        moving = [Seen(dw, dh, js[k % len(js)], (TURN[0] * (k + 1), TURN[1] * (k + 1))) for k in range(FRAMES)]
        reach = math.ceil(2.5 * ratio)
        a, b = within(low, high, reach)
        edges = b - a > 0.15
        a, b = within(turned_low, turned_high, reach)
        for name, width, keep in WAYS:
            def other(d, want=True):
                t = math.tan(FOV / 2)
                DEV.ok(LIB.vg_bind_image(layout, 0, 2, 0, d.image), "depth")
                steps.view_map[:48] = struct.pack("<12f", dw, dh, *d.jitter, t * W / H, t, NEAR, FAR, FROM, FULL, width, keep)
                DEV.begin()
                LIB.vg_cmd_bind_compute(pipe, layout)
                LIB.vg_cmd_dispatch((W + 7) // 8, (H + 7) // 8, 1)
                DEV.submit()
                return read(steps.kept, W, H, R16F).astype(np.float32) if want else None
            frame = other
            if name == "Kiln":
                frame = scope.frame
                scope.play(distance_from=FROM, distance_full=FULL)
                frame(depths[-1], False)
                kiln.ready()
            for i in range(math.ceil(60 / len(js)) * len(js) if keep != 0 else 0):   # it settles
                frame(depths[i % len(js)], False)
            cycle = np.stack([frame(d) for d in depths])
            swing = np.abs(np.diff(cycle, axis=0)).max(0)
            off = np.abs(cycle.mean(0) - still)
            for k in range(FRAMES):
                last = frame(moving[k], k == FRAMES - 1)
            # How far an amount is outside of everything there is within 2.5 depth texels: more than nothing would be a trail.
            stray = np.maximum(np.maximum(a - last, last - b), 0).max()
            largest, most = swing.max(), np.percentile(swing[edges], 99)
            print(f"  {f'{dw}x{dh} (1/{ratio:g})':16} {name:17} {f'{largest:.3f} (99 %: {most:.3f})':>26} {off[edges].mean():13.3f} {off[~edges].max():14.4f} {stray:15.4f}", flush=True)
            if name == "filter 3 texels":
                wide = off[edges].mean()
            elif name == "remembers freely":
                check(f"1/{ratio:g}: a trail would be noticed", stray > 0.1, f"{stray:.4f} when last frame's value isn't held within this frame's texels")
            elif name == "Kiln":
                if ratio < 3:
                    check(f"1/{ratio:g}: no pixel's amount jumps between frames", largest < 0.1, f"{largest:.3f}")
                else:   # a blade thinner than one depth texel is in one frame's depth and gone from the next: nothing here can know better
                    check(f"1/{ratio:g}: 99 of 100 pixels at edges don't jump between frames", most < 0.12, f"{most:.3f}, the worst {largest:.3f}")
                check(f"1/{ratio:g}: right away from edges", off[~edges].max() < 0.02, f"{off[~edges].max():.4f}")
                check(f"1/{ratio:g}: nothing trails when the view turns", stray < 0.01, f"{stray:.4f}")
                check(f"1/{ratio:g}: closer to the truth at edges than the wide filter", off[edges].mean() < wide, f"{off[edges].mean():.3f} against {wide:.3f}")
    kiln.lib.wg_stop_all()


# ---- 5: not enough graphics memory ---------------------------------------------------------------------------------------
def short(kiln):
    print("graphics memory for some of the distances only", flush=True)
    target = image(W, H, RGBA16F, 6)
    eye = Seen(W // 2, H // 2, (0.2, -0.1))
    half = dict(exposure=-1.0, distance_around=CAMERA)     # each halves the light everywhere: all there is lies beyond its `full`

    def drawn(frames=4):
        """How many of them each pixel has in the last of these frames."""
        for _ in range(frames):
            DEV.begin()
            LIB.vg_cmd_pass_begin(1, (ctypes.c_int * 1)(target), -1, 0, (ctypes.c_float * 4)(1, 1, 1, 1))
            LIB.vg_cmd_pass_end()
            kiln.record(target, W, H, RGBA16F, True, depth=eye)
            DEV.submit()
            kiln.ready()
        return -np.log2(from_srgb(read(target, W, H, RGBA16F)[..., :3].astype(float)))
    kiln.lib.wg_most(4)
    some = [kiln.play(**half, distance_from=0.1 * i, distance_full=1 + 0.1 * i, seconds=-1.0 if i < 4 else 1.0) for i in range(8)]
    many = drawn(8)
    check("room for four of eight distances: every pixel has four effects", np.allclose(many, 4, atol=0.05), f"{many.min():.3f} to {many.max():.3f}")
    check("one line says so", kiln.lib.wg_log().decode().count("has room for 4 different distances") == 1)
    kiln.stop(some[0])
    many = drawn()
    check("one ends: another has its room", np.allclose(many, 4, atol=0.05), f"{many.min():.3f} to {many.max():.3f}")
    for _ in range(3):
        kiln.now += 3
        many = drawn(1)
    check("those with a length end, drawn or not", np.allclose(many, 3, atol=0.05) and [bool(kiln.lib.wg_playing(h)) for h in some] == [i in (1, 2, 3) for i in range(8)],
          f"{many.min():.3f} to {many.max():.3f}")
    kiln.lib.wg_stop_all()
    kiln.lib.wg_release(kiln.number)
    kiln.lib.wg_most(0)
    kiln.play(**half, distance_from=0.0, distance_full=1.0)
    kiln.play(exposure=-1.0)
    many = drawn()
    check("room for none: the one without a distance is drawn, nothing is off", np.allclose(many, 1, atol=0.05) and not kiln.status()[3], f"{many.min():.3f} to {many.max():.3f}")
    kiln.lib.wg_stop_all()
    kiln.lib.wg_release(kiln.number)


# ---- --cost ------------------------------------------------------------------------------------------------------------
def cost():
    """Kiln's own measuring: what its steps take on the GPU, the median of 31 frames."""
    w, h = 3840, 2160
    print(f"cost at {w}x{h}", flush=True)
    kiln = Kiln()
    for fmt, label in ((RGBA8, "SDR"), (RGBA16F, "HDR")):
        target = image(w, h, fmt, 6)
        for ratio in (1.5, 2.0):
            seen = Seen(round(w / ratio), round(h / ratio), (0.2, -0.1))
            took = []
            for count in (0, 1, 2, 4, 8):       # different distances; 0: one effect everywhere
                for i in range(max(count, 1)):
                    kiln.play(**HAZE, **(dict(distance_from=FROM + i, distance_full=FULL + i, distance_around=CAMERA) if count else {}))
                for k in range(45):
                    DEV.begin()
                    kiln.record(target, w, h, fmt, fmt == RGBA16F, depth=seen)
                    DEV.submit()
                    if k == 0:
                        kiln.ready()
                took.append(f"{count or 'no'} distance{'s' if count != 1 else ''} {kiln.status()[2]:.3f} ms")
                kiln.lib.wg_stop_all()
            print(f"  {label}, depth {seen.w}x{seen.h}: " + ", ".join(took), flush=True)
    kiln.lib.wg_close()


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
        far(game, kiln)
    formats(kiln)
    short(kiln)
    kiln.lib.wg_close()
    found = [f for f in DEV.validation() if f["severity"] == "error"]
    for f in found:
        print(f"  {f['count']} x {f['id']}: {f['message'][:600]}", flush=True)
    check("it has nothing to say about Kiln's steps", not found)
else:
    if not gpu.have_game():
        print("KILN_GAME isn't set: the game's own steps are left out", flush=True)
    kiln = Kiln()
    if args.part in (None, "picture"):
        for hdr in (False, True):
            whole(Game(hdr), kiln)
        in_flight(Game(False), kiln)
        formats(kiln)
    if args.part in (None, "far"):
        for hdr in (False, True):
            far(Game(hdr), kiln)
        memory(kiln)
    if args.part in (None, "distance"):
        distance(kiln)
    if args.part in (None, "short"):   # the last: this Kiln has room for fewer distances afterwards
        short(kiln)
    kiln.lib.wg_close()
print("FAILED: " + "; ".join(failures) if failures else "all held", flush=True)
sys.exit(1 if failures else 0)
