# SPDX-License-Identifier: MIT
"""A mod's settings (files the mod or the owner wrote into its folder, settings files the owner changed) over an update,
switching off and removing: also after an error or a kill half way, from an older image's manifest, for a folder source
and for ShroudForge mods; and what must not come back: the old version's own files."""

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


def _as_an_older_image_left_it(m: _Mods) -> None:
    """The manifest without the lists of placed files, signed by the older image's rules."""
    path = m.state / "mods-sync-manifest.json"
    doc = json.loads(path.read_text())
    del doc["placedFiles"]
    with mock.patch.object(mods_sync, "SYNC_RULES", 3):
        doc["sourcesSig"] = mods_sync.mods_signature(m.mods, m.protected)
    path.write_text(json.dumps(doc))


def _leftovers(m: _Mods) -> list[str]:
    return [p.name for p in m.server.rglob(".kiln-*")]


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

            manifest_path = m.state / "mods-sync-manifest.json"
            _as_an_older_image_left_it(m)
            self.assertFalse(m.in_sync(), "the new image makes the list once")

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
            with mock.patch.object(mods_sync, "_list_source", side_effect=AssertionError("should not rebuild")):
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
            _as_an_older_image_left_it(m)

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
            self.assertEqual(_leftovers(m), [])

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
                mods_sync, "_keep_owner_files", side_effect=OSError(errno.ENOSPC, "No space left on device")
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
                mods_sync, "_keep_owner_files", side_effect=OSError(errno.ENOSPC, "No space left on device")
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

            # Case 2: simulate hard crash where dst is gone and a half unpacked staging folder remains
            shutil.rmtree(unit_dir)
            stale_stage = m.server / mods_sync.STAGE_DIR_NAME / "greeneye" / "deshrouded"
            (stale_stage / "new").mkdir(parents=True)
            (stale_stage / "new" / "half.dll").write_bytes(b"half")

            res_recover = m.sync()
            self.assertEqual(res_recover["synced"], ["greeneye/deshrouded"])
            self.assertEqual(_leftovers(m), [], "leftover staging folder is cleaned up")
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

            # Older manifest without placedFiles still carries owner SF values and switch on update
            _as_an_older_image_left_it(m)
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
            _as_an_older_image_left_it(m)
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


