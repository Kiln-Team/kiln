#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""What the client's loop over the texture feedback lists costs the processor each frame, by the number of lists (docs/re/vfx.md 5.2).

    python native/services/assets/tests/gpu/readback_loop.py

Each frame the client (27410447, c1af0) goes over every list, used or not: 16 counters, whose sign bits say which levels were asked for, become one
byte. It reads them from the first memory type that is visible to the host and cached (ffe60f, 1000583), which the card has just written. So here
the card writes them before each pass too, and 32 MiB of other memory are touched in between, as by the rest of a frame. CODE does what the
client's loop does, instruction for instruction. Like tail_memory.py: only Python and the card's Vulkan driver, no file, a few seconds.
"""
import ctypes as c
import mmap
import random
import struct as pack
import sys
import time

from tail_memory import AllocInfo, App, DeviceInfo, Family, InstanceInfo, Memory2, Need, QueueInfo, ok, struct, u32, u64, vp

SIZES = (4096, 8192, 16384)
FRAMES = 200
# rcx: the counters, rdx: a byte for each list, r8d: how many lists
CODE = bytes.fromhex(
    "4531c94489c8c1e0044189c20f104481300f104c8120440f50d8420f10449110"
    "0f50c141c1e3044109c30f50c0420f10049141c1e3044109c30f50c041c1e304"
    "4109c37410410fbcc341ba20000000440f45d0eb0641ba100000004688140a41"
    "ffc14539c1729cc3"
)
BufferInfo = struct(("sType", u32), ("pNext", vp), ("flags", u32), ("size", u64), ("usage", u32), ("sharing", u32), ("nf", u32), ("families", vp))
PoolInfo = struct(("sType", u32), ("pNext", vp), ("flags", u32), ("family", u32))
CmdInfo = struct(("sType", u32), ("pNext", vp), ("pool", u64), ("level", u32), ("count", u32))
BeginInfo = struct(("sType", u32), ("pNext", vp), ("flags", u32), ("inherit", vp))
Copy = struct(("src", u64), ("dst", u64), ("size", u64))
Barrier = struct(("sType", u32), ("pNext", vp), ("src", u32), ("dst", u32))
Submit = struct(("sType", u32), ("pNext", vp), ("nw", u32), ("waits", vp), ("stages", vp), ("nc", u32), ("cmds", vp), ("ns", u32), ("signals", vp))
Range = struct(("sType", u32), ("pNext", vp), ("memory", u64), ("offset", u64), ("size", u64))


def loop():
    """CODE as a function. Windows' calling convention on both systems."""
    if sys.platform == "win32":
        take = c.windll.kernel32.VirtualAlloc
        take.restype, take.argtypes = vp, (vp, c.c_size_t, u32, u32)
        at = take(None, 4096, 0x3000, 0x40)
        c.memmove(at, CODE, len(CODE))
        return c.WINFUNCTYPE(None, vp, vp, u32)(at), None
    page = mmap.mmap(-1, 4096, prot=mmap.PROT_READ | mmap.PROT_WRITE | mmap.PROT_EXEC)
    page.write(bytes.fromhex("4189d04889f94889f2") + CODE)  # from System V's rdi, rsi, edx
    return c.CFUNCTYPE(None, vp, vp, u32)(c.addressof(c.c_char.from_buffer(page))), page


def counters(lists, used, rng):
    """Half of the used lists were seen this frame: some levels have their sign bit."""
    out = bytearray(lists * 64)
    for i in range(used):
        if rng.random() < 0.5:
            for level in range(rng.randrange(16), 16):
                pack.pack_into("<I", out, i * 64 + level * 4, 0x80000000 | rng.randrange(1000))
    return bytes(out)


def expected(data):
    words = pack.unpack(f"<{len(data) // 4}I", data)
    return bytes(next((k for k in range(16) if words[i + k] >> 31), 16) for i in range(0, len(words), 16))


