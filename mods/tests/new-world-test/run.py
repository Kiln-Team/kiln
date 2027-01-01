#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Kiln's brand-new world sign on a lab server, player free. A driver of `tools/run lab --no-start` (KILN_LAB_DIR,
KILN_LAB_CTL, KILN_LAB_OUT), with the mod new-world-test:

    run.py earlier   one new world, made by the Kiln of this build; its save and Kiln data go to KILN_LAB_OUT/world/
    run.py repaired  a new world with no save folder, the same world after a restart, a second world in one process (on
                     Kiln's lab hooks), then, with --save <earlier's folder>, the world `earlier` made

"earlier" is for a Kiln from before the repair and only reports; "repaired" exits non-zero on a FAIL.
"""
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import time
import uuid
from pathlib import Path

TAG = "new-world-test"
LAB = Path(os.environ["KILN_LAB_DIR"])
OUT = Path(os.environ["KILN_LAB_OUT"])
CTL = os.environ["KILN_LAB_CTL"]
KILN = LAB / "kiln"
LOG = KILN / "logs/kiln.log"
SAVES = LAB / "savegame"
fails = 0


def check(ok, what):
    global fails
    fails += not ok
    print(f"{'PASS' if ok else 'FAIL'} {what}", flush=True)


def guid_of_save():
    b = (SAVES / "world0.ksd").read_bytes()
    assert b[:4] == b"SV2C", "world0.ksd is not a world file"
    return str(uuid.UUID(bytes_le=b[0x0C:0x1C])), struct.unpack("<I", b[0x1C:0x20])[0]


def stored(guid, prefix, key):
    """Whether the world's Kiln data on disk has this mod's key in a scope that starts with prefix."""
    for blob in LAB.rglob(f"{guid}/blobs/*/*.json"):
        doc = json.loads(blob.read_text())
        if doc["scope"].startswith(prefix) and doc["scope"].endswith(f"/{TAG}") and key in doc["keys"]:
            return True
    return False


def start(name):
    LOG.unlink(missing_ok=True)
    print(f"== {name}: savegame {'present' if SAVES.is_dir() else 'ABSENT'} before the start", flush=True)
    subprocess.run([CTL, "start"], check=True, capture_output=True)
    end = time.monotonic() + 600
    text = ""
    told = False
    while time.monotonic() < end:
        text = LOG.read_text(errors="replace") if LOG.is_file() else ""
        if not told and "saves: world loaded: " in text:
            told = True
            print(f"   at the world's load: savegame {'present' if SAVES.is_dir() else 'ABSENT'}", flush=True)
        if f"{TAG}: READY" in text or f"{TAG}: threw" in text:
            break
        time.sleep(1)
    time.sleep(3)
    subprocess.run([CTL, "stop"], check=True, capture_output=True)
    text = LOG.read_text(errors="replace") if LOG.is_file() else ""
    (OUT / f"kiln-{name}.log").write_text(text)
    for line in text.splitlines():
        if any(s in line for s in (f"{TAG}:", "saves: world loaded", "server-characters:", "missing gamedata:",
                                   "has no record of its saves", "terrain:", "new world (no file yet)", "is dropped")):
            print("   " + line[:420], flush=True)
    return text


def read(text):
    load = re.findall(rf"{TAG}: load world (\S+) revision (\d+) new (\w+) data (\w+) boot (\d+) server-characters (\w+)", text)
    core = re.findall(r"saves: world loaded: .*", text)
    return {
        "load": load, "core": core,
        "core_new": sum(line.rstrip().endswith(", a new world") for line in core),
        "terrain": dict(re.findall(rf"{TAG}: terrain (\w+) (\w+)", text)),
        "requested": len(re.findall(rf"{TAG}: saved reason Request ", text)),
        "early": " ".join(" ".join(m) for m in re.findall(
            rf"{TAG}: what OnLoad wrote is (\w+) player (\w+) character (\w+) held (\w+) (\d+)", text)),
        "dropped": [line for line in text.splitlines() if "while no world's data was open is dropped" in line],
        "second": "".join(re.findall(rf"{TAG}: second world: what was stored while closed is (\w+)", text)),
        "no_record": "has no record of its saves" in text,
        "ready": f"{TAG}: READY save True" in text,
    }


def earlier():
    shutil.rmtree(SAVES, ignore_errors=True)
    shutil.rmtree(KILN / "data", ignore_errors=True)
    text = start("earlier-new-world")
    r = read(text)
    print(json.dumps({k: v for k, v in r.items() if k != "core"}), flush=True)
    check(r["ready"] and len(r["load"]) == 1, "the world loaded and the plan ran")
    guid, revision = guid_of_save()
    world = OUT / "world"
    shutil.copytree(SAVES, world)
    shutil.copytree(KILN / "data", world / "kilndata")
    files = sorted(p.name for p in SAVES.iterdir())
    (world / "world.json").write_text(json.dumps({"guid": guid, "revision": revision, "files": files}))
    print(f"kept world {guid} at revision {revision}: {files}", flush=True)


def repaired():
    # --save put the earlier Kiln's world into the lab's save folder: keep it aside for the last start
    aside = LAB / "earlier-world"
    world = None
    if (SAVES / "world.json").is_file():
        shutil.move(SAVES, aside)
        world = json.loads((aside / "world.json").read_text())
    shutil.rmtree(SAVES, ignore_errors=True)
    shutil.rmtree(KILN / "data", ignore_errors=True)
    config = KILN / "config/server-characters.json"
    config.parent.mkdir(parents=True, exist_ok=True)
    config.write_text('{"enabled":true}')

    r = read(start("new-world"))
    guid, revision = guid_of_save()
    check(r["ready"] and len(r["load"]) == 1, "new world: loaded once and the plan ran")
    check(r["core_new"] == 1 and len(r["core"]) == 1, "new world: kiln.saves says new, once")
    load = r["load"][0] if r["load"] else ("", "", "", "", "", "")
    check(load[2] == "True" and load[1] == "0", "new world: WorldLoadedEvent.NewWorld at revision 0")
    check(load[0] == guid, f"new world: the event already has the id its file gets ({guid})")
    check(load[5] == "True", "new world: server characters are on")
    check(r["requested"] == 1, "new world: no save was asked for but the mod's own")
    check(r["terrain"] == {"first": "Completed"}, f"new world: the plan installs without being asked ({r['terrain']})")
    check(not r["no_record"], "new world: no 'no record of its saves' line")
    check(r["early"] == "there there there True 10",
          f"new world: what OnLoad stored is the world's, and the object got there is still the stored one ({r['early']})")
    # server characters switch on after mods load, but what OnLoad stores for a character is theirs already
    check(stored(guid, "server-character/", "early") and not stored(guid, "character/", "early"),
          "new world: the character value OnLoad stored is saved in the server characters' set, and only there")
    check(not r["dropped"], "new world: nothing is dropped")

    r = read(start("same-world-again"))
    load = r["load"][0] if r["load"] else ("", "", "", "", "", "")
    check(r["ready"] and len(r["load"]) == 1, "restart: loaded once and the plans ran")
    check(r["core_new"] == 0 and load[2] == "False", "restart: not new")
    check(load[0] == guid and int(load[1] or 0) >= 1 and load[4] == "2", "restart: the same world and its data")
    check(r["early"] == "there there there True 21",
          f"restart: the same, and the change made after the first load was saved ({r['early']})")
    check(not r["dropped"], "restart: nothing is dropped")
    check(r["terrain"] == {"first": "AlreadyApplied", "later": "Completed"},
          f"restart: the record is kept, and a plan added later installs in a world made under the ledger ({r['terrain']})")

    marker = KILN / "data" / TAG / "second-world"
    marker.parent.mkdir(parents=True, exist_ok=True)
    marker.write_text("")
    r = read(start("second-world"))
    marker.unlink()
    check(r["ready"] and r["second"] == "gone", f"second world: what was stored while closed is not in it ({r['second']})")
    check(len(r["dropped"]) == 1 and f"mod {TAG}:" in r["dropped"][0] and 'WorldData "closed"' in r["dropped"][0],
          f"second world: one warning names the mod and the key ({r['dropped']})")

    if world is None:
        return
    new_world = LAB / "new-world"
    shutil.move(SAVES, new_world)
    SAVES.mkdir()
    for name in world["files"]:
        (shutil.copytree if (aside / name).is_dir() else shutil.copy2)(aside / name, SAVES / name)
    shutil.copytree(aside / "kilndata", KILN / "data", dirs_exist_ok=True)
    r = read(start("earlier-kiln-world"))
    load = r["load"][0] if r["load"] else ("", "", "", "", "", "")
    check(r["ready"] and len(r["load"]) == 1, "earlier Kiln's world: loaded once and the plans ran")
    check(r["core_new"] == 0 and load[2] == "False", "earlier Kiln's world: not new")
    check(load[0] == world["guid"] and int(load[1] or 0) >= 1 and load[4] == "2",
          "earlier Kiln's world: the same world, its data went on")
    check(r["terrain"] == {"first": "NeedsAdoption", "later": "NeedsAdoption"},
          f"earlier Kiln's world: terrain decides as it did before ({r['terrain']})")


{"earlier": earlier, "repaired": repaired}[sys.argv[1]]()
print(f"{'FAILED ' + str(fails) if fails else 'ok'}", flush=True)
sys.exit(1 if fails else 0)
