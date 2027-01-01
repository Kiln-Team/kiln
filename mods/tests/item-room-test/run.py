#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The item room on a real dedicated server (docs/re/gamedata.md "Item room"): worlds whose item and recipe lists are one short
of the game's room, just full, one over, and far over with a lab player who gets, keeps and finds items from past the room.

    tools/run lab <worktree> --name item-room --build --no-start --mod mods/tests/labbot-test --mod mods/tests/item-room-test \\
        --out <dir> -- python3 -I mods/tests/item-room-test/run.py edges|many|older [...]

edges  4,095 and 8,191; 4,096 and 8,192; 4,097 and 8,193 entries, each in a new world, and two more during play of the first
many   12,000 items (all random loot) and 8,000 recipes of a mod; the same world again; with 100 and 50; with all again
older  a chest with items from past the game's own room, opened and saved twice by the published Kiln 1.0.5 (downloaded here),
       then opened by this one again
Prints PASS and FAIL lines; exit 1 on a FAIL.
"""
import gzip
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
import urllib.request
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools/labbot"))
import labbot  # noqa: E402

TAG = "item-room-test"
LAB, OUT, CTL = Path(os.environ["KILN_LAB_DIR"]), Path(os.environ["KILN_LAB_OUT"]), os.environ["KILN_LAB_CTL"]
LOG, SAVES, DATA, GAME_LOG = LAB / "kiln/logs/kiln.log", LAB / "savegame", LAB / "kiln/data", LAB / "logs/enshrouded_server.log"
OLDER = "https://github.com/Kiln-Team/kiln/releases/download/v1.0.5-beta.1/"  # kiln-server-1.0.5.zip and its SHA256SUMS
ABOUT = re.compile(r"list grew from room|make a backup|could not make it longer|stays allocated|not registered in the|has no random-loot entry|"
                   r"missing content: (?!item )|\bcop(y|ied)\b.*world|world.*\bcop(y|ied)\b|maxContentKiB|workshop list|recipe room|random loot: |the sync of the|\[E ")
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


def running():
    return bool(subprocess.run([CTL, "pid"], capture_output=True, text=True).stdout.strip())


def last_words():
    """What the server said last, when it is gone."""
    if running():
        return False
    game = GAME_LOG.read_text(errors="replace").splitlines() if GAME_LOG.is_file() else []
    code = LAB / "kiln/state/exit-code.txt"
    say(f"   THE SERVER IS GONE, exit code {code.read_text().strip() if code.is_file() else '?'}; the game's log and kiln.log end with")
    for line in game[-8:] + text().splitlines()[-5:]:
        say("     " + line[:300])
    return True


def start(name, items, recipes, later=0, loot=False, new=False):
    if new:
        shutil.rmtree(SAVES, ignore_errors=True)
        shutil.rmtree(DATA, ignore_errors=True)
    (LAB / "kiln/config").mkdir(parents=True, exist_ok=True)
    (LAB / f"kiln/config/{TAG}.json").write_text(json.dumps({"items": items, "recipes": recipes, "later": later, "loot": loot}))
    LOG.unlink(missing_ok=True)
    say(f"== {name}: {items} items and {recipes} recipes of a mod, {'a new world' if new else 'the same world'}")
    began = time.monotonic()
    began_up = subprocess.run([CTL, "start"], capture_output=True, text=True)
    if began_up.returncode:
        raise RuntimeError(f"{name} did not start: {began_up.stdout[-3000:]}{began_up.stderr[-1000:]}")
    up = time.monotonic() - began
    state = told("READY")
    say(f"   start command {up:.1f} s, ready told at {time.monotonic() - began:.1f} s; registering: {json.dumps(told('DEFINED', 1))}")
    say(f"   {json.dumps(state)}")
    return state or {}


def stop(name, own=True):
    last_words()
    subprocess.run([CTL, "stop"], check=True, capture_output=True)
    log = text()
    (OUT / f"kiln-{name}.log.gz").write_bytes(gzip.compress(log.encode()))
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
    if own:
        check(" stays allocated" not in log and "could not make it longer" not in log, f"{name}: no list failed to grow, every old table was freed")
    return log


def grew(log):
    """{what: (from, to, in it)} of every growth."""
    return {m[0]: tuple(int(x) for x in m[1:]) for m in
            re.findall(r"server world's (item|recipe|random-loot) list grew from room for (\d+) to room for (\d+): (\d+) in it", log)}


def whole(state, items, recipes, name, gone=0):
    """`gone`: items the world has had and this start does not have."""
    check(state.get("items") == {"registered": items, **({"placeholder": gone} if gone else {})} and state.get("items_found") == items + gone,
          f"{name}: the world has all {items} items" + (f" and a stand-in for each of the {gone} that are gone" if gone else ""))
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
            # up to READY: with `later` the two more are registered right after it, and the lists may have grown by now
            check("list grew" not in text().split(f"{TAG}: READY")[0], f"{name}: no list grew, and nothing is said")
        if later:
            s = told("LATER") or {}
            say(f"   {json.dumps(told('LATER-COST', 1))}\n   {json.dumps(s)}")
            whole(s, items + later, recipes + later, f"{name}, {later} more during play")
            room(s, "item_room", 16384, 8192 + over + later, name)
            room(s, "recipe_room", 8192, 4096 + over + later, name)
        log = stop(name)
        want = {"item": (8192, 16384, 8192), "recipe": (4096, 8192, 4096)} if over > 0 or later else {}
        check(grew(log) == want and log.count("list grew") == len(want), f"{name}: each list grew {'once' if want else 'never'} ({grew(log)})")
        check(log.count("before you go back to a Kiln older than 1.0.6, make a backup") == bool(want), f"{name}: going back to an older Kiln is {'warned of once' if want else 'not spoken of'}")


def player():
    end = time.monotonic() + 150
    while True:
        try:
            bot = labbot.Lab(int(os.environ["KILN_LAB_PORT"]), name="labbot", props=labbot.server_handshake_props(LAB)).spawn("Ro Ashford")
            bot.ready()
            return bot
        except (labbot.LabBotError, OSError) as e:
            if last_words() or time.monotonic() > end:
                check(False, f"a lab player joins ({e})")
                return None
            time.sleep(3)


def chest(bot, word):
    since = text().count(f"{TAG}: CHEST ")
    bot.command(f"irt {word}")
    got = told("CHEST", 240 if word == "chest" else 90, since) or {"failed": re.findall(rf"{TAG}: FAILED .*", text())[-1:]}
    if word == "chest":
        for line in re.findall(rf"{TAG}: PLACED .*", text()):
            say("   " + line)
    return got


def stacks(c):
    return sorted((s["name"], s["count"]) for s in c.get("holds") or [])


def held(items):
    """What irt chest puts in: the first, the middle and the last item."""
    return [(f"Kiln_Room_Item_{i:05}", n) for i, n in ((0, 3), (items // 2, 4), (items - 1, 5))]


def many():
    items, recipes = 12000, 8000
    holds = held(items)
    last = holds[2][0]

    for name, new in (("many", True), ("many-again", False)):
        s = start(name, items, recipes, later=3 if new else 0, loot=True, new=new)
        whole(s, items, recipes, name, 0 if new else 3)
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
            check("its list grows" in text() and running(), f"{name}: a roll had more than 1,024 items to choose from, and the server lives")
        log = stop(name)
        check(set(grew(log)) == {"item", "recipe", "random-loot"} and log.count("list grew") == 3, f"{name}: each list grew once ({grew(log)})")

    s = start("fewer", 100, 50, loot=True)
    say("   the other items are stand-ins (the world remembers every item it had)")
    whole(s, 100, 50, "fewer", items + 3 - 100)
    if bot := player():
        c = chest(bot, "look")
        check(sorted(x["count"] for x in c.get("holds") or []) == [3, 4, 5], f"fewer: no stack is lost ({c})")
        check([x["placeholder"] for x in sorted(c.get("holds") or [], key=lambda x: x["count"])] == [False, True, True],
              "fewer: what the mod no longer has is a stand-in")
        bot.leave()
    stop("fewer")

    s = start("back", items, recipes, loot=True)
    whole(s, items, recipes, "back", 3)
    if bot := player():
        c = chest(bot, "look")
        check(stacks(c) == holds and not any(x["placeholder"] for x in c["holds"]), f"back: the three stacks are the mod's items again ({c})")
        bot.leave()
    stop("back")


def other_kiln(store, name):
    """Puts the other Kiln's files into the server's folder, as unpacking its package over this one does: what belongs to the
    world, the mods and the owner (data, config, state, mods, backups, kiln.json) stays."""
    here = {"kiln": LAB / "kiln", "dll": LAB / "dinput8.dll"}
    now = (store / "now").read_text()
    for k, p in here.items():
        p.rename(store / now / k)
        (store / name / k).rename(p)
    for stays in ("data", "config", "state", "mods", "backups", "kiln.json"):
        old, new = store / now / "kiln" / stays, here["kiln"] / stays
        if old.exists():
            shutil.rmtree(new) if new.is_dir() else new.unlink(missing_ok=True)
            old.rename(new)
    (here["kiln"] / "logs").mkdir(exist_ok=True)
    (store / "now").write_text(name)
    say(f"   the server's folder has {name}")


def restore_copy():
    """Puts Kiln's first ...-missing-mods copy back, as a restore does: each file of its backup.json to where it came from."""
    copies = sorted(p for p in (LAB / "kiln/backups/new-build").glob("*missing-mods*") if (p / "backup.json").is_file())
    if not check(bool(copies), f"restored: Kiln 1.0.5 left a copy of the world ({[p.name for p in copies]})"):
        return False
    copy = copies[0]  # the first: from before Kiln 1.0.5 saved anything
    manifest = json.loads((copy / "backup.json").read_text())
    say(f"   savegame before the restore: {sorted(p.name for p in SAVES.iterdir())}")
    put = []
    for e in manifest.get("entries", []) + manifest.get("worldFiles", []):
        to = Path(re.sub(r"^[A-Za-z]:", "", e["source"].replace("\\", "/"))).resolve()
        if LAB.resolve() not in to.parents:
            return check(False, f"restored: {e['source']} is outside the lab's folder")
        to.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(copy / e["dir"] / e["rel"], to)
        put.append(f"{e['dir']}/{e['rel']}")
    say(f"   put back {len(put)} files of {copy.name}: {put}")
    return check(any(p.startswith("savegame/") for p in put), "restored: the copy holds the world file")


