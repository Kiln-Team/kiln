#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Tests for tools/release/archive_releases.py."""
from __future__ import annotations

import json
import os
import sys
import tempfile
import unittest
from unittest import mock
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import archive_releases as ar  # noqa: E402


def write_file(path: Path, data: bytes | str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    if isinstance(data, str):
        path.write_text(data, encoding="utf-8")
    else:
        path.write_bytes(data)


def mark_published(state_dir: Path, version: str, *, undone: bool = False) -> None:
    d = state_dir / version
    d.mkdir(parents=True, exist_ok=True)
    lines = [
        {"schema": 1, "t": "2026-12-29T00:00:00Z", "ev": "public", "receipt": "a" * 64},
    ]
    lines.append({"schema": 1, "t": "2026-12-29T00:01:00Z", "ev": "finished", "receipt": "a" * 64})
    if undone:
        lines.append({"schema": 1, "t": "2026-12-29T01:00:00Z", "ev": "undo", "reason": "rolled back"})
    (d / "ledger.jsonl").write_text("\n".join(json.dumps(x) for x in lines) + "\n", encoding="utf-8")


class ArchiveReleasesTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix="kiln-archive-")
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.source = self.root / "built"
        self.state = self.root / "state"
        self.symbols = self.root / "symbols"
        self.dest = self.root / "archive"
        for d in (self.source, self.state, self.symbols, self.dest):
            d.mkdir()

    def make_release(self, version: str, *, published: bool = True, undone: bool = False) -> Path:
        folder = self.source / version
        write_file(folder / "release/README.txt", f"Kiln {version}\n")
        write_file(folder / "release/bin.dat", f"payload-{version}".encode() * 100)
        write_file(folder / "symbols/kiln.debug", f"sym-{version}".encode())
        os.symlink("README.txt", folder / "release/LATEST.txt")
        if published:
            mark_published(self.state, version, undone=undone)
        return folder

    def test_public_without_finished_is_not_published(self):
        self.make_release("1.0.0")
        self.make_release("1.0.1")
        ledger = self.state / "1.0.0/ledger.jsonl"
        ledger.write_text(ledger.read_text().splitlines()[0] + "\n")
        self.assertFalse(ar.is_published(self.state, "1.0.0"))

    def test_work_lock_is_held_for_copy_and_source_is_checked_again(self):
        src = self.make_release("1.0.0")
        self.make_release("1.0.1")
        copy = ar.copy_and_verify_local
        def change(src, dst):
            self.assertTrue(ar.work_lock_held(self.state, "1.0.0"))
            result = copy(src, dst)
            write_file(src / "late.debug", b"late")
            return result
        with mock.patch.object(ar, "copy_and_verify_local", change), self.assertRaises(ar.ArchiveError):
            ar.run_archive(self.source, self.state, dest=self.dest, go=True)
        self.assertTrue((src / "late.debug").exists())

    def test_no_overlapping_archives_or_state_removal(self):
        src = self.make_release("1.0.0")
        self.make_release("1.0.1")
        for dest in (self.source, src / "archive", self.state):
            with self.subTest(dest=dest), self.assertRaises(ar.ArchiveError):
                ar.run_archive(self.source, self.state, dest=dest, go=True)
        self.assertTrue((src / "release/bin.dat").exists())

    def test_interrupted_removal_never_leaves_a_partial_release(self):
        src = self.make_release("1.0.0")
        self.make_release("1.0.1")
        (src / "latest-symbols").symlink_to("symbols")
        for f in ("receipt/receipt.json", "sign-off.txt"):
            write_file(self.state / "1.0.0" / f, b"kept")
        with mock.patch.object(ar.shutil, "rmtree", side_effect=KeyboardInterrupt), self.assertRaises(KeyboardInterrupt):
            ar.run_archive(self.source, self.state, dest=self.dest, go=True)
        self.assertFalse(src.exists())
        self.assertTrue((self.source / "1.0.0.archived.txt").exists())
        self.assertEqual("symbols", os.readlink(self.dest / "1.0.0/latest-symbols"))
        for f in ("receipt/receipt.json", "sign-off.txt"):
            self.assertEqual(b"kept", (self.state / "1.0.0" / f).read_bytes())

    def test_success_without_matching_files_keeps_original(self):
        src = self.make_release("1.0.0")
        self.make_release("1.0.1")
        with mock.patch.object(ar.subprocess, "run", return_value=ar.subprocess.CompletedProcess([], 0, "", "")):
            with self.assertRaises(ar.ArchiveError):
                ar.run_archive(self.source, self.state, rclone_dest="remote:/archive", go=True)
        self.assertTrue(src.exists())

    def test_release_line_grouping(self):
        self.assertEqual("0.2.0-dev.33", ar.release_line("0.2.0-dev.33.42"))
        self.assertEqual("0.2.0-dev.33", ar.release_line("0.2.0-dev.33.44"))
        self.assertEqual("0.2.0-dev.34", ar.release_line("0.2.0-dev.34"))
        self.assertEqual("1.0.0-beta", ar.release_line("1.0.0-beta.1"))
        self.assertEqual("1.0.0-beta", ar.release_line("1.0.0-beta.3"))
        self.assertEqual("1.0", ar.release_line("1.0.0"))
        self.assertEqual("1.0", ar.release_line("1.0.2"))

    def test_keeps_newest_published_per_line_and_skips_unpublished(self):
        self.make_release("0.2.0-dev.33.42", published=True)
        self.make_release("0.2.0-dev.33.43", published=True)
        self.make_release("0.2.0-dev.33.44", published=True)
        self.make_release("0.2.0-dev.33.45", published=False)
        self.make_release("1.0.0-beta.1", published=True)
        self.make_release("1.0.0-beta.2", published=True)
        self.make_release("1.0.0-beta.3", published=True, undone=True)
        (self.source / "not-a-version").mkdir()

        plan = ar.plan_archive(self.source, self.state)
        self.assertEqual({"0.2.0-dev.33": "0.2.0-dev.33.44", "1.0.0-beta": "1.0.0-beta.2"}, plan["keep_newest"])
        self.assertEqual(["0.2.0-dev.33.42", "0.2.0-dev.33.43", "1.0.0-beta.1"], [x["version"] for x in plan["archive"]])
        self.assertEqual(["0.2.0-dev.33.45", "1.0.0-beta.3"], plan["skip_unpublished"])

    def test_dry_run_changes_nothing_and_go_verifies_and_writes_notes(self):
        self.make_release("0.2.0-dev.33.43", published=True)
        self.make_release("0.2.0-dev.33.44", published=True)
        write_file(self.symbols / "0.2.0-dev.33.43-abc123/kiln.debug", b"sym")

        dry = ar.run_archive(self.source, self.state, symbols_dir=self.symbols, dest=self.dest, go=False)
        self.assertEqual(["0.2.0-dev.33.43"], [x["version"] for x in dry["archive"]])
        self.assertTrue((self.source / "0.2.0-dev.33.43").is_dir())
        self.assertFalse((self.dest / "0.2.0-dev.33.43").exists())

        done = ar.run_archive(self.source, self.state, symbols_dir=self.symbols, dest=self.dest, go=True)
        self.assertEqual(["0.2.0-dev.33.43"], [x["version"] for x in done["archived"]])
        self.assertFalse((self.source / "0.2.0-dev.33.43").exists())
        self.assertTrue((self.source / "0.2.0-dev.33.44").is_dir())
        self.assertTrue((self.dest / "0.2.0-dev.33.43/ARCHIVED-MANIFEST.sha256").is_file())
        self.assertEqual("README.txt", os.readlink(self.dest / "0.2.0-dev.33.43/release/LATEST.txt"))

        stub = (self.source / "0.2.0-dev.33.43.archived.txt").read_text(encoding="utf-8")
        self.assertIn(str(self.dest / "0.2.0-dev.33.43"), stub)
        self.assertIn("0.2.0-dev.33.43-abc123", stub)
        self.assertIn(f"{self.dest / '0.2.0-dev.33.43'}/symbols", stub)
        self.assertIn("0.2.0-dev.33.43", (self.source / "ARCHIVED.md").read_text(encoding="utf-8"))
        self.assertIn("0.2.0-dev.33.43", (self.symbols / "ARCHIVED.md").read_text(encoding="utf-8"))

    def test_failed_verification_keeps_local_copy(self):
        self.make_release("0.2.0-dev.33.43", published=True)
        self.make_release("0.2.0-dev.33.44", published=True)
        fake_rclone = self.root / "fake-rclone"
        fake_rclone.write_text(
            "#!/bin/sh\n"
            "if [ \"$1\" = copy ]; then exit 0; fi\n"
            "if [ \"$1\" = check ]; then echo '1 differences found' >&2; exit 1; fi\n"
            "exit 2\n",
            encoding="utf-8",
        )
        fake_rclone.chmod(0o755)
        with self.assertRaisesRegex(ar.ArchiveError, "byte check failed"):
            ar.run_archive(self.source, self.state, rclone_dest="storage:/data/builds/kiln-releases",
                           rclone_bin=str(fake_rclone), go=True)
        self.assertTrue((self.source / "0.2.0-dev.33.43/release/README.txt").is_file())
        self.assertFalse((self.source / "0.2.0-dev.33.43.archived.txt").exists())

    def test_rclone_mode_succeeds_when_copy_and_check_pass(self):
        self.make_release("0.2.0-dev.33.43", published=True)
        self.make_release("0.2.0-dev.33.44", published=True)
        log = self.root / "rclone.log"
        fake_rclone = self.root / "fake-rclone-ok"
        fake_rclone.write_text(f"""#!/bin/sh
echo "$@" >> {log}
if [ "$1" = check ]; then
  printf '%s\\n' release/README.txt release/bin.dat symbols/kiln.debug release/LATEST.txt.rclonelink
fi
exit 0
""", encoding="utf-8")
        fake_rclone.chmod(0o755)
        done = ar.run_archive(self.source, self.state, symbols_dir=self.symbols,
                              rclone_dest="remote:/archive/kiln-releases",
                              rclone_config="/tmp/rclone-test.conf", rclone_bin=str(fake_rclone), go=True)
        self.assertEqual(["0.2.0-dev.33.43"], [x["version"] for x in done["archived"]])
        self.assertFalse((self.source / "0.2.0-dev.33.43").exists())
        calls = log.read_text(encoding="utf-8").splitlines()
        self.assertEqual(2, len(calls))
        self.assertTrue(all("--links" in c for c in calls))
        self.assertIn("--match -", calls[1])
        self.assertIn("copy --config=/tmp/rclone-test.conf", calls[0])
        self.assertIn("check --download --config=/tmp/rclone-test.conf", calls[1])


if __name__ == "__main__":
    unittest.main()
