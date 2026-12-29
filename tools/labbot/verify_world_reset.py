#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Do water, terrain (dug pit and raised mound) and building blocks Kiln keeps outside Flame Altar bases survive the
game's 30-minute SceneChunk reset and a subsequent save/restart?

Runs without any lab-only debug channel (kiln/data/kiln.build/debug, waterstore, waterwatch) and without needing
build.water_reset_keep in the native runtime, so it runs directly against the released 33.44 server runtime as well as
patched builds. Requires only the mods labbot-test and water-wake-test.

Creates four combined sites inside the same 256 m SceneChunk:
  - base:     inside a Flame Altar build zone (control: survives reset and restart)
  - kept:     outside any base, written with default Keep (BuildFlags.None)
  - gamesave: outside any base, written with BuildFlags.GameSave (no kept region; control: reset by the game)
  - released: outside any base, written with default Keep and then released with Build.Release before leaving
              (expected: reset by the game at the next SceneChunk reset; skip with --no-released)

Each site has four spatially disjoint features:
  - water: a 3 m dug basin filled with simulated water
  - pit:   a dry 3 m dug pit (live solid-voxel air count below original ground)
  - mound: a raised 2 m terrain mound (live solid-voxel terrain count above original ground)
  - block: a 2x2x2 cell (1 m cube) Rough Wood Block, material 143 (live voxel readback + Build.BlockAt)

