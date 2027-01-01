#!/usr/bin/env python3
"""Can a job on this machine use the graphics card? Opens Vulkan without a window, lists the devices, and lets one of them fill a small buffer.

    python native/services/vfx/shaders/gpu/probe.py [--device AMD]

Needs Python and the Vulkan loader the graphics driver brings, nothing to build. It writes no file. Exit code 0: the device did the work.
The other lines say what the graphics tests beside this file would find here.
"""

import argparse
import ctypes as c
import importlib.util
import os
import platform
import shutil
import sys

VK_STRUCT = {"app": 0, "instance": 1, "queue": 2, "device": 3, "submit": 4, "memory": 5, "fence": 8, "buffer": 12, "pool": 39, "commands": 40, "begin": 42}
KINDS = {0: "other", 1: "integrated", 2: "discrete", 3: "virtual", 4: "cpu"}
SIZE = 1 << 20
PATTERN = 0x4B494C4E

P, U32, U64 = c.c_void_p, c.c_uint32, c.c_uint64


def struct(name, *fields):
    return type(name, (c.Structure,), {"_fields_": list(fields)})


App = struct("App", ("s", U32), ("next", P), ("name", c.c_char_p), ("v", U32), ("engine", c.c_char_p), ("ev", U32), ("api", U32))
InstanceInfo = struct("InstanceInfo", ("s", U32), ("next", P), ("flags", U32), ("app", P), ("layers", U32), ("lp", P), ("exts", U32), ("ep", P))
QueueInfo = struct("QueueInfo", ("s", U32), ("next", P), ("flags", U32), ("family", U32), ("count", U32), ("priorities", P))
DeviceInfo = struct("DeviceInfo", ("s", U32), ("next", P), ("flags", U32), ("queues", U32), ("qp", P), ("layers", U32), ("lp", P), ("exts", U32), ("ep", P), ("features", P))
Family = struct("Family", ("flags", U32), ("count", U32), ("stamp", U32), ("grain", U32 * 3))
BufferInfo = struct("BufferInfo", ("s", U32), ("next", P), ("flags", U32), ("size", U64), ("usage", U32), ("sharing", U32), ("families", U32), ("fp", P))
Needs = struct("Needs", ("size", U64), ("align", U64), ("types", U32))
MemoryInfo = struct("MemoryInfo", ("s", U32), ("next", P), ("size", U64), ("type", U32))
PoolInfo = struct("PoolInfo", ("s", U32), ("next", P), ("flags", U32), ("family", U32))
CommandsInfo = struct("CommandsInfo", ("s", U32), ("next", P), ("pool", U64), ("level", U32), ("count", U32))
BeginInfo = struct("BeginInfo", ("s", U32), ("next", P), ("flags", U32), ("inherit", P))
FenceInfo = struct("FenceInfo", ("s", U32), ("next", P), ("flags", U32))
SubmitInfo = struct("SubmitInfo", ("s", U32), ("next", P), ("waits", U32), ("wp", P), ("stages", P), ("commands", U32), ("cp", P), ("signals", U32), ("sp", P))
MemoryType = struct("MemoryType", ("flags", U32), ("heap", U32))
MemoryHeap = struct("MemoryHeap", ("size", U64), ("flags", U32))
Memory = struct("Memory", ("types", U32), ("type", MemoryType * 32), ("heaps", U32), ("heap", MemoryHeap * 16))


class Properties(c.Structure):
    _fields_ = [("api", U32), ("driver", U32), ("vendor", U32), ("id", U32), ("kind", U32), ("name", c.c_char * 256), ("rest", c.c_uint8 * 2048)]


def ok(result, what):
    if result:
        raise SystemExit(f"FAILED: {what} answered {result}")


