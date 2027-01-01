#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Ends a lab run with an error when a test mod's check fails. `--wait-log` alone ends with 0 once the mod says it is done,
whatever it found. For the test mods that have no script of their own, as a driver of `tools/run lab`:

    tools/run lab <worktree> --build --name <lab> --mod mods/tests/world-switch-test \\
        -- python3 mods/tests/lab_checks.py 'world-switch-test done:'

The argument is a regular expression for the mod's last line in kiln.log, as for `--wait-log`. Only lines that mods log are
judged: PASS and FAIL lines, and a summary's count ("3 FAIL", "3 failed", "fail=3").
Exit code: 0 all passed; 1 a check failed, or no check passed; 2 the last line never came.
"""
import argparse
import os
import re
import subprocess
import sys
import time
from pathlib import Path

MOD = re.compile(r"\[mod:[^\]]+\] (.*)")
COUNT = re.compile(r"\b(\d+) (?:FAIL|failed)\b|\bfail=(\d+)\b")
MARK = re.compile(r"(?:^|[:\s\[])(PASS|FAIL)(?:ED)?(?=$|[:\s\]])")


def judge(text):
    """(passed, failed, the lines to show) of a kiln.log."""
    passed, failed, shown = 0, 0, []
    for line in text.splitlines():
        said = MOD.search(line)
        if not said:
            continue
        said = said[1]
        count = COUNT.search(said)
        if count:
            failed_here = int(count[1] or count[2]) > 0
            # a summary's failures that no FAIL line named
            failed += failed_here and not failed
            shown.append(said)
        elif mark := MARK.search(said):
            failed += mark[1] == "FAIL"
            passed += mark[1] == "PASS"
            shown.append(said)
    return passed, failed, shown


def server_runs():
    ctl = os.environ.get("KILN_LAB_CTL")
    if not ctl:
        return True
    try:
        return bool(subprocess.run([ctl, "pid"], capture_output=True, text=True).stdout.strip())
    except OSError:
        return True  # no way to ask here: the time limit ends it


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("done", help="regular expression for the mod's last line")
    ap.add_argument("--timeout", type=float, default=600, help="seconds to wait for it (default 600)")
    args = ap.parse_args(argv)
    done = re.compile(args.done)
    log = Path(os.environ["KILN_LAB_DIR"]) / "kiln/logs/kiln.log"
    end = time.monotonic() + args.timeout
    while True:
        alive = server_runs()
        text = log.read_text(encoding="utf-8", errors="replace") if log.is_file() else ""
        finished = done.search(text) is not None
        if finished or not alive or time.monotonic() >= end:
            break
        time.sleep(2)
    passed, failed, shown = judge(text)
    for said in shown:
        print(said[:400])
    if not finished:
        why = "the server stopped" if not alive else f"{args.timeout:g} s passed"
        print(f"RESULT incomplete: {why} before kiln.log said /{args.done}/")
        return 2
    ok = passed > 0 and failed == 0
    print(f"RESULT {'passed' if ok else 'failed'}: {passed} PASS lines, {failed} FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
