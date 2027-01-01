# SPDX-License-Identifier: MIT
"""Package cooks under the default-length Steam path. Only writes inside a temporary directory."""
import contextlib
import ctypes
import errno
import hashlib
import io
import json
import os
import pickle
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

TOOLS = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(TOOLS / "modelcook"))
from cook import cookpaths as CP  # noqa: E402


class PackagePaths(unittest.TestCase):
    def test_hashes_belong_to_immutable_buffers_only(self):
        buf = bytearray(b"same")
        data = bytes(buf)
        expected = hashlib.sha256(data).hexdigest()
        digest = CP.output_hasher()
        with mock.patch.object(hashlib, "sha256", wraps=hashlib.sha256) as h:
            self.assertEqual(digest(data), expected)
            self.assertEqual(digest(data), expected)
            self.assertEqual(h.call_count, 1)
            self.assertEqual(digest(buf), expected)
            buf[0] += 1
            self.assertNotEqual(digest(buf), expected)
            self.assertEqual(h.call_count, 3)
            self.assertEqual(CP.output_hasher()(data), expected)
            self.assertEqual(h.call_count, 4)

    def test_new_leaf_needs_no_listing_and_no_result_is_kept(self):
        with tempfile.TemporaryDirectory() as d:
            mod = Path(d)
            folder = mod / "assets/cooked"
            folder.mkdir(parents=True)
            recipe = mod / "assets/cook.json"
            leaf = folder / "fresh"
            with mock.patch.object(os, "listdir", wraps=os.listdir) as listing:
                self.assertEqual(CP.cooked(recipe, leaf, "new"), leaf)
                self.assertNotIn(mock.call(folder), listing.call_args_list)
            CP.write(leaf, b"original")
            with mock.patch.object(os, "listdir", wraps=os.listdir) as listing:
                self.assertEqual(CP.cooked(recipe, leaf, "existing"), leaf)
                self.assertNotIn(mock.call(folder), listing.call_args_list)
            if os.name != "nt":
                leaf.unlink()
                leaf.symlink_to(mod / "gone")
                with self.assertRaises(CP.Refused):
                    CP.cooked(recipe, leaf, "again")
                with self.assertRaises(CP.Refused):
                    CP.write(leaf, b"replacement")
                self.assertFalse((mod / "gone").exists())

    def test_ledger_material_in_default_steam_folder(self):
        length = len(r"C:\Program Files (x86)\Steam\steamapps\common\Enshrouded")
        self.assertEqual(length, 56)
        with tempfile.TemporaryDirectory() as d:
            base = Path(d).absolute()
            game = base / ("g" * max(1, length - len(str(base)) - 1))
            mod = game / "kiln/data/kiln-storage-terminal/.kiln-content" / ("a" * 64)
            recipe = mod / "assets/cook.json"
            recipe.parent.mkdir(parents=True)
            recipe.write_text("{}")
            image = recipe.parent / "cooked/materials/flamebound-ledger/Ember-stained_slate_albedo.png"
            target = CP.cooked(recipe, image, "texture")
            old_tmp = target.with_name(f".{target.name}.0123456789ab.cook-tmp")
            self.assertEqual(len(str(target)) - len(str(game)) + length, 240)
            self.assertEqual(len(str(old_tmp)) - len(str(game)) + length, 263)
            real_open = os.open
            created = []

            def open_temp(path, flags, mode):
                # Emulate legacy MAX_PATH even on runners with long paths enabled.
                if len(path.name) + len(str(old_tmp)) - len(old_tmp.name) - len(str(game)) + length >= 260:
                    raise FileNotFoundError(errno.ENOENT, "temporary filename too long", str(path))
                self.assertEqual(path.parent, target.parent)
                self.assertTrue(flags & os.O_EXCL)
                created.append(path.name)
                return real_open(path, flags, mode)

            with mock.patch.object(os, "open", open_temp):
                self.assertEqual(CP.write(target, b"old"), target)
                self.assertEqual(CP.write(target, b"new"), target)
            self.assertEqual(target.read_bytes(), b"new")
            self.assertEqual(len(set(created)), 2)
            self.assertTrue(all(target.name not in name for name in created))
            self.assertEqual(list(target.parent.iterdir()), [target])

    def test_near_component_limit_and_cleanup_after_failed_replace(self):
        with tempfile.TemporaryDirectory() as d:
            path = Path(d) / ("x" * 238 + ".png")
            CP.write(path, b"first")
            with mock.patch.object(os, "replace", side_effect=PermissionError("in use")):
                with self.assertRaises(PermissionError):
                    CP.write(path, b"second")
            self.assertEqual([f.name for f in path.parent.iterdir()], [path.name])
            self.assertEqual(CP.fs_path(path).read_bytes(), b"first")

    def test_what_a_cook_replaces_of_the_mods_own_files_is_kept_and_noted_first(self):
        """What Kiln reads after a failed cook to take this cook's writes out again and leave the author's (cook.rs `SetAside::undo`)."""
        sha = lambda b: hashlib.sha256(b).hexdigest()
        with tempfile.TemporaryDirectory() as d:
            kept, mod = Path(d) / "kept", Path(d) / "mod"
            manifest, blocks = mod / "assets/assets.json", mod / "blocks/gl\u00f6ckchen.materials.json"
            kept.mkdir()
            CP.write(manifest, b"1")
            self.assertEqual(list(kept.iterdir()), [], "a tool run by hand keeps nothing")
            with mock.patch.dict(os.environ, KILN_COOK_REPLACED=str(kept)):
                CP.write(manifest, b"2")
                CP.write(mod / "assets/cooked/a.bin", b"made here")
                CP.write(blocks, b"3")
                with mock.patch.object(os, "replace", side_effect=PermissionError("in use")), self.assertRaises(PermissionError):
                    CP.write(manifest, b"4")
            want = [(sha(b"1"), sha(b"2"), "assets.json"), ("-", sha(b"3"), blocks.name), (sha(b"2"), sha(b"4"), "assets.json")]
            self.assertEqual((kept / "writes").read_bytes().decode(), "".join(" ".join(w) + "\n" for w in want))
            self.assertEqual({f.name: f.read_bytes() for f in kept.iterdir() if f.name != "writes"}, {sha(b"1"): b"1", sha(b"2"): b"2"})
            notes = (kept / "writes").read_bytes()
            real = Path.write_bytes

            def full(path, data):
                if path.parent == kept:
                    raise OSError(28, "No space left on device")
                return real(path, data)
            for folder, text in ((Path(d) / "gone", b"5"), (kept, b"6")):
                with mock.patch.dict(os.environ, KILN_COOK_REPLACED=str(folder)), mock.patch.object(Path, "write_bytes", full):
                    CP.write(manifest, text)
                self.assertEqual((manifest.read_bytes(), (kept / "writes").read_bytes()), (text, notes), "no room for the copy stops no cook, and nothing is noted")

    def test_tool_copies_match(self):
        copies = [(TOOLS / package / "cookpaths.py").read_bytes() for package in
                  ("modelcook/cook", "animcook/anicook", "soundcook/sndcook", "impact/impact")]
        self.assertEqual(len(set(copies)), 1)

    @unittest.skipUnless(os.name == "nt", "needs Windows path handling")
    def test_windows_deep_package_keeps_logical_receipt_paths(self):
        with tempfile.TemporaryDirectory() as d:
            game = Path(d)
            mod = game / "kiln/data/kiln-storage-terminal/.kiln-content" / ("a" * 64)
            recipe = mod / "assets/cook.json"
            recipe.parent.mkdir(parents=True)
            recipe.write_text("{}")
            target = CP.cooked(recipe, "cooked/" + "deep/" * 34 + "image.png", "texture")
            self.assertGreater(len(str(target)), 260)
            self.assertTrue(str(CP.fs_path(target)).startswith("\\\\?\\"))
            self.assertEqual(CP.fs_path(CP.fs_path(target)), CP.fs_path(target))
            self.assertEqual(CP.write(target, b"asset"), target)
            self.assertTrue(CP.matches(target, hashlib.sha256(b"asset").hexdigest()))
            self.assertFalse(CP.matches(target, hashlib.sha256(b"other").hexdigest()))
            with mock.patch.dict(os.environ, KILN_COOK_RECEIPT="1"):
                doc = json.loads(CP.receipt(game, recipe, "modelcook", {target: b"asset"}).read_bytes())
            self.assertEqual(doc["mod"], str(mod))
            self.assertEqual(list(doc["files"]), [target.relative_to(recipe.parent).as_posix()])
            unc = Path(r"\\server\share") / ("subfolder/" * 32)
            self.assertTrue(str(CP.fs_path(unc)).startswith("\\\\?\\UNC\\server\\share\\"))


