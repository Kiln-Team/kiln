# SPDX-License-Identifier: MIT
"""Tests for preserving owner/mod-written settings across updates, disable/enable, removal,
crash/error recovery, parked conflicts, older manifests, folder sources, and ShroudForge mods."""

from __future__ import annotations

import errno
import io
import json
import os
import shutil
import tempfile
import unittest
import zipfile
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path
from typing import Any
from unittest import mock

import helpers  # noqa: F401
from helpers import make_env_for_root

from kiln_docker import mods_sync
from test_mods_greeneye import (
    GREENEYE_MOD_DLL,
    _Mods,
    greeneye_files,
    pe_dll,
    universal_files,
    write_tree,
    write_zip,
)


def _capture_logs(fn: Any, *args: Any, **kwargs: Any) -> tuple[Any, str]:
    buf = io.StringIO()
    with redirect_stdout(buf), redirect_stderr(buf):
        res = fn(*args, **kwargs)
    return res, buf.getvalue()


def _sf_files(version: str, ext_doc: dict[str, Any], lua: bytes = b"return {}\n") -> dict[str, bytes]:
    mod_doc = {
        "id": "sf-tweaks",
        "name": "SF Tweaks",
        "version": version,
        "capabilities": ["runtime"],
    }
    return {
        "mod.json": json.dumps(mod_doc).encode(),
        "extended.mod.json": (json.dumps(ext_doc, indent=2) + "\n").encode(),
        "src/mod.lua": lua,
    }


def _bump_mtime(path: Path, delta_ns: int = 10_000_000_000) -> None:
    st = path.stat()
    os.utime(path, ns=(st.st_atime_ns, st.st_mtime_ns + delta_ns))


class SettingsClassificationTests(unittest.TestCase):
    def test_settings_and_protected_file_rules(self) -> None:
        for ext in ("ini", "cfg", "toml", "yaml", "yml", "json", "txt", "dat", "db", "sqlite", "sav", "csv", "log"):
            self.assertTrue(mods_sync.is_settings_file(f"config.{ext}"), ext)
            self.assertTrue(mods_sync.is_settings_file(f"data/sub/FILE.{ext.upper()}"), ext)
        # Nested mod.json is not a top-level manifest (matches engine_mods::is_protected_mod_file)
        self.assertTrue(mods_sync.is_settings_file("data/mod.json"))
        for protected in (
            "mod.json",
            "Mod.JSON",
            "kiln.mod.json",
            "kiln.native.json",
            "native.json",
            "flame.json",
            "pack.toml",
            "init.lua",
            "extended.mod.json",
            "native-plugin.ini",
            "xhl-plugin.json",
            "shroudtopia.json",
            "src/config.json",
            "src/nested/data.ini",
            ".kiln-temp/config.ini",
            "sub/.kiln-library.json",
            "config.ini.kiln-tmp",
            "my.dll.mod",
        ):
            self.assertTrue(mods_sync.is_protected_mod_file(protected), protected)
            self.assertFalse(mods_sync.is_settings_file(protected), protected)
        for non_settings in (
            "deshrouded.dll",
            "voice/song.wav",
            "icon.png",
            "README",
            ".ini",
            ".json",
            "../escape.ini",
            "a\\b.ini",
            "CON.ini",
        ):
            self.assertFalse(mods_sync.is_settings_file(non_settings), non_settings)


