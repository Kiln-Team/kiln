#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""What the game's own code does with an effect whose picture is not in the pool (docs/re/effect-pictures.md). The routines are
read out of the client executable and stepped through as data (code_stepper.py), on a made-up effect system with a tiny pool;
the graphics driver, the files and the streaming thread are Python. The executable is only read, never run. Kiln's part from 3 on is
its own code (texture_turns.cpp), built here as a library.

It shows, on every client build given:

 1. an effect whose picture is still on its way does not start, and starts in the first frame after the picture is there;
 2. with a full pool the picture is given up at once and for good, although an effect nobody plays holds the room;
 3. letting the game evict that effect, and answering "not yet" for "no room", brings the picture in;
 4. one chosen idle effect can go while the game's own, idle for longer, stay;
 5. an effect that was given up while it waited can be cleared, with its picture still being read or already there;
 6. an evicted effect loads again at its next play;
 7. a large picture after many small idle effects: as many as it takes leave at once, also when the free room lies in pieces;
 8. a picture that takes just the room that came back is shown, and nobody else goes for it;
 9. with only effects that play in the pool nobody goes, and the one that waits comes when one of them ends.

Usage: effect_pictures_code_test.py [--exe <enshrouded.exe> ...] [--build N] (else the stored copies). Without any exe it says
so and exits 0. Needs python3-capstone and g++."""
import argparse
import ctypes
import glob
import hashlib
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import weakref

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
sys.path[:0] = [str(ROOT / 'tools/sigport'), str(HERE)]
from peimg import Image  # noqa: E402

import capstone  # noqa: E402
from code_stepper import BASE, Cpu, Fault, HEAP, u32, u64  # noqa: E402

STORED = ('/mnt/Dongus/kiln-wave/sfi/out/binaries', str(Path.home() / 'kiln-runner/game-exes/sfi-binaries'))
REFERENCE = 27410447
# sha256 -> build, and where the walk below starts: the system's update of each frame, an instance's start, its release, the
# pool allocator's set-up.
BUILDS = {
    '5d9ef2f140b8ed49e30dbee655841b89d08baec20f799a1817e171a18a850c77': (26430625, (0x1b1610, 0x1a9520, 0x19c9f0, 0x8be1d0)),
    '9dc2f50dbc4e1734e75bdfc1f76cba141e5013529fa2b6b3f1af04398470253c': (27054636, (0x1b38f0, 0x1ab800, 0x19eda0, 0x8c45d0)),
    '20f1d447dffba3f027295ce8923296305b3ca7cd3db7e582c6030b958c306e9d': (27063612, (0x1b38f0, 0x1ab800, 0x19eda0, 0x8c4540)),
    '12360f808cd3116e4169269e7f8ffd012cdb37ed38956c8dbfebf3bc0bb4bc33': (27093864, (0x1b3800, 0x1ab710, 0x19ecb0, 0x8c4640)),
    '598f0973a2bc5752f0e9ce1f70a5fccbe1387f9b9a0a19100b8aa80dabdf21d6': (27234833, (0x1b3850, 0x1ab760, 0x19ed00, 0x8c4a30)),
    '189a2b130a91ebcd87a5735c48e54ec6f6e29f8c91db6d49c3fece672add8478': (27410447, (0x1b3850, 0x1ab760, 0x19ed00, 0x8c4ac0)),
}

# The routines that are stepped through, by their address in the reference build, with their length.
CODE = {
    'update': (0x1b3850, 0x3f6), 'resolve': (0x1a2510, 0x19b), 'activate': (0x1b1d90, 0x1355), 'evict_oldest': (0x1ae490, 0x67),
    'evict': (0x1ae5a0, 0x3d6), 'release': (0x19ed00, 0x2c1), 'start': (0x1ab760, 0x7cd), 'idle_unlink': (0x1a04e0, 0x69),
    'loader_update': (0x18c590, 0x137), 'loader_finish': (0x18cc40, 0x1a3), 'acquire': (0x18b020, 0x2f6), 'state': (0x18ae20, 0x124),
    'create': (0x18c6d0, 0x561), 'set_error': (0x18bf40, 0xae), 'texture_release': (0x18c480, 0x6c), 'texture_free': (0x189c30, 0x191),
    'key_find': (0x18b330, 0x24b), 'key_remove': (0x18ba00, 0x159), 'first_bit': (0x40da0, 0x7a), 'pool_alloc': (0xfe9f30, 0x9d),
    'range_alloc': (0x8c3560, 0x286), 'range_insert': (0x8c7490, 0x116), 'range_free': (0x8c66f0, 0x179), 'range_init': (0x8c4ac0, 0x197),
    'range_reset': (0x8c4240, 0x1d9), 'range_clear': (0x8c5650, 0xb8), 'bits_init': (0x45680, 0x1b4), 'free_later': (0x10193c0, 0x10a),
    'frame_set': (0xfed770, 4), 'free_now': (0x102d890, 8), 'free_ring': (0x102d790, 0xf1), 'image_drop': (0x1012ad0, 0x23),
    'pop_free': (0xb96a0, 0x78), 'block_free': (0x8c6680, 0x31),
}
# Everything else they call: answered in Python. By the address in the reference build.
OUTSIDE = {
    'free': 0x8a2f00, 'alloc': 0x88d420, 'alloc2': 0x88d1a0, 'memset': 0x13fab80, 'memcpy': 0x13fa4e0, 'temp': 0x88a770,
    'log': 0x8bbdc0, 'die': 0x30690, 'streamed': 0xabb310, 'u1': 0x1b1b80, 'u2': 0x1b0ff0, 'u3': 0x1b3110, 'u4': 0x1b0330,
    'u5': 0x1af2d0, 'u6': 0x1b08a0, 'frame': 0x101ac40, 'frame_done': 0x101c260, 'lock': 0x10a8d30, 'unlock': 0x10ac430,
    'ref': 0x10a91f0, 'key_of': 0x10a7480, 'queue_room': 0xababb0, 'image': 0x100a650, 'image_need': 0x102c510, 'view': 0x1054c70,
    'bind': 0xfeec50, 'submit': 0xabe1a0, 'small_drop': 0x18bd70, 'image_free': 0x1012b00, 'view_free': 0x1056af0,
    'descriptor': 0x1045170, 'sampler': 0xb6940, 'sampler_drop': 0xb8c00, 'sampler_state': 0xb9970, 'map': 0xfeae70, 'copy': 0x102c960,
}

MD = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
M32 = 0xffffffff
PAGE = 0x20000  # as Kiln counts a picture: whole pages of 64 KiB, and 128 KiB for the driver
MS = 16  # a frame
NO_ROOM = 0x27
checks = 0


def check(ok, text):
    global checks
    checks += 1
    if not ok:
        raise AssertionError(text)
    print('PASS ' + text, flush=True)


def same_code(ref, other, a, b, size, found):
    """Walks two copies of one routine side by side: the same instructions, apart from where calls and globals are. Notes the
    second image's address of everything the first one calls."""
    for i, j in zip(MD.disasm(bytes(ref.img[a:a + size]), a), MD.disasm(bytes(other.img[b:b + size]), b)):
        x, y = i.op_str, j.op_str
        if (i.mnemonic == 'call' or i.mnemonic.startswith('j')) and re.fullmatch('0x[0-9a-f]+', x):
            p, q = int(x, 16), int(y, 16)
            if a <= p < a + size:
                x, y = p - a, q - b
            else:
                if found.setdefault(p, q) != q:
                    return f'{p:#x} is two routines'
                x = y = ''
        else:
            x, y = (re.sub(r'rip [+-] (0x[0-9a-f]+|[0-9]+)', 'rip', t) for t in (x, y))
        if (i.mnemonic, x) != (j.mnemonic, y):
            return f'{a:#x}: "{i.mnemonic} {i.op_str}" is "{j.mnemonic} {j.op_str}" at {j.address:#x}'
    return None