Optionally shortens the 30-minute SceneChunk reset timer to --reset seconds (default 60 s; guarded by server build
27410843; pass --reset 1800 to leave the game's own 30-minute timer untouched), moves the bot player far away while
keeping it ONLINE for the full wait (so the server stays unpaused and active), returns and reads live voxels and water,
leaves so the world saves, restarts the server, returns and reads live voxels and water again.

Prints one table (before / after reset / after restart) and one RESULT line per kind:
  RESULT terrain kept|lost ...
  RESULT blocks  kept|lost ...
  RESULT water   kept|lost ...

--expect accepts either a single verdict ("kept" or "lost", applied to all three kinds) or comma-separated per-kind
expectations such as "terrain=lost,blocks=lost,water=kept".
"""
import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import time

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
REPO_ROOT = os.path.dirname(os.path.dirname(SCRIPT_DIR))
sys.path.insert(0, SCRIPT_DIR)
import labbot  # noqa: E402

KINDS = ("terrain", "blocks", "water")
EXPECT_KINDS = KINDS + ("trees",)
BASE_SITES = ("base", "kept", "gamesave")


def parse_expect(spec):
    if not spec:
        return {}
    spec = spec.strip().lower()
    if spec in ("kept", "lost"):
        return {"*": spec}
    want = {}
    for part in spec.split(","):
        part = part.strip()
        if not part:
            continue
        if "=" not in part:
            raise argparse.ArgumentTypeError(f"invalid --expect entry '{part}' (use kept|lost or kind=kept|lost)")
        k, v = (s.strip() for s in part.split("=", 1))
        if k not in EXPECT_KINDS or v not in ("kept", "lost"):
            raise argparse.ArgumentTypeError(f"invalid --expect entry '{part}' (kinds: {','.join(EXPECT_KINDS)}; values: kept|lost)")
        want[k] = v
    if not want:
        raise argparse.ArgumentTypeError("empty --expect")
    return want


ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument("--at", type=float, nargs=2, default=(3760, 1434), help="Flame Altar x z (all 3 sites sit inside one 256 m SceneChunk)")
ap.add_argument("--far", type=float, nargs=2, default=(3024, 1550), help="where the bot stays online during the reset")
ap.add_argument("--reset", type=float, default=60, help="seconds until an unused SceneChunk resets; 1800 leaves the game's 30-min timer untouched")
ap.add_argument("--away", type=float, default=60, help="extra seconds to stay online at --far past --reset for unload + scan + reload")
ap.add_argument("--min-water", type=float, default=2.0, help="minimum water cells for a basin to count as wet")
ap.add_argument("--min-frac", type=float, default=0.5, help="minimum fraction of before-cells for pit/mound/block to count as kept")
ap.add_argument("--no-base", action="store_true", help="skip placing a new Flame Altar at --at (use one already there)")
ap.add_argument("--no-released", action="store_true", help="skip the 4th 'released' (Build.Release) site")
ap.add_argument("--trees", action="store_true", help="also remove natural trees/bushes at base, near-kept, far, "
                "gamesave (BuildFlags.GameSave) and released (Build.Release), and verify kept ones stay gone while "
                "gamesave, released and untouched control plants stand. Undo two more removals and count plants "
                "within 0.5 m after reset and restart. Require one inside the base and at most one outside")
ap.add_argument("--expect", type=parse_expect, default={}, help="kept | lost | comma-separated kind=kept|lost (e.g. terrain=lost,blocks=lost,water=kept)")
a = ap.parse_args()
SITES = BASE_SITES if a.no_released else BASE_SITES + ("released",)

lab, name = os.environ["KILN_LAB_DIR"], os.environ["KILN_LAB_NAME"]
if not os.environ.get("KILN_LAB_CTL") and os.name == "nt":
    raise SystemExit("verify_world_reset.py restarts the lab server, and a win1 lab gives its driver no way to: run it "
                     "on hz1 or the PC")
klog = os.path.join(lab, "kiln/logs/kiln.log")
out_dir = os.environ.get("KILN_LAB_OUT", ".")
os.makedirs(out_dir, exist_ok=True)
out = open(os.path.join(out_dir, "driver.log"), "a", buffering=1)
SAVE_WRITTEN = re.compile(r"saves: world written: revision (\d+)")
LAB_SH = os.path.join(REPO_ROOT, "tools/lab/lab.sh")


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
    ctl = os.environ.get("KILN_LAB_CTL")
    steps = [[ctl, "restart"]] if ctl else [[LAB_SH, "stop", name], [LAB_SH, "start", name]]
    for step in steps:
        subprocess.run(step, check=True, stdin=subprocess.DEVNULL)


def connect_bot(bot_name="World Reset"):
    for _ in range(90):
        try:
            lb = labbot.Lab(int(os.environ["KILN_LAB_PORT"]))
            break
        except (labbot.LabBotError, OSError):
            time.sleep(1)
    else:
        raise SystemExit("no lab channel on KILN_LAB_PORT")
    bot = lb.spawn(bot_name)
    bot.ready()
    ww(bot, "safe")  # creatures at --far kill the bot, and a dead bot cannot be teleported back
    time.sleep(3)
    return lb, bot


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


# Where to look for a plant to remove, as (dx, dz, radius) from --at, tried in order.
TREE_SPOTS = {
    "base": ((0, 0, 18), (-8, 8, 18), (-8, -8, 18), (8, 8, 18)),
    "near-kept": ((48, 0, 30), (48, -14, 30), (40, 20, 30)),
    "far": ((-24, 70, 24), (-30, -14, 24), (-32, 40, 30)),
    "gamesave": ((48, 48, 30), (30, 64, 30), (-16, 70, 30), (-32, 40, 30)),
    "released": ((8, 48, 30), (-8, 64, 30), (24, 64, 30), (-32, 40, 30)),
}
UNDO_SPOTS = {
    "undo": ((-24, 34, 32), (30, 64, 40), (0, 0, 100)),
    "undo-base": TREE_SPOTS["base"] + ((0, 0, 28),),
}


def read_tree(bot, place):
    got = ww(bot, f"tree-read {place}")
    said = dict(re.findall(r"(\w+)=(\w+)", got))
    read = {"stands": said["stands"] == "True", "other": said["other"] == "True",
            "there": int(said["there"]), "around": int(said["around"])}
    if place in UNDO_SPOTS:
        read.update({k: int(said[k]) for k in ("matches", "baked", "copies")})
    return read


def read_trees(bot, tag, plants):
    reads = {}
    for place, t in plants.items():
        go(bot, round(t["x"]) + 3, round(t["z"]) + 3)
        time.sleep(8)
        reads[place] = read_tree(bot, place)
    say(f"trees {tag}:", json.dumps(reads))
    return reads


def read_sites(bot, tag):
    ww(bot, f"sites-read {tag}", wait=120)
    src = os.path.join(lab, f"kiln/data/water-wake-test/sites-{tag}.json")
    if not os.path.exists(src):
        raise SystemExit(f"missing {src}")
    shutil.copy(src, os.path.join(out_dir, f"sites-{tag}.json"))
    with open(src, encoding="utf-8") as f:
        data = json.load(f)
    say(f"sites {tag}:", json.dumps(data))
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


# ---- Phase 1: create combined sites in one 256 m SceneChunk --------------------------------------------------------
lb, bot = connect_bot()
ww(bot, "sites-clear")

ax, az = a.at[0], a.at[1]
# All four sites sit inside [ax+6.5 .. ax+53] x [az-6 .. az+54] (one 256 m SceneChunk on both 0- and 128-aligned grids
# for default --at 3760 1434). The Flame Altar has half-extent 20 m; kept (+48, 0), gamesave (+48, +48), and released
# (+8, +48) each sit >= 22 m outside the base and share no 16 m Kiln chunk with each other or with the base.
go(bot, ax, az)
if not a.no_base:
    ww(bot, f"base {ax} {az}")
    time.sleep(2)

go(bot, ax + 8, az)
ww(bot, f"site base {ax + 8} {az} base")

go(bot, ax + 48, az)
ww(bot, f"site kept {ax + 48} {az} keep")

go(bot, ax + 48, az + 48)
ww(bot, f"site gamesave {ax + 48} {az + 48} gamesave")

if not a.no_released:
    go(bot, ax + 8, az + 48)
    ww(bot, f"site released {ax + 8} {az + 48} keep")

time.sleep(3)
before = read_sites(bot, "before")

if not a.no_released:
    ww(bot, "release-site released")

trees, tree_reads = {}, {}
undo_trees, undo_reads = {}, {}
if a.trees:
    ww(bot, "trees-clear")
    tree_reads["removed"] = {}
    undo_reads = {"removed": {}, "undone": {}}
    for place, spots in {**TREE_SPOTS, **UNDO_SPOTS}.items():
        for dx, dz, r in spots:
            go(bot, ax + dx, az + dz)
            time.sleep(6)
            got = ww(bot, f"tree {place} {ax + dx} {az + dz} {r} {ax} {az}", must=False)
            if got:
                break
        else:
            raise SystemExit(f"no natural tree or bush to remove for {place}")
        said = dict(re.findall(r"(\w+)=(\S+)", got))
        target = {"x": float(said["x"]), "y": float(said["y"]), "z": float(said["z"]),
                  "name": said["name"], "other": said["other"]}
        if place == "released":
            ww(bot, "release-tree released")
        time.sleep(2)
        removed = read_tree(bot, place)
        if place in UNDO_SPOTS:
            undo_trees[place] = {**target, "family": said["family"]}
            undo_reads["removed"][place] = removed
            ww(bot, f"undo-tree {place}")
            time.sleep(2)
            undo_reads["undone"][place] = read_tree(bot, place)
        else:
            trees[place] = target
            tree_reads["removed"][place] = removed
    say("trees removed:", json.dumps(tree_reads["removed"]))
    say("trees undo:", json.dumps(undo_reads))

# ---- Phase 2: shorten reset timer (unless 1800 s), stay ONLINE far away, return and read live voxels + water -------
if a.reset != 1800:
    ww(bot, f"reset {a.reset}")
else:
    say("leaving the game's own 1800 s SceneChunk reset timer untouched")

go(bot, *a.far)
total_wait = a.reset + a.away
say(f"staying online at far ({a.far[0]:.0f}, {a.far[1]:.0f}) for {total_wait:.0f} s (reset {a.reset:.0f} s + away {a.away:.0f} s)")
left = time.time()
deadline = left + total_wait
last_ping = left
progress_step = 120.0 if total_wait >= 600.0 else 30.0
next_progress = left + progress_step
while time.time() < deadline:
    now = time.time()
    if now - last_ping >= 15.0:
        bot.info()
        last_ping = now
    if now >= next_progress:
        say(f"away online: {now - left:.0f} / {total_wait:.0f} s")
        next_progress = now + progress_step
    time.sleep(min(2.0, max(0.1, deadline - time.time())))

go(bot, ax + 30, az + 16)
time.sleep(8)
after = read_sites(bot, "after")
if a.trees:
    tree_reads["after"] = read_trees(bot, "after", trees)
    undo_reads["after"] = read_trees(bot, "undo after", undo_trees)

# ---- Phase 3: save world, restart server, return and read live voxels + water again --------------------------------
save_start = size()
bot.leave()
rev = wait_save(save_start)

restart()
lb, bot = connect_bot()
go(bot, ax + 30, az + 16)
time.sleep(8)
restarted = read_sites(bot, "restarted")
if a.trees:
    tree_reads["restarted"] = read_trees(bot, "restarted", trees)
    undo_reads["restarted"] = read_trees(bot, "undo restarted", undo_trees)
bot.leave()


# ---- Table and verdicts --------------------------------------------------------------------------------------------
def fmt_water(r):
    v = r.get("Water")
    return "unread" if v is None else f"{v:.1f}"


def fmt_count(r, key, total_key, extra=None):
    v = r.get(key)
    tot = r.get(total_key, 0)
    if v is None:
        return "unread"
    s = f"{v}/{tot}"
    if extra:
        s += f" ({extra})"
    return s


rows = []
for site in SITES:
    b0, a0, r0 = before[site], after[site], restarted[site]
    rows.append((site, "water", fmt_water(b0), fmt_water(a0), fmt_water(r0)))
    rows.append((site, "pit", fmt_count(b0, "PitAir", "PitTotal"), fmt_count(a0, "PitAir", "PitTotal"), fmt_count(r0, "PitAir", "PitTotal")))
    rows.append((site, "mound", fmt_count(b0, "MoundSolid", "MoundTotal"), fmt_count(a0, "MoundSolid", "MoundTotal"), fmt_count(r0, "MoundSolid", "MoundTotal")))
    rows.append((
        site,
        "block",
        fmt_count(b0, "BlockCells", "BlockTotal", b0.get("BlockAt")),
        fmt_count(a0, "BlockCells", "BlockTotal", a0.get("BlockAt")),
        fmt_count(r0, "BlockCells", "BlockTotal", r0.get("BlockAt")),
    ))

headers = ("site", "kind", "before", "after reset", "after restart")
widths = [max(len(h), *(len(row[i]) for row in rows)) for i, h in enumerate(headers)]
fmt = "  ".join(f"{{:<{w}}}" for w in widths)
say("TABLE:")
say(fmt.format(*headers))
say("  ".join("-" * w for w in widths))
for row in rows:
    say(fmt.format(*row))


def judge_discrete(key):
    def present(stage, site):
        bval, val = before[site].get(key), stage[site].get(key)
        return bval is not None and bval > 0 and val is not None and (val / bval) >= a.min_frac

    def gone(stage, site):
        bval, val = before[site].get(key), stage[site].get(key)
        return bval is not None and bval > 0 and val is not None and (val / bval) <= 0.1

    if not all(present(before, s) for s in SITES):
        return "setup failed"
    if not gone(after, "gamesave"):
        return "no reset seen"
    if not (present(after, "base") and present(restarted, "base")):
        return "base lost"
    if not gone(restarted, "gamesave"):
        return "gamesave returned"
    if "released" in SITES:
        if not gone(after, "released"):
            return "released not lost"
        if not gone(restarted, "released"):
            return "released returned"
    if present(after, "kept") and present(restarted, "kept"):
        return "kept"
    if gone(after, "kept") and gone(restarted, "kept"):
        return "lost"
    if present(after, "kept") and not present(restarted, "kept"):
        return "lost on restart"
    return "partial"


def judge_water():
    def wet(stage, site):
        v = stage[site].get("Water")
        return v is not None and v >= a.min_water

    def dry(stage, site):
        v = stage[site].get("Water")
        return v is not None and v <= 0.05

    if not all(wet(before, s) for s in SITES):
        return "setup failed"
    if not dry(after, "gamesave"):
        return "no reset seen"
    if not (wet(after, "base") and wet(restarted, "base")):
        return "base lost"
    if not dry(restarted, "gamesave"):
        return "gamesave returned"
    if "released" in SITES:
        if not dry(after, "released"):
            return "released not lost"
        if not dry(restarted, "released"):
            return "released returned"
    if wet(after, "kept") and wet(restarted, "kept"):
        return "kept"
    if dry(after, "kept") and dry(restarted, "kept"):
        return "lost"
    if wet(after, "kept") and not wet(restarted, "kept"):
        return "lost on restart"
    return "partial"


pit_v = judge_discrete("PitAir")
mound_v = judge_discrete("MoundSolid")
terrain_v = pit_v if pit_v == mound_v else f"split (pit={pit_v}, mound={mound_v})"
blocks_v = judge_discrete("BlockCells")
water_v = judge_water()

verdicts = {"terrain": terrain_v, "blocks": blocks_v, "water": water_v}
say(f"RESULT terrain {terrain_v} (pit={pit_v}, mound={mound_v})")
say(f"RESULT blocks {blocks_v}")
say(f"RESULT water {water_v}")


def judge_tree(place):
    removed, gone, back = (tree_reads[t][place] for t in ("removed", "after", "restarted"))
    if removed["stands"]:
        return "not removed"
    if not (removed["other"] and gone["other"] and back["other"]):
        return "unreadable"  # the untouched plant beside it was not seen either
    if gone["stands"]:
        return "lost" if back["stands"] else "lost then vanished"
    return "lost on restart" if back["stands"] else "kept"


def judge_trees_overall(tv):
    if any(v in ("not removed", "unreadable", "lost then vanished") for v in tv.values()):
        return "setup failed"
    if tv.get("base") != "kept":
        return "base lost"
    if tv.get("gamesave") != "lost":
        return "gamesave not lost"
    if tv.get("released") != "lost":
        return "released not lost"
    nk, fr = tv.get("near-kept"), tv.get("far")
    if nk == "kept" and fr == "kept":
        return "kept"
    if nk == "lost" and fr == "lost":
        return "lost"
    if nk == "lost on restart" or fr == "lost on restart":
        return "lost on restart"
    return "partial"


tree_verdicts, undo_verdicts = {}, {}
if a.trees:
    say("TREES (kept = the removal held, the plant stayed gone; lost = the game put it back):")
    say(f"{'place':<10} {'removed plant':<44} {'removed':<8} {'after reset':<12} {'after restart':<13} {'other':<8}")
    for place, t in trees.items():
        now = {tag: "stands" if tree_reads[tag][place]["stands"] else "gone" for tag in tree_reads}
        other_ok = all(tree_reads[tag][place]["other"] for tag in ("removed", "after", "restarted"))
        say(f"{place:<10} {t['name']:<44} {now['removed']:<8} {now['after']:<12} {now['restarted']:<13} {'ok' if other_ok else 'MISSING':<8}")
    for place in trees:
        tree_verdicts[place] = judge_tree(place)
        say(f"RESULT trees {tree_verdicts[place]} ({place})")
    trees_v = judge_trees_overall(tree_verdicts)
    verdicts["trees"] = trees_v
    say(f"RESULT trees {trees_v} ({', '.join(f'{p}={tree_verdicts[p]}' for p in trees)})")

    stages = ("removed", "undone", "after", "restarted")
    for place in UNDO_SPOTS:
        counts = [undo_reads[tag][place]["matches"] for tag in stages]
        other_ok = all(undo_reads[tag][place]["other"] for tag in stages)
        allowed = (0, 1) if place == "undo" else (1,)
        undo_verdicts[place] = other_ok and counts[:2] == [0, 1] and all(n in allowed for n in counts[2:])
        say(f"RESULT undo {'ok' if undo_verdicts[place] else 'failed'} ({place}) "
            f"removed={counts[0]} undone={counts[1]} after={counts[2]} restarted={counts[3]} "
            f"other={'ok' if other_ok else 'MISSING'}")

summary = {
    "at": list(a.at),
    "far": list(a.far),
    "reset_s": a.reset,
    "away_s": a.away,
    "saved_rev": rev,
    "verdicts": verdicts,
    "pit_verdict": pit_v,
    "mound_verdict": mound_v,
    "before": before,
    "after": after,
    "restarted": restarted,
    "trees": {"plants": trees, "reads": tree_reads, "verdicts": tree_verdicts},
}
if a.trees:
    summary["trees"]["undo"] = {"plants": undo_trees, "reads": undo_reads, "verdicts": undo_verdicts}
with open(os.path.join(out_dir, "world-reset-result.json"), "w", encoding="utf-8") as f:
    json.dump(summary, f, indent=2)

ok = all(v in ("kept", "lost") for v in verdicts.values()) and all(undo_verdicts.values())
if a.expect:
    if "*" in a.expect:
        want = {k: a.expect["*"] for k in verdicts}
    else:
        want = a.expect
    ok = ok and all(verdicts.get(k) == v for k, v in want.items())
sys.exit(0 if ok else 1)