class ModSettingsKeepTests(unittest.TestCase):
    def test_universal_zip_update_keeps_mod_written_settings_and_drops_old_files(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            m = _Mods(Path(td))
            v1 = universal_files("deshrouded")
            v1["greeneye/deshrouded/old-asset.wav"] = b"OLD-WAV"
            write_zip(m.mods / "Deshrouded-1.0.7.zip", v1)
            res1 = m.sync()
            self.assertEqual(res1["synced"], ["greeneye/deshrouded"])

            # Mod writes its own settings & runtime files into its placed folder
            unit_dir = m.server / "greeneye" / "deshrouded"
            (unit_dir / "minimap_config.ini").write_text("[map]\nzoom=2.5\n")
            (unit_dir / "data").mkdir()
            (unit_dir / "data" / "looted_chests.ini").write_text("chest1=1\n")
            (unit_dir / "deshrouded.log").write_text("started\n")
            (unit_dir / "runtime-cache.bin").write_bytes(b"\x01\x02\x03")

            # Replace v1 Universal zip with v2 Universal zip (new DLL, new asset, old asset removed)
            (m.mods / "Deshrouded-1.0.7.zip").unlink()
            v2_dll = pe_dll(["GreeneyeModStart"], b"deshrouded-v2")
            v2 = universal_files("deshrouded")
            v2["greeneye/deshrouded/deshrouded.dll"] = v2_dll
            v2["greeneye/deshrouded/new-asset.wav"] = b"NEW-WAV"
            write_zip(m.mods / "Deshrouded-1.0.8.zip", v2)

            res2, logs = _capture_logs(m.sync)
            self.assertEqual(res2["synced"], ["greeneye/deshrouded"])
            self.assertEqual(res2["removed"], [])
            self.assertEqual((unit_dir / "deshrouded.dll").read_bytes(), v2_dll)
            self.assertTrue((unit_dir / "new-asset.wav").is_file())
            self.assertFalse((unit_dir / "old-asset.wav").exists())
            self.assertEqual((unit_dir / "minimap_config.ini").read_text(), "[map]\nzoom=2.5\n")
            self.assertEqual((unit_dir / "data" / "looted_chests.ini").read_text(), "chest1=1\n")
            self.assertEqual((unit_dir / "deshrouded.log").read_text(), "started\n")
            self.assertEqual((unit_dir / "runtime-cache.bin").read_bytes(), b"\x01\x02\x03")
            self.assertFalse((m.state / mods_sync.KEPT_DIR_NAME).exists())
            self.assertIn("greeneye/deshrouded: put back 4 files", logs)
            self.assertIn("mods-kept/greeneye/deshrouded", logs)

    def test_shipped_settings_file_changed_vs_unchanged_and_non_settings_conflict(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            m = _Mods(Path(td))
            v1 = greeneye_files("deshrouded")
            v1["changed.ini"] = b"val=v1\n"
            v1["unchanged.ini"] = b"def=v1\n"
            write_zip(m.mods / "deshrouded.zip", v1, top="deshrouded")
            m.sync()

            unit_dir = m.server / "greeneye" / "deshrouded"
            (unit_dir / "changed.ini").write_bytes(b"val=owner\n")
            # Non-settings file added by owner/mod, which v2 will also ship under the same name
            (unit_dir / "extra.bin").write_bytes(b"owner-bin")

            v2 = greeneye_files("deshrouded")
            v2["deshrouded.dll"] = pe_dll(["GreeneyeModStart"], b"v2")
            v2["changed.ini"] = b"val=v2\n"
            v2["unchanged.ini"] = b"def=v2\n"
            v2["extra.bin"] = b"v2-bin"
            write_zip(m.mods / "deshrouded.zip", v2, top="deshrouded")

            res2, logs = _capture_logs(m.sync)
            self.assertEqual(res2["synced"], ["greeneye/deshrouded"])
            # Changed settings file: owner wins and leaves mods-kept
            self.assertEqual((unit_dir / "changed.ini").read_bytes(), b"val=owner\n")
            kept_dir = m.state / mods_sync.KEPT_DIR_NAME / "greeneye" / "deshrouded"
            self.assertFalse((kept_dir / "changed.ini").exists())
            # Unchanged settings file: new version's default replaces it
            self.assertEqual((unit_dir / "unchanged.ini").read_bytes(), b"def=v2\n")
            self.assertFalse((kept_dir / "unchanged.ini").exists())
            # Non-settings file also shipped by v2: v2 stays, owner's stays in mods-kept
            self.assertEqual((unit_dir / "extra.bin").read_bytes(), b"v2-bin")
            self.assertEqual((kept_dir / "extra.bin").read_bytes(), b"owner-bin")
            self.assertIn("greeneye/deshrouded:", logs)
            self.assertIn("put back 1 file (changed.ini)", logs)
            self.assertIn("kept 1 file (extra.bin)", logs)
            self.assertIn("mods-kept/greeneye/deshrouded", logs)

            # A third version still remembers v2's shipped hash, so owner's changed.ini keeps winning
            v3 = dict(v2)
            v3["deshrouded.dll"] = pe_dll(["GreeneyeModStart"], b"v3")
            v3["changed.ini"] = b"val=v3\n"
            write_zip(m.mods / "deshrouded.zip", v3, top="deshrouded")
            m.sync()
            self.assertEqual((unit_dir / "changed.ini").read_bytes(), b"val=owner\n")

    def test_switch_off_and_on_keeps_and_restores_settings(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            m = _Mods(Path(td))
            v1 = universal_files("deshrouded")
            v1["greeneye/deshrouded/defaults.ini"] = b"speed=1\n"
            v1["greeneye/deshrouded/untouched.ini"] = b"mode=stock\n"
            write_zip(m.mods / "Deshrouded-1.0.7.zip", v1)
            m.sync()

            unit_dir = m.server / "greeneye" / "deshrouded"
            (unit_dir / "defaults.ini").write_bytes(b"speed=5\n")
            (unit_dir / "minimap_config.ini").write_bytes(b"zoom=3\n")

            off, logs_off = _capture_logs(m.change, action="disable", dest="greeneye/deshrouded")
            self.assertTrue(off["ok"], off)
            self.assertFalse(unit_dir.exists())
            kept_dir = m.state / mods_sync.KEPT_DIR_NAME / "greeneye" / "deshrouded"
            self.assertEqual((kept_dir / "defaults.ini").read_bytes(), b"speed=5\n")
            self.assertEqual((kept_dir / "minimap_config.ini").read_bytes(), b"zoom=3\n")
            self.assertFalse((kept_dir / "untouched.ini").exists())
            self.assertIn("greeneye/deshrouded: kept 2 files", logs_off)

            on, logs_on = _capture_logs(m.change, action="enable", dest="greeneye/deshrouded")
            self.assertTrue(on["ok"], on)
            self.assertEqual((unit_dir / "defaults.ini").read_bytes(), b"speed=5\n")
            self.assertEqual((unit_dir / "minimap_config.ini").read_bytes(), b"zoom=3\n")
            self.assertEqual((unit_dir / "untouched.ini").read_bytes(), b"mode=stock\n")
            self.assertFalse((m.state / mods_sync.KEPT_DIR_NAME).exists())
            self.assertIn("greeneye/deshrouded: put back 2 files", logs_on)

    def test_remove_and_put_back_keeps_and_restores_settings(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            m = _Mods(Path(td))
            write_zip(m.mods / "Deshrouded-1.0.7.zip", universal_files("deshrouded"))
            m.sync()

            unit_dir = m.server / "greeneye" / "deshrouded"
            (unit_dir / "settings.toml").write_text("enabled = true\n")
            (unit_dir / "sub").mkdir()
            (unit_dir / "sub" / "world.db").write_bytes(b"SQLITE")

            gone = m.change(action="remove", dest="greeneye/deshrouded")
            self.assertTrue(gone["ok"], gone)
            self.assertFalse(unit_dir.exists())
            kept_dir = m.state / mods_sync.KEPT_DIR_NAME / "greeneye" / "deshrouded"
            self.assertEqual((kept_dir / "settings.toml").read_text(), "enabled = true\n")
            self.assertEqual((kept_dir / "sub" / "world.db").read_bytes(), b"SQLITE")

            back = m.change(action="put_back", name=gone["removed"])
            self.assertTrue(back["ok"], back)
            self.assertEqual((unit_dir / "settings.toml").read_text(), "enabled = true\n")
            self.assertEqual((unit_dir / "sub" / "world.db").read_bytes(), b"SQLITE")
            self.assertFalse((m.state / mods_sync.KEPT_DIR_NAME).exists())

    def test_older_manifest_without_list_unchanged_source_backfills_once(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            m = _Mods(Path(td))
            v1 = greeneye_files("deshrouded")
            v1["defaults.ini"] = b"x=1\n"
            write_zip(m.mods / "deshrouded.zip", v1, top="deshrouded")
            m.sync()

            unit_dir = m.server / "greeneye" / "deshrouded"
            (unit_dir / "defaults.ini").write_bytes(b"x=owner\n")
            (unit_dir / "runtime.ini").write_bytes(b"rt=1\n")
            (unit_dir / "custom.bin").write_bytes(b"bin")

            # Rewrite manifest in the older format (no placedFiles)
            manifest_path = m.state / "mods-sync-manifest.json"
            doc = json.loads(manifest_path.read_text())
            doc.pop("placedFiles", None)
            manifest_path.write_text(json.dumps(doc))
            self.assertFalse(m.in_sync(), "missing placedFiles triggers one-time backfill")

            # First sync backfills placedFiles from the source without rewriting the placed folder
            res1 = m.sync()
            self.assertEqual((res1["synced"], res1["removed"]), ([], []))
            self.assertEqual((unit_dir / "defaults.ini").read_bytes(), b"x=owner\n")
            doc_after = json.loads(manifest_path.read_text())
            placed = doc_after["placedFiles"]["greeneye/deshrouded"]
            self.assertEqual(placed["defaults.ini"], mods_sync.sha256_bytes(b"x=1\n"))
            self.assertNotIn("runtime.ini", placed)
            self.assertNotIn("custom.bin", placed)
            self.assertIsNone(placed["deshrouded.dll"])
            self.assertTrue(m.in_sync())

            # Second unchanged sync does NOT re-read the source to rebuild the list
            with mock.patch.object(mods_sync, "_placed_from_source", side_effect=AssertionError("should not rebuild")):
                res2 = m.sync()
            self.assertEqual((res2["synced"], res2["removed"]), ([], []))

            # Next update now has the list: changed defaults.ini wins and custom.bin survives
            v2 = greeneye_files("deshrouded")
            v2["deshrouded.dll"] = pe_dll(["GreeneyeModStart"], b"v2")
            v2["defaults.ini"] = b"x=2\n"
            write_zip(m.mods / "deshrouded.zip", v2, top="deshrouded")
            res3 = m.sync()
            self.assertEqual(res3["synced"], ["greeneye/deshrouded"])
            self.assertEqual((unit_dir / "defaults.ini").read_bytes(), b"x=owner\n")
            self.assertEqual((unit_dir / "runtime.ini").read_bytes(), b"rt=1\n")
            self.assertEqual((unit_dir / "custom.bin").read_bytes(), b"bin")

    def test_older_manifest_without_list_changed_source_keeps_settings_and_defers_shipped_conflict(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            m = _Mods(Path(td))
            v1 = greeneye_files("deshrouded")
            v1["defaults.ini"] = b"x=1\n"
            v1["old.wav"] = b"OLD"
            write_zip(m.mods / "deshrouded.zip", v1, top="deshrouded")
            m.sync()

            unit_dir = m.server / "greeneye" / "deshrouded"
            (unit_dir / "defaults.ini").write_bytes(b"x=owner\n")
            (unit_dir / "runtime.ini").write_bytes(b"rt=1\n")
            (unit_dir / "extra.bin").write_bytes(b"non-settings")

            # Older manifest without placedFiles, and source is already v2
            manifest_path = m.state / "mods-sync-manifest.json"
            doc = json.loads(manifest_path.read_text())
            doc.pop("placedFiles", None)
            manifest_path.write_text(json.dumps(doc))

            v2 = greeneye_files("deshrouded")
            v2["deshrouded.dll"] = pe_dll(["GreeneyeModStart"], b"v2")
            v2["defaults.ini"] = b"x=2\n"
            write_zip(m.mods / "deshrouded.zip", v2, top="deshrouded")

            res, logs = _capture_logs(m.sync)
            self.assertEqual(res["synced"], ["greeneye/deshrouded"])
            # Runtime settings file not shipped by v2 goes back and leaves mods-kept
            self.assertEqual((unit_dir / "runtime.ini").read_bytes(), b"rt=1\n")
            kept_dir = m.state / mods_sync.KEPT_DIR_NAME / "greeneye" / "deshrouded"
            self.assertFalse((kept_dir / "runtime.ini").exists())
            # Shipped settings file without a list: v2's stays in server, owner's stays in mods-kept
            self.assertEqual((unit_dir / "defaults.ini").read_bytes(), b"x=2\n")
            self.assertEqual((kept_dir / "defaults.ini").read_bytes(), b"x=owner\n")
            self.assertIn("kept 1 file (defaults.ini)", logs)
            self.assertIn("mods-kept/greeneye/deshrouded", logs)
            # Non-settings files from old version are NOT kept when there was no list
            self.assertFalse((unit_dir / "old.wav").exists())
            self.assertFalse((unit_dir / "extra.bin").exists())
            self.assertFalse((kept_dir / "old.wav").exists())
            self.assertFalse((kept_dir / "extra.bin").exists())

    def test_broken_zip_update_leaves_old_mod_and_settings_intact(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            m = _Mods(Path(td))
            v1_dll = pe_dll(["GreeneyeModStart"], b"v1-good")
            v1 = universal_files("deshrouded")
            v1["greeneye/deshrouded/deshrouded.dll"] = v1_dll
            write_zip(m.mods / "Deshrouded.zip", v1)
            m.sync()

            unit_dir = m.server / "greeneye" / "deshrouded"
            (unit_dir / "minimap_config.ini").write_text("zoom=4\n")

            # Case 1: completely invalid zip replacing the same filename
            (m.mods / "Deshrouded.zip").write_bytes(b"not a valid zip archive")
            res1, _ = _capture_logs(m.sync)
            self.assertEqual(res1["synced"], [])
            self.assertEqual(res1["removed"], [])
            self.assertTrue(res1["skipped"])
            self.assertEqual((unit_dir / "deshrouded.dll").read_bytes(), v1_dll)
            self.assertEqual((unit_dir / "minimap_config.ini").read_text(), "zoom=4\n")

            # Case 2: valid zip central directory (plans greeneye/deshrouded), corrupt CRC inside body
            # Also test with a NEW filename while the old zip is gone!
            (m.mods / "Deshrouded.zip").unlink()
            v2_path = m.mods / "Deshrouded-v2.zip"
            v2 = universal_files("deshrouded")
            v2["greeneye/deshrouded/deshrouded.dll"] = pe_dll(["GreeneyeModStart"], b"v2-good")
            v2["greeneye/deshrouded/payload.bin"] = b"ABCDEFGH" * 200
            with zipfile.ZipFile(v2_path, "w", compression=zipfile.ZIP_STORED) as zf:
                for rel, data in v2.items():
                    zf.writestr(rel, data)
            raw = bytearray(v2_path.read_bytes())
            idx = raw.index(b"ABCDEFGH")
            raw[idx:idx + 8] = b"CORRUPT!"
            v2_path.write_bytes(bytes(raw))

            res2, _ = _capture_logs(m.sync)
            self.assertEqual(res2["synced"], [])
            self.assertEqual(res2["removed"], [])
            self.assertTrue(res2["skipped"])
            self.assertEqual((unit_dir / "deshrouded.dll").read_bytes(), v1_dll)
            self.assertEqual((unit_dir / "minimap_config.ini").read_text(), "zoom=4\n")
            self.assertEqual(
                [p.name for p in (m.server / "greeneye").iterdir() if p.name.startswith(mods_sync.SYNC_STAGE_PREFIX)],
                [],
            )

            # Replacing the broken zip with a valid v2 updates cleanly and keeps settings
            write_zip(v2_path, v2)
            res3 = m.sync()
            self.assertEqual(res3["synced"], ["greeneye/deshrouded"])
            self.assertEqual((unit_dir / "deshrouded.dll").read_bytes(), v2["greeneye/deshrouded/deshrouded.dll"])
            self.assertEqual((unit_dir / "minimap_config.ini").read_text(), "zoom=4\n")

    def test_keep_copy_failure_leaves_old_folder_and_settings_untouched(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            m = _Mods(Path(td))
            v1 = greeneye_files("deshrouded")
            write_zip(m.mods / "deshrouded.zip", v1, top="deshrouded")
            m.sync()

            unit_dir = m.server / "greeneye" / "deshrouded"
            (unit_dir / "minimap_config.ini").write_text("zoom=9\n")

            # Failure during update
            v2 = greeneye_files("deshrouded")
            v2["deshrouded.dll"] = pe_dll(["GreeneyeModStart"], b"v2")
            write_zip(m.mods / "deshrouded.zip", v2, top="deshrouded")
            with mock.patch.object(
                mods_sync, "_keep_unit_owner_files", side_effect=OSError(errno.ENOSPC, "No space left on device")
            ):
                res, logs = _capture_logs(m.sync)
            self.assertEqual(res["synced"], [])
            self.assertEqual(res["removed"], [])
            self.assertTrue(res["skipped"])
            self.assertIn("No space left on device", logs)
            self.assertEqual((unit_dir / "deshrouded.dll").read_bytes(), GREENEYE_MOD_DLL)
            self.assertEqual((unit_dir / "minimap_config.ini").read_text(), "zoom=9\n")

            # Failure during removal
            (m.mods / "deshrouded.zip").unlink()
            with mock.patch.object(
                mods_sync, "_keep_unit_owner_files", side_effect=OSError(errno.ENOSPC, "No space left on device")
            ):
                res_rm, logs_rm = _capture_logs(m.sync)
            self.assertEqual(res_rm["removed"], [])
            self.assertTrue(res_rm["skipped"])
            self.assertIn("leaving old folder in place", logs_rm)
            self.assertEqual((unit_dir / "minimap_config.ini").read_text(), "zoom=9\n")

            # Retry removal once space is free: keeps settings and removes old folder
            res_ok = m.sync()
            self.assertEqual(res_ok["removed"], ["greeneye/deshrouded"])
            self.assertFalse(unit_dir.exists())
            kept_file = m.state / mods_sync.KEPT_DIR_NAME / "greeneye" / "deshrouded" / "minimap_config.ini"
            self.assertEqual(kept_file.read_text(), "zoom=9\n")

    def test_stop_between_keeping_and_placing_and_stale_staging_cleanup(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            m = _Mods(Path(td))
            v1 = greeneye_files("deshrouded")
            write_zip(m.mods / "deshrouded.zip", v1, top="deshrouded")
            m.sync()

            unit_dir = m.server / "greeneye" / "deshrouded"
            (unit_dir / "minimap_config.ini").write_text("zoom=7\n")

            # Case 1: failure right after keeping, before rename completes -> rolls back old folder, kept copy stays safe
            v2 = greeneye_files("deshrouded")
            v2["deshrouded.dll"] = pe_dll(["GreeneyeModStart"], b"v2")
            write_zip(m.mods / "deshrouded.zip", v2, top="deshrouded")

            real_rename = os.rename

            def fail_swap(src: Any, dst: Any) -> None:
                if Path(src).name == "new" and Path(dst) == unit_dir:
                    raise OSError(errno.EIO, "simulated stop during swap")
                real_rename(src, dst)

            with mock.patch.object(mods_sync.os, "rename", side_effect=fail_swap):
                res_stop, _ = _capture_logs(m.sync)
            self.assertEqual(res_stop["synced"], [])
            self.assertEqual((unit_dir / "deshrouded.dll").read_bytes(), GREENEYE_MOD_DLL)
            self.assertEqual((unit_dir / "minimap_config.ini").read_text(), "zoom=7\n")
            kept_file = m.state / mods_sync.KEPT_DIR_NAME / "greeneye" / "deshrouded" / "minimap_config.ini"
            self.assertEqual(kept_file.read_text(), "zoom=7\n")

            # Case 2: simulate hard crash where dst is gone and a leftover .kiln-sync-* staging folder remains
            shutil.rmtree(unit_dir)
            stale_stage = m.server / "greeneye" / f"{mods_sync.SYNC_STAGE_PREFIX}deadbeef1234"
            (stale_stage / "new").mkdir(parents=True)
            (stale_stage / "new" / "half.dll").write_bytes(b"half")

            res_recover = m.sync()
            self.assertEqual(res_recover["synced"], ["greeneye/deshrouded"])
            self.assertFalse(stale_stage.exists(), "leftover staging folder is cleaned up")
            self.assertEqual((unit_dir / "deshrouded.dll").read_bytes(), v2["deshrouded.dll"])
            self.assertEqual((unit_dir / "minimap_config.ini").read_text(), "zoom=7\n")
            self.assertFalse((m.state / mods_sync.KEPT_DIR_NAME).exists())

    def test_parked_conflict_never_overwrites_earlier_kept_file(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            m = _Mods(Path(td))
            v1 = greeneye_files("deshrouded")
            v1["config.ini"] = b"v=default\n"
            write_zip(m.mods / "deshrouded.zip", v1, top="deshrouded")
            m.sync()

            unit_dir = m.server / "greeneye" / "deshrouded"
            kept_dir = m.state / mods_sync.KEPT_DIR_NAME / "greeneye" / "deshrouded"

            # An earlier kept file is already waiting in mods-kept (e.g. from an earlier conflict/disable)
            kept_dir.mkdir(parents=True)
            (kept_dir / "config.ini").write_bytes(b"v=earlier-1\n")

            # Current placed copy holds different owner bytes
            (unit_dir / "config.ini").write_bytes(b"v=owner-2\n")

            # Remove first -> earlier-1 is parked as config.ini.kept-1; owner-2 becomes config.ini
            (m.mods / "deshrouded.zip").unlink()
            m.sync()
            self.assertEqual((kept_dir / "config.ini").read_bytes(), b"v=owner-2\n")
            self.assertEqual((kept_dir / "config.ini.kept-1").read_bytes(), b"v=earlier-1\n")

            # Put mod back: owner-2 goes into server, config.ini.kept-1 stays untouched in mods-kept
            write_zip(m.mods / "deshrouded.zip", v1, top="deshrouded")
            m.sync()
            self.assertEqual((unit_dir / "config.ini").read_bytes(), b"v=owner-2\n")
            self.assertFalse((unit_dir / "config.ini.kept-1").exists(), "parked recovery files never enter server")
            self.assertFalse((kept_dir / "config.ini").exists())
            self.assertEqual((kept_dir / "config.ini.kept-1").read_bytes(), b"v=earlier-1\n")

            # Second conflict while config.ini.kept-1 exists -> parks as config.ini.kept-2
            (kept_dir / "config.ini").write_bytes(b"v=earlier-2\n")
            (unit_dir / "config.ini").write_bytes(b"v=owner-3\n")
            v2 = greeneye_files("deshrouded")
            v2["deshrouded.dll"] = pe_dll(["GreeneyeModStart"], b"v2")
            v2["config.ini"] = b"v=default-v2\n"
            write_zip(m.mods / "deshrouded.zip", v2, top="deshrouded")
            _, logs = _capture_logs(m.sync)
            self.assertEqual((unit_dir / "config.ini").read_bytes(), b"v=owner-3\n")
            self.assertEqual((kept_dir / "config.ini.kept-1").read_bytes(), b"v=earlier-1\n")
            self.assertEqual((kept_dir / "config.ini.kept-2").read_bytes(), b"v=earlier-2\n")
            self.assertFalse((kept_dir / "config.ini").exists())
            self.assertIn("config.ini.kept-2", logs)

            # Identical bytes already kept do NOT create another .kept-N
            (kept_dir / "config.ini").write_bytes(b"v=owner-3\n")
            (m.mods / "deshrouded.zip").unlink()
            m.sync()
            self.assertFalse((kept_dir / "config.ini.kept-3").exists())

    def test_shroudforge_values_and_switch_survive_update_and_disable_enable(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            m = _Mods(Path(td))
            ext_v1 = {
                "schemaVersion": 1,
                "enabled": False,
                "targets": ["client", "server"],
                "settings": {
                    "speed": {"value": 2, "label": "Speed v1", "min": 1, "max": 10},
                    "ratio": {"value": 1.0, "label": "Ratio"},
                    "mode": {"value": "a", "options": {"a": "Alpha", "b": "Beta"}},
                    "flag": {"value": True},
                    "tags": {"value": ["a"], "options": {"a": "A", "b": "B"}},
                    "untouched": {"value": "v1-default"},
                    "removedKey": {"value": True},
                    "retyped": {"value": 10},
                    "boolToInt": {"value": True},
                    "raw": 5,
                },
            }
            write_zip(m.mods / "sf-tweaks.zip", _sf_files("1.0.0", ext_v1), top="sf-tweaks")
            res1 = m.sync()
            self.assertEqual(res1["synced"], ["mods/sf-tweaks"])

            ext_path = m.server / "mods" / "sf-tweaks" / "extended.mod.json"
            cur = json.loads(ext_path.read_text())
            cur["enabled"] = True
            cur["settings"]["speed"]["value"] = 7
            cur["settings"]["ratio"]["value"] = 2  # whole number for a float setting
            cur["settings"]["mode"]["value"] = "b"
            cur["settings"]["flag"]["value"] = False
            cur["settings"]["tags"]["value"] = ["a", "b"]
            cur["settings"]["removedKey"]["value"] = False
            cur["settings"]["retyped"]["value"] = 42
            cur["settings"]["boolToInt"]["value"] = False
            cur["settings"]["raw"] = 9
            ext_path.write_text(json.dumps(cur, indent=2) + "\n")

            ext_v2 = {
                "schemaVersion": 1,
                "enabled": False,
                "targets": ["client", "server"],
                "settings": {
                    "speed": {"value": 2, "label": "Speed v2", "description": "Updated label"},
                    "ratio": {"value": 1.5, "label": "Ratio v2"},
                    "mode": {"value": "a", "options": {"a": "Alpha", "b": "Beta", "c": "Gamma"}},
                    "flag": {"value": True},
                    "tags": {"value": ["a"], "options": {"a": "A", "b": "B"}},
                    "untouched": {"value": "v2-default"},
                    "retyped": {"value": "ten"},
                    "boolToInt": {"value": 1},
                    "raw": 5,
                    "added": {"value": "hello"},
                },
                "groups": [{"label": "Main", "settings": ["speed", "added"]}],
            }
            write_zip(m.mods / "sf-tweaks.zip", _sf_files("2.0.0", ext_v2, b"return {v=2}\n"), top="sf-tweaks")
            res2, logs = _capture_logs(m.sync)
            self.assertEqual(res2["synced"], ["mods/sf-tweaks"])
            self.assertIn("mods/sf-tweaks: put back 1 file (extended.mod.json)", logs)
            self.assertFalse((m.state / mods_sync.KEPT_DIR_NAME).exists())

            raw_after = ext_path.read_text()
            after = json.loads(raw_after)
            self.assertIs(after["enabled"], True)
            self.assertEqual(after["settings"]["speed"]["value"], 7)
            self.assertEqual(after["settings"]["speed"]["label"], "Speed v2")
            self.assertEqual(after["settings"]["speed"]["description"], "Updated label")
            # Float setting written with a decimal fraction (2.0), never downgraded to integer 2
            self.assertIsInstance(after["settings"]["ratio"]["value"], float)
            self.assertEqual(after["settings"]["ratio"]["value"], 2.0)
            self.assertIn('"value": 2.0', raw_after)
            self.assertEqual(after["settings"]["mode"]["value"], "b")
            self.assertIs(after["settings"]["flag"]["value"], False)
            self.assertEqual(after["settings"]["tags"]["value"], ["a", "b"])
            self.assertEqual(after["settings"]["untouched"]["value"], "v2-default")
            self.assertNotIn("removedKey", after["settings"])
            self.assertEqual(after["settings"]["retyped"]["value"], "ten")
            self.assertEqual(after["settings"]["boolToInt"]["value"], 1)
            self.assertNotIsInstance(after["settings"]["boolToInt"]["value"], bool)
            self.assertEqual(after["settings"]["raw"], 9)
            self.assertEqual(after["settings"]["added"]["value"], "hello")
            self.assertEqual(after["groups"], ext_v2["groups"])

            # Disable and re-enable preserves the owner's ShroudForge switch and values too
            off = m.change(action="disable", dest="mods/sf-tweaks")
            self.assertTrue(off["ok"], off)
            self.assertFalse((m.server / "mods" / "sf-tweaks").exists())
            on = m.change(action="enable", dest="mods/sf-tweaks")
            self.assertTrue(on["ok"], on)
            after_on = json.loads(ext_path.read_text())
            self.assertIs(after_on["enabled"], True)
            self.assertEqual(after_on["settings"]["speed"]["value"], 7)
            self.assertEqual(after_on["settings"]["raw"], 9)
            self.assertEqual(after_on["settings"]["untouched"]["value"], "v2-default")
            self.assertFalse((m.state / mods_sync.KEPT_DIR_NAME).exists())

            # Older manifest without sfDefaults / placedFiles still carries owner SF values and switch on update
            manifest_path = m.state / "mods-sync-manifest.json"
            doc = json.loads(manifest_path.read_text())
            doc.pop("placedFiles", None)
            doc.pop("sfDefaults", None)
            manifest_path.write_text(json.dumps(doc))
            ext_v3 = dict(ext_v2)
            write_zip(m.mods / "sf-tweaks.zip", _sf_files("3.0.0", ext_v3, b"return {v=3}\n"), top="sf-tweaks")
            m.sync()
            after_v3 = json.loads(ext_path.read_text())
            self.assertIs(after_v3["enabled"], True)
            self.assertEqual(after_v3["settings"]["speed"]["value"], 7)
            self.assertEqual(after_v3["settings"]["raw"], 9)

    def test_folder_source_update_disable_enable_and_old_manifest_backfill(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            m = _Mods(Path(td))
            v1 = greeneye_files("deshrouded")
            v1["defaults.ini"] = b"a=1\n"
            v1["old.wav"] = b"OLD"
            src_dir = write_tree(m.mods / "deshrouded", v1)
            m.sync()

            unit_dir = m.server / "greeneye" / "deshrouded"
            (unit_dir / "defaults.ini").write_bytes(b"a=owner\n")
            (unit_dir / "mod-written.ini").write_bytes(b"k=v\n")

            # Strip placedFiles to test folder-source backfill when unchanged
            manifest_path = m.state / "mods-sync-manifest.json"
            doc = json.loads(manifest_path.read_text())
            doc.pop("placedFiles", None)
            manifest_path.write_text(json.dumps(doc))
            self.assertEqual(m.sync()["synced"], [])
            self.assertEqual(
                json.loads(manifest_path.read_text())["placedFiles"]["greeneye/deshrouded"]["defaults.ini"],
                mods_sync.sha256_bytes(b"a=1\n"),
            )

            # Update the folder source in place
            v2_dll = pe_dll(["GreeneyeModStart"], b"folder-v2")
            (src_dir / "deshrouded.dll").write_bytes(v2_dll)
            (src_dir / "defaults.ini").write_bytes(b"a=22\n")
            (src_dir / "old.wav").unlink()
            (src_dir / "new.wav").write_bytes(b"NEW")
            _bump_mtime(src_dir / "deshrouded.dll")

            res = m.sync()
            self.assertEqual(res["synced"], ["greeneye/deshrouded"])
            self.assertEqual((unit_dir / "deshrouded.dll").read_bytes(), v2_dll)
            self.assertFalse((unit_dir / "old.wav").exists())
            self.assertTrue((unit_dir / "new.wav").is_file())
            self.assertEqual((unit_dir / "defaults.ini").read_bytes(), b"a=owner\n")
            self.assertEqual((unit_dir / "mod-written.ini").read_bytes(), b"k=v\n")

            # Unpacked Universal folder source also keeps settings on disable & enable
            shutil.rmtree(src_dir)
            m.sync()
            uni_dir = write_tree(m.mods / "Deshrouded-Folder", universal_files("deshrouded"))
            m.sync()
            self.assertEqual((unit_dir / "defaults.ini").read_bytes(), b"a=owner\n")
            self.assertEqual((unit_dir / "mod-written.ini").read_bytes(), b"k=v\n")
            self.assertTrue(uni_dir.is_dir())

    def test_symlinks_refused_and_emf_and_single_files_keep_existing_rules(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            m = _Mods(Path(td))
            write_zip(m.mods / "deshrouded.zip", greeneye_files("deshrouded"), top="deshrouded")
            m.sync()

            unit_dir = m.server / "greeneye" / "deshrouded"
            outside = Path(td) / "secret.ini"
            outside.write_text("secret=1\n")
            (unit_dir / "evil.ini").symlink_to(outside)

            v2 = greeneye_files("deshrouded")
            v2["deshrouded.dll"] = pe_dll(["GreeneyeModStart"], b"v2")
            write_zip(m.mods / "deshrouded.zip", v2, top="deshrouded")
            res, _ = _capture_logs(m.sync)
            self.assertEqual(res["synced"], [])
            self.assertTrue(res["skipped"])
            self.assertFalse((m.state / mods_sync.KEPT_DIR_NAME).exists())
            self.assertEqual((unit_dir / "deshrouded.dll").read_bytes(), GREENEYE_MOD_DLL)
            (unit_dir / "evil.ini").unlink()

            # Symlink inside mods-kept/<unit> is also refused without following or copying
            kept_dir = m.state / mods_sync.KEPT_DIR_NAME / "greeneye" / "deshrouded"
            kept_dir.mkdir(parents=True)
            (kept_dir / "evil-kept.ini").symlink_to(outside)
            res_kept_link, _ = _capture_logs(m.sync)
            self.assertEqual(res_kept_link["synced"], [])
            self.assertTrue(res_kept_link["skipped"])
            self.assertFalse((unit_dir / "evil-kept.ini").exists())
            self.assertEqual((unit_dir / "deshrouded.dll").read_bytes(), GREENEYE_MOD_DLL)
            shutil.rmtree(m.state / mods_sync.KEPT_DIR_NAME)

            # Single .kiln file and EMF mod stay untouched by placedFiles / mods-kept
            with zipfile.ZipFile(m.mods / "one.kiln", "w") as zf:
                zf.writestr("kiln.mod.json", '{"id":"one"}')
            write_tree(
                m.mods / "emf-mod",
                {
                    "mod.json": json.dumps({"id": "emf-mod", "version": "1.0.0", "main": "main.lua"}).encode(),
                    "main.lua": b"return {}\n",
                },
            )
            m.sync()
            manifest = json.loads((m.state / "mods-sync-manifest.json").read_text())
            self.assertIn("greeneye/deshrouded", manifest["placedFiles"])
            self.assertNotIn("kiln/mods/one.kiln", manifest["placedFiles"])
            self.assertNotIn("emf/mods/emf-mod", manifest["placedFiles"])


if __name__ == "__main__":
    unittest.main()
