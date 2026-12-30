#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Verify the renderer's real graph destructor and Vulkan backend dispatch table offline.
Pass explicit copies of the measured clients or servers. No game or driver calls.
"""
import copy
import json
import os
from pathlib import Path
import re
import struct
import sys

root = Path(__file__).resolve().parents[4]
sys.path.insert(0, str(root / "tools/sigport"))
from peimg import Image
from sigdb_check import Resolver

parts = root / "sigdb/symbols/client.d"
mesh = json.loads((parts / "mesh-recording.json").read_text())
depth = json.loads((parts / "mesh-depth.json").read_text())
preview = json.loads((parts / "character-preview.json").read_text())
assert set(mesh["constants"]) == set().union(*(v["constants"] for v in mesh["features"].values()))
for entry in ("MeshBuffer", "MeshPipelineCreate", "MeshLayoutCreate", "GraphClose", "MeshObjectRelease"):
    assert "render/" + entry in mesh["features"]["render.mesh_device"]["symbols"]

def i32(raw):
    return struct.unpack("<i", raw)[0]


def motion_format(code):
    """The format renderView gives the picture it hands the upscaler pass as motion. It must be one a mesh can draw into."""
    # The pass's inputs: the view's lit colour at +0x10, the depth at +0x20, the motion at +0x30.
    calls = [m for m in re.finditer(
        rb"\x0f\x10\x83(....)\x48\x8d\x8d....\x0f\x11\x85(....)\x0f\x10\x00\x0f\x11\x85(....)"
        rb"\x0f\x10\x8b(....)\x0f\x11\x8d(....)", code, re.S)
        if i32(m[3]) - i32(m[2]) == 16 and i32(m[5]) - i32(m[2]) == 32]
    assert len(calls) == 1
    # The view's pictures start with the depth pair, the lit colour is two handles on. Usage bits 3 (attachment), 2 and 6.
    at = i32(calls[0][4]) - (i32(calls[0][1]) - 0x20)
    made = [m[1][0] for m in re.finditer(
        rb"\x66\xc7\x45.\x03\x02\xc6\x45.\x06.{0,64}?\x49\x8d\x95" + re.escape(struct.pack("<i", at)) +
        rb"\x49\x8b\x4f\x18\x4c\x8d\x44\x24\x30\xc6\x44\x24\x45(.)\xe8", code, re.S)]
    assert len(made) == 1
    return made[0]


kiln_motion = int(re.search(r"kMotionFormat = (\d+);", (root / "native/services/ui/mesh_recorder.h").read_text())[1])
for exe in map(Path, sys.argv[1:]):
    image = Image(exe)
    found, values, features = Resolver(image, copy.deepcopy(mesh)).run()
    early, dims, stages = Resolver(image, copy.deepcopy(depth)).run()
    if "server" in exe.name.lower() or str(exe) == os.getenv("KILN_SERVER_EXE"):
        assert not any(features.values())
        assert not any(stages.values())
        print(exe.parent.name, "no mesh recorder")
        continue
    assert all(features.values()), (exe, [k for k, m in found.items() if not m["ok"]])
    if "26430625" in exe.parent.name:
        assert not stages["render.mesh_depth"] and not stages["render.mesh_motion"]
    else:
        assert all(stages.values()), (exe, [k for k, m in early.items() if not m["ok"]])
        assert dims["mesh/input.motion"]["value"] == 48 and dims["mesh/input.exposure"]["value"] == 160
        assert dims["mesh/state.viewport"]["value"] == 168 and dims["mesh/state.half"]["value"] == 544
        assert dims["mesh/state.depth_index"]["value"] == 2128
        assert motion_format(bytes(image.img)) == kiln_motion, (exe, motion_format(bytes(image.img)))
        print(exe.parent.name, "checked selector, viewport, exposure, motion with its format and half depth")
    p, constants, _ = Resolver(image, copy.deepcopy(preview)).run()
    vtable = p["preview/VulkanBackendVtable"]["rva"]
    assert vtable
    for offset, fn in [(56, "MeshLayoutCreate"), (64, "MeshPipelineCreate")]:
        function = struct.unpack_from("<Q", image.img, vtable + offset)[0] - image.base
        assert function == found["render/" + fn]["rva"], (exe, fn, hex(function))
    assert found["mesh/CloseImage"]["rva"] == p["preview/ImageRelease"]["rva"]
    assert values["mesh/graph.textures"]["value"] == constants["preview/owner.textures"]["value"]
    assert values["mesh/backend.vulkan"]["value"] == constants["preview/backend.vulkan"]["value"]
    assert values["mesh/graph.buffers"]["value"] != values["mesh/graph.textures"]["value"]
    print(exe.parent.name, "checked both backend slots, image drops, texture and buffer tables")