def addresses(ref, other, starts):
    """The reference build's address of every routine -> the other build's."""
    if ref is other:
        return {v: v for v in [a for a, _ in CODE.values()] + list(OUTSIDE.values())}
    found = dict(zip((CODE[n][0] for n in ('update', 'start', 'release', 'range_init')), starts))
    done, grown = set(), True
    while grown:
        grown = False
        for name, (a, size) in CODE.items():
            if a in found and name not in done:
                done.add(name)
                grown = True
                why = same_code(ref, other, a, found[a], size, found) if size else None
                if why:
                    raise AssertionError(f'{name} is other code in this build: {why}')
    return found


class World:
    """An effect system with `pages` pages of picture pool. Effects are (picture name, pages) lists; one picture is one texture."""
    EFFECTS = 8
    SYS, SCENE = 0x2200, 0x900

    def __init__(self, image, where, pages):
        c = self.c = Cpu(image.img)
        self.at = {name: where[a] for name, (a, _) in CODE.items() if a in where}
        self.frame_now = 10
        self.log, self.sent, self.done, self.descriptors, self.images = [], [], [], {}, {}
        self.resources, self.handles, self.pictures = {}, {}, {}
        self.not_yet = False  # Kiln's part: "no room" is answered as "not yet"
        for name, a in OUTSIDE.items():
            if a in where:
                c.stubs[where[a]] = getattr(self, 's_' + name, lambda cpu: 0)
        self.heap = c.alloc(16)  # an allocator object: its table's second entry gives memory, the third takes it back
        table = c.alloc(8 * 8)
        for n, stub in ((1, self.s_alloc), (2, lambda cpu: 0)):
            c.stubs[n] = stub  # no code lies there
            c.write(table + 8 * n, BASE + n, 8)
        c.write(self.heap, table, 8)
        self.sys, self.loader = c.alloc(self.SYS), c.alloc(0x700)
        self.table = c.alloc(0xc0 * self.EFFECTS)
        s = self.sys
        for off, v in ((0x118, self.heap), (0x138, self.heap), (0x148, self.heap), (0x150, self.heap), (0x178, self.loader),
                       (0x1c38, self.table), (0x2118, self.table), (0x20f8, c.alloc(8)), (0x2100, 64),
                       (0x1be0, c.alloc(8)), (0x1be8, 64), (0x1c00, c.alloc(16 * 64)), (0x1c18, c.alloc(4 * 64)), (0x1c48, self.heap)):
            c.write(s + off, v, 8)
        c.write(s + 0x1f4, 2, 1)
        c.write(s + 0x2138, 2, 1)
        # the effects' data store: large enough never to matter here
        self.call('range_init', s + 0x1c60, self.heap, 0x4000, 64)
        t = self.loader
        self.textures = c.alloc(0x40 * 40)
        free = c.alloc(4 * 40)
        for n in range(40):
            c.write(free + 4 * n, 39 - n, 4)
        ring = c.alloc(4 * 64)
        for off, v in ((8, self.heap), (0x10, self.heap), (0x18, self.heap), (0x20, PAGE), (0x28, self.heap), (0x590, self.heap),
                       (0x598, free), (0x5a0, 39), (0x5a8, 40), (0x5c8, self.textures), (0x5d8 + 8, c.alloc(8)), (0x5d8 + 0x10, 64),
                       (0x5d8 + 0x28, c.alloc(32 * 64)), (0x5d8 + 0x40, c.alloc(4 * 64)), (0x638, c.alloc(8)), (0x640, 64),
                       (0x658, c.alloc(8)), (0x660, 64), (0x30 + 0x540, ring), (0x30 + 0x548, 64)):
            c.write(t + off, v, 8)
        c.write(t + 0x5d8 + 0x50, 32, 4)
        c.write(t + 0x630, 1000, 4)
        self.call('range_init', t + 0x38, self.heap, pages, 64)
        # one instance per effect, as a scene holds them
        self.scene = c.alloc(self.SCENE)
        self.instances = c.alloc(0xc0 * self.EFFECTS)
        for off, v in ((8, s), (0x50, self.instances), (0x58, self.EFFECTS), (0x60, self.instances), (0x20, c.alloc(4 * 64)),
                       (0x30, 64)):
            c.write(self.scene + off, v, 8)
        self.view = c.alloc(0x700)
        c.write(self.view, self.scene, 8)
        self.count = self.made = 0
        self.names = {}

    # ---- the outside ----
    def s_alloc(self, c):
        return c.alloc(max(c.r['rdx'], 16))

    s_alloc2 = s_alloc

    def s_memset(self, c):
        c.put(c.r['rcx'], bytes([c.r['rdx'] & 255]) * c.r['r8']) if c.r['r8'] else None
        return c.r['rcx']

    def s_memcpy(self, c):
        if c.r['r8']:
            c.put(c.r['rcx'], c.bytes(c.r['rdx'], c.r['r8']))
        return c.r['rcx']

    def s_log(self, c):
        at = c.r['rdx'] - BASE
        self.log.append(bytes(c.image[at:c.image.index(0, at)]).decode())

    def s_die(self, c):
        at = c.r['rdx'] - BASE
        raise Fault('the game would stop: ' + bytes(c.image[at:c.image.index(0, at)]).decode())

    def s_streamed(self, c):
        """The next finished request of the pictures' loader (the first call of a frame is the loader's own)."""
        if not self.done or c.r['rip'] - BASE in range(self.at['update'], self.at['update'] + CODE['update'][1]):
            return 0
        index = self.done.pop(0)
        out = c.r['rcx']
        c.write(out, 0, 8)
        c.write(out + 8, index, 4)
        c.write(out + 0x10, 0, 1)
        return 1

    def s_frame(self, c):
        return self.frame_now

    def s_frame_done(self, c):
        return self.frame_now - 2  # the graphics card is two frames behind

    def s_ref(self, c):
        key = c.bytes(c.r['r8'], 32)
        handle = self.handles.setdefault(key, len(self.handles) + 1)
        c.write(c.r['rcx'], handle, 4)
        return c.r['rcx']

    def s_key_of(self, c):
        key = next(k for k, h in self.handles.items() if h == c.r['r8'] & M32)
        c.put(c.r['rcx'], u64(0) + key)
        return c.r['rcx']

    def s_lock(self, c):
        key = next((k for k, h in self.handles.items() if h == c.r['r8'] & M32), None)
        c.put(c.r['rcx'], u64(self.resources.get(key and key[:16], 0)) + u64(1) + u64(1))
        return c.r['rcx']

    def s_queue_room(self, c):
        return 64

    def s_image(self, c):
        at = c.alloc(16)
        self.made += 1
        self.images[at] = c.read(c.r['rdx'] + 4, 4)  # the width: these pictures are as wide as they have pages
        return at

    def s_image_need(self, c):
        c.put(c.r['rcx'], u64(self.images[c.r['r8']] * PAGE) + u64(PAGE) + u64(1))
        return c.r['rcx']

    def s_view(self, c):
        c.put(c.r['rcx'], u64(c.r['r8']) + u64(7))
        return c.r['rcx']

    def s_submit(self, c):
        self.sent.append(c.reg('r15d'))
        return 1

    def s_image_free(self, c):
        del self.images[c.r['rdx']]

    def s_view_free(self, c):
        c.put(c.r['rdx'], bytes(16))

    def s_descriptor(self, c):
        self.descriptors[c.r['rdx'] & M32] = c.r['r8']

    def s_sampler(self, c):
        return 5

    def s_sampler_state(self, c):
        c.put(c.r['rcx'], bytes(16))
        return c.r['rcx']

    def s_map(self, c):
        out = c.r['rcx']
        c.write(out, 0, 8)
        self.block = c.alloc(64)
        c.write(out + 0x40, self.block, 8)
        return out

    def s_temp(self, c):
        return 0

    # ---- what a test does ----
    def call(self, name, *args):
        return self.c.call(self.at[name], *args)

    def effect(self, *pictures):
        """Registers an effect that names these (picture, pages); returns its index."""
        c, n = self.c, self.count
        self.count += 1
        self.names[n] = pictures
        r = c.alloc(0x100 + 0x18 * len(pictures))
        c.write(r + 0x30, 64, 4)   # its data, 64 bytes of zeroes: the picture's numbers are written into it
        c.write(r + 0x2c, 0xf0 - 0x2c, 4)
        c.write(r + 0x4c, 0x100 - 0x4c, 4)
        c.write(r + 0x50, len(pictures), 4)
        for k, (name, pages) in enumerate(pictures):
            guid = hashlib.md5(name.encode()).digest()
            c.write(r + 0x100 + 0x18 * k, 8 * k, 2)
            c.put(r + 0x104 + 0x18 * k, guid)
            if guid not in self.resources:
                t = self.resources[guid] = c.alloc(0x80)
                for off, v, size in ((0, pages, 2), (2, 1, 2), (4, 1, 2), (6, 1, 2), (8, 1, 1), (0x38, 1, 1)):
                    c.write(t + off, v, size)
                self.pictures[name] = guid
        c.write(self.table + 0xc0 * n + 0x10, r, 8)
        guid = u32(n + 1) + b'effect------'
        s = self.sys
        bits = c.read(s + 0x1be0, 8)
        c.write(bits, c.read(bits, 8) | 1 << (n + 1), 8)
        c.put(c.read(s + 0x1c00, 8) + 16 * (n + 1), guid)
        c.write(c.read(s + 0x1c18, 8) + 4 * (n + 1), n, 4)
        c.write(s + 0x1c2c, self.count, 4)
        self.guids = getattr(self, 'guids', {})
        self.guids[n] = c.alloc(16)
        c.put(self.guids[n], guid)
        return n

    def play(self, n):
        """What the start of an instance does first: resolve the effect, which takes a reference."""
        check_index = self.call('resolve', self.sys, self.guids[n]) & M32
        assert check_index == n
        i = self.instances + 0xc0 * n
        self.c.write(i + 8, 0x10000 | n, 4)
        self.c.write(i + 0x70, n, 4)
        self.c.write(self.scene + 0x78, self.c.read(self.scene + 0x78, 4) + 1, 4)

    def stop(self, n):
        self.call('release', self.scene, self.c.read(self.instances + 0xc0 * n + 8, 4))

    def starts(self, n):
        """What an instance's start answers: 1 = not yet, 2 = past the check (it asks for a place in the scene; there is none)."""
        return self.call('start', self.heap, self.view, self.instances + 0xc0 * n) & M32

    def frame(self, kiln=None):
        self.frame_now += 1
        if kiln:
            kiln()
        self.call('update', self.sys)

    def arrive(self):
        """The streaming thread has finished everything it was sent."""
        self.done += self.sent
        self.sent = []

    # ---- what a test asks ----
    def pending(self, n):
        return self.c.read(self.c.read(self.sys + 0x20f8, 8), 8) >> n & 1

    def ready(self, n):
        return not self.pending(n) and self.c.read(self.table + 0xc0 * n + 0xe, 1) == 3

    def idle(self):
        """The effects nobody plays, the one that has been idle longest first."""
        out, at = [], self.c.read(self.sys + 0x2128, 4)
        while at:
            out.append(at - 1)
            at = self.c.read(self.table + 0xc0 * (at - 1) + 4, 4)
        assert len(out) == self.c.read(self.sys + 0x2130, 4)
        return out

    def used(self):
        return self.c.read(self.loader + 0x38 + 0x14, 4)

    def error(self, n, k=0):
        handles = self.c.read(self.table + 0xc0 * n + 0x98, 8)
        return self.c.read(self.textures + 0x40 * (self.c.read(handles + 8 * k, 4) & 0xfffff) + 0x38, 1)

    def load(self, *effects):
        """Plays and stops effects one after the other, each until it was there."""
        for n in effects:
            self.play(n)
            self.arrive()
            self.frame()
            assert self.ready(n) and self.starts(n) == 2
            self.stop(n)


