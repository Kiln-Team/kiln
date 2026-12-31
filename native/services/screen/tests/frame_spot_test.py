#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Where a pass of Kiln's fits between the finished world and the game's UI (docs/re/frame-order.md), read from the game's program. Static:
the program is never run.

For every client given it checks:
- the last step of the world's picture (PostUpscale) is found by one pattern at its entry and one at its call, and has no other caller;
- the call is in the function that draws the scene, and that function then calls the frosted glass behind menus, never PostUpscale again:
  what Kiln records right after PostUpscale is on the picture the glass blurs;
- the UI is drawn by the function that has the whole world drawn first: only calls before the UI's lead to PostUpscale, none after it.

Usage: frame_spot_test.py [--exe enshrouded.exe ...] (or KILN_CLIENT_EXE, KILN_CLIENT_NEW_EXE). Without a program it says so and exits 0."""
import argparse
import bisect
import os
from pathlib import Path
import struct
import sys

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "tools/sigport"))
from peimg import Image  # noqa: E402

ENTRY = "48 8B C4 48 89 58 20 55 56 57 41 54 41 55 41 56 41 57 48 8D A8 ?? ?? FF FF 48 81 EC ?? ?? 00 00 48 8B 72 18 4C 8B E9 48 8B 0A 4C 8B FA 0F 29 70 B8 4D 8B F0"
# Each ends with the call's opcode.
CALL = "8B 43 10 C1 E8 13 24 01 88 85 ?? ?? 00 00 0F B7 87 ?? ?? 00 00 66 0F 6E C0 0F 5B C0 F3 0F 11 85 ?? ?? 00 00 0F 10 8B ?? ?? 00 00 0F 11 8D ?? ?? 00 00 E8"
GLASS = "4C 8B 85 ?? ?? 00 00 4D 85 C0 74 ?? 49 8D 40 10 4D 8B CE 4C 8D 85 ?? ?? 00 00 48 89 44 24 20 48 8D 8D ?? ?? 00 00 E8"
UI = "48 8B 8F ?? ?? 00 00 4C 8D 45 ?? 66 0F 73 DE 08 66 0F 7E F0 88 87 ?? ?? ?? 00 41 0F 10 47 20 49 8B 17 0F 11 45 ?? E8"
DEEP = 6   # calls from the function that draws the UI down to PostUpscale's caller, at most


class Program:
    def __init__(self, path):
        self.img = Image(path)
        raw = self.img.img
        at, size = self.img.sections[".pdata"]     # the unwind table: every function that isn't a leaf
        rows = [struct.unpack_from("<III", raw, at + i) for i in range(0, size - 11, 12)]
        self.rows = sorted(r for r in rows if r[0])
        self.starts = [r[0] for r in self.rows]
        self.known = {}

    def first(self, row):
        """The start of the function a table row belongs to (a function can have several rows)."""
        start, _, info = row
        raw = self.img.img
        while raw[info] >> 3 & 4:
            start, _, info = struct.unpack_from("<III", raw, info + 4 + 2 * (raw[info + 2] + 1 & ~1))
        return start

    def function(self, at):
        row = self.rows[bisect.bisect_right(self.starts, at) - 1]
        assert row[0] <= at < row[1], f"{at:#x} is in no function"
        return self.first(row)

    def target(self, at):
        return at + 5 + struct.unpack_from("<i", self.img.img, at + 1)[0]

    def calls(self, start):
        """[(where, target)] of a function's direct calls, in the order of the code."""
        if start not in self.known:
            raw, out = self.img.img, []
            i = bisect.bisect_left(self.starts, start)
            while i < len(self.rows) and self.first(self.rows[i]) == start:
                a, b, _ = self.rows[i]
                at = raw.find(b"\xe8", a, b)
                while at != -1:
                    if at + 5 <= b:
                        t = self.target(at)
                        j = bisect.bisect_left(self.starts, t)
                        if j < len(self.starts) and self.starts[j] == t:
                            out.append((at, t))
                    at = raw.find(b"\xe8", at + 1, b)
                i += 1
            self.known[start] = out
        return self.known[start]

    def leads_to(self, start, goal):
        seen, now = {start}, [start]
        for _ in range(DEEP):
            if goal in seen:
                return True
            now = [t for f in now for _, t in self.calls(f) if t not in seen and not seen.add(t)]
        return goal in seen

    def one(self, name, pattern):
        found = self.img.find(pattern, 3)
        assert len(found) == 1, f"{name}: {len(found)} places, not one"
        return found[0]


def check(path):
    p = Program(path)
    entry = p.one("PostUpscale", ENTRY)
    length = lambda pattern: len(pattern.split()) - 1
    call, glass, ui = (p.one(n, q) + length(q) for n, q in (("PostUpscale's call", CALL), ("the frosted glass's call", GLASS), ("the UI's call", UI)))
    assert p.target(call) == entry, "the call goes elsewhere"
    text, va = p.img.text, p.img.text_va
    callers, at = [], text.find(b"\xe8")
    while at != -1 and at + 5 <= len(text):
        if p.target(va + at) == entry:
            callers.append(va + at)
        at = text.find(b"\xe8", at + 1)
    assert callers == [call], f"PostUpscale is called from {[hex(c) for c in callers]}"
    scene = p.function(call)
    assert p.function(glass) == scene and 0 < glass - call < 0x100, "the frosted glass doesn't follow in the same function"
    whole = p.function(ui)
    before = [c for c, t in p.calls(whole) if c < ui and p.leads_to(t, scene)]
    after = [c for c, t in p.calls(whole) if c >= ui and p.leads_to(t, scene)]
    assert before and not after, f"the world is drawn by {[hex(c) for c in before]} before the UI and {[hex(c) for c in after]} after it"
    print(f"ok {path}: PostUpscale {entry:#x}, its only call {call:#x} in {scene:#x}, frosted glass {glass:#x}; "
          f"{whole:#x} has the world drawn at {', '.join(hex(c) for c in before)}, then the UI at {ui:#x}")


ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument("--exe", action="append", default=[])
exes = ap.parse_args().exe or [os.environ[n] for n in ("KILN_CLIENT_EXE", "KILN_CLIENT_NEW_EXE") if os.environ.get(n)]
if not exes:
    print("no client given (--exe or KILN_CLIENT_EXE): nothing checked")
for exe in exes:
    check(exe)
