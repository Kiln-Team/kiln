# SPDX-License-Identifier: MIT
import math

from lab import seen


def rollback(record, restore, keep, restored_again, kept_again):
    j = seen.Facts()
    for r, changed, after in ((restore, 0, restored_again), (keep, 1, kept_again)):
        j.same("first cell", r["a"], r["oldA"])
        j.same("second cell", r["b"], r["other"] if changed else r["oldB"])
        j.same("restored", r["restored"], 2 - changed)
        j.same("kept", r["kept"], changed)
        j.same("journal entries", r["journal"], 0)
        j.same("grouped chest removed", r["removed"], 1)
        j.same("chests after rollback", r["chests"], 0)
        j.same("chests after restart", after["chests"], 0)
        j.same("first cell after restart", after["a"], r["a"])
        j.same("second cell after restart", after["b"], r["b"])
    return j


def heard(record, noise):
    j = seen.Facts()
    for field in ("latest", "source", "self", "outside", "farReacted"):
        j.same(field, noise.get(field, seen.MISSING), field in ("latest", "source"))
    quiet = noise.get("quietError")
    j.fact(f"quiet noise position error {quiet}", quiet is not None and quiet <= 0.5)
    distance = noise.get("distance")
    j.fact(f"noise position error {distance}", distance is not None and distance <= 0.5)
    states = noise.get("states", [])
    j.fact(f"noise reaction {states}", any(any(word in s for word in ("NoiseHeard", "ReactToNoise", "Investigate"))
                                         for s in states))
    return j


def orbit(record):
    j = seen.Facts()
    samples = seen.of(seen.records(record.log(1), "field-lab"), "TURN")
    if len(samples) != 20 or not all(isinstance(t, dict) for t in samples):
        j.fact(f"incomplete flight series ({len(samples)} of 20)", None)
        return j
    j.same("sample order", [t["i"] for t in samples], list(range(20)))
    j.fact("took off by the second sample", any(t["flying"] for t in samples[:2]))
    j.fact("held fire for all samples", all(t["ok"] and t["mine"] and t["hold"] and t["hits"] == 0 and
                                           t["life"] is not None and t["hp"] == t["life"] > 0 for t in samples))
    settled = [t for t in samples[-10:] if t["phase"] == "Circling" and t["flying"] and
               abs(t["radius"] - 40) <= 8 and abs(t["height"] - 25) <= 8]
    j.fact(f"{len(settled)} of last 10 samples near the ordered circle", len(settled) >= 5)
    # Left turns from +x towards +z. The dragon flies about 30 m each second, or 0.75 radians at 40 m.
    # Count signed turns between successive samples so a crossing of -pi and a reversal both count correctly.
    angles = [math.atan2(t["z"], t["x"]) for t in samples[3:]]
    turns = [math.remainder(b - a, math.tau) for a, b in zip(angles, angles[1:])]
    total = sum(turns)
    expected = len(turns) * 30 / 40
    j.fact(f"left turn of {total:.2f} radians in {len(turns)} s, expected about {expected:.2f}",
           0.75 * expected <= total <= 1.25 * expected)
    j.fact(f"kept turning left, smallest one-second turn {min(turns):.2f} radians", min(turns) > 0.25)
    return j