def measure(vk, phys, run):
    raw = (c.c_uint8 * 1024)()
    vk.vkGetPhysicalDeviceProperties(phys, raw)
    raw = bytes(raw)
    print(f"\n{raw[20:276].split(bytes(1))[0].decode('utf-8', 'replace')} (kind {int.from_bytes(raw[16:20], 'little')})")
    if int.from_bytes(raw[16:20], "little") not in (1, 2):
        return print("  not a graphics card, left out")
    prio = c.c_float(1)
    queues = QueueInfo(sType=2, family=0, count=1, prio=c.addressof(prio))
    n = u32()
    vk.vkGetPhysicalDeviceQueueFamilyProperties(phys, c.byref(n), None)
    fam = (Family * n.value)()
    vk.vkGetPhysicalDeviceQueueFamilyProperties(phys, c.byref(n), fam)
    queues.family = next(i for i, f in enumerate(fam) if f.flags & 1)
    dev, queue, pool, cmd = vp(), vp(), u64(), vp()
    ok(vk.vkCreateDevice(phys, c.byref(DeviceInfo(sType=3, nq=1, queues=c.addressof(queues))), None, c.byref(dev)), "vkCreateDevice")
    vk.vkGetDeviceQueue(dev, queues.family, 0, c.byref(queue))
    mem = Memory2(sType=1000059006)
    vk.vkGetPhysicalDeviceMemoryProperties2(phys, c.byref(mem))
    ok(vk.vkCreateCommandPool(dev, c.byref(PoolInfo(sType=39, flags=2, family=queues.family)), None, c.byref(pool)), "vkCreateCommandPool")
    ok(vk.vkAllocateCommandBuffers(dev, c.byref(CmdInfo(sType=40, pool=pool.value, count=1)), c.byref(cmd)), "vkAllocateCommandBuffers")

    def buffer(size, usage, flags):
        b, m, need, at = u64(), u64(), Need(), vp()
        ok(vk.vkCreateBuffer(dev, c.byref(BufferInfo(sType=12, size=size, usage=usage)), None, c.byref(b)), "vkCreateBuffer")
        vk.vkGetBufferMemoryRequirements(dev, b, c.byref(need))
        kind = next(i for i in range(mem.m.nt) if need.types >> i & 1 and mem.m.types[i].flags & flags == flags)
        ok(vk.vkAllocateMemory(dev, c.byref(AllocInfo(sType=5, size=need.size, type=kind)), None, c.byref(m)), "vkAllocateMemory")
        ok(vk.vkBindBufferMemory(dev, b, m, u64(0)), "vkBindBufferMemory")
        ok(vk.vkMapMemory(dev, m, u64(0), u64(2**64 - 1), 0, c.byref(at)), "vkMapMemory")
        return b, m, at.value, kind

    most = max(SIZES)
    src, src_mem, src_at, _ = buffer(most * 64, 1, 2 | 4)
    dst, dst_mem, dst_at, kind = buffer(most * 64, 2, 2 | 8)
    print(f"  read back from memory type {kind}, flags {mem.m.types[kind].flags:#x}")
    out, other, rng = (c.c_uint8 * most)(), (c.c_uint8 * (32 << 20))(), random.Random(1)
    whole = Range(sType=6, memory=dst_mem.value, size=2**64 - 1)
    for what, used in (("4,000 lists in use", lambda n: 4000), ("every list in use", lambda n: n)):
        for lists in SIZES:
            data = counters(lists, used(lists), rng)
            c.memmove(src_at, data, len(data))
            ok(vk.vkBeginCommandBuffer(cmd, c.byref(BeginInfo(sType=42))), "vkBeginCommandBuffer")
            vk.vkCmdCopyBuffer(cmd, src, dst, 1, c.byref(Copy(size=len(data))))
            vk.vkCmdPipelineBarrier(cmd, 0x1000, 0x4000, 0, 1, c.byref(Barrier(sType=46, src=0x1000, dst=0x2000)), 0, None, 0, None)
            ok(vk.vkEndCommandBuffer(cmd), "vkEndCommandBuffer")
            one = Submit(sType=4, nc=1, cmds=c.addressof(cmd))
            invalidate, first, again = [], [], []
            for frame in range(FRAMES):
                ok(vk.vkQueueSubmit(queue, 1, c.byref(one), u64(0)), "vkQueueSubmit")
                ok(vk.vkQueueWaitIdle(queue), "vkQueueWaitIdle")
                c.memset(other, frame & 255, len(other))
                t = [time.perf_counter_ns()]
                vk.vkInvalidateMappedMemoryRanges(dev, 1, c.byref(whole))
                t.append(time.perf_counter_ns())
                run(dst_at, c.addressof(out), lists)
                t.append(time.perf_counter_ns())
                run(dst_at, c.addressof(out), lists)
                t.append(time.perf_counter_ns())
                for a, b in zip((invalidate, first, again), (t[i + 1] - t[i] for i in range(3))):
                    a.append(b / 1000)
            if bytes(out[:lists]) != expected(data):
                raise SystemExit("the loop's bytes are wrong")
            for a in (invalidate, first, again):
                a.sort()
            print(f"  {lists:6} lists, {lists // 16:5} KiB, {what:18}: {first[FRAMES // 2]:6.1f} us a frame (least {first[0]:.1f}, 19 of 20 below "
                  f"{first[FRAMES * 19 // 20]:.1f}), in the cache {again[FRAMES // 2]:.1f}, made visible {invalidate[FRAMES // 2]:.1f}", flush=True)
    for b, m in ((src, src_mem), (dst, dst_mem)):
        vk.vkDestroyBuffer(dev, b, None)
        vk.vkFreeMemory(dev, m, None)
    vk.vkDestroyCommandPool(dev, pool, None)
    vk.vkDestroyDevice(dev, None)