class ModSettingsFaultTests(unittest.TestCase):
    """Stops, mixed sources and other engines' files: each of these once lost, damaged or brought back something."""

    def setUp(self) -> None:
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.m = _Mods(self.root)
        self.unit_dir = self.m.server / "greeneye" / "deshrouded"
        self.kept_dir = self.m.state / "mods-kept" / "greeneye" / "deshrouded"

    def put(self, version: str, more: dict[str, bytes] | None = None, name: str = "deshrouded") -> dict[str, bytes]:
        """`<name>.zip` in /data/mods holds this version of the Greeneye mod `name`."""
        files = {**greeneye_files(name), f"{name}.dll": pe_dll(["GreeneyeModStart"], version.encode()), **(more or {})}
        write_zip(self.m.mods / f"{name}.zip", files, top=name)
        return files

    def sync_apart(self, patch: Any) -> int:
        """A sync in a process of its own, where `patch` can end it (`os._exit(9)`: a kill, nothing cleans up). Its code;
        0: it came to its end."""
        pid = os.fork()
        if pid == 0:
            code = 1
            try:
                with open(os.devnull, "w") as null, redirect_stdout(null), redirect_stderr(null), patch:
                    self.m.sync()
                code = 0
            finally:
                os._exit(code)
        return os.waitstatus_to_exitcode(os.waitpid(pid, 0)[1])

    def killed_sync(self, target: Any, name: str, dies: Any) -> None:
        self.assertEqual(self.sync_apart(mock.patch.object(target, name, dies)), 9, "stopped where the test wants it")

    def killed_at(self, nth: int) -> bool:
        """A sync that dies just before its nth rename, replace or delete. False: it has fewer."""
        calls: list[int] = []

        def dying(real: Any) -> Any:
            def call(*a: Any, **kw: Any) -> Any:
                calls.append(1)
                return os._exit(9) if len(calls) == nth else real(*a, **kw)

            return call

        code = self.sync_apart(mock.patch.multiple(os, **{n: dying(getattr(os, n)) for n in ("rename", "replace", "unlink")}))
        self.assertIn(code, (0, 9))
        return code == 9

    def kill_in_the_swap(self) -> None:
        """Dies when the old folder is out and the new one is not in yet."""
        real = os.rename

        def dies(src: Any, dst: Any) -> None:
            if Path(dst) == self.unit_dir:
                os._exit(9)
            real(src, dst)

        self.killed_sync(mods_sync.os, "rename", dies)
        self.assertFalse(self.unit_dir.exists())

    def test_the_old_mod_comes_back_after_a_kill_in_the_swap(self) -> None:
        v1 = self.put("v1")
        self.m.sync()
        (self.unit_dir / "minimap.ini").write_text("zoom=4\n")
        self.put("v2")
        self.kill_in_the_swap()
        # the only copy of the mod waits in the stage, and the source is no help any more
        (self.m.mods / "deshrouded.zip").write_bytes(b"cut short")
        _capture_logs(self.m.sync)
        self.assertEqual((self.unit_dir / "deshrouded.dll").read_bytes(), v1["deshrouded.dll"])
        self.assertEqual((self.unit_dir / "minimap.ini").read_text(), "zoom=4\n")
        self.assertEqual(_leftovers(self.m), [])
        self.put("v2")
        self.assertEqual(self.m.sync()["synced"], ["greeneye/deshrouded"])
        self.assertEqual((self.unit_dir / "minimap.ini").read_text(), "zoom=4\n")

    def test_the_launchers_own_stage_is_never_deleted(self) -> None:
        # kiln-manage's server control stages in `<mod folder>/.kiln-sync-<hex>`, also while the manager syncs, and
        # leaves a mod's only copy there when it could not put it back
        only_copy = self.m.server / "greeneye" / ".kiln-sync-0a1b2c3d4e5f" / "old"
        write_tree(only_copy, greeneye_files("hollow"))
        self.put("v1")
        self.m.sync()
        self.assertTrue((only_copy / "hollow.dll").is_file())

    def test_no_loader_can_find_a_folder_that_is_swapped_or_removed(self) -> None:
        # Flame, Shroudtopia, Enshwick and Kiln's hosts read every folder in theirs, one with a dot too
        ext = {"enabled": True, "settings": {}}
        write_zip(self.m.mods / "sf-tweaks.zip", _sf_files("1.0.0", ext), top="sf-tweaks")
        self.m.sync()
        unit, seen = self.m.server / "mods" / "sf-tweaks", []
        real_rename, real_rmtree = os.rename, shutil.rmtree

        def look() -> None:
            seen.extend(p for p in (self.m.server / "mods").rglob("*") if p.is_file() and unit not in p.parents)

        def rename(src: Any, dst: Any) -> None:
            real_rename(src, dst)
            look()

        def rmtree(path: Any, **kw: Any) -> None:
            look()
            real_rmtree(path, **kw)

        with mock.patch.object(mods_sync.os, "rename", rename), mock.patch.object(mods_sync.shutil, "rmtree", rmtree):
            write_zip(self.m.mods / "sf-tweaks.zip", _sf_files("2.0.0", ext), top="sf-tweaks")
            self.assertEqual(self.m.sync()["synced"], ["mods/sf-tweaks"])
            (self.m.mods / "sf-tweaks.zip").unlink()
            self.assertEqual(self.m.sync()["removed"], ["mods/sf-tweaks"])
        self.assertEqual(seen, [])

    def test_a_mod_folder_on_a_mount_of_its_own(self) -> None:
        mount, real = self.m.server / "greeneye", os.rename

        def rename(src: Any, dst: Any) -> None:
            if (mount in Path(src).parents) != (mount in Path(dst).parents):
                raise OSError(errno.EXDEV, "Invalid cross-device link")
            real(src, dst)

        with mock.patch.object(mods_sync.os, "rename", rename):
            self.put("v1")
            self.m.sync()
            (self.unit_dir / "minimap.ini").write_text("zoom=4\n")
            v2 = self.put("v2")
            self.kill_in_the_swap()
            self.assertEqual(self.m.sync()["synced"], ["greeneye/deshrouded"])
            self.assertEqual((self.unit_dir / "deshrouded.dll").read_bytes(), v2["deshrouded.dll"])
            self.assertEqual((self.unit_dir / "minimap.ini").read_text(), "zoom=4\n")
            self.assertEqual(_leftovers(self.m), [])
            (self.m.mods / "deshrouded.zip").unlink()
            self.assertEqual(self.m.sync()["removed"], ["greeneye/deshrouded"])
            self.assertEqual((self.kept_dir / "minimap.ini").read_text(), "zoom=4\n")

    def test_a_linked_mod_folder_still_updates(self) -> None:
        (self.root / "drive").mkdir()
        (self.m.server / "greeneye").symlink_to(self.root / "drive")
        self.put("v1")
        self.m.sync()
        (self.unit_dir / "minimap.ini").write_text("zoom=4\n")
        v2 = self.put("v2")
        self.assertEqual(self.m.sync()["synced"], ["greeneye/deshrouded"])
        self.assertEqual((self.root / "drive" / "deshrouded" / "deshrouded.dll").read_bytes(), v2["deshrouded.dll"])
        self.assertEqual((self.unit_dir / "minimap.ini").read_text(), "zoom=4\n")

    def test_a_version_placed_before_a_stop_is_not_taken_for_the_owners(self) -> None:
        self.put("v1", {"defaults.ini": b"x=1\n"})
        self.put("v1", name="hollow")
        self.m.sync()
        (self.unit_dir / "minimap.ini").write_text("zoom=4\n")
        self.put("v2", {"defaults.ini": b"x=2\n", "v2-only.bin": b"v2"})
        self.put("v2", name="hollow")
        real = mods_sync.extract_zip_safely

        def dies(zip_path: Path, *a: Any, **kw: Any) -> Any:
            return os._exit(9) if zip_path.name == "hollow.zip" else real(zip_path, *a, **kw)

        self.killed_sync(mods_sync, "extract_zip_safely", dies)
        self.put("v3", {"defaults.ini": b"x=3\n"})
        self.m.sync()
        self.assertEqual((self.unit_dir / "defaults.ini").read_bytes(), b"x=3\n")
        self.assertFalse((self.unit_dir / "v2-only.bin").exists())
        self.assertEqual((self.unit_dir / "minimap.ini").read_text(), "zoom=4\n")
        self.assertFalse(self.kept_dir.exists())

    def test_two_files_for_the_same_mod_in_one_sync_do_not_mix(self) -> None:
        old = {**greeneye_files("deshrouded"), "old.ini": b"old=1\n", "defaults.ini": b"x=1\n"}
        new = {**greeneye_files("deshrouded"), "defaults.ini": b"x=2\n"}
        write_zip(self.m.mods / "Deshrouded-1.zip", old, top="deshrouded")
        write_zip(self.m.mods / "Deshrouded-2.zip", new, top="deshrouded")
        self.m.sync()
        self.assertEqual(self.m.server_files(), sorted(f"greeneye/deshrouded/{rel}" for rel in new))
        self.assertEqual((self.unit_dir / "defaults.ini").read_bytes(), b"x=2\n")
        self.assertFalse(self.kept_dir.exists())

    def test_a_broken_source_at_the_first_start_does_not_sync_for_ever(self) -> None:
        v1 = self.put("v1")
        self.m.sync()
        _as_an_older_image_left_it(self.m)
        (self.m.mods / "deshrouded.zip").write_bytes(b"cut short")
        _capture_logs(self.m.sync)
        self.assertEqual((self.unit_dir / "deshrouded.dll").read_bytes(), v1["deshrouded.dll"])
        self.assertTrue(self.m.in_sync())

    def test_an_owners_file_name_that_is_not_utf8(self) -> None:
        self.put("v1")
        self.m.sync()
        odd = os.path.join(os.fsencode(self.unit_dir), b"caf\xe9.ini")
        with open(odd, "wb") as handle:
            handle.write(b"x=1\n")
        self.put("v2")
        with redirect_stdout(io.TextIOWrapper(io.BytesIO(), encoding="utf-8")):  # strict, as the container's own output
            self.assertEqual(self.m.sync()["synced"], ["greeneye/deshrouded"])
            self.assertEqual(self.m.sync()["synced"], [])
        self.assertTrue(os.path.isfile(odd))

    def test_wine_finds_one_settings_file_whatever_its_case(self) -> None:
        self.put("v1")
        self.m.sync()
        (self.unit_dir / "Config.ini").write_bytes(b"x=owner\n")
        self.put("v2", {"config.ini": b"x=2\n"})
        self.m.sync()
        self.assertEqual((self.unit_dir / "config.ini").read_bytes(), b"x=owner\n")
        self.assertFalse((self.unit_dir / "Config.ini").exists())

    def test_a_private_file_stays_private(self) -> None:
        self.put("v1")
        self.m.sync()
        secret = self.unit_dir / "webhook.ini"
        secret.write_bytes(b"token=1\n")
        secret.chmod(0o600)
        self.put("v2")
        self.m.sync()
        self.assertEqual(secret.stat().st_mode & 0o777, 0o600)
        self.m.change(action="disable", dest="greeneye/deshrouded")
        self.assertEqual((self.kept_dir / "webhook.ini").stat().st_mode & 0o777, 0o600)

    def test_an_unknown_settings_file_stays_unknown_after_a_stop(self) -> None:
        self.put("v1", {"defaults.ini": b"x=1\n"})
        self.m.sync()
        _as_an_older_image_left_it(self.m)
        self.put("v2", {"defaults.ini": b"x=2\n"})
        real = os.replace

        def dies(src: Any, dst: Any) -> None:  # the file is copied, what is known about it is not written yet
            if Path(dst).name == ".kiln-kept.json":
                os._exit(9)
            real(src, dst)

        self.killed_sync(mods_sync.os, "replace", dies)
        self.m.sync()
        # nobody can tell v1's own defaults.ini from an owner's: v2's stays, the other one waits
        self.assertEqual((self.unit_dir / "defaults.ini").read_bytes(), b"x=2\n")
        self.assertEqual((self.kept_dir / "defaults.ini").read_bytes(), b"x=1\n")

    def kiln_mod(self, version: str, more: dict[str, bytes]) -> None:
        files = {"kiln.mod.json": json.dumps({"id": "bricks", "version": version}).encode(), **more}
        write_zip(self.m.mods / "bricks.zip", files, top="bricks")

    def test_an_old_versions_cook_does_not_come_back(self) -> None:
        unit = self.m.server / "kiln" / "mods" / "bricks"
        self.kiln_mod("1.0.0", {"assets/assets.json": b"{}", "blocks/red.json": b'{"v": 1}'})
        self.m.sync()
        # the server's own cook writes into the mod's folder (Kiln.Host ServerCookTransaction)
        write_tree(unit, {"assets/cooked/red.bin": b"v1", "assets/assets.json": b'{"red": 1}',
                          "assets/cook.json": b"{}", "blocks/red.materials.json": b"{}", "notes.txt": b"mine"})
        self.kiln_mod("2.0.0", {"assets/assets.json": b"{ }", "blocks/red.json": b'{"v": 2}'})
        self.m.sync()
        self.assertEqual(sorted(p.relative_to(unit).as_posix() for p in unit.rglob("*") if p.is_file()),
                         ["assets/assets.json", "blocks/red.json", "kiln.mod.json", "notes.txt"])
        self.assertEqual((unit / "assets" / "assets.json").read_bytes(), b"{ }")

    def test_an_old_versions_data_files_do_not_come_back_from_an_older_image(self) -> None:
        unit, kept = self.m.server / "kiln" / "mods" / "bricks", self.m.state / "mods-kept" / "kiln" / "mods" / "bricks"
        self.kiln_mod("1.0.0", {"blocks/old.json": b"{}"})
        self.m.sync()
        write_tree(unit, {"settings.json": b'{"mine": 1}', "world.dat": b"\x01"})
        _as_an_older_image_left_it(self.m)
        self.kiln_mod("2.0.0", {"blocks/new.json": b"{}"})
        _, logs = _capture_logs(self.m.sync)
        # Kiln would load blocks/old.json again; it may be the owner's, so it waits
        self.assertFalse((unit / "blocks" / "old.json").exists())
        self.assertTrue((kept / "blocks" / "old.json").is_file())
        self.assertIn("kept 1 file (blocks/old.json)", logs)
        self.assertEqual((unit / "settings.json").read_bytes(), b'{"mine": 1}')
        self.assertEqual((unit / "world.dat").read_bytes(), b"\x01")

    def test_shroudforge_values_the_new_version_refuses_keep_its_own(self) -> None:
        ext_path = self.m.server / "mods" / "sf-tweaks" / "extended.mod.json"

        def settings(speed: dict[str, Any], mode: dict[str, str], name: dict[str, Any], levels: dict[str, str]) -> dict[str, Any]:
            return {"enabled": True, "settings": {
                "speed": {"value": 2, **speed}, "mode": {"value": "a", "options": mode}, "name": {"value": "me", **name},
                "level": {"value": 1, "options": levels}, "tags": {"value": [1], "options": levels}, "scale": {"value": 1.5, "max": 3},
            }}

        write_zip(self.m.mods / "sf-tweaks.zip", _sf_files("1.0.0", settings(
            {"max": 100}, {"a": "A", "b": "B"}, {}, {"1": "One", "2": "Two", "3": "Three"})), top="sf-tweaks")
        self.m.sync()
        doc = json.loads(ext_path.read_text())
        for key, value in {"speed": 50, "mode": "b", "name": "a long name", "level": 2, "tags": [2, 3], "scale": 3}.items():
            doc["settings"][key]["value"] = value
        ext_path.write_text(json.dumps(doc))
        # ShroudForge refuses the whole mod for one value out of its range, length or options
        write_zip(self.m.mods / "sf-tweaks.zip", _sf_files("2.0.0", settings(
            {"max": 10}, {"a": "A", "c": "C"}, {"maxLength": 4}, {"1": "One", "2": "Two"})), top="sf-tweaks")
        _, logs = _capture_logs(self.m.sync)
        values = {k: s["value"] for k, s in json.loads(ext_path.read_text())["settings"].items()}
        self.assertEqual(values, {"speed": 2, "mode": "a", "name": "me", "level": 2, "tags": [1], "scale": 3.0})
        self.assertIsInstance(values["scale"], float)
        self.assertIn("speed=50: out of range", logs)
        self.assertIn("mode='b': not among the options", logs)

    def test_a_shroudforge_switch_the_mod_did_not_ship(self) -> None:
        # ShroudForge writes extended.mod.json itself for a mod without one; without it the mod does not run
        files = _sf_files("1.0.0", {})
        del files["extended.mod.json"]
        write_zip(self.m.mods / "sf-tweaks.zip", files, top="sf-tweaks")
        self.m.sync()
        ext_path = self.m.server / "mods" / "sf-tweaks" / "extended.mod.json"
        ext_path.write_text('{"enabled": true}')
        write_zip(self.m.mods / "sf-tweaks.zip", {**files, "src/mod.lua": b"return {v=2}\n"}, top="sf-tweaks")
        self.m.sync()
        self.assertEqual(ext_path.read_text(), '{"enabled": true}')

    def put_version(self, version: str, more: dict[str, bytes] | None = None, folder: bool = False) -> str:
        """`Mod-<version>` in /data/mods, its files at the top of the zip (or a folder of that name): the version is part
        of the unit's name. Returns the unit."""
        files = {**greeneye_files("mod"), "mod.dll": pe_dll(["GreeneyeModStart"], version.encode()), **(more or {})}
        if folder:
            write_tree(self.m.mods / f"Mod-{version}", files)
        else:
            write_zip(self.m.mods / f"Mod-{version}.zip", files)
        return f"greeneye/Mod-{version}"

    def take(self, name: str) -> None:
        path = self.m.mods / name
        shutil.rmtree(path) if path.is_dir() else path.unlink()

    def kept(self) -> list[str]:
        base = self.m.state / "mods-kept"
        return sorted(p.relative_to(base).as_posix() for p in base.rglob("*") if p.is_file() and p.name != ".kiln-kept.json")

    def test_a_version_in_the_name_keeps_the_settings_and_back_again(self) -> None:
        for folder, syncs in ((False, 1), (False, 2), (True, 1)):
            with self.subTest(folder=folder, syncs=syncs):
                self.setUp()
                end = "" if folder else ".zip"
                old = self.put_version("1.0.7", {"speed.ini": b"x=1\n", "sound.ini": b"y=1\n"}, folder)
                self.m.sync()
                write_tree(self.m.server / old, {"speed.ini": b"x=owner\n", "minimap.ini": b"zoom=4\n", "extra.bin": b"mine"})
                self.take(f"Mod-1.0.7{end}")
                if syncs == 2:
                    self.assertEqual(self.m.sync()["removed"], [old])
                new = self.put_version("1.0.8", {"speed.ini": b"x=2\n", "sound.ini": b"y=2\n", "extra.bin": b"theirs"}, folder)
                res, logs = _capture_logs(self.m.sync)
                self.assertEqual((res["synced"], res["removed"]), ([new], [old] if syncs == 1 else []))
                self.assertIn(f"{new}: took over the settings of {old}", logs)
                unit = self.m.server / new
                self.assertEqual({n: (unit / n).read_bytes() for n in ("speed.ini", "sound.ini", "minimap.ini", "extra.bin")},
                                 {"speed.ini": b"x=owner\n", "sound.ini": b"y=2\n", "minimap.ini": b"zoom=4\n", "extra.bin": b"theirs"})
                self.assertFalse((self.m.server / old).exists())
                self.assertEqual(self.kept(), [f"{new}/extra.bin"], "one kept folder, under the new name")
                self.assertTrue(self.m.in_sync())
                # back to the old version: the settings go back with it, with what was changed since
                (unit / "minimap.ini").write_bytes(b"zoom=5\n")
                self.take(f"Mod-1.0.8{end}")
                self.put_version("1.0.7", {"speed.ini": b"x=1\n", "sound.ini": b"y=1\n"}, folder)
                self.assertEqual(self.m.sync()["synced"], [old])
                unit = self.m.server / old
                self.assertEqual({n: (unit / n).read_bytes() for n in ("speed.ini", "sound.ini", "minimap.ini", "extra.bin")},
                                 {"speed.ini": b"x=owner\n", "sound.ini": b"y=1\n", "minimap.ini": b"zoom=5\n", "extra.bin": b"mine"})
                self.assertEqual(self.kept(), [])

    def test_a_shroudforge_mod_with_the_version_in_its_name(self) -> None:
        def ext(speed: int, label: str) -> dict[str, Any]:
            return {"enabled": False, "settings": {"speed": {"value": speed, "label": label}, "scale": {"value": speed}}}

        for syncs in (1, 2):
            with self.subTest(syncs=syncs):
                self.setUp()
                write_zip(self.m.mods / "Tweaks-1.0.7.zip", _sf_files("1.0.7", ext(1, "old")))
                self.m.sync()
                path = self.m.server / "mods" / "Tweaks-1.0.7" / "extended.mod.json"
                doc = json.loads(path.read_text())
                doc["enabled"], doc["settings"]["speed"]["value"] = True, 7
                path.write_text(json.dumps(doc))
                self.take("Tweaks-1.0.7.zip")
                if syncs == 2:
                    self.m.sync()
                write_zip(self.m.mods / "Tweaks-1.0.8.zip", _sf_files("1.0.8", ext(2, "new")))
                self.m.sync()
                doc = json.loads((self.m.server / "mods" / "Tweaks-1.0.8" / "extended.mod.json").read_text())
                self.assertEqual(doc, {"enabled": True, "settings": {"speed": {"value": 7, "label": "new"}, "scale": {"value": 2}}})
                self.assertEqual(self.kept(), [])

    def test_an_old_version_that_stays_keeps_its_settings(self) -> None:
        for protected in (False, True):
            with self.subTest(protected=protected):
                self.setUp()
                old = self.put_version("1.0.7")
                self.m.sync()
                write_tree(self.m.server / old, {"minimap.ini": b"zoom=4\n"})
                if protected:
                    self.take("Mod-1.0.7.zip")
                    self.m.protected = {old}
                new = self.put_version("1.0.8")
                res, logs = _capture_logs(self.m.sync)
                self.assertEqual((res["synced"], res["removed"]), ([new], []))
                self.assertIn(f"the same mod is also in {self.m.server / old}, which keeps its own settings", logs)
                self.assertEqual((self.m.server / old / "minimap.ini").read_bytes(), b"zoom=4\n")
                self.assertFalse((self.m.server / new / "minimap.ini").exists())

    def test_two_old_versions_are_not_guessed_between(self) -> None:
        for same in (False, True):
            for syncs in (1, 2):
                with self.subTest(same=same, syncs=syncs):
                    self.setUp()
                    olds = [self.put_version("1.0.6"), self.put_version("1.0.7")]
                    self.m.sync()
                    for n, old in enumerate(olds):
                        write_tree(self.m.server / old, {"minimap.ini": b"zoom=4\n" if same else b"zoom=%d\n" % n})
                    self.take("Mod-1.0.6.zip")
                    self.take("Mod-1.0.7.zip")
                    if syncs == 2:
                        self.m.sync()
                    new = self.put_version("1.0.8")
                    _, logs = _capture_logs(self.m.sync)
                    taken = self.m.server / new / "minimap.ini"
                    if same:
                        self.assertEqual(taken.read_bytes(), b"zoom=4\n")
                        self.assertEqual(self.kept(), [])
                    else:
                        self.assertFalse(taken.exists())
                        self.assertEqual(self.kept(), [f"{old}/minimap.ini" for old in olds])
                        for old in olds:
                            self.assertIn(str(self.m.state / "mods-kept" / old), logs)

    def running_beside_a_waiting(self, mine: dict[str, bytes]) -> tuple[str, str, list[str]]:
        """Mod-1.0.6 and Mod-1.0.7 stood side by side with settings of their own (1.0.7: `mine`) until 1.0.6 was taken out.
        Returns the units and what waits in mods-kept."""
        waits, runs = self.put_version("1.0.6"), self.put_version("1.0.7", {"speed.ini": b"x=1\n"})
        self.m.sync()
        write_tree(self.m.server / waits, {"minimap.ini": b"zoom=1\n", "only6.ini": b"a=1\n"})
        write_tree(self.m.server / runs, mine)
        self.take("Mod-1.0.6.zip")
        self.m.sync()
        kept = [f"{waits}/minimap.ini", f"{waits}/only6.ini"]
        self.assertEqual(self.kept(), kept)
        return waits, runs, kept

    def test_the_version_in_the_server_wins_over_one_that_waits(self) -> None:
        waits, old, kept = self.running_beside_a_waiting({"minimap.ini": b"zoom=4\n"})
        for zoom, version in ((4, "1.0.8"), (5, "1.0.9"), (6, "1.0.6")):  # the last: back to the one that waits itself
            write_tree(self.m.server / old, {"minimap.ini": b"zoom=%d\n" % zoom})
            self.take(f"Mod-{old.rpartition('-')[2]}.zip")
            new = self.put_version(version)
            _, logs = _capture_logs(self.m.sync)
            self.assertIn(f"{new}: took over the settings of {old}", logs)
            self.assertEqual((self.m.server / new / "minimap.ini").read_bytes(), b"zoom=%d\n" % zoom)
            self.assertFalse((self.m.server / new / "only6.ini").exists())
            if new == waits:
                kept = [rel.replace(waits, f"{waits}.kept-1") for rel in kept]
                self.assertIn(f"they wait in {self.m.state / 'mods-kept' / waits}.kept-1", logs)
            self.assertEqual(self.kept(), kept)
            old = new

    def test_older_settings_do_not_come_back_past_the_version_in_the_server(self) -> None:
        # 1.0.7 ran without settings of its own; and of two new versions only the first takes something over
        for mine in ({}, {"minimap.ini": b"zoom=4\n"}):
            with self.subTest(mine=mine):
                self.setUp()
                _, _, kept = self.running_beside_a_waiting(mine)
                self.take("Mod-1.0.7.zip")
                first, second = self.put_version("1.0.8"), self.put_version("1.0.9")
                self.m.sync()
                self.assertEqual(self.m.server_files(), sorted(
                    [f"{unit}/{rel}" for unit in (first, second) for rel in greeneye_files("mod")]
                    + [f"{first}/{rel}" for rel in mine]))
                self.assertEqual(self.kept(), kept)

    def test_only_the_same_id_takes_over(self) -> None:
        old = self.put_version("1.0.7")
        self.m.sync()
        write_tree(self.m.server / old, {"minimap.ini": b"zoom=4\n"})
        self.take("Mod-1.0.7.zip")
        write_zip(self.m.mods / "Mod-1.0.8.zip", greeneye_files("another"))
        nameless = {**greeneye_files("mod"), "mod.json": b'{"loader": "greeneye"}'}
        write_zip(self.m.mods / "Mod-1.0.9.zip", nameless)
        self.assertEqual(self.m.sync()["synced"], ["greeneye/Mod-1.0.8", "greeneye/Mod-1.0.9"])
        self.assertEqual(self.kept(), [f"{old}/minimap.ini"])

    def test_the_id_comes_from_the_manifest_the_loader_reads(self) -> None:
        for files, want in (
            ({"kiln.mod.json": b'{"id": "k"}', "mod.json": b'{"id": "other"}'}, "k"),
            ({"native.json": b'{"id": "n"}'}, "n"),
            ({"pack.toml": b'id = "e"\n[side]\nid = "x"\n', "mod.json": b'{"id": "other"}'}, "e"),
            ({"pack.toml": b"id = broken"}, None),
            ({"flame.json": b"{}", "mod.json": b'{"id": "f"}'}, "f"),
            ({"init.lua": b"return {}", "mod.json": b'{"id": "s"}'}, "s"),
            ({"mod.json": b'{"id": 5}'}, None),
            ({"init.lua": b"return {}"}, None),
        ):
            folder = Path(tempfile.mkdtemp(dir=self.root))
            self.assertEqual(mods_sync._mod_id(mods_sync._folder_reader(write_tree(folder, files))), want, files)

    def test_a_kill_at_any_step_of_an_update_is_repaired(self) -> None:
        # Mod-1.0.7 to Mod-1.0.7 (the same unit) and to Mod-1.0.8 (the settings change their unit); then while older
        # settings wait in Mod-1.0.6: to 1.0.8, back to 1.0.6 itself, and to 1.0.8 without settings in 1.0.7
        owners = {"speed.ini": b"x=owner\n", "minimap.ini": b"zoom=4\n"}
        for version, waiting, mine in (("1.0.7", False, owners), ("1.0.8", False, owners),
                                       ("1.0.8", True, owners), ("1.0.6", True, owners), ("1.0.8", True, {})):
            for nth in range(1, 100):
                self.setUp()
                kept: list[str] = []
                if waiting:
                    waits, _, kept = self.running_beside_a_waiting(mine)
                    if version == "1.0.6":
                        kept = [rel.replace(waits, f"{waits}.kept-1") for rel in kept]
                else:
                    old = self.put_version("1.0.7", {"speed.ini": b"x=1\n"})
                    self.m.sync()
                    write_tree(self.m.server / old, mine)
                self.take("Mod-1.0.7.zip")
                new = self.put_version(version, {"speed.ini": b"x=2\n"})
                if not self.killed_at(nth):
                    break
                self.m.sync()
                with self.subTest(version=version, waiting=waiting, mine=bool(mine), step=nth):
                    want = {"speed.ini": b"x=2\n", **mine}
                    self.assertEqual({rel: (self.m.server / new / rel).read_bytes() for rel in want}, want)
                    self.assertEqual(self.m.server_files(), sorted(f"{new}/{rel}" for rel in [*greeneye_files("mod"), *want]))
                    self.assertEqual((self.kept(), _leftovers(self.m), self.m.in_sync()), (kept, [], True))
            self.assertGreater(nth, 12 if mine else 5)

    def test_a_new_name_at_the_first_start_after_an_older_image(self) -> None:
        old = self.put_version("1.0.7", {"speed.ini": b"x=1\n"})
        self.m.sync()
        write_tree(self.m.server / old, {"minimap.ini": b"zoom=4\n"})
        _as_an_older_image_left_it(self.m)
        self.take("Mod-1.0.7.zip")
        new = self.put_version("1.0.8", {"speed.ini": b"x=2\n"})
        self.m.sync()
        self.assertEqual((self.m.server / new / "minimap.ini").read_bytes(), b"zoom=4\n")
        self.assertEqual((self.m.server / new / "speed.ini").read_bytes(), b"x=2\n")
        self.assertEqual(self.kept(), [f"{new}/speed.ini"], "not known to be the owner's: it waits")

    def test_a_broken_emf_update_does_not_end_its_updates(self) -> None:
        def emf(body: bytes) -> dict[str, bytes]:
            return {"mod.json": json.dumps({"id": "one", "version": "1.0.0", "main": "main.lua"}).encode(), "main.lua": body}

        placed = self.m.server / "emf" / "mods" / "one" / "main.lua"
        write_zip(self.m.mods / "one.zip", emf(b"-- 1"), top="one")
        self.m.sync()
        (self.m.mods / "one.zip").write_bytes(b"cut short")
        _capture_logs(self.m.sync)
        self.assertEqual(placed.read_bytes(), b"-- 1")
        write_zip(self.m.mods / "one.zip", emf(b"-- 2"), top="one")
        self.assertEqual(self.m.sync()["synced"], ["emf/mods/one"])
        self.assertEqual(placed.read_bytes(), b"-- 2")


if __name__ == "__main__":
    unittest.main()
