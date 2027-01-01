#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""More than 8,192 different templates standing in one world, on a lab server, player free. A driver of
`tools/run lab --no-start` with the mod template-save-test:

    run.py game                       what the game does by itself, with a Kiln that leaves its save alone: it only reports
    run.py kiln [8192] [8193] [cube]  what Kiln makes of it, in these worlds (all of them without a name): exits non-zero on a FAIL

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
PROXY = LAB / "dinput8.dll"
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
            "text": text, "guids": {g for t in found for g in t}}


def without_kiln(name):
    """The game alone on the same world, until it has written the world by itself. The templates in the file then."""
    before = tables()[0]
    print(f"== {name}: the game without Kiln", flush=True)
    LOG.unlink(missing_ok=True)
    aside = LAB / "dinput8.aside"
    PROXY.rename(aside)
    try:
        ctl("start")
        end = time.monotonic() + 420
        while time.monotonic() < end and tables_safe()[0] in (None, before):
            time.sleep(2)
        ctl("stop")
    finally:
        aside.rename(PROXY)
    revision, found = tables()
    print(f"   world file: revision {before} before, {revision} after, tables {[len(t) for t in found]}", flush=True)
    check(not LOG.is_file() and revision != before, f"{name}: the game alone read the world and wrote it again")
    return {g for t in found for g in t}


def tables_safe():
    try:
        return tables()
    except (struct.error, OSError):  # the game is writing the file
        return None, []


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


def own(guids):
    """Without the clones of the test, which the game alone does not know."""
    return {g for g in guids if g[:4] != bytes.fromhex("1eab577e")}


SAYS = f"saves: more than {ROOM} different things"


def kept(name, run, different):
    """One start of Kiln: every save went well, and the file holds that many templates, none of its tables longer than the game loads."""
    check(run["ready"] and not run["gone"], f"{name}: the server ran until it was stopped")
    check(run["saved"] and set(run["saved"].values()) == {"True"}, f"{name}: every save went well ({run['saved']})")
    check(run["different"] == different, f"{name}: {run['different']} different templates in the file, {different} wanted")
    check(run["tables"] and max(run["tables"]) <= ROOM, f"{name}: no table is longer than the game loads ({run['tables']})")
    check(run["text"].count(SAYS) == (different > ROOM), f"{name}: Kiln says it {'once' if different > ROOM else 'not at all'}")


def all_there(name, run):
    there = run["there"]
    check(there and there[0] == there[1] > 0 and not there[2], f"{name}: every thing is there once after the restart ({there})")


def kiln(*names):
    names = names or ("8192", "8193", "cube")
    base = empty()
    if "8192" in names:
        placed, again = world("8192", base, ROOM)
        kept("8,192", placed, ROOM)
        kept("8,192, started again", again, ROOM)
        all_there("8,192", again)
    if "8193" in names:
        placed, again = world("8193", base, ROOM + 1, More=1)
        kept("8,193", placed, ROOM + 1)
        kept("8,193, started again", again, ROOM + 1)
        all_there("8,193", again)
        left = without_kiln("8,193")
        missing = own(again["guids"]) - left
        check(len(own(again["guids"])) > 1000 and not missing, f"8,193: the game alone kept each of the {len(own(again['guids']))} different things it knows ({len(missing)} missing)")
    if "cube" in names:
        many = ROOM + 300
        placed, again = world("cube", base, many, OneCube=True)
        kept("one cube", placed, many)
        kept("one cube, started again", again, many)
        all_there("one cube", again)


{"game": game, "kiln": kiln}[sys.argv[1]](*sys.argv[2:])
print(f"{'FAILED ' + str(fails) if fails else 'ok'}", flush=True)
sys.exit(1 if fails else 0)