READ = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_uint64, ctypes.c_void_p, ctypes.c_uint64)
EVICT = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_uint64, ctypes.c_uint32)


def build_turns(into):
    """Kiln's own code (texture_turns.cpp) as a library."""
    here = Path(__file__).resolve().parent
    out = Path(into) / 'turns.so'
    subprocess.run(['g++', '-std=c++20', '-O1', '-Wall', '-Wextra', '-shared', '-fPIC', '-pthread', here / 'texture_turns_shim.cpp',
                    here.parent / 'texture_turns.cpp', here.parent / 'texture_pool.cpp', '-o', out], check=True)
    lib = ctypes.CDLL(str(out))
    p, u32_, u64_, i = ctypes.c_void_p, ctypes.c_uint32, ctypes.c_uint64, ctypes.c_int
    for name, back, args in (('new', p, [READ, READ, EVICT]), ('delete', None, [p]), ('effect', None, [p, u32_]), ('picture', None, [p, ctypes.c_char_p, u32_]),
                             ('begin', None, [p, u64_, u64_, i]), ('again', i, [p, u64_, u32_, u64_]), ('answer', i, [p, u64_, u32_, u64_, i]),
                             ('frame', i, [p, u64_, u64_, u32_])):
        f = getattr(lib, 'turns_' + name)
        f.restype, f.argtypes = back, args
    return lib


