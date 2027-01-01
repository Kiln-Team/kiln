#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The item room on a real dedicated server (docs/re/gamedata.md "Item room"): worlds whose item and recipe lists are one short
of the game's room, just full, one over, and far over with a lab player who gets, keeps and finds items from past the room.

    tools/run lab <worktree> --name item-room --build --no-start --mod mods/tests/labbot-test --mod mods/tests/item-room-test \\
        --out <dir> -- python3 -I mods/tests/item-room-test/run.py edges|many

edges  4,095 and 8,191; 4,096 and 8,192; 4,097 and 8,193 entries, each in a new world, and two more during play of the first
many   12,000 items (all random loot) and 8,000 recipes of a mod; the same world again; with 100 and 50; with all again
Prints PASS and FAIL lines; exit 1 on a FAIL.
"""
import json
import os
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools/labbot"))
import labbot  # noqa: E402

TAG = "item-room-test"
LAB, OUT, CTL = Path(os.environ["KILN_LAB_DIR"]), Path(os.environ["KILN_LAB_OUT"]), os.environ["KILN_LAB_CTL"]
LOG, SAVES, DATA = LAB / "kiln/logs/kiln.log", LAB / "savegame", LAB / "kiln/data"
ABOUT = re.compile(r"list grew from room|could not make it longer|stays allocated|not registered in the|has no random-loot entry|"
                   r"missing content: \d+ item|world \S+: \d+ new item|maxContentKiB|workshop list|\[E ")
fails = 0


def say(*what):
    print(time.strftime("%H:%M:%S"), *what, flush=True)


def check(ok, what):
    global fails
    fails += not ok
    say("PASS" if ok else "FAIL", what)
    return ok


def text():
    return LOG.read_text(errors="replace") if LOG.is_file() else ""


def told(what, seconds=300, since=0):
    """The newest "item-room-test: WHAT {json}" line after `since` of them, or None."""
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        found = re.findall(rf"{TAG}: {what} (\{{.*\}})", text())
        if len(found) > since:
            return json.loads(found[-1])
        if f"{TAG}: FAILED" in text():
            break
        time.sleep(0.5)
    return None


def start(name, items, recipes, later=0, loot=False, new=False):
    if new:
        shutil.rmtree(SAVES, ignore_errors=True)
        shutil.rmtree(DATA, ignore_errors=True)
    (LAB / "kiln/config").mkdir(parents=True, exist_ok=True)
    (LAB / f"kiln/config/{TAG}.json").write_text(json.dumps({"items": items, "recipes": recipes, "later": later, "loot": loot}))
    LOG.unlink(missing_ok=True)
    say(f"== {name}: {items} items and {recipes} recipes of a mod, {'a new world' if new else 'the same world'}")
    began = time.monotonic()
    subprocess.run([CTL, "start"], check=True, capture_output=True)
    up = time.monotonic() - began
    state = told("READY")
    say(f"   start command {up:.1f} s, ready told at {time.monotonic() - began:.1f} s; registering: {json.dumps(told('DEFINED', 1))}")
    say(f"   {json.dumps(state)}")
    return state or {}


def stop(name):
    subprocess.run([CTL, "stop"], check=True, capture_output=True)
    log = text()
    (OUT / f"kiln-{name}.log").write_text(log)
    seen = {}
    for line in log.splitlines():
        if ABOUT.search(line):
            kind = re.sub(r"[0-9a-fx]{4,}|\d+", "#", line[16:])[:90]
            seen[kind] = seen.get(kind, 0) + 1
            if seen[kind] <= 2:
                say("   " + line[:700])
    for kind, n in seen.items():
        if n > 2:
            say(f"   ... {n} lines like: {kind}")
    check(" stays allocated" not in log and "could not make it longer" not in log, f"{name}: no list failed to grow, every old table was freed")
    return log


def grew(log):
    """{what: (from, to, in it)} of every growth."""
    return {m[0]: tuple(int(x) for x in m[1:]) for m in
            re.findall(r"server world's (item|recipe|random-loot) list grew from room for (\d+) to room for (\d+): (\d+) in it", log)}


def whole(state, items, recipes, name):
    check(state.get("items") == {"registered": items} and state.get("items_found") == items, f"{name}: the world has all {items} items")
    check(state.get("recipes") == {"registered": recipes} and state.get("recipes_found") == recipes, f"{name}: and all {recipes} recipes")


def room(state, which, size, total, name):
    r = state.get(which, {})
    check(r.get("ok") and (r["room"], r["game"] + r["mods"]) == (size, total), f"{name}: kiln.limits tells {total} of {size} ({r})")


def edges():
    first = start("measure", 1, 1, new=True)
    stop("measure")
    own_items = first["item_room"]["game"] + first["item_room"]["mods"] - 1
    own_recipes = first["recipe_room"]["game"] + first["recipe_room"]["mods"] - 1
    say(f"   without the mod: {own_items} items, {own_recipes} recipes")
    for name, over, later in (("one-left", -1, 2), ("just-full", 0, 0), ("one-more", 1, 0)):
        items, recipes = 8192 + over - own_items, 4096 + over - own_recipes
        s = start(name, items, recipes, later, new=True)
        whole(s, items, recipes, name)
        room(s, "item_room", 8192 if over <= 0 else 16384, 8192 + over, name)
        room(s, "recipe_room", 4096 if over <= 0 else 8192, 4096 + over, name)
        if over <= 0:
            check("list grew" not in text(), f"{name}: no list grew, and nothing is said")
        if later:
            s = told("LATER") or {}
            say(f"   {json.dumps(told('LATER-COST', 1))}\n   {json.dumps(s)}")
            whole(s, items + later, recipes + later, f"{name}, {later} more during play")
            room(s, "item_room", 16384, 8192 + over + later, name)
            room(s, "recipe_room", 8192, 4096 + over + later, name)
        log = stop(name)
        want = {"item": (8192, 16384, 8192), "recipe": (4096, 8192, 4096)} if over > 0 or later else {}
        check(grew(log) == want and log.count("list grew") == len(want), f"{name}: each list grew {'once' if want else 'never'} ({grew(log)})")


def player():
    end = time.monotonic() + 150
    while True:
        try:
            bot = labbot.Lab(int(os.environ["KILN_LAB_PORT"]), name="labbot", props=labbot.server_handshake_props(LAB)).spawn("Ro Ashford")
            bot.ready()
            return bot
        except (labbot.LabBotError, OSError) as e:
            if time.monotonic() > end:
                check(False, f"a lab player joins ({e})")
                return None
            time.sleep(3)


def chest(bot, word):
    since = text().count(f"{TAG}: CHEST ")
    bot.command(f"irt {word}")
    return told("CHEST", 90, since) or {"failed": re.findall(rf"{TAG}: FAILED .*", text())[-1:]}


def many():
    items, recipes = 12000, 8000
    first, middle, last = (f"Kiln_Room_Item_{i:05}" for i in (0, items // 2, items - 1))
    holds = [(first, 3), (middle, 4), (last, 5)]
    stacks = lambda c: sorted((s["name"], s["count"]) for s in c.get("holds") or [])  # noqa: E731

    for name, new in (("many", True), ("many-again", False)):
        s = start(name, items, recipes, later=3 if new else 0, loot=True, new=new)
        whole(s, items, recipes, name)
        loot = s.get("loot") or {}
        check(loot.get("newAtTheEnd") == items and loot.get("lootFind") == items, f"{name}: all of them are random loot ({loot})")
        if new:
            s = told("LATER", 600) or {}
            say(f"   {json.dumps(told('LATER-COST', 1))}")
            whole(s, items + 3, recipes + 3, f"{name}, 3 more during play")
        if bot := player():
            c = chest(bot, "chest" if new else "look")
            check(stacks(c) == holds, f"{name}: the chest holds the first, the middle and the last item ({c})")
            bot.give(last, 7)
            check(bot.count(last) == 7, f"{name}: the player has 7 of the last item")
            bot.stay(5)
            bot.leave()
        log = stop(name)
        check(set(grew(log)) == {"item", "recipe", "random-loot"} and log.count("list grew") == 3, f"{name}: each list grew once ({grew(log)})")

    s = start("fewer", 100, 50, loot=True)
    say("   the other items are stand-ins (the world remembers every item it had)")
    check(s.get("items", {}).get("registered") == 100 and s.get("recipes") == {"registered": 50}, "fewer: the mod's 100 items and 50 recipes")
    if bot := player():
        c = chest(bot, "look")
        check(sorted(x["count"] for x in c.get("holds") or []) == [3, 4, 5], f"fewer: no stack is lost ({c})")
        check([x["placeholder"] for x in sorted(c.get("holds") or [], key=lambda x: x["count"])] == [False, True, True],
              "fewer: what the mod no longer has is a stand-in")
        bot.leave()
    stop("fewer")

    s = start("back", items, recipes, loot=True)
    whole(s, items, recipes, "back")
    if bot := player():
        c = chest(bot, "look")
        check(stacks(c) == holds and not any(x["placeholder"] for x in c["holds"]), f"back: the three stacks are the mod's items again ({c})")
        bot.leave()
    stop("back")


try:
    {"edges": edges, "many": many}[sys.argv[1]]()
except Exception as e:  # noqa: BLE001
    check(False, f"the test stopped: {type(e).__name__}: {e}")
    (OUT / "kiln-last.log").write_text(text())
say("RESULT", f"FAILED {fails}" if fails else "passed")
sys.exit(1 if fails else 0)
