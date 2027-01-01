#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""More than 8,192 different templates standing in one world, on a lab server, player free. A driver of
`tools/run lab --no-start` with the mod template-save-test:

    run.py game     what the game does by itself, with a Kiln that leaves its save alone: it only reports
    run.py kiln     what Kiln makes of it: exits non-zero on a FAIL

Each world: a new one, its templates placed and saved, then the server started again and the templates counted. The world
file is read here, without Kiln: every entity container ("S2BH", zstd) begins with its own table of template GUIDs.
"""
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import time
from pathlib import Path

TAG = "template-save-test"
LAB, OUT, CTL = Path(os.environ["KILN_LAB_DIR"]), Path(os.environ["KILN_LAB_OUT"]), os.environ["KILN_LAB_CTL"]
KILN, SAVES = LAB / "kiln", LAB / "savegame"
LOG, DATA, WORLD = KILN / "logs/kiln.log", KILN / "data" / TAG, SAVES / "world0.ksd"
ROOM = 8192
fails = 0


def check(ok, what):
    global fails
    fails += not ok
    print(f"{'PASS' if ok else 'FAIL'} {what}", flush=True)


def ctl(op):
    return subprocess.run([CTL, op], stdin=subprocess.DEVNULL, capture_output=True, text=True)


def alive():
    return re.search(r"\d+", ctl("pid").stdout) is not None


def tables():
    """The revision of the world file and the template GUIDs of each of its entity containers."""
    if not WORLD.is_file():
        return None, []
    b = WORLD.read_bytes()
    at, count = struct.unpack_from("<II", b, 0x28)
    found = []
    for i in range(count):
        offset, size = struct.unpack_from("<II", b, at + 40 + 20 * i + 8)
        blob = b[offset:offset + size]
        if blob[:4] != b"S2BH" or blob[8] != 3:
            continue
        raw = subprocess.run(["zstd", "-dc", "--long=27"], input=blob[14:], capture_output=True).stdout
        n = struct.unpack_from("<H", raw)[0]
        found.append([raw[2 + 16 * k:18 + 16 * k] for k in range(n)])
    return struct.unpack_from("<I", b, 0x1C)[0], found


def start(name, **config):
    (KILN / "config").mkdir(parents=True, exist_ok=True)
    (KILN / f"config/{TAG}.json").write_text(json.dumps(config))
    LOG.unlink(missing_ok=True)
    print(f"== {name}: {config}", flush=True)
    ctl("start")
    end, text, gone = time.monotonic() + 420, "", False
    while time.monotonic() < end:
        text = LOG.read_text(errors="replace") if LOG.is_file() else ""
        if f"{TAG}: READY" in text or f"{TAG}: threw" in text:
            break
        if f"{TAG}: OnLoad" in text and not alive():
            gone = True
            break
        time.sleep(1)
    before_stop = tables()
    ctl("stop")
    text = LOG.read_text(errors="replace") if LOG.is_file() else ""
    (OUT / f"kiln-{name}.log").write_text(text)
    for line in text.splitlines():
        if f"{TAG}:" in line or "different templates" in line or re.search(r"saves: .*(FAILED|world loaded)|crash|exception", line, re.I):
            print("   " + line[:360], flush=True)
    revision, found = tables()
    different = len({g for t in found for g in t})
    print(f"   world file: revision {before_stop[0]} before the stop, {revision} after it, tables {[len(t) for t in found]}, "
          f"{different} different; the server {'ENDED BY ITSELF' if gone else 'was stopped'}", flush=True)
    there = re.search(rf"{TAG}: there (\d+) of (\d+) placed, (\d+) more", text)
    return {"gone": gone, "ready": f"{TAG}: READY" in text, "revision": revision, "tables": [len(t) for t in found], "different": different,
            "saved": dict(re.findall(rf"{TAG}: saved (\w+) (\w+)", text)), "there": tuple(map(int, there.groups())) if there else None,
            "text": text}


def new_world():
    shutil.rmtree(SAVES, ignore_errors=True)
    shutil.rmtree(DATA, ignore_errors=True)
    shutil.rmtree(KILN / "data/worlds", ignore_errors=True)
    shutil.rmtree(KILN / "data/spawn", ignore_errors=True)


def world(name, base, different, **more):
    """A new world with `different` templates in its save (`base` of them are there without the test's), and its restart."""
    new_world()
    first = start(f"{name}-placed", Want=different - base - more.get("More", 0), **more)
    return first, start(f"{name}-again", **more)


def empty():
    new_world()
    start("warm-up")  # a server makes its first world before the mods are there: the larger template table comes with the next start
    new_world()
    r = start("altar-only")
    return r["different"]


def game():
    base = empty()
    print(f"INFO a base with nothing in it has {base} different templates in its save", flush=True)
    for name, different, more in (("8191", ROOM - 1, {}), ("8192", ROOM, {}), ("8193", ROOM + 1, {"More": 1})):
        placed, again = world(name, base, different, **more)
        print(f"INFO {name}: ended by itself {placed['gone']}, saves {placed['saved']}, tables {placed['tables']}; after the restart "
              f"{again['there']}, ended by itself {again['gone']}", flush=True)


{"game": game}[sys.argv[1]]()
print(f"{'FAILED ' + str(fails) if fails else 'ok'}", flush=True)
sys.exit(1 if fails else 0)