class Kiln:
    """Kiln's part, its own code (texture_turns.cpp): in front of the routine that makes a picture, and once a frame."""
    LIB = None

    def __init__(self, world, mine, ahead=0):
        """mine: the mods' effects. ahead: pages to keep free, so that a first play finds room."""
        self.w, self.thrown = world, []
        c, create, lib = world.c, world.at['create'], self.LIB

        def read(at, out, n):
            ctypes.memmove(out, c.bytes(at, n), n)
            return 1

        def write(at, data, n):
            c.put(at, ctypes.string_at(data, n))
            return 1

        def evict(sys_, index):
            self.thrown.append(index)
            world.call('evict', sys_, index)
            return 1

        self.calls = READ(read), READ(write), EVICT(evict)  # kept: the library holds only their addresses
        self.turns = lib.turns_new(*self.calls)
        weakref.finalize(self, lib.turns_delete, self.turns)
        for n in mine:
            lib.turns_effect(self.turns, n)
            for name, pages in world.names[n]:
                lib.turns_picture(self.turns, name.encode(), pages)
        lib.turns_begin(self.turns, world.loader, ahead * PAGE, ahead > 0)

        def hook(cpu):
            loader, index, now = cpu.r['rcx'], cpu.r['rdx'] & M32, world.frame_now * MS
            if lib.turns_again(self.turns, loader, index, now):
                return 0
            back, sp, saved = cpu.r['rip'], cpu.r['rsp'], dict(cpu.r)
            del cpu.stubs[create]
            answer = self._run(cpu, create, loader, index)
            cpu.stubs[create] = hook
            cpu.r.update({k: saved[k] for k in ('rbx', 'rbp', 'rsi', 'rdi', 'r12', 'r13', 'r14', 'r15')})
            cpu.r['rsp'], cpu.r['rip'] = sp, back
            return lib.turns_answer(self.turns, loader, index, now, answer & 255)

        c.stubs[create] = hook

    @staticmethod
    def _run(cpu, rva, *args):
        stop = 0x7ff000100
        for name, v in zip(('rcx', 'rdx'), args):
            cpu.r[name] = v
        cpu.r['rsp'] = (cpu.r['rsp'] - 0x100) & ~15
        cpu.write(cpu.r['rsp'], stop, 8)
        cpu.r['rip'] = BASE + rva
        while cpu.r['rip'] != stop:
            cpu.step()
        return cpu.r['rax']

    def update(self):
        """From the effects' update of the client world, on the thread the game itself evicts on."""
        assert self.LIB.turns_frame(self.turns, self.w.sys, self.w.frame_now * MS, self.w.count) >= 0, 'Kiln stopped making room'


