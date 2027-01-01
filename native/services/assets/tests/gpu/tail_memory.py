#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""How much graphics memory the mip tails of 4,096 more streamed textures need on this machine's card (docs/re/texture-shapes.md).

    python native/services/assets/tests/gpu/tail_memory.py

Only Python and the card's own Vulkan driver: nothing is built, fetched, installed or written to a file. It makes the images as the client
does (27410447, 1009fd0): 2D, one layer, optimal tiling, TRANSFER_DST | SAMPLED, shared between the graphics and the copy queue where they
differ. Then it lays them out one behind the other at the driver's alignment (c11f0), asks for that memory as one block and binds them all.
A tail is every level from which 4 KiB or less are left (vfx.md 5.2). So the shapes below are the largest and the commonest there can be.
"""
import ctypes as c
import sys
import time

COUNT = 4096
BC1, BC4, BC5, BC6H, BC7, BC7S, RGBA8 = 131, 139, 141, 143, 145, 146, 37
SHAPES = (  # format, width, height, levels, what it is
    (BC7, 32, 32, 6, "BC7 tail of any square texture from 64x64 up: nearly all"),
    (BC7S, 32, 32, 6, "the same, sRGB"),
    (BC7, 16, 16, 5, "BC7 one-colour map"),
    (BC7, 64, 32, 7, "BC7 tail of a 2:1 texture"),
    (BC7, 128, 16, 8, "BC7 tail of an 8:1 texture"),
    (BC5, 32, 32, 6, "BC5 tail"),
    (BC6H, 32, 32, 6, "BC6H tail"),
    (BC4, 64, 64, 7, "BC4 tail of a square texture"),
    (BC1, 64, 64, 7, "BC1 tail of a square texture"),
    (RGBA8, 16, 16, 5, "RGBA8 tail"),
    (RGBA8, 32, 16, 6, "RGBA8 tail of a 2:1 texture"),
)
u32, u64, vp = c.c_uint32, c.c_uint64, c.c_void_p


def struct(*fields):
    return type("S", (c.Structure,), {"_fields_": [(f"f{i}" if isinstance(f, type) else f[0], f if isinstance(f, type) else f[1]) for i, f in enumerate(fields)]})


App = struct(("sType", u32), ("pNext", vp), ("name", c.c_char_p), ("v", u32), ("engine", c.c_char_p), ("ev", u32), ("api", u32))
InstanceInfo = struct(("sType", u32), ("pNext", vp), ("flags", u32), ("app", vp), ("nl", u32), ("layers", vp), ("ne", u32), ("ext", vp))
QueueInfo = struct(("sType", u32), ("pNext", vp), ("flags", u32), ("family", u32), ("count", u32), ("prio", vp))
DeviceInfo = struct(("sType", u32), ("pNext", vp), ("flags", u32), ("nq", u32), ("queues", vp), ("nl", u32), ("layers", vp), ("ne", u32), ("ext", vp), ("features", vp))
ImageInfo = struct(("sType", u32), ("pNext", vp), ("flags", u32), ("type", u32), ("format", u32), ("w", u32), ("h", u32), ("d", u32), ("levels", u32),
                   ("layers", u32), ("samples", u32), ("tiling", u32), ("usage", u32), ("sharing", u32), ("nf", u32), ("families", vp), ("layout", u32))
Need = struct(("size", u64), ("align", u64), ("types", u32))
AllocInfo = struct(("sType", u32), ("pNext", vp), ("size", u64), ("type", u32))
MemType = struct(("flags", u32), ("heap", u32))
MemHeap = struct(("size", u64), ("flags", u32))
Memory = struct(("nt", u32), ("types", MemType * 32), ("nh", u32), ("heaps", MemHeap * 16))
Family = struct(("flags", u32), ("count", u32), ("bits", u32), ("gran", u32 * 3))
Budget = struct(("sType", u32), ("pNext", vp), ("budget", u64 * 16), ("usage", u64 * 16))
Memory2 = struct(("sType", u32), ("pNext", vp), ("m", Memory))
Maint3 = struct(("sType", u32), ("pNext", vp), ("sets", u32), ("largest", u64))
Props2 = struct(("sType", u32), ("pNext", vp), ("raw", c.c_uint8 * 1024))
MIB = 1 << 20


def ok(r, what):
    if r:
        raise SystemExit(f"{what}: VkResult {r}")


def measure(vk, phys):
    limit = Maint3(sType=1000168000)
    props = Props2(sType=1000059001, pNext=c.addressof(limit))
    vk.vkGetPhysicalDeviceProperties2(phys, c.byref(props))
    raw = bytes(props.raw)
    driver, kind = int.from_bytes(raw[4:8], "little"), int.from_bytes(raw[16:20], "little")
    name = raw[20:276].split(b"\0")[0].decode("utf-8", "replace")
    print(f"\n{name} (kind {kind}, driver {driver:#x}), largest block {limit.largest / MIB:.0f} MiB")
    if kind not in (1, 2):
        return print("  not a graphics card, left out")
    n = u32()
    vk.vkGetPhysicalDeviceQueueFamilyProperties(phys, c.byref(n), None)
    fam = (Family * n.value)()
    vk.vkGetPhysicalDeviceQueueFamilyProperties(phys, c.byref(n), fam)
    gfx = next(i for i, f in enumerate(fam) if f.flags & 1)
    copy = next((i for i, f in enumerate(fam) if f.flags & 4 and not f.flags & 3), gfx)
    prio = c.c_float(1)
    queues = (QueueInfo * 2)(*[QueueInfo(sType=2, family=f, count=1, prio=c.addressof(prio)) for f in (gfx, copy)])
    dev = vp()
    ok(vk.vkCreateDevice(phys, c.byref(DeviceInfo(sType=3, nq=1 + (copy != gfx), queues=c.addressof(queues))), None, c.byref(dev)), "vkCreateDevice")
    families = (u32 * 2)(gfx, copy)
    budget = Budget(sType=1000237000)
    mem = Memory2(sType=1000059006, pNext=c.addressof(budget))

    def used():
        vk.vkGetPhysicalDeviceMemoryProperties2(phys, c.byref(mem))
        return list(budget.usage)

    used()

    def run(shapes, what):
        start, images, offsets, end, bits, size_, align_ = time.perf_counter(), [], [], 0, 0xFFFFFFFF, set(), set()
        block = u64()
        try:
            for i in range(COUNT):
                f, w, h, levels = shapes[i % len(shapes)][:4]
                info = ImageInfo(sType=14, type=1, format=f, w=w, h=h, d=1, levels=levels, layers=1, samples=1, usage=6)
                if copy != gfx:
                    info.sharing, info.nf, info.families = 1, 2, c.addressof(families)
                image, need = u64(), Need()
                ok(vk.vkCreateImage(dev, c.byref(info), None, c.byref(image)), "vkCreateImage")
                images.append(image)
                vk.vkGetImageMemoryRequirements(dev, image, c.byref(need))
                size_.add(need.size), align_.add(need.align)
                at = -(-end // need.align) * need.align
                offsets.append(at)
                end, bits = at + need.size, bits & need.types
            kind_ = next(i for i in range(mem.m.nt) if bits >> i & 1 and mem.m.types[i].flags & 1)
            heap, before = mem.m.types[kind_].heap, used()
            ok(vk.vkAllocateMemory(dev, c.byref(AllocInfo(sType=5, size=end, type=kind_)), None, c.byref(block)), "vkAllocateMemory")
            for image, at in zip(images, offsets):
                ok(vk.vkBindImageMemory(dev, image, block, u64(at)), "vkBindImageMemory")
            grown = (used()[heap] - before[heap]) / MIB
            print(f"  {end / MIB:7.2f} MiB for {COUNT}  each {'/'.join(map(str, sorted(size_)))} at {'/'.join(map(str, sorted(align_)))}"
                  f"  driver says +{grown:.1f} MiB  {time.perf_counter() - start:.2f} s  {what}", flush=True)
        finally:
            for image in images:
                vk.vkDestroyImage(dev, image, None)
            if block.value:
                vk.vkFreeMemory(dev, block, None)

    for s in SHAPES:
        run([s], f"{s[1]}x{s[2]}, {s[3]} levels: {s[4]}")
    run(SHAPES, "all of these mixed")
    vk.vkDestroyDevice(dev, None)


def main():
    vk = c.CDLL("vulkan-1.dll" if sys.platform == "win32" else "libvulkan.so.1")
    for fn, args in {"vkCreateImage": (vp, vp, vp, vp), "vkGetImageMemoryRequirements": (vp, u64, vp), "vkBindImageMemory": (vp, u64, u64, u64),
                     "vkDestroyImage": (vp, u64, vp), "vkFreeMemory": (vp, u64, vp), "vkAllocateMemory": (vp, vp, vp, vp),
                     "vkCreateDevice": (vp, vp, vp, vp), "vkDestroyDevice": (vp, vp), "vkDestroyInstance": (vp, vp)}.items():
        getattr(vk, fn).argtypes = args
    inst = vp()
    app = App(sType=0, name=b"tail_memory", api=(1 << 22) | (1 << 12))
    ok(vk.vkCreateInstance(c.byref(InstanceInfo(sType=1, app=c.addressof(app))), None, c.byref(inst)), "vkCreateInstance")
    n = u32()
    vk.vkEnumeratePhysicalDevices(inst, c.byref(n), None)
    found = (vp * n.value)()
    ok(vk.vkEnumeratePhysicalDevices(inst, c.byref(n), found), "vkEnumeratePhysicalDevices")
    for p in found:
        measure(vk, vp(p))
    vk.vkDestroyInstance(inst, None)


if __name__ == "__main__":
    main()