def main():
    vk = c.CDLL("vulkan-1.dll" if sys.platform == "win32" else "libvulkan.so.1")
    for fn, args in {"vkCreateBuffer": (vp, vp, vp, vp), "vkGetBufferMemoryRequirements": (vp, u64, vp), "vkBindBufferMemory": (vp, u64, u64, u64),
                     "vkMapMemory": (vp, u64, u64, u64, u32, vp), "vkInvalidateMappedMemoryRanges": (vp, u32, vp), "vkGetDeviceQueue": (vp, u32, u32, vp),
                     "vkCreateCommandPool": (vp, vp, vp, vp), "vkAllocateCommandBuffers": (vp, vp, vp), "vkBeginCommandBuffer": (vp, vp),
                     "vkCmdCopyBuffer": (vp, u64, u64, u32, vp), "vkCmdPipelineBarrier": (vp, u32, u32, u32, u32, vp, u32, vp, u32, vp),
                     "vkEndCommandBuffer": (vp,), "vkQueueSubmit": (vp, u32, vp, u64), "vkQueueWaitIdle": (vp,), "vkDestroyBuffer": (vp, u64, vp),
                     "vkFreeMemory": (vp, u64, vp), "vkAllocateMemory": (vp, vp, vp, vp), "vkDestroyCommandPool": (vp, u64, vp),
                     "vkCreateDevice": (vp, vp, vp, vp), "vkDestroyDevice": (vp, vp), "vkDestroyInstance": (vp, vp)}.items():
        getattr(vk, fn).argtypes = args
    run, page = loop()
    inst = vp()
    app = App(sType=0, name=b"readback_loop", api=(1 << 22) | (1 << 12))
    ok(vk.vkCreateInstance(c.byref(InstanceInfo(sType=1, app=c.addressof(app))), None, c.byref(inst)), "vkCreateInstance")
    n = u32()
    vk.vkEnumeratePhysicalDevices(inst, c.byref(n), None)
    found = (vp * n.value)()
    ok(vk.vkEnumeratePhysicalDevices(inst, c.byref(n), found), "vkEnumeratePhysicalDevices")
    for p in found:
        measure(vk, vp(p), run)
    vk.vkDestroyInstance(inst, None)


if __name__ == "__main__":
    main()
