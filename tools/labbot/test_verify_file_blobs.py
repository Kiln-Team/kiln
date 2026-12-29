#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Offline checks with synthetic tiles, log lines and stop events. No lab or game."""
from pathlib import Path
import sys
import tomllib
import unittest

here = Path(__file__).resolve().parent
sys.path[:0] = [str(here), str(here.parent / "pipe")]
import verify_file_blobs as probe
from lab import expect, judge


class FileBlobs(unittest.TestCase):
    def test_override_differs_at_the_measured_cell(self):
        tile = probe.voxeltile.TileCells.empty(3, 2)
        tile.set(11, 17, 13, 0x21)
        tile.set(3, 17, 5, 0x1234)
        raw = tile.to_bytes()
        changed = probe.swap_column(raw, 11, 13)
        self.assertEqual(len(raw), len(changed))
        read = probe.voxeltile.TileCells.from_bytes(changed)
        self.assertEqual(read.get(11, 17, 13), 0x1234)
        self.assertEqual(read.get(3, 17, 5), 0x21)
        self.assertIsNone(probe.swap_column(probe.voxeltile.empty_tile(2, 2), 0, 0))

    def test_prefetch_cannot_satisfy_the_reload(self):
        marker = "answered a game read from a mod file"
        start = f"{probe.MOD}: PASS world running"
        self.assertFalse(probe.read_after_reload(marker + "\n" + start, marker))
        self.assertFalse(probe.read_after_reload(start, marker))
        self.assertTrue(probe.read_after_reload(start + "\n" + marker, marker))

    def test_exit_zero_alone_is_insufficient(self):
        scenario = here.parents[1] / "labs/assets.file-blobs/scenario.toml"
        facts = tomllib.loads(scenario.read_text())["fact"]
        rule = expect.parse(next(row["expect"] for row in facts if "server.ended" in row["expect"]))
        for how, code, passed in (("itself", 0, False), ("forced", 0, False), ("stop", 1, False), ("stop", 0, True)):
            record = judge.Record()
            record.add(dict(event="server.ended", how="stop", code=0))
            record.add(dict(event="server.ended", how=how, code=code))
            self.assertIs(expect.value(rule, record.scope()), passed, how)


if __name__ == "__main__":
    unittest.main()