def scenarios(image, where, build):
    def world(pages):
        return World(image, where, pages)

    # 1. A picture on its way.
    w = world(16)
    e = w.effect(('spark', 6), ('smoke', 4))
    w.play(e)
    check(w.pending(e) and len(w.sent) == 2, f'{build}: the first play asks for both pictures at once')
    check([w.starts(e) for _ in range(3)] == [1, 1, 1] and not w.log, f'{build}: until they are there the effect does not start; no error')
    for _ in range(50):
        w.frame()
    check(w.pending(e) and w.starts(e) == 1 and len(w.sent) == 2, f'{build}: it waits 50 frames without asking again')
    first, second = w.sent
    w.done, w.sent = [first], [second]
    w.frame()
    check(w.pending(e) and w.starts(e) == 1, f'{build}: with one of its two pictures it still does not start: never half of an effect')
    w.arrive()
    w.frame()
    check(w.ready(e) and w.starts(e) == 2, f'{build}: it starts in the first frame after the last picture is there')
    slots = [w.c.read(w.block + 8 * k, 4) for k in range(2)]
    check(sorted(slots) == [1000 + first, 1000 + second], f'{build}: its data then names both pictures: {slots}')

    # 2. A full pool, as the game has it.
    w = world(10)
    a, b = w.effect(('a', 6)), w.effect(('b', 6))
    w.load(a)
    check(w.idle() == [a] and w.used() == 6, f'{build}: an effect that ended keeps its picture in the pool')
    w.play(b)
    check(w.error(b) == NO_ROOM and w.log == ["[graphics] Could not create texture '%s'"], f'{build}: a picture without room fails at once')
    for _ in range(200):
        w.frame()
    check(w.pending(b) and w.starts(b) == 1 and w.idle() == [a] and not w.sent,
          f'{build}: after 200 frames it is still missing, and the idle effect still has the room')
    w.stop(b)
    w.play(b)
    for _ in range(10):
        w.frame()
    check(w.pending(b) and w.error(b) == NO_ROOM, f'{build}: playing it again does not help: it is gone for the session')

    # 3. The same with Kiln's part.
    w = world(10)
    a, b = w.effect(('a', 6)), w.effect(('b', 6))
    w.load(a)
    k = Kiln(w, [a, b])
    w.play(b)
    check(w.error(b) == 0 and w.pending(b), f'{build}: "not yet" instead of "no room": the picture stays asked for')
    frames = 0
    while not w.sent:
        w.frame(k.update)
        frames += 1
        assert frames < 20
    check(frames <= 4 and w.idle() == [] and not w.ready(a), f'{build}: the idle effect made room, and the picture is being read after {frames} frames')
    w.arrive()
    w.frame(k.update)
    check(w.ready(b) and w.starts(b) == 2 and w.used() == 6, f'{build}: the effect starts in the next frame')
    check(len(w.log) == 1 and w.made == 3, f'{build}: one line in the game\'s log and one image made in vain, however long it waited')
    w.stop(b)

    # 6. The one that made room comes back in the same way.
    w.play(a)
    frames = 0
    while not w.ready(a):
        w.arrive()
        w.frame(k.update)
        frames += 1
        assert frames < 20
    check(w.starts(a) == 2 and frames <= 5, f'{build}: the evicted effect loads again at its next play ({frames} frames)')
    check(len(w.images) == 1, f'{build}: no image is left over')

    # 4. Only the mods' effects take turns.
    w = world(12)
    own, m1, m2, m3 = w.effect(('own', 4)), w.effect(('m1', 4)), w.effect(('m2', 4)), w.effect(('m3', 4))
    w.load(own, m1, m2)
    check(w.idle() == [own, m1, m2], f'{build}: three idle effects, the game\'s own the longest')
    k = Kiln(w, [m1, m2, m3])
    w.play(m3)
    for _ in range(6):
        w.arrive()
        w.frame(k.update)
    check(w.ready(m3) and w.idle() == [own, m2] and w.ready(own), f'{build}: the oldest idle one of the mods went, the game\'s own stayed')

    # 7. A large effect after many small ones.
    for text, pages, kept in (('the pool is full of six small idle effects, and enough of them leave at once', 8, False),
                              ('room is kept free ahead, and it lies in one piece', 6, True),
                              ('room is kept free ahead, but it lies in two pieces', 8, True)):
        w = world(12)
        small = [w.effect((f's{n}', 2)) for n in range(6)]
        large = w.effect(('large', pages))
        k = Kiln(w, [*small, large], ahead=8)
        for n in small:
            w.load(n)
            for _ in range(4 if kept else 0):
                w.frame(k.update)
        free = 12 - w.used()
        w.play(large)
        frames = 0
        while not w.sent:
            w.frame(k.update)
            frames += 1
            assert frames < 20
        check(free == (8 if kept else 0) and (frames == 0 if pages == 6 else frames <= 4) and len(w.log) == (pages != 6),
              f'{build}: a large picture ({pages} of 12 pages, {free} free), {text}: read after {frames} frames')
        w.arrive()
        w.frame(k.update)
        check(w.ready(large) and w.starts(large) == 2, f'{build}: and it starts in the next frame')

    # 8. The room that comes back is just what the waiting picture takes, so as much is free as when it was refused.
    w = world(12)
    a, b, m = w.effect(('a', 6)), w.effect(('b', 6)), w.effect(('m', 6))
    w.load(a, b)
    k = Kiln(w, [a, b, m])
    w.play(m)
    for _ in range(10):  # its bytes take their time
        w.frame(k.update)
    check(len(w.sent) == 1 and w.used() == 12 and k.thrown == [a] and w.idle() == [b],
          f'{build}: a picture that is being read asks for no more room: only the oldest idle effect went')
    w.arrive()
    w.frame(k.update)
    check(w.ready(m) and w.starts(m) == 2 and w.ready(b) and w.made == 4, f'{build}: and its effect starts in the next frame')

    # 9. All that plays has the room, and one of them ends.
    w = world(6)
    a, b = w.effect(('a', 6)), w.effect(('b', 6))
    k = Kiln(w, [a, b])
    w.play(a)
    w.arrive()
    w.frame(k.update)
    w.play(b)
    for _ in range(100):
        w.frame(k.update)
    check(w.ready(a) and w.pending(b) and not k.thrown and w.made == 2 and len(w.log) == 1,
          f'{build}: an effect that plays is never thrown out, and 100 frames of waiting make one image in vain')
    w.stop(a)
    for _ in range(12):
        w.arrive()
        w.frame(k.update)
    check(k.thrown == [a] and w.ready(b) and w.starts(b) == 2, f'{build}: it ends, and the one that waited starts')

    # 5. An effect given up while it waited.
    for when in ('while its picture is read', 'after its picture was refused'):
        w = world(10)
        a, b = w.effect(('a', 6)), w.effect(('b', 6))
        if when.startswith('after'):
            w.load(a)
        w.play(b)
        w.stop(b)
        w.frame()
        check(w.pending(b) and b not in w.idle(), f'{build}: {when}, an effect nobody waits for stays pending')
        w.call('evict', w.sys, b)
        w.arrive()
        for _ in range(4):
            w.frame()
        check(not w.pending(b) and w.c.read(w.sys + 0x2110, 4) == 0 and w.used() == (6 if when.startswith('after') else 0) and
              len(w.images) == (1 if when.startswith('after') else 0), f'{build}: {when}, the game\'s evict clears it and gives everything back')
        if when.startswith('while'):
            w.load(b)
            check(w.idle() == [b], f'{build}: and it loads at its next play')


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--exe', action='append', default=[])
    ap.add_argument('--build', type=int)
    args = ap.parse_args()
    images = {}
    for path in args.exe or [p for root in STORED for p in sorted(glob.glob(root + '/client-*/enshrouded.exe'))]:
        known = BUILDS.get(hashlib.sha256(Path(path).read_bytes()).hexdigest())
        if not known:
            print(f'note: {path}: not one of the client builds in this test; skipped')
        elif known[0] not in images:
            images[known[0]] = (Image(path), known[1])
    if not images:
        print('effect_pictures_code_test: no client executable here; nothing checked')
        return 0
    if REFERENCE not in images:
        print(f'effect_pictures_code_test: needs the executable of {REFERENCE} to compare with')
        return 1
    ref = images[REFERENCE][0]
    with tempfile.TemporaryDirectory() as tmp:
        Kiln.LIB = build_turns(tmp)
        for build, (image, starts) in sorted(images.items()):
            if args.build in (None, build):
                scenarios(image, addresses(ref, image, starts), build)
    missing = sorted({b for b, _ in BUILDS.values()} - set(images))
    if missing:
        print(f'note: not checked, no copy here: {", ".join(map(str, missing))}')
    print(f'effect_pictures_code_test: {checks} checks, all passed')
    return 0


if __name__ == '__main__':
    sys.exit(main())
