#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""A damaged model file ends the cook with one sentence that names the file, in both tools (cook/gltf.py `check_shape`, `parse_json`, `_load`)."""
import contextlib
import io
import json
import struct
import sys
import tempfile
import unittest
from pathlib import Path

TOOLS = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(TOOLS / "modelcook"), str(TOOLS / "animcook"), str(TOOLS)]

import animcook  # noqa: E402
from anicook.gltfdoc import Doc  # noqa: E402
from cook import gltf  # noqa: E402

GOOD = {"asset": {"version": "2.0"}, "nodes": [{"name": "root", "children": [1]}, {"name": "tip"}]}


def glb(doc, chunk=b"", cut=0):
    raw = json.dumps(doc).encode()
    raw += b" " * (-len(raw) % 4)
    body = struct.pack("<II", len(raw), 0x4E4F534A) + raw + (struct.pack("<II", len(chunk), 0x004E4942) + chunk if chunk else b"")
    out = struct.pack("<4sII", b"glTF", 2, 12 + len(body)) + body
    return out[:len(out) - cut] if cut else out


class BrokenFiles(unittest.TestCase):
    def setUp(self):
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        self.dir = Path(d.name)

    def file(self, data, name="hat.gltf"):
        p = self.dir / name
        p.write_bytes(data if isinstance(data, bytes) else json.dumps(data).encode())
        return p

    def refused(self, path, *words):
        for read in (gltf._load, Doc):
            with self.subTest(read=read.__name__), self.assertRaises(gltf.GltfError) as e:
                read(path)
            text = str(e.exception)
            self.assertNotIn("\n", text)
            for w in (path.name, *words):
                self.assertIn(w, text)

    def test_lists_that_are_none(self):
        self.refused(self.file({**GOOD, "nodes": "broken-not-an-array"}), "'nodes' is not a list of objects")
        self.refused(self.file({**GOOD, "nodes": {"0": {}}}), "'nodes'")
        self.refused(self.file({**GOOD, "skins": [None]}), "'skins'")
        self.refused(self.file({**GOOD, "buffers": "x"}), "'buffers'")
        self.refused(self.file(glb({**GOOD, "nodes": 7}), "hat.glb"), "'nodes'")

    def test_children_that_are_no_nodes(self):
        for kids in ([2], [-1], ["tip"], [1.0], [True], "1", 1):
            self.refused(self.file({**GOOD, "nodes": [{"children": kids}, {}]}), "node 0 has a child that is no node")

    def test_no_json_and_no_gltf(self):
        self.refused(self.file(b"{ \"nodes\": ["), "its JSON does not read")
        self.refused(self.file(b"\xff\xfe\x00"), "its JSON does not read")
        self.refused(self.file(b"[]"), "is no glTF file")
        self.refused(self.file(b"null"), "is no glTF file")

    def test_buffers_that_do_not_read(self):
        self.refused(self.file({**GOOD, "buffers": [{"uri": "hat.bin", "byteLength": 4}]}), "needs the file hat.bin beside it")
        self.refused(self.file({**GOOD, "buffers": [{"uri": 5}]}), "the uri of buffer 0")
        self.refused(self.file({**GOOD, "buffers": [{"uri": "data:none"}]}), "the data of buffer 0")
        with self.assertRaisesRegex(gltf.GltfError, "hat.glb is cut off"):
            gltf._load(self.file(glb(GOOD)[:14], "hat.glb"))

    def test_good_files_read_as_before(self):
        for data, name in ((GOOD, "hat.gltf"), (glb(GOOD), "hat.glb"), (glb({**GOOD, "buffers": [{"byteLength": 4}]}, b"abcd"), "hat.glb")):
            p = self.file(data, name)
            self.assertEqual(gltf._load(p)[0]["nodes"], GOOD["nodes"])
            self.assertEqual(Doc(p).names, ["root", "tip"])
        # null says the same as a key that is not there
        p = self.file({**GOOD, "nodes": [{"name": "root", "children": None}], "skins": None})
        self.assertEqual(gltf._load(p)[0], {"asset": GOOD["asset"], "nodes": [{"name": "root"}]})

    def test_a_cook_ends_with_one_line(self):
        self.file({"asset": {"version": "2.0"}, "nodes": "broken-not-an-array"})
        recipe = self.dir / "mod" / "assets" / "cook.json"
        recipe.parent.mkdir(parents=True)
        recipe.write_text(json.dumps({"format": 1, "tool": "animcook", "out": "cooked", "mod": "broken-hat",
                                      "steps": [{"op": "skeleton", "name": "s", "gltf": "../../hat.gltf"}]}))
        err = io.StringIO()
        with contextlib.redirect_stderr(err), contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(animcook.main(["recipe", str(recipe)]), 2)
        self.assertEqual(err.getvalue().strip().splitlines()[-1],
                         "animcook: step 0 (skeleton): hat.gltf is a broken glTF file ('nodes' is not a list of objects): export the model again")
        self.assertNotIn("Traceback", err.getvalue())


if __name__ == "__main__":
    unittest.main()
