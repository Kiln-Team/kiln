#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Sigdb check for the game's Esc-menu Hide HUD toggle (@ui/PlayStateUi.hide_hud):

  - @ui/PlayStateUi.hide_hud captures ui/data.options_rev, ui/data.options and ui/options.hide_hud;
  - none are hard-coded values and none are required inputs of any feature (a missing build keeps ui.screens on);
  - both game.cpp and ui_map_canvas.cpp read all three constants;
  - on every static client exe passed with --exe (read as a file, never launched): the probe matches uniquely,
    captures the build's expected offsets, and breaking the probe holds zero features.
"""
import argparse
import copy
import re
import sys
from pathlib import Path

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[4]
sys.path.insert(0, str(ROOT / "tools/sigport"))
from peimg import Image  # noqa: E402
from sides import merged  # noqa: E402
from sigdb_check import Resolver  # noqa: E402

PROBE = "@ui/PlayStateUi.hide_hud"
CONSTANTS = ("ui/data.options_rev", "ui/data.options", "ui/options.hide_hud")
EXPECTED_BY_BUILD = {
    "client-26430625": (0x33AA8, 0x336B0, 0x2D0),
    "client-27054636": (0x340E8, 0x33CF0, 0x2D0),
    "client-27063612": (0x340E8, 0x33CF0, 0x2D0),
    "client-27093864": (0x340E8, 0x33CF0, 0x2D0),
    "client-27234833": (0x340E8, 0x33CF0, 0x2D0),
    "client-27410447": (0x340E8, 0x33CF0, 0x2D0),
}


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--exe", type=Path, action="append", default=[], help="a static client exe copy (repeat)")
    args = parser.parse_args()
    doc = merged(ROOT / "sigdb/symbols/client.json")
    checks = 0

    assert PROBE in doc["symbols"], f"missing probe {PROBE}"
    users = sorted(f for f, d in doc["features"].items() if PROBE in d.get("symbols", []))
    assert users == [], f"{PROBE} must be optional (not a feature input), got {users}"
    checks += 2

    for name in CONSTANTS:
        assert name in doc["constants"], f"missing constant {name}"
        assert "value" not in doc["constants"][name], f"{name} must be captured, not hard-coded"
        c_users = sorted(f for f, d in doc["features"].items() if name in d.get("constants", []))
        assert c_users == [], f"{name} must be optional (not a feature input), got {c_users}"
        checks += 3

    for rel in ("native/services/ui/hide_hud.h", "native/core/src/services/ui_map_canvas.cpp"):
        text = (ROOT / rel).read_text(encoding="utf-8")
        found = set(re.findall(r'"(ui/(?:data\.options_rev|data\.options|options\.hide_hud))"', text))
        assert found == set(CONSTANTS), f"{rel} reads {sorted(found)}, expected {sorted(CONSTANTS)}"
        checks += 1

    for exe in args.exe:
        label = exe.parent.name
        image = Image(exe)
        symbols, constants, features = Resolver(image, doc).run()
        assert features["ui.screens"], f"{label}: ui.screens off"
        assert symbols[PROBE]["ok"], f"{label}: {PROBE} did not resolve: {symbols[PROBE]}"
        vals = tuple(constants[n]["value"] for n in CONSTANTS if constants.get(n, {}).get("ok"))
        assert len(vals) == 3, f"{label}: missing captured constants: {[constants.get(n) for n in CONSTANTS]}"
        if label in EXPECTED_BY_BUILD:
            assert vals == EXPECTED_BY_BUILD[label], f"{label}: got {[hex(v) for v in vals]}, expected {[hex(v) for v in EXPECTED_BY_BUILD[label]]}"
        else:
            assert vals[0] > 0 and vals[1] > 0 and vals[2] > 0 and vals[0] != vals[1], f"{label}: implausible offsets {vals}"
        checks += 4

        broken = copy.deepcopy(doc)
        for strat in broken["symbols"][PROBE]["find"]:
            strat["pattern"] = "DE AD BE EF 11 22 33 44 55 66 77 88"
        b_syms, b_consts, b_feats = Resolver(image, broken).run()
        assert not b_syms[PROBE]["ok"], f"{label}: broken probe still matched"
        for name in CONSTANTS:
            assert not b_consts.get(name, {}).get("ok"), f"{label}: {name} still resolved without {PROBE}"
        moved = sorted(f for f in features if b_feats.get(f) != features[f])
        assert moved == [], f"{label}: breaking optional {PROBE} changed features {moved}"
        checks += 5
        print(f"PASS {label}: {PROBE} -> rev={vals[0]:#x} opts={vals[1]:#x} hide_hud={vals[2]:#x}; missing probe holds 0 features", flush=True)

    print(f"hud_hidden_sigdb_test: {checks} checks passed across {len(args.exe)} static exe(s)")


if __name__ == "__main__":
    main()