class _FakeWinFunc:
    def __init__(self, impl):
        self.impl = impl
        self.argtypes = None
        self.restype = None
        self.calls = 0

    def __call__(self, *args):
        self.calls += 1
        return self.impl(*args)


class _FakeNtdll:
    def __init__(self, version=(10, 0, 15063), status=0, peb_addr=0, has_peb=True):
        self.seen_version_size = None

        def rtl_get_version(ver_ptr):
            ver = ver_ptr._obj
            self.seen_version_size = ver.dwOSVersionInfoSize
            ver.dwMajorVersion, ver.dwMinorVersion, ver.dwBuildNumber = version
            return status

        self.RtlGetVersion = _FakeWinFunc(rtl_get_version)
        if has_peb:
            self.RtlGetCurrentPeb = _FakeWinFunc(lambda: peb_addr)


class LongPathFlag(unittest.TestCase):
    def test_sets_peb_bit_on_supported_windows(self):
        for version in ((10, 0, 15063), (10, 0, 26100), (10, 1, 0), (11, 0, 0)):
            peb = ctypes.create_string_buffer(b"\x11\x22\x33\x24\x55\x66\x77\x88", 8)
            fake = _FakeNtdll(version=version, peb_addr=ctypes.addressof(peb))
            out, err = io.StringIO(), io.StringIO()
            with mock.patch.object(os, "name", "nt"), \
                    mock.patch.object(ctypes, "WinDLL", return_value=fake, create=True) as windll, \
                    contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
                self.assertTrue(CP._enable_long_paths(), version)
                self.assertTrue(CP._enable_long_paths(), version)
            windll.assert_called_with("ntdll")
            self.assertEqual(fake.seen_version_size, 276)
            self.assertEqual(len(fake.RtlGetVersion.argtypes), 1)
            self.assertEqual(ctypes.sizeof(fake.RtlGetVersion.argtypes[0]._type_), 276)
            self.assertIs(fake.RtlGetVersion.restype, ctypes.c_int32)
            self.assertEqual(fake.RtlGetCurrentPeb.argtypes, [])
            self.assertIs(fake.RtlGetCurrentPeb.restype, ctypes.c_void_p)
            self.assertEqual(peb.raw, b"\x11\x22\x33\xa4\x55\x66\x77\x88")
            self.assertEqual((out.getvalue(), err.getvalue()), ("", ""))

    def test_skips_older_windows_and_silent_on_errors(self):
        initial = b"\x11\x22\x33\x24\x55\x66\x77\x88"
        for version in ((10, 0, 15062), (6, 3, 9600), (6, 1, 7601)):
            peb = ctypes.create_string_buffer(initial, 8)
            fake = _FakeNtdll(version=version, peb_addr=ctypes.addressof(peb))
            out, err = io.StringIO(), io.StringIO()
            with mock.patch.object(os, "name", "nt"), \
                    mock.patch.object(ctypes, "WinDLL", return_value=fake, create=True), \
                    contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
                self.assertFalse(CP._enable_long_paths(), version)
            self.assertEqual(fake.RtlGetCurrentPeb.calls, 0)
            self.assertEqual(peb.raw, initial)
            self.assertEqual((out.getvalue(), err.getvalue()), ("", ""))

        for fake in (
            _FakeNtdll(version=(10, 0, 19045), status=-1073741823, peb_addr=1234),
            _FakeNtdll(version=(10, 0, 19045), status=0, peb_addr=0),
            _FakeNtdll(version=(10, 0, 19045), status=0, peb_addr=None),
            _FakeNtdll(version=(10, 0, 19045), status=0, has_peb=False),
        ):
            out, err = io.StringIO(), io.StringIO()
            with mock.patch.object(os, "name", "nt"), \
                    mock.patch.object(ctypes, "WinDLL", return_value=fake, create=True), \
                    contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
                self.assertFalse(CP._enable_long_paths())
            self.assertEqual((out.getvalue(), err.getvalue()), ("", ""))

        out, err = io.StringIO(), io.StringIO()
        with mock.patch.object(os, "name", "nt"), \
                mock.patch.object(ctypes, "WinDLL", side_effect=OSError("no ntdll"), create=True), \
                contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            self.assertFalse(CP._enable_long_paths())
        self.assertEqual((out.getvalue(), err.getvalue()), ("", ""))

        with mock.patch.object(os, "name", "posix"), \
                mock.patch.object(ctypes, "WinDLL", side_effect=AssertionError("must not call WinDLL"), create=True):
            self.assertFalse(CP._enable_long_paths())

    def test_server_audit_hook_not_disturbed(self):
        with tempfile.TemporaryDirectory() as d:
            root = Path(d)
            work = root / "work"
            game = root / "game"
            outside = root / "outside"
            for folder in (work, game, outside):
                folder.mkdir()
            (work / "inside.txt").write_text("ok", encoding="utf-8")
            (outside / "secret.txt").write_text("no", encoding="utf-8")
            script = (
                "import ctypes, os, pathlib, sys\n"
                "from pathlib import Path\n"
                "from unittest import mock\n"
                "tools, work, outside = Path(sys.argv[1]), Path(sys.argv[2]), Path(sys.argv[3])\n"
                "sys.path[:0] = [str(tools / 'modelcook'), str(tools / 'animcook')]\n"
                "from cook import cookpaths as cp1\n"
                "from anicook import cookpaths as cp2\n"
                "peb = ctypes.create_string_buffer(b'\\x01\\x02\\x03\\x24\\x05\\x06\\x07\\x08', 8)\n"
                "class Fn:\n"
                "    def __init__(self, f): self.f, self.argtypes, self.restype = f, None, None\n"
                "    def __call__(self, *a): return self.f(*a)\n"
                "class Fake:\n"
                "    def __init__(self):\n"
                "        def gv(p):\n"
                "            v = p._obj\n"
                "            v.dwMajorVersion, v.dwMinorVersion, v.dwBuildNumber = 10, 0, 19045\n"
                "            return 0\n"
                "        self.RtlGetVersion = Fn(gv)\n"
                "        self.RtlGetCurrentPeb = Fn(lambda: ctypes.addressof(peb))\n"
                "def fake_windll(name):\n"
                "    sys.audit('ctypes.dlopen', name)\n"
                "    return Fake()\n"
                "path_cls = pathlib.WindowsPath if os.name == 'nt' else pathlib.PosixPath\n"
                "with mock.patch.object(cp1, 'Path', path_cls), mock.patch.object(cp2, 'Path', path_cls), \\\n"
                "        mock.patch.object(os, 'name', 'nt'), mock.patch.object(ctypes, 'WinDLL', fake_windll, create=True):\n"
                "    assert cp1._enable_long_paths() is True\n"
                "    assert cp2._enable_long_paths() is True\n"
                "assert peb.raw == b'\\x01\\x02\\x03\\xa4\\x05\\x06\\x07\\x08'\n"
                "assert (work / 'inside.txt').read_text(encoding='utf-8') == 'ok'\n"
                "try:\n"
                "    (outside / 'secret.txt').read_text(encoding='utf-8')\n"
                "except PermissionError:\n"
                "    pass\n"
                "else:\n"
                "    raise AssertionError('audit hook did not block outside read')\n"
            )
            env = {k: v for k, v in os.environ.items() if not k.startswith("KILN_")}
            env.update(KILN_SERVER_COOK="1", KILN_SERVER_WORK=str(work), KILN_SERVER_GAME=str(game))
            res = subprocess.run([sys.executable, "-I", "-c", script, str(TOOLS), str(work), str(outside)],
                                 env=env, capture_output=True, text=True)
            self.assertEqual(res.returncode, 0, res.stderr or res.stdout)

    def test_cook_entrypoints_and_helper_import_cookpaths(self):
        env = {k: v for k, v in os.environ.items() if k != "KILN_SERVER_COOK"}
        check_entries = (
            "import ctypes, importlib.util, os, sys\n"
            "from pathlib import Path\n"
            "tools = Path(sys.argv[1])\n"
            "kind, expected = sys.argv[2], sys.argv[3]\n"
            "if kind == 'impact':\n"
            "    sys.path.insert(0, str(tools / 'impact'))\n"
            "    import impact.cli\n"
            "else:\n"
            "    spec = importlib.util.spec_from_file_location('_entry', tools / kind)\n"
            "    mod = importlib.util.module_from_spec(spec)\n"
            "    spec.loader.exec_module(mod)\n"
            "assert expected in sys.modules, (kind, expected)\n"
            "if os.name == 'nt' and sys.getwindowsversion()[:3] >= (10, 0, 15063):\n"
            "    fn = ctypes.WinDLL('ntdll').RtlAreLongPathsEnabled\n"
            "    fn.argtypes, fn.restype = [], ctypes.c_uint8\n"
            "    assert fn() == 1, kind\n"
        )
        for kind, expected in (
            ("modelcook/modelcook.py", "cook.cookpaths"),
            ("animcook/animcook.py", "anicook.cookpaths"),
            ("soundcook/soundcook.py", "sndcook.cookpaths"),
            ("impact", "impact.cookpaths"),
        ):
            res = subprocess.run([sys.executable, "-I", "-c", check_entries, str(TOOLS), kind, expected],
                                 env=env, capture_output=True, text=True)
            self.assertEqual(res.returncode, 0, f"{kind}: {res.stderr or res.stdout}")

        with tempfile.TemporaryDirectory() as d:
            probe = Path(d) / "helper_probe.py"
            probe.write_text(
                "import ctypes, os, sys\n"
                "def work(_ctx):\n"
                "    def piece(jobs):\n"
                "        enabled = None\n"
                "        if os.name == 'nt' and sys.getwindowsversion()[:3] >= (10, 0, 15063):\n"
                "            fn = ctypes.WinDLL('ntdll').RtlAreLongPathsEnabled\n"
                "            fn.argtypes, fn.restype = [], ctypes.c_uint8\n"
                "            enabled = int(fn())\n"
                "        for _ in jobs:\n"
                "            yield (os.getpid(), 'cook.cookpaths' in sys.modules, enabled)\n"
                "    return piece\n",
                encoding="utf-8",
            )
            sys.path.insert(0, d)
            try:
                import helper_probe  # noqa: E402
                with subprocess.Popen(
                    [sys.executable, "-I", str(TOOLS / "modelcook/cook/helper.py")],
                    stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env,
                ) as proc:
                    try:
                        pickle.dump([str(TOOLS / "modelcook"), d, *sys.path], proc.stdin)
                        pickle.dump((helper_probe.work, None), proc.stdin)
                        pickle.dump([0], proc.stdin)
                        proc.stdin.flush()
                        pid, imported, enabled = pickle.load(proc.stdout)
                        proc.stdin.close()
                        err = proc.stderr.read().decode("utf-8", "replace")
                        rc = proc.wait(timeout=10)
                    finally:
                        if proc.poll() is None:
                            proc.kill()
                            proc.wait(timeout=5)
                self.assertEqual(rc, 0, err)
                self.assertNotEqual(pid, os.getpid())
                self.assertTrue(imported, "helper.py must import cookpaths even outside server cooks")
                if os.name == "nt" and sys.getwindowsversion()[:3] >= (10, 0, 15063):
                    self.assertEqual(enabled, 1)
            finally:
                sys.path.remove(d)
                sys.modules.pop("helper_probe", None)

    @unittest.skipUnless(os.name == "nt", "needs Windows")
    def test_windows_rtl_are_long_paths_enabled_and_plain_open(self):
        if sys.getwindowsversion()[:3] < (10, 0, 15063):
            self.skipTest("Windows < 10.0.15063")
        fn = ctypes.WinDLL("ntdll").RtlAreLongPathsEnabled
        fn.argtypes = []
        fn.restype = ctypes.c_uint8
        self.assertEqual(fn(), 1)
        with tempfile.TemporaryDirectory() as d:
            deep = Path(d)
            for i in range(9):
                deep = deep / f"segment_{i}_{'a' * 24}"
            deep = deep / "recipe.json"
            self.assertGreaterEqual(len(str(deep)), 270)
            self.assertFalse(str(deep).startswith("\\\\?\\"))
            payload = b'{"format": 1}\n'
            CP.write(deep, payload)
            with open(str(deep), "rb") as f:
                self.assertEqual(f.read(), payload)
            child = (
                "import ctypes, sys\n"
                "tools, target = sys.argv[1], sys.argv[2]\n"
                "ntdll = ctypes.WinDLL('ntdll')\n"
                "fn = ntdll.RtlAreLongPathsEnabled\n"
                "fn.argtypes, fn.restype = [], ctypes.c_uint8\n"
                "if int(fn()) != 0:\n"
                "    get_peb = ntdll.RtlGetCurrentPeb\n"
                "    get_peb.argtypes, get_peb.restype = [], ctypes.c_void_p\n"
                "    peb = get_peb()\n"
                "    assert peb\n"
                "    bf = ctypes.c_uint8.from_address(peb + 3)\n"
                "    bf.value &= 0x7F\n"
                "    assert int(fn()) == 0, 'failed to clear PEB long-path bit in child'\n"
                "try:\n"
                "    open(target, 'rb').close()\n"
                "except OSError:\n"
                "    pass\n"
                "else:\n"
                "    raise AssertionError('plain long path opened before cookpaths import')\n"
                "sys.path.insert(0, tools)\n"
                "from cook import cookpaths\n"
                "assert int(fn()) == 1, 'RtlAreLongPathsEnabled still 0 after cookpaths import'\n"
                "with open(target, 'rb') as f:\n"
                "    data = f.read()\n"
                "assert data == b'{\"format\": 1}\\n', data\n"
            )
            env = {k: v for k, v in os.environ.items() if k != "KILN_SERVER_COOK"}
            res = subprocess.run([sys.executable, "-I", "-c", child, str(TOOLS / "modelcook"), str(deep)],
                                 env=env, capture_output=True, text=True)
            self.assertEqual(res.returncode, 0, res.stderr or res.stdout)


if __name__ == "__main__":
    unittest.main()
