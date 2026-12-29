#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Does water Kiln keeps outside Flame Altar bases survive the game's 30-minute SceneChunk reset and a save/restart?

docs/re/world.md "The 30-minute SceneChunk reset". Run with the mods labbot-test and water-wake-test.
Creates three wet basins inside the same 256 m SceneChunk:
  - base:     inside a Flame Altar build zone (control: survives reset and restart)
  - kept:     outside any base, dug and filled with default Keep (BuildFlags.None)
  - gamesave: outside any base, dug and filled with BuildFlags.GameSave (no kept region; control: emptied by reset)
Shortens the game's 30-minute SceneChunk reset timer to --reset seconds (default 60 s), moves the player far away until
the reset runs, returns and measures all three basins, waits for a world save, restarts the server, returns and measures
all three basins again.
Prints one RESULT line:
  - "kept": kept survived both reset and save/restart, base survived both, gamesave emptied by reset and stayed empty.
  - "lost": kept emptied by reset (baseline without repair), base survived both, gamesave emptied.
  - anything else ("no reset seen", "base lost", "lost on restart", ...): failure.
Use --expect kept (with repair) or --expect lost (without repair) so the exit code enforces the expected answer.
Restarts the lab server (requires hz1 or the PC; a win1 lab without KILN_LAB_CTL cannot restart from a driver).
"""
import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import labbot  # noqa: E402

ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument("--at", type=float, nargs=2, default=(3760, 1434), help="Flame Altar x z (all 3 basins sit within +48 m)")
ap.add_argument("--far", type=float, nargs=2, default=(3024, 1550), help="where the player waits during the reset")
ap.add_argument("--reset", type=float, default=60, help="seconds until an unused SceneChunk resets; 1800: game default")
ap.add_argument("--away", type=float, default=45, help="extra seconds to stay away after the reset is seen")
ap.add_argument("--min-cells", type=float, default=2.0, help="minimum cells for a basin to count as full/wet")
ap.add_argument("--expect", choices=("kept", "lost"), help="require this exact RESULT answer (exit 1 otherwise)")
a = ap.parse_args()

lab, name = os.environ["KILN_LAB_DIR"], os.environ["KILN_LAB_NAME"]
if not os.environ.get("KILN_LAB_CTL") and os.name == "nt":
    raise SystemExit("verify_water_reset.py restarts the lab server, and a win1 lab gives its driver no way to: run it "
                     "on hz1 or the PC")
dbg = os.path.join(lab, "kiln/data/kiln.build")
klog = os.path.join(lab, "kiln/logs/kiln.log")
out_dir = os.environ.get("KILN_LAB_OUT", ".")
os.makedirs(out_dir, exist_ok=True)
out = open(os.path.join(out_dir, "driver.log"), "a", buffering=1)
COUNTS = re.compile(r"mode (-?\d+), flowing (-?\d+), sleeping (-?\d+), wake requests (-?\d+), failed wakes (-?\d+).*reloading (-?\d+)")
WATCH_STEP = re.compile(r"water watch step (\d+): .*wake requests (-?\d+), failed wakes (-?\d+), scenes reloading (-?\d+)")
SAVE_WRITTEN = re.compile(r"saves: world written: revision (\d+)")


def say(*parts):
    line = time.strftime("%H:%M:%S ") + " ".join(str(p) for p in parts)
    print(line, flush=True)
    out.write(line + "\n")


def size():
    try:
        return os.path.getsize(klog)
    except OSError:
        return 0


def since(start):
    try:
        with open(klog, "rb") as f:
            f.seek(start)
            return f.read().decode("utf-8", "replace").replace("\r", "").splitlines()
    except OSError:
        return []


def restart():
    os.makedirs(dbg, exist_ok=True)
    open(os.path.join(dbg, "debug"), "w").close()
    ctl = os.environ.get("KILN_LAB_CTL")
    for step in ([[ctl, "restart"]] if ctl else [["tools/lab/lab.sh", "stop", name], ["tools/lab/lab.sh", "start", name]]):
        subprocess.run(step, check=True, stdin=subprocess.DEVNULL)


def connect_bot(bot_name="Water Reset"):
    for _ in range(90):
        try:
            lb = labbot.Lab(int(os.environ["KILN_LAB_PORT"]))
            break
        except (labbot.LabBotError, OSError):
            time.sleep(1)
    else:
        raise SystemExit("no lab channel after restart")
    bot = lb.spawn(bot_name)
    bot.ready()
    time.sleep(3)
    return lb, bot


def debug(line, wait=30):
    cmd, start, end = os.path.join(dbg, "cmd"), size(), time.time() + wait
    with open(cmd + ".tmp", "w") as f:
        f.write(line + "\n")
    os.replace(cmd + ".tmp", cmd)
    while os.path.exists(cmd):
        if time.time() > end:
            raise SystemExit(f"kiln.build never took '{line}': is the debug channel on?")
        time.sleep(0.1)
    time.sleep(0.5)
    return [ln for ln in since(start) if "build debug" in ln]


def log_waterstore():
    got = None
    for ln in debug("waterstore"):
        say(ln)
        m = COUNTS.search(ln)
        if m:
            got = dict(zip(("mode", "flowing", "sleeping", "requests", "failed", "reloading"), map(int, m.groups())))
    return got


def ww(bot, line, wait=120, must=True):
    start, what, end = size(), line.split()[0], time.time() + wait
    rep = bot.command("ww " + line)
    if rep.get("denied") or not rep.get("found", True) or rep.get("error"):
        if must:
            raise SystemExit(f"ww {line}: {json.dumps(rep)}")
        say(f"ww {line}:", json.dumps(rep))
        return None
    pat = re.compile(rf"water-wake-test: (DONE|FAIL) {re.escape(what)} ?(.*)")
    while time.time() < end:
        for ln in since(start):
            m = pat.search(ln)
            if m:
                say(f"ww {line}:", m.group(1), m.group(2))
                if must and m.group(1) == "FAIL":
                    raise SystemExit(1)
                return m.group(2) if m.group(1) == "DONE" else None
        time.sleep(0.2)
    raise SystemExit(f"ww {line}: no answer in {wait} s")


def go(bot, x, z):
    y = float(re.search(r" y=(\S+)", " " + ww(bot, f"ground {x} {z}")).group(1))
    say("player at", bot.move_to(x, y + 1, z))


def read_basins(bot, tag):
    ww(bot, f"basins-level {tag}", wait=120)
    src = os.path.join(lab, f"kiln/data/water-wake-test/basins-{tag}.json")
    if not os.path.exists(src):
        raise SystemExit(f"missing {src}")
    shutil.copy(src, os.path.join(out_dir, f"basins-{tag}.json"))
    with open(src, encoding="utf-8") as f:
        data = json.load(f)
    say(f"basins {tag}:", json.dumps(data))
    return data


def wait_save(start, timeout=90):
    end = time.time() + timeout
    while time.time() < end:
        for ln in since(start):
            m = SAVE_WRITTEN.search(ln)
            if m:
                say(f"world saved: revision {m.group(1)}")
                return int(m.group(1))
        time.sleep(0.5)
    raise SystemExit(f"no world save written in {timeout} s")


# ---- Phase 1: create three basins in one 256 m SceneChunk ----------------------------------------------------------
restart()
lb, bot = connect_bot()
log_waterstore()
ww(bot, "basins-clear")

ax, az = a.at[0], a.at[1]
# All three basins lie within a 48 m x 48 m square (inside one 256 m SceneChunk on both 0- and 128-aligned grids).
# The Flame Altar has half-extent 20 m; kept (+48, 0) and gamesave (+48, +48) sit well outside the base and 3 full
# 16 m Kiln chunks away from each other so their kept-region sets are completely disjoint.
go(bot, ax, az)
ww(bot, f"base {ax} {az}")
time.sleep(2)

go(bot, ax + 6, az)
ww(bot, f"basin base {ax + 6} {az} base")

go(bot, ax + 48, az)
ww(bot, f"basin kept {ax + 48} {az} keep")

go(bot, ax + 48, az + 48)
ww(bot, f"basin gamesave {ax + 48} {az + 48} gamesave")

time.sleep(3)
before = read_basins(bot, "before")
log_waterstore()

# ---- Phase 2: shorten reset timer, leave area, wait for SceneChunk reset, return and measure -----------------------
if a.reset != 1800:
    ww(bot, f"reset {a.reset}")
watch_start = size()
debug(f"waterwatch {int(min(7200, a.reset + a.away + 300))}")

go(bot, *a.far)
left = time.time()
seen_after = None
min_wait = max(15.0, a.reset - 5.0)
deadline = left + a.reset + 240.0
last_ping = left
while time.time() < deadline:
    elapsed = time.time() - left
    if time.time() - last_ping >= 15.0:
        bot.info()
        last_ping = time.time()
    if elapsed < min_wait:
        watch_start = size()
    else:
        for ln in since(watch_start):
            m = WATCH_STEP.search(ln)
            if m and (int(m.group(2)) >= 1 or int(m.group(4)) >= 1):
                if seen_after is None:
                    seen_after = elapsed
                    say(f"reset activity seen {seen_after:.0f} s after leaving: {ln}")
                break
        if seen_after is not None and elapsed >= seen_after + a.away:
            break
        if elapsed >= a.reset + 60.0 + a.away:
            say(f"waited {elapsed:.0f} s away (past reset + 60 + away); returning")
            break
    time.sleep(2)

go(bot, ax + 30, az + 16)
time.sleep(6)
after = read_basins(bot, "after")
log_waterstore()

# ---- Phase 3: save world, restart server, return and measure again -------------------------------------------------
save_start = size()
bot.leave()
rev = wait_save(save_start)

restart()
lb, bot = connect_bot()
log_waterstore()
go(bot, ax + 30, az + 16)
time.sleep(6)
restarted = read_basins(bot, "restarted")
bot.leave()

# ---- Verdict -------------------------------------------------------------------------------------------------------
def is_wet(v):
    return v is not None and v >= a.min_cells


def is_empty(v):
    return v is not None and v <= 0.05


if not (is_wet(before.get("base")) and is_wet(before.get("kept")) and is_wet(before.get("gamesave"))):
    answer = "setup failed"
elif not is_empty(after.get("gamesave")):
    answer = "no reset seen"
elif not (is_wet(after.get("base")) and is_wet(restarted.get("base"))):
    answer = "base lost"
elif not is_empty(restarted.get("gamesave")):
    answer = "gamesave returned"
elif is_wet(after.get("kept")) and is_wet(restarted.get("kept")):
    answer = "kept"
elif is_empty(after.get("kept")) and is_empty(restarted.get("kept")):
    answer = "lost"
elif is_wet(after.get("kept")) and not is_wet(restarted.get("kept")):
    answer = "lost on restart"
else:
    answer = "partial"

summary = {
    "at": list(a.at),
    "far": list(a.far),
    "reset_s": a.reset,
    "seen_after_s": round(seen_after, 1) if seen_after is not None else None,
    "saved_rev": rev,
    "before": before,
    "after": after,
    "restarted": restarted,
}
say("RESULT", answer, json.dumps(summary))

if a.expect:
    sys.exit(0 if answer == a.expect else 1)
sys.exit(0 if answer in ("kept", "lost") else 1)
