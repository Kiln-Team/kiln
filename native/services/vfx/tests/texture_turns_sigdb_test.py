#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The signatures behind effect pictures that take turns (texture_turns.h, texture_pool_hook.cpp) on every client build.
Read-only static copies of the executables, never run.

On every copy given it checks:

- the feature vfx.texture_turns resolves, at the build's addresses, with the values that were read (docs/re/effect-pictures.md);
- the four routines Kiln stands in front of or calls are, instruction for instruction, the ones that were read: the one that
  makes a picture, the one that writes its error, and the two that throw an effect out. Another shape on a new build is no
  failure of the game's: read them again (effect_pictures_code_test.py steps through them), then add its hash.

Usage: texture_turns_sigdb_test.py [--exe <enshrouded.exe> ...] (or KILN_CLIENT_EXE / KILN_CLIENT_NEW_EXE, and the stored
copies when they are there). Without any exe it says so and exits 0. Needs python3-capstone."""
import argparse
import glob
import hashlib
import os
from pathlib import Path
import sys

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
import texture_pool_sigdb_test as pool  # noqa: E402

FEATURE = 'vfx.texture_turns'
# the build -> what makes a picture, writes its error, takes a reference, takes room back, throws the oldest out, throws one out
BUILDS = {
    26430625: (0x18a3c0, 0x189c30, 0x188d10, 0x1005830, 0x1ac250, 0x1ac360),
    27054636: (0x18c770, 0x18bfe0, 0x18b0c0, 0x102be30, 0x1ae530, 0x1ae640),
    27063612: (0x18c770, 0x18bfe0, 0x18b0c0, 0x102c910, 0x1ae530, 0x1ae640),
    27093864: (0x18c680, 0x18bef0, 0x18afd0, 0x102d1a0, 0x1ae440, 0x1ae550),
    27234833: (0x18c6d0, 0x18bf40, 0x18b020, 0x102d6c0, 0x1ae490, 0x1ae5a0),
    27410447: (0x18c6d0, 0x18bf40, 0x18b020, 0x102d790, 0x1ae490, 0x1ae5a0),
}
VALUES = {
    'vfx/texture_loader.records': 0x5c8, 'vfx/texture_loader.page': 0x20, 'vfx/texture_loader.pool': 0x30,
    'vfx/texture_loader.free_slots': 0x5a0, 'vfx/texture_record.error': 0x38, 'vfx/texture_record.generation': 0x36,
    'vfx/gpu_pool.ring_head': 0x528, 'vfx/gpu_pool.ring_tail': 0x530, 'vfx/sys.texture_loader': 0x178,
    'vfx/sys.idle_oldest': 0x2128, 'vfx/sys.idle_count': 0x2130, 'vfx/sys.vfx_table': 0x1c38, 'caps/vfx.table_stride': 0xc0,
    'caps/vfx.pending': 0x20f8, 'vfx/vfx_slot.next': 4, 'vfx/vfx_slot.refs': 0xc, 'vfx/vfx_slot.state': 0xe,
    'vfx/vfx_slot.pictures': 0x98,
}
NAMES = ('vfx/TextureTryCreate', 'vfx/TextureSetError', 'vfx/TextureAcquire', 'vfx/PoolTakeBack', 'vfx/EffectEvictOldest', 'vfx/EffectEvict')
# length and hash of the instructions, call targets and rip displacements left out
SHAPES = {'vfx/TextureTryCreate': (0x561, 'f4d14be3bfb9eaf5'), 'vfx/TextureSetError': (0xae, 'a3e5502ca6683b40'),
          'vfx/EffectEvictOldest': (0x71, 'd1fdd53907b84d4d'), 'vfx/EffectEvict': (0x3d6, '1e18f405a57c2381')}


def one(path, doc, seen):
    data = Path(path).read_bytes()
    sha = hashlib.sha256(data).hexdigest()
    if sha not in pool.BUILDS:
        print(f'note: {path}: not one of the client builds in this test; skipped')
        return None
    build = pool.BUILDS[sha][0]
    if build in seen:
        return None
    image = pool.Image(path)
    syms, consts, feats = pool.Resolver(image, doc).run()
    pool.check(feats.get(FEATURE) is True, f'{build}: feature {FEATURE} resolves')
    for name, rva in zip(NAMES, BUILDS[build]):
        pool.check(syms[name]['rva'] == rva, f'{build}: {name} is {rva:#x}')
    for name, v in VALUES.items():
        pool.check(consts[name]['ok'] and consts[name]['value'] == v, f'{build}: {name} is {v:#x}')
    for name, (size, want) in SHAPES.items():
        pool.check(pool.shape(image, syms[name]['rva'], size) == want, f'{build}: {name} is the code that was read')
    return build


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--exe', action='append', default=[])
    args = ap.parse_args()
    exes = list(args.exe)
    if not exes:
        exes = [os.environ[n] for n in ('KILN_CLIENT_EXE', 'KILN_CLIENT_NEW_EXE') if os.environ.get(n)]
        for root in pool.STORED:
            exes += sorted(glob.glob(root + '/client-*/enshrouded.exe'))
    if not exes:
        print('texture_turns_sigdb_test: no client executable here; nothing checked')
        return 0
    doc = pool.needed(pool.merged(str(pool.ROOT / 'sigdb/symbols/client.json')), (FEATURE,))
    seen = set()
    for path in exes:
        build = one(path, doc, seen)
        if build:
            seen.add(build)
    missing = sorted(set(BUILDS) - seen)
    if missing:
        print(f'note: not checked, no copy here: {", ".join(map(str, missing))}')
    print(f'texture_turns_sigdb_test: {pool.checks} checks on {len(seen)} client builds, all passed')
    return 0


if __name__ == '__main__':
    sys.exit(main())
