#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""More than 8,192 different templates standing in one world, on a lab server, player free. A driver of
`tools/run lab --no-start` with the mod template-save-test:

    run.py game [8191] [8192] [8193]  what the game does by itself, with a Kiln that leaves its save alone (take the start of
                                      save_templates.cpp out of saves.cpp for it): it only reports
    run.py kiln [8192] [8193] [cube] [older]
                                      what Kiln makes of it: exits non-zero on a FAIL. Without a name: the first three worlds.
                                      older: the world with 8,193 on a published Kiln from before this (OLDER), on copies of it, as
                                      it is, with fewer things standing, without the mod; then on this Kiln again. It reports what
                                      the older one does and fails only when this one can't go on with the world
    run.py many                       24,000 templates in the list and 9,000 of them standing, the mod's from its end; with a lab
                                      player (needs the mod labbot-test too), with a mod that has fewer, with the game alone, and
                                      on copies of it the published Kiln and this one after it
    run.py first                      a server that is new with this Kiln and has 700 templates of a mod, 300 of them standing,
                                      the last of the list; then the published Kiln for the first time there: with the number this
                                      one left it, and without it, which shows that something is lost then

A dozen cabinets that Kiln gave slots stand in every world, filled; after each restart they are compared slot by slot.

Each world: a new one, its templates placed and saved, then the server started again and the templates counted. The world
file is read here, without Kiln: every entity container ("S2BH", zstd) begins with its own table of template GUIDs. The
first world is a small one, which the game saves by itself: it shows which things come along or change without the limit.
"""
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import time
import urllib.request
import uuid
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools/labbot"))
import labbot  # noqa: E402

TAG = "template-save-test"
LAB, OUT, CTL = Path(os.environ["KILN_LAB_DIR"]), Path(os.environ["KILN_LAB_OUT"]), os.environ["KILN_LAB_CTL"]
KILN, SAVES = LAB / "kiln", LAB / "savegame"
PROXY = LAB / "dinput8.dll"
LOG, DATA, WORLD = KILN / "logs/kiln.log", KILN / "data" / TAG, SAVES / "world0.ksd"
ROOM = 8192
LIST, STANDING = 24000, 9000
LIST_BEFORE = 13000  # the list a Kiln from before this makes at the first start of a server
OLDER = ("https://github.com/Kiln-Team/kiln/releases/download/v1.0.5-beta.1/kiln-server-1.0.5.zip", "d2b223be05e772c571461038cb18d73a58b14a53dc41dc4a09f2f509f83c062b")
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


def whole():
    """The file is put together as every world file (crates/kiln-manage/src/server/save_proof.rs, which judges a server's last save by it)."""
    b = WORLD.read_bytes()
    size, at, count = struct.unpack_from("<I", b, 8)[0], 0x28 + struct.unpack_from("<I", b, 0x28)[0], struct.unpack_from("<I", b, 0x2C)[0]
    end = 0x30
    for i in range(count):
        offset, length = struct.unpack_from("<II", b, at + 20 * i + 8)
        if offset != end:
            return False
        end += length
    return size == len(b) and at == (end + 15) // 16 * 16


def start(name, during=None, **config):
    """One start of the server until the mod is READY, and `during` after that. What was seen then."""
    (KILN / "config").mkdir(parents=True, exist_ok=True)
    (KILN / f"config/{TAG}.json").write_text(json.dumps(config))
    LOG.unlink(missing_ok=True)
    print(f"== {name}: {config}", flush=True)
    ctl("start")
    end, text, gone = time.monotonic() + 900, "", False
    while time.monotonic() < end:
        text = LOG.read_text(errors="replace") if LOG.is_file() else ""
        if f"{TAG}: READY" in text or f"{TAG}: threw" in text:
            break
        if f"{TAG}: OnLoad" in text and not alive():
            gone = True
            break
        time.sleep(1)
    if during and not gone:
        during()
        gone = not alive()
    before_stop = tables()
    ctl("stop")
    text = LOG.read_text(errors="replace") if LOG.is_file() else ""
    (OUT / f"kiln-{name}.log").write_text(text)
    for line in text.splitlines():
        if f"{TAG}:" in line or "different templates" in line or re.search(r"saves: .*(FAILED|world loaded)|crash|exception|template table|held back|missing content|mod templates|\[E ", line, re.I) and "is not made: the world's template table" not in line:
            print("   " + line[:1500], flush=True)
    revision, found = tables()
    different = len({g for t in found for g in t})
    for line in re.findall(r"saves: world write #\d+ FAILED.*", text)[:2]:
        print("   " + line, flush=True)
    print(f"   world file: revision {before_stop[0]} before the stop, {revision} after it, tables {[len(t) for t in found]}, "
          f"{different} different; the server {'ENDED BY ITSELF' if gone else 'was stopped'}", flush=True)
    cabinets = re.search(rf"{TAG}: cabinets (\d+) of (\d+) hold what they held, (\d+) stacks", text)
    there = re.search(rf"{TAG}: there (\d+) of (\d+) as often as before; others: (.*)", text)
    listed = re.search(rf"{TAG}: list (\d+) of (\d+), clones (\d+) of (\d+)", text)
    return {"list": tuple(map(int, listed.groups())) if listed else (0, 0, 0, 0), "gone": gone, "ready": f"{TAG}: READY" in text, "revision": revision, "tables": [len(t) for t in found], "different": different,
            "saved": dict(re.findall(rf"{TAG}: saved (\w+) (\w+)", text)), "there": int(there[1]) if there else 0, "changed": set(filter(None, there[3].strip().split(", "))) if there else None,
            "cabinets": tuple(map(int, cabinets.groups())) if cabinets else None, "whole": WORLD.is_file() and whole(), "text": text, "guids": {g for t in found for g in t}}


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


def world(name, different, **more):
    """A new world with `different` templates in its save, and its restart. SMALL tells how many of them come along."""
    new_world()
    first = start(f"{name}-placed", Want=different - SMALL["along"] - more.get("More", 0), **more)
    return first, start(f"{name}-again", **more)


SMALL = {"along": 0}


def small():
    """What comes along with the things the test places, and what changes by itself over a restart."""
    new_world()
    placed, again = world("small", 8000)
    mine = set(json.loads((DATA / "placed.json").read_text())) if (DATA / "placed.json").is_file() else set()
    others = sorted({str(uuid.UUID(bytes_le=g)) for g in placed["guids"]} - mine)
    SMALL.update(along=placed["different"] - 8000, rest=placed["list"][0] - placed["list"][2], changed={c.split(" ")[0] for c in again["changed"] or ()})
    print(f"INFO 8000 placed: {SMALL['along']} more templates came along: {others}; changed over the restart: {sorted(SMALL['changed'])}", flush=True)
    check(placed["ready"] and again["ready"] and again["there"] > 7900, "the small world was saved and loaded")
    check(again["cabinets"] == (12, 12, 576), f"the small world's cabinets hold what they held {again['cabinets']}")


def game(*names):
    small()
    for name, different, more in (("8191", ROOM - 1, {}), ("8192", ROOM, {}), ("8193", ROOM + 1, {"More": 1})):
        if names and name not in names:
            continue
        placed, again = world(name, different, **more)
        print(f"INFO {name}: ended by itself {placed['gone']}, saves {placed['saved']}, {placed['different']} different in the file, tables {placed['tables']}; "
              f"after the restart {again['there']} there, changed {again['changed']}, ended by itself {again['gone']}", flush=True)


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
    check(run["whole"], f"{name}: the world file is put together as every other")
    check(run["text"].count(SAYS) == (different > ROOM), f"{name}: Kiln says it {'once' if different > ROOM else 'not at all'}")


def all_there(name, run):
    more = {c.split(" ")[0] for c in run["changed"] or ()} - SMALL["changed"]
    check(run["cabinets"] == (12, 12, 576), f"{name}: the cabinets hold what they held before the restart {run['cabinets']}")
    check(run["there"] > ROOM - 200 and not more, f"{name}: {run['there']} things stand there as before the restart; changed, but not in the small world: {sorted(more)}")


def kiln(*names):
    names = names or ("8192", "8193", "cube")  # "small" alone: the small world and its cabinets
    small()
    if "8192" in names:
        placed, again = world("8192", ROOM)
        kept("8,192", placed, ROOM)
        kept("8,192, started again", again, ROOM)
        all_there("8,192", again)
    if "8193" in names or "older" in names:
        placed, again = world("8193", ROOM + 1, More=1)
        kept("8,193", placed, ROOM + 1)
        kept("8,193, started again", again, ROOM + 1)
        all_there("8,193", again)
        if "older" in names:
            older()
    if "8193" in names:
        left = without_kiln("8,193")
        missing = own(again["guids"]) - left
        check(len(own(again["guids"])) > 1000 and not missing, f"8,193: the game alone kept each of the {len(own(again['guids']))} different things it knows ({len(missing)} missing)")
    if "cube" in names:
        placed, again = world("cube", ROOM + 300, OneCube=True)
        many = placed["different"]  # packed like this, not quite as many things come along as in the small world
        check(many > ROOM + 200, f"one cube: {many} different templates in the file")
        kept("one cube", placed, many)
        kept("one cube, started again", again, many)
        all_there("one cube", again)


def older_kiln():
    """The files of the published Kiln in place of this one's; what a server keeps (mods, data, settings) stays. Returns the way back."""
    url, sha = OLDER
    aside = LAB / "aside"
    aside.mkdir()
    pack = aside / "older.zip"
    with urllib.request.urlopen(urllib.request.Request(url, headers={"User-Agent": "kiln-build"}), timeout=300) as got, pack.open("wb") as f:
        shutil.copyfileobj(got, f)
    assert hashlib.sha256(pack.read_bytes()).hexdigest() == sha, "the package isn't the one its checksum names"
    this = aside / "this"
    with zipfile.ZipFile(pack) as z:
        parts = {"/".join(n.split("/")[:2]) for n in z.namelist() if n.startswith("kiln/")} - {"kiln/mods", "kiln/kiln.json", "kiln/"} | {"dinput8.dll"}
        moved = [p for p in sorted(parts) if (LAB / p).exists()]
        for p in moved:
            (this / p).parent.mkdir(parents=True, exist_ok=True)
            (LAB / p).rename(this / p)
        z.extractall(LAB, [n for n in z.namelist() if n == "dinput8.dll" or "/".join(n.split("/")[:2]) in parts])

    def back():
        for p in parts:
            shutil.rmtree(LAB / p) if (LAB / p).is_dir() else (LAB / p).unlink(missing_ok=True)
        for p in moved:
            (this / p).rename(LAB / p)
    return back


def without_the_mod(name):
    """The older Kiln on the world without the mod that has most of its things, until the world was written. What the file holds then."""
    before = tables()[0]
    print(f"== {name}", flush=True)
    LOG.unlink(missing_ok=True)
    here, away = KILN / "mods" / TAG, LAB / "aside" / TAG
    here.rename(away)
    try:
        ctl("start")
        end = time.monotonic() + 420
        while time.monotonic() < end and tables_safe()[0] in (None, before) and (time.monotonic() < end - 390 or alive()):
            time.sleep(2)
        gone = not alive()
        ctl("stop")
    finally:
        away.rename(here)
    text = LOG.read_text(errors="replace") if LOG.is_file() else ""
    (OUT / f"kiln-{name}.log").write_text(text)
    revision, found = tables()
    print(f"   world file: revision {before} before, {revision} after, tables {[len(t) for t in found]}; the server {'ENDED BY ITSELF' if gone else 'was stopped'}", flush=True)
    return revision != before and not gone


PLACES = (SAVES, DATA, KILN / "data/worlds", KILN / "data/spawn")


def keep(copy):
    """The world as it is now, aside in the lab's folder."""
    for i, p in enumerate(PLACES):
        if p.exists():
            shutil.copytree(p, LAB / copy / str(i))


def put_back(copy):
    for i, p in enumerate(PLACES):
        shutil.rmtree(p, ignore_errors=True)
        if (LAB / copy / str(i)).exists():
            shutil.copytree(LAB / copy / str(i), p)


def older():
    keep("world-of-8193")
    made = WORLD.read_bytes()
    fewer = start("fewer", TakeAway=20)
    check(fewer["different"] <= ROOM, f"20 templates less on this Kiln: {fewer['different']} are left")
    kept("fewer", fewer, fewer["different"])
    keep("world-of-fewer")
    back = older_kiln()

    def tell(name, what, copy, **config):
        put_back(copy)
        before = WORLD.read_bytes()
        run = start(name, **config)
        version = (re.search(r"Kiln v?(\d+\.\d+\.\d+[^\s,]*)", run["text"]) or [None, "?"])[1]
        print(f"INFO Kiln {version}, {what}: {run['there']} things there, cabinets {run['cabinets']}, saves {run['saved']}, ended by itself {run['gone']}, "
              f"{run['different']} different in the file, tables {run['tables']}, the file is {'as it was' if WORLD.read_bytes() == before else 'a new one'}", flush=True)

    tell("older-once", "the world as it is", "world-of-8193", More=1)
    tell("older-no-furniture", "the world as it is, no furniture of Kiln's", "world-of-8193", Furniture=False)
    tell("older-fewer", "20 templates taken away before its first save", "world-of-8193", TakeAway=20)
    tell("older-after-fewer", "the world with 20 templates less from this Kiln", "world-of-fewer")
    put_back("world-of-8193")
    print(f"INFO the older Kiln without the mod: {'saved' if without_the_mod('older-without-the-mod') else 'NOT SAVED'}", flush=True)
    check(WORLD.read_bytes() == made, "the older Kiln left the world file as it was")
    put_back("world-of-8193")
    back()
    run = start("newer-again", More=1)
    kept("8,193, on this Kiln again", run, ROOM + 1)
    all_there("8,193, on this Kiln again", run)


def player():
    """A lab player joins, stands among the things for a while, leaves and comes back."""
    end = time.monotonic() + 180
    for turn in ("joined", "came back"):
        while True:
            try:
                bot = labbot.Lab(int(os.environ["KILN_LAB_PORT"]), name="labbot", props=labbot.server_handshake_props(LAB)).spawn("Ro Ashford")
                bot.ready()
                break
            except (labbot.LabBotError, OSError) as e:
                if not alive() or time.monotonic() > end:
                    return check(False, f"the lab player {turn} ({e})")
                time.sleep(3)
        bot.move_to(3840, 836, 1522)
        bot.stay(20)
        check(alive(), f"the lab player {turn} and stood at {bot.position()} beside all of it")
        bot.leave()


def gone(run):
    """The share of the placed things that are not in the world file any more. A player near the base, which stands in the air, makes some of them go: others each time."""
    mine = {uuid.UUID(g).bytes_le for g in json.loads((DATA / "placed.json").read_text())}
    lost = mine - run["guids"]
    clones = {g for g in lost if g[:4] == bytes.fromhex("1eab577e")}
    print(f"INFO of {len(mine)} placed, {len(lost)} are not in the file any more, {len(clones)} of them clones", flush=True)
    return len(lost) / len(mine)


def many():
    small()
    # what a player near them makes of the things, where the list is not long
    control = start("small-player", during=player)
    SMALL.update(player=gone(control))
    clones = {"Clones": LIST - SMALL["rest"], "Last": True}
    name = f"{LIST:,}"

    def whole_list(what, run):
        check(run["list"][0] == LIST and run["list"][2] == run["list"][3], f"{what}: the list has {run['list'][0]} templates, {run['list'][2]} of the mod's {run['list'][3]}")
        check(run["text"].count("template table grew") == 2, f"{what}: the log says of both steps that the list grew")

    new_world()
    placed = start("many-placed", Want=STANDING - SMALL["along"], **clones)
    whole_list(name, placed)
    kept(name, placed, STANDING)
    again = start("many-again", **clones)
    whole_list(f"{name}, started again", again)
    kept(f"{name}, started again", again, STANDING)
    all_there(name, again)
    keep("world-of-many")

    fewer = start("many-fewer", Clones=2000)
    check(fewer["list"][0] == LIST and "get no stand-in" not in fewer["text"] and re.search(rf"{LIST - SMALL['rest'] - 2000} stand-in\(s\)", fewer["text"]),
          f"{name}, then a mod with fewer: each of its templates that is gone has a stand-in ({fewer['list'][0]} in the list)")
    kept(f"{name}, then a mod with fewer", fewer, STANDING)
    all_there(f"{name}, then a mod with fewer", fewer)
    back = start("many-all-back", **clones)
    kept(f"{name}, the whole mod again", back, STANDING)
    all_there(f"{name}, the whole mod again", back)

    visited = start("many-player", during=player, **clones)
    all_there(f"{name}, before the player", visited)
    more = gone(visited)
    check(more < 1.5 * SMALL["player"] + 0.02, f"{name}, with a player beside them: {more:.1%} of the things went, {SMALL['player']:.1%} in the small world")

    put_back("world-of-many")
    left = without_kiln("many-without-kiln")
    missing = own(again["guids"]) - left
    check(len(own(again["guids"])) > 1000 and not missing, f"{name}: the game alone kept each of the {len(own(again['guids']))} different things it knows ({len(missing)} missing)")

    put_back("world-of-many")
    made = WORLD.read_bytes()
    this_kiln = older_kiln()
    before = set((KILN / "backups/new-build").glob("*"))
    for turn in ("once", "twice"):
        run = start(f"many-older-{turn}", **clones)
        version = (re.search(r"Kiln v?(\d+\.\d+\.\d+[^\s,]*)", run["text"]) or [None, "?"])[1]
        print(f"INFO Kiln {version}, {turn}: list {run['list']}, {run['there']} things there, others {sorted(run['changed'] or ())[:40]}, cabinets {run['cabinets']}, saves {run['saved']}, "
              f"{run['different']} different in the file, ended by itself {run['gone']}, the world file is {'as it was' if WORLD.read_bytes() == made else 'ANOTHER'}", flush=True)
        if turn == "once":
            copies = [p for p in set((KILN / "backups/new-build").glob("*-missing-mods")) - before if any(w.read_bytes() == made for w in p.rglob(WORLD.name))]
            check(copies, f"Kiln {version} copied the world as it was before it saved it ({[p.name for p in copies]})")
    this_kiln()
    run = start("many-newer-again", **clones)
    whole_list(f"{name}, on this Kiln again", run)
    print(f"INFO on this Kiln again: {run['there']} things there, others {sorted(run['changed'] or ())[:40]}", flush=True)
    check(run["ready"] and not run["gone"] and set(run["saved"].values()) == {"True"}, f"{name}, on this Kiln again: the world goes on")
    check(run["cabinets"] == (12, 12, 576), f"{name}, on this Kiln again: the cabinets hold what they held {run['cabinets']}")


def first():
    number = KILN / "data/content/template-room.json"
    new_world()
    number.unlink(missing_ok=True)
    clones = {"Clones": 700, "Last": True}
    placed = start("first-placed", Want=5000, **clones)
    made = re.search(rf"{TAG}: placed (\d+) different templates \((\d+) clones\)", placed["text"])
    past = min(placed["list"][0] - LIST_BEFORE, int(made[2]) if made else 0)
    check(placed["ready"] and not placed["gone"] and placed["saved"] == {"first": "True"}, f"the world was saved ({placed['saved']})")
    check(past > 100, f"a list of {placed['list'][0]}, {made and made[2]} of the mod's 700 stand there, {past} of them from past the {LIST_BEFORE:,}th")
    check(number.is_file(), f"this Kiln left the number for an older one: {number.read_text() if number.is_file() else None}")
    left = number.read_bytes() if number.is_file() else None
    keep("world-of-first")
    again = start("first-again", **clones)
    itself = {c.split(" ")[0] for c in again["changed"] or ()}
    check(again["changed"] is not None and again["there"] > 4800 and "clones" not in itself, f"this Kiln again: {again['there']} there as before, changed by itself {sorted(itself)}")
    back = older_kiln()

    def on_the_older(name, number_there):
        put_back("world-of-first")
        number.unlink(missing_ok=True)
        if number_there and left:
            number.write_bytes(left)
        run = start(name, **clones)
        version = (re.search(r"Kiln v?(\d+\.\d+\.\d+[^\s,]*)", run["text"]) or [None, "?"])[1]
        print(f"INFO Kiln {version}, {'with' if number_there else 'without'} the number: list {run['list']}, {run['there']} there, others {sorted(run['changed'] or ())[:20]}, "
              f"cabinets {run['cabinets']}, saves {run['saved']}, {run['different']} different in the file, ended by itself {run['gone']}", flush=True)
        return run

    def besides(run):
        """What changed that did not on this Kiln's own restart; a start that never looked counts as a change."""
        return {"nothing was looked at"} if run["changed"] is None else {c.split(" ")[0] for c in run["changed"]} - itself

    lost = on_the_older("first-older-without", False)
    check(lost["gone"] or "clones" in besides(lost), "without the number the older Kiln loses some of them, so this test sees it")
    run = on_the_older("first-older", True)
    more = besides(run)
    check(run["ready"] and not run["gone"] and run["list"][2:] == (700, 700), f"the older Kiln's first start there: each of the 700 is in its list {run['list']}")
    check(run["there"] > 4800 and not more, f"the older Kiln's first start there: {run['there']} there as before; changed, but not on this Kiln: {sorted(more)}")
    check(run["cabinets"] == (12, 12, 576) and run["saved"] == {"again": "True"}, f"the older Kiln's first start there: cabinets {run['cabinets']}, saves {run['saved']}")
    back()
    run = start("first-newer-again", **clones)
    more = besides(run)
    check(run["ready"] and run["there"] > 4800 and not more, f"on this Kiln again: {run['there']} there; changed besides: {sorted(more)}")


{"game": game, "kiln": kiln, "many": many, "first": first}[sys.argv[1]](*sys.argv[2:])
print(f"{'FAILED ' + str(fails) if fails else 'ok'}", flush=True)
sys.exit(1 if fails else 0)