def surroundings():
    print(f"machine: {platform.platform()}, Python {platform.python_version()} {'64' if sys.maxsize > 2**32 else '32'} bit")
    if os.name == "nt":
        session = U32()
        c.windll.kernel32.ProcessIdToSessionId(os.getpid(), c.byref(session))
        print(f"session: {session.value} (0 has no desktop)")
    print("modules:", ", ".join(f"{m} {'yes' if importlib.util.find_spec(m) else 'no'}" for m in ("numpy", "zstandard", "PIL")))
    print("tools:", ", ".join(f"{t} {'yes' if shutil.which(t) else 'no'}" for t in ("glslc", "glslangValidator", "spirv-val", "spirv-dis", "clang-cl", "cl", "g++", "cmake", "bash")))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--device", default="", help="part of the device's name; without it the first discrete one, else the first")
    args = ap.parse_args()
    surroundings()
    try:
        vk = c.WinDLL("vulkan-1.dll") if os.name == "nt" else c.CDLL("libvulkan.so.1")
    except OSError as e:
        raise SystemExit(f"FAILED: no Vulkan loader: {e}")
    app = App(VK_STRUCT["app"], None, b"kiln-gpu-probe", 1, None, 0, (1 << 22) | (2 << 12))
    instance = P()
    ok(vk.vkCreateInstance(c.byref(InstanceInfo(VK_STRUCT["instance"], None, 0, c.addressof(app), 0, None, 0, None)), None, c.byref(instance)), "vkCreateInstance")
    n = U32()
    ok(vk.vkEnumeratePhysicalDevices(instance, c.byref(n), None), "vkEnumeratePhysicalDevices")
    cards = (P * max(1, n.value))()
    if n.value:
        ok(vk.vkEnumeratePhysicalDevices(instance, c.byref(n), cards), "vkEnumeratePhysicalDevices")
    found = []
    for card in cards[:n.value]:
        p = Properties()
        vk.vkGetPhysicalDeviceProperties(P(card), c.byref(p))
        name = p.name.decode(errors="replace")
        found.append((card, name, p.kind))
        print(f"device: {name}, {KINDS.get(p.kind, p.kind)}, Vulkan {p.api >> 22}.{p.api >> 12 & 1023}.{p.api & 4095}, vendor {p.vendor:#06x}, driver {p.driver:#x}")
    fits = [d for d in found if args.device.lower() in d[1].lower()]
    if not fits:
        raise SystemExit(f"FAILED: no device{' named ' + args.device if args.device else ''} among {len(found)}")
    card, name, _ = next((d for d in fits if d[2] == 2), fits[0])
    card = P(card)

    vk.vkGetPhysicalDeviceQueueFamilyProperties(card, c.byref(n), None)
    families = (Family * n.value)()
    vk.vkGetPhysicalDeviceQueueFamilyProperties(card, c.byref(n), families)
    family = next(i for i, f in enumerate(families) if f.flags & 1)
    one = c.c_float(1)
    queue_info = QueueInfo(VK_STRUCT["queue"], None, 0, family, 1, c.addressof(one))
    device = P()
    ok(vk.vkCreateDevice(card, c.byref(DeviceInfo(VK_STRUCT["device"], None, 0, 1, c.addressof(queue_info), 0, None, 0, None, None)), None, c.byref(device)), "vkCreateDevice")
    queue = P()
    vk.vkGetDeviceQueue(device, family, 0, c.byref(queue))

    buffer = U64()
    ok(vk.vkCreateBuffer(device, c.byref(BufferInfo(VK_STRUCT["buffer"], None, 0, SIZE, 2, 0, 0, None)), None, c.byref(buffer)), "vkCreateBuffer")
    needs = Needs()
    vk.vkGetBufferMemoryRequirements(device, buffer, c.byref(needs))
    memory = Memory()
    vk.vkGetPhysicalDeviceMemoryProperties(card, c.byref(memory))
    print("memory: " + ", ".join(f"{memory.heap[i].size / 2**30:.1f} GB{' on the card' if memory.heap[i].flags & 1 else ''}" for i in range(memory.heaps)))
    kind = next(i for i in range(memory.types) if needs.types >> i & 1 and memory.type[i].flags & 6 == 6)  # visible to the processor, no flush
    block = U64()
    ok(vk.vkAllocateMemory(device, c.byref(MemoryInfo(VK_STRUCT["memory"], None, needs.size, kind)), None, c.byref(block)), "vkAllocateMemory")
    ok(vk.vkBindBufferMemory(device, buffer, block, U64(0)), "vkBindBufferMemory")
    data = P()
    ok(vk.vkMapMemory(device, block, U64(0), U64(SIZE), 0, c.byref(data)), "vkMapMemory")
    c.memset(data, 0, SIZE)

    pool, commands, fence = U64(), P(), U64()
    ok(vk.vkCreateCommandPool(device, c.byref(PoolInfo(VK_STRUCT["pool"], None, 0, family)), None, c.byref(pool)), "vkCreateCommandPool")
    ok(vk.vkAllocateCommandBuffers(device, c.byref(CommandsInfo(VK_STRUCT["commands"], None, pool, 0, 1)), c.byref(commands)), "vkAllocateCommandBuffers")
    ok(vk.vkBeginCommandBuffer(commands, c.byref(BeginInfo(VK_STRUCT["begin"], None, 1, None))), "vkBeginCommandBuffer")
    vk.vkCmdFillBuffer(commands, buffer, U64(0), U64(SIZE), U32(PATTERN))
    ok(vk.vkEndCommandBuffer(commands), "vkEndCommandBuffer")
    ok(vk.vkCreateFence(device, c.byref(FenceInfo(VK_STRUCT["fence"], None, 0)), None, c.byref(fence)), "vkCreateFence")
    ok(vk.vkQueueSubmit(queue, 1, c.byref(SubmitInfo(VK_STRUCT["submit"], None, 0, None, None, 1, c.addressof(commands), 0, None)), fence), "vkQueueSubmit")
    ok(vk.vkWaitForFences(device, 1, c.byref(fence), 1, U64(5 * 10**9)), "vkWaitForFences (5 seconds)")
    right = c.string_at(data, SIZE) == PATTERN.to_bytes(4, "little") * (SIZE // 4)

    vk.vkDestroyFence(device, fence, None)
    vk.vkDestroyCommandPool(device, pool, None)
    vk.vkDestroyBuffer(device, buffer, None)
    vk.vkFreeMemory(device, block, None)
    vk.vkDestroyDevice(device, None)
    vk.vkDestroyInstance(instance, None)
    if not right:
        raise SystemExit(f"FAILED: {name} answered, but the buffer isn't what it should have written")
    print(f"OK: {name} filled 1 MB as told")


if __name__ == "__main__":
    main()
