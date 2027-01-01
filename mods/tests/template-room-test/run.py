#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The world's template list on a real dedicated server (docs/re/gamedata.md "Template room"), with the mod template-room-test:

    tools/run lab <worktree> --name template-room --build --no-start --mod mods/tests/template-room-test --out <dir> \\
        -- python3 -I mods/tests/template-room-test/run.py far|edge|full|cost [...]

far   24,000 templates in the list: a barrel, a wild goat and a farm goat from both ends of it stand in a base beside the game's
      own, over three starts
edge  the list passes 16,384, where the game's own map of it has to grow too, with templates made while the world runs
full  more templates than the game can number: 65,534 are in, the rest is refused by name; then the same with "expandedRoom" off
cost  start time and memory with 0 to 53,000 templates of a mod
Prints PASS and FAIL lines; exit 1 on a FAIL.
"""
import gzip
import json
import os
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path

TAG = "template-room-test"
LAB, OUT, CTL = Path(os.environ["KILN_LAB_DIR"]), Path(os.environ["KILN_LAB_OUT"]), os.environ["KILN_LAB_CTL"]
KILN = LAB / "kiln"
LOG, SAVES, DATA = KILN / "logs/kiln.log", LAB / "savegame", KILN / "data"
GAMES, MOST = 13000, 65534  # the game's own table; the last place its save can name
ABOUT = re.compile(r"template table|held back|mod templates|creature room|maxContentKiB|content sync|the sync of|\[E |\[W |crash|exception|took \d+ ms", re.I)
fails = 0


def say(*what):
    print(time.strftime("%H:%M:%S"), *what, flush=True)


def check(ok, what):
    global fails
    fails += not ok
    say("PASS" if ok else "FAIL", what)


def text():
    return LOG.read_text(errors="replace") if LOG.is_file() else ""


def pid():
    return int((re.findall(r"\d+", subprocess.run([CTL, "pid"], capture_output=True, text=True).stdout) or [0])[0])


def memory():
    """What the server holds now and held at most, in MiB."""
    try:
        status = Path(f"/proc/{pid()}/status").read_text()
        return tuple(int(re.search(rf"{k}:\s+(\d+)", status)[1]) // 1024 for k in ("VmRSS", "VmHWM"))
    except (OSError, TypeError):
        return 0, 0


def run(name, clones, places=MOST, witnesses=False, new=False, quiet=False):
    """One start until the test mod is done, then a stop. Returns what was seen."""
    if new:
        shutil.rmtree(SAVES, ignore_errors=True)
        shutil.rmtree(DATA, ignore_errors=True)
    (KILN / "config").mkdir(parents=True, exist_ok=True)
    (KILN / f"config/{TAG}.json").write_text(json.dumps({"clones": clones, "places": places, "witnesses": witnesses}))
    LOG.unlink(missing_ok=True)
    say(f"== {name}: {clones} template clones of a mod{', a new world' if new else ''}")
    began, seen, log, gone = time.monotonic(), {}, "", False
    subprocess.run([CTL, "start"], capture_output=True)
    while time.monotonic() - began < 900:
        log = text()
        for what, mark in (("loaded", f"{TAG}: OnLoad"), ("defined", f"{TAG}: defined"), ("settled", f"{TAG}: settled"), ("done", f"{TAG} done:")):
            if mark in log:
                seen.setdefault(what, round(time.monotonic() - began, 1))
        if "done" in seen:
            break
        if "loaded" in seen and not pid():
            gone = True
            break
        time.sleep(0.25)
    time.sleep(3)
    now, most = memory()
    subprocess.run([CTL, "stop"], capture_output=True)
    log = text()
    (OUT / f"kiln-{name}.log.gz").write_bytes(gzip.compress(log.encode()))
    kinds = {}
    for line in log.splitlines():
        if (f"{TAG}:" in line and not quiet) or ABOUT.search(line):
            kind = re.sub(r"[0-9a-fx-]{4,}|\d+", "#", line[16:])[:70]
            kinds[kind] = kinds.get(kind, 0) + 1
            if f"{TAG}:" in line or kinds[kind] <= 2:
                print("   " + line[:900], flush=True)
    say(f"   seconds from the start command: {seen}; memory {now} MiB, at most {most}; log {len(log) // 1024} KiB; growth told {log.count('template table grew')} times")
    ended = re.search(rf"{TAG} done: (\d+) PASS, (\d+) FAIL", log)
    check(not gone and ended and ended[2] == "0", f"{name}: {ended[0] if ended else 'the test did not end'}{', THE SERVER ENDED BY ITSELF' if gone else ''}")
    table = re.search(r"the world's table: (\d+) places, (\d+) the game's, (\d+) Kiln mods'", log)
    return {"seen": seen, "now": now, "most": most, "log": log, "grew": log.count("template table grew"), **dict(zip(("places", "game", "mods"), map(int, table.groups()) if table else (0, 0, 0)))}


def games_own():
    first = run("measure", 1, new=True)
    check(first["grew"] == 0, "one template more fits the game's own table: it does not grow, and nothing is said")
    return first["game"]


def far():
    clones = 24000 - games_own() - 9
    for n in (1, 2, 3):
        r = run(f"far-{n}", clones, witnesses=True, new=n == 1)
        check(r["grew"] == 2, f"far-{n}: the log says of both steps that the table grew ({r['grew']})")


def edge():
    clones = 16384 - games_own() - 3 - 3 - 1  # early, behind, and one place left before the next step
    for n in (1, 2):
        run(f"edge-{n}", clones, witnesses=True, new=n == 1)


def full():
    game = games_own()
    r = run("full", MOST - game + 7, new=True)
    check(r["game"] + r["mods"] == MOST, f"full: the table holds {r['game'] + r['mods']}")
    r = run("full-again", MOST - game + 7)
    check(r["game"] + r["mods"] == MOST, f"full, started again: the table holds {r['game'] + r['mods']}")
    switch = KILN / "config/content.json"
    was = switch.read_bytes() if switch.is_file() else None
    try:
        switch.write_text('{"expandedRoom": false}')
        r = run("switch-off", 1000, places=GAMES, new=True)
        check(r["game"] + r["mods"] == GAMES and r["grew"] == 0, f"switch off: the table holds {r['game'] + r['mods']} and did not grow")
    finally:
        switch.write_bytes(was) if was is not None else switch.unlink()


def cost():
    rows, game = [], games_own()
    for turn in (1, 2):
        for total in (0, GAMES - 50, 16000, 20000, 24000, 30000, MOST - 50):
            r = run(f"cost-{total}-{turn}", max(0, total - game), quiet=True)
            rows.append((total or game, turn, r))
    print(f"{'templates':>9} {'turn':>4} {'mods loaded':>11} {'defined':>8} {'settled':>8} {'MiB':>6} {'most':>6} {'log KiB':>8}")
    for total, turn, r in sorted(rows, key=lambda x: x[:2]):
        s = r["seen"]
        print(f"{total:>9} {turn:>4} {s.get('loaded', 0):>11} {s.get('defined', 0):>8} {s.get('settled', 0):>8} {r['now']:>6} {r['most']:>6} {len(r['log']) // 1024:>8}")


for part in sys.argv[1:]:
    {"far": far, "edge": edge, "full": full, "cost": cost}[part]()
say("RESULT", f"FAILED {fails}" if fails else "passed")
sys.exit(1 if fails else 0)