def loaded():
    """What Kiln says of the world it loaded."""
    return (re.findall(r"saves: world loaded: .*?revision \d+", text()) or ["(no 'world loaded' line)"])[-1]


def cabinet(c):
    """The cabinet with Kiln's 48 slots that stands beside the chest (CHEST's "cabinet")."""
    return c.get("cabinet") or {}


def older():
    items, recipes = 4400, 2000  # a few hundred past each of the game's rooms
    store = Path(tempfile.mkdtemp(prefix=".older-", dir=LAB.parent))
    try:
        for n in ("this Kiln", "Kiln 1.0.5"):
            (store / n).mkdir()
        (store / "now").write_text("this Kiln")
        package = "kiln-server-1.0.5.zip"
        for n in (package, "SHA256SUMS"):
            urllib.request.urlretrieve(OLDER + n, store / n)
        sha = hashlib.sha256((store / package).read_bytes()).hexdigest()
        if not check(re.search(rf"^{sha}\s+\*?(\S*/)?{re.escape(package)}$", (store / "SHA256SUMS").read_text(), re.M), f"{package} is the published one ({sha})"):
            return
        with zipfile.ZipFile(store / package) as z:
            z.extractall(store / "unpacked")
        (store / package).unlink()
        (store / "unpacked/kiln").rename(store / "Kiln 1.0.5/kiln")
        (store / "unpacked/dinput8.dll").rename(store / "Kiln 1.0.5/dll")
        # the lab players' service is in no release: this tree's own
        shutil.copy2(LAB / "kiln/services/kiln-labbot.dll", store / "Kiln 1.0.5/kiln/services")

        def look(name, word="look"):
            c = {}
            if bot := player():
                c = chest(bot, word)
                say(f"   the chest: {json.dumps(c)}")
                bot.leave()
            return c

        s = start("grown", items, recipes, new=True)
        whole(s, items, recipes, "grown")
        fit = 8192 - (s["item_room"]["game"] + s["item_room"]["mods"] - items)
        holds = held(items)
        put = look("grown", "chest")
        # the three stacks are the condition for everything after: without them, nothing below would say anything
        if not check(stacks(put) == holds, "grown: the chest holds the first, the middle and the last item, and the world is saved"):
            stop("grown")
            say("   older ends here: the three stacks were not put away (a fault of the test, nothing is known about Kiln 1.0.5)")
            return
        check(stacks(cabinet(put)) == holds, "grown: the cabinet holds the same three")
        ids = sorted((x["id"], x["count"]) for x in put.get("holds") or [])
        check({"item", "recipe"} == set(grew(stop("grown"))), "grown: both lists grew")

        start("grown-again", items, recipes)
        say(f"   {loaded()}")
        again = look("grown-again")
        stop("grown-again")
        kept = check(again.get("game_item") == 7, "grown-again: after a restart of this Kiln the chest holds the game item put in beside them")
        if not check(stacks(again) == holds, "grown-again: after a restart of this Kiln the three stacks are there"):
            say("   older ends here: " + ("the chest keeps a game item and not the mod's stacks (Kiln's fault, not the test's)" if kept else
                                          "the chest keeps nothing over a restart (a fault of the test)") + "; nothing is known about Kiln 1.0.5")
            return
        check(stacks(cabinet(again)) == holds, "grown-again: the cabinet's three stacks are there")

        other_kiln(store, "Kiln 1.0.5")
        for name in ("1.0.5", "1.0.5-again"):
            s = start(name, items, recipes)
            registered = s.get("items", {}).get("registered", 0)
            check(registered == fit, f"{name}: the list does not grow, {registered} of the mod's items fit")
            say(f"   {loaded()}")
            c = look(name, "save")
            check(bool(ids) and sorted((x["id"], x["count"]) for x in c.get("holds") or []) == ids, f"{name}: the three stacks stay, same items and counts")
            check(sorted((x["id"], x["count"]) for x in cabinet(c).get("holds") or []) == ids, f"{name}: the cabinet's three stacks stay")
            log = stop(name, own=False)
            say(f"   Kiln's copies of worlds: {sorted(p.name for p in (LAB / 'kiln/backups/new-build').glob('*'))}")
            check("list grew" not in log and "Kiln 1.0.5" in log, f"{name}: it was Kiln 1.0.5")

        other_kiln(store, "this Kiln")
        whole(start("newer", items, recipes), items, recipes, "newer")
        c = look("newer")
        check(stacks(c) == holds and not any(x["placeholder"] for x in c["holds"]), "newer: the three stacks are the mod's items again, same counts")
        check(stacks(cabinet(c)) == holds, "newer: the cabinet's three stacks are the mod's items again")
        stop("newer")

        # the copy Kiln 1.0.5 made before its first save, put back and opened with this Kiln
        if restore_copy():
            whole(start("restored", items, recipes), items, recipes, "restored")
            say(f"   {loaded()}")
            c = look("restored")
            check(stacks(c) == holds and not any(x["placeholder"] for x in c["holds"]), "restored: the copy brings the three stacks back, same counts")
            check(stacks(cabinet(c)) == holds, "restored: and the cabinet's")
            stop("restored")

        # not about the world above: what 1.0.5 does when a roll has more than 1,024 items to choose from
        other_kiln(store, "Kiln 1.0.5")
        start("1.0.5-loot", 3000, 1, loot=True, new=True)
        if player():
            time.sleep(15)
        say(f"   with 3,000 items that are random loot, Kiln 1.0.5's server {'runs on' if running() else 'stops'}")
        stop("1.0.5-loot", own=False)
    finally:
        subprocess.run([CTL, "stop"], capture_output=True)
        if (store / "now").is_file() and (store / "now").read_text() != "this Kiln":
            other_kiln(store, "this Kiln")
        shutil.rmtree(store, ignore_errors=True)


for part in sys.argv[1:]:
    try:
        {"edges": edges, "many": many, "older": older}[part]()
    except Exception as e:  # noqa: BLE001
        check(False, f"{part} stopped: {type(e).__name__}: {e}")
        (OUT / f"kiln-{part}-last.log.gz").write_bytes(gzip.compress(text().encode()))
        subprocess.run([CTL, "stop"], capture_output=True)
say("RESULT", f"FAILED {fails}" if fails else "passed")
sys.exit(1 if fails else 0)
