# SPDX-License-Identifier: MIT
"""Check the client feet ray and the lifetime of its reader against each recorded game file."""
import argparse
import copy
import hashlib
import json
from pathlib import Path
import struct
import sys
import unittest

ROOT = Path(__file__).resolve().parents[4]
sys.path.insert(0, str(ROOT / "tools/sigport"))
sys.path.insert(0, str(ROOT / "tools/typegen"))
from catalog import read_descriptor  # noqa: E402
from peimg import Image  # noqa: E402
from sigdb_check import Resolver  # noqa: E402

# Feet call setup, backend choice, nearest, reader, try-lock, filter, cast, narrow phase, AddHit.
PINS = {
    27410447: (0x38f8b1, 0xa13c70, 0xa13d80, 0x9797e0, 0x8bf2c0, 0x9b7270, 0x3c1d0, 0x580480, 0x37b50),
    26430625: (0x38ae51, 0xa0c960, 0xa0ca70, 0x972b90, 0x8b89d0, 0x9b01b0, 0x3a550, 0x57a2b0, 0x35ed0),
    27054636: (0x38f691, 0xa13470, 0xa13580, 0x9792f0, 0x8bedd0, 0x9b6b90, 0x3c1d0, 0x57fc10, 0x37b50),
    27063612: (0x38f691, 0xa133e0, 0xa134f0, 0x979260, 0x8bed40, 0x9b6b00, 0x3c1d0, 0x57fc10, 0x37b50),
    27093864: (0x38f7c1, 0xa13930, 0xa13a40, 0x9793b0, 0x8bee40, 0x9b6e40, 0x3c1d0, 0x57fd40, 0x37b50),
    27234833: (0x38f8b1, 0xa13ba0, 0xa13cb0, 0x979710, 0x8bf230, 0x9b71a0, 0x3c1d0, 0x580410, 0x37b50),
}


class Ray(unittest.TestCase):
    def check_build(self, build, sites):
        image_path = self.binaries / f"client-{build}/enshrouded.exe"
        sha = hashlib.sha256(image_path.read_bytes()).hexdigest()
        record = json.loads((ROOT / f"sigdb/builds/client/{sha}.json").read_text())
        self.assertEqual((sha, build, True), (record["sha256"], record["steam_build"], record["verified"]))
        doc = json.loads((ROOT / "sigdb/symbols/client.d/queries-client-ray.json").read_text())
        image = Image(image_path)
        b = image.img
        syms, constants, features = Resolver(image, doc).run()
        key = "queries.client_ray"
        self.assertTrue(features[key] and record["features"][key])
        self.assertEqual(record["qualified"][key]["level"], "static")
        for hold in record.get("holds", []):
            self.assertNotEqual(hold.get("feature"), key)
            self.assertNotIn(hold.get("capability"), (key, "qualified/" + key))
        for name, value in zip(("physics", "lock", "scene"), (0x1a0, 0x1c, 0x10)):
            name = "queries/ray." + name
            self.assertEqual(constants[name]["value"], value)
            self.assertEqual(record["constants"][name], hex(value))
        feet, outer, nearest, reader, lock, mask, cast, narrow, add = sites
        for name, address in (("queries/ClientRayFilter", mask), ("queries/ClientRayCast", cast)):
            self.assertEqual(syms[name]["rva"], address)
            self.assertEqual(record["symbols"][name], hex(address))

        def at(pos, code):
            self.assertTrue(b.startswith(bytes.fromhex(code), pos), hex(pos))

        def rel(pos):
            return pos + 4 + struct.unpack_from("<i", b, pos)[0]

        def call(pos):
            at(pos, "e8")
            return rel(pos + 1)

        def program(name, flags, group, slot):
            encoded = name.encode()
            name_pos = b.index(encoded + b"\0")
            pos = b.index(struct.pack("<QQ", image.base + name_pos, len(encoded)))
            desc = read_descriptor(image, pos)
            self.assertEqual((desc["name"], desc["flags"]), (name, flags))
            self.assertIn(slot, desc["lists"][group])
            return struct.unpack_from("<Q", b, pos + 16)[0] - image.base

        program("client_update_animation_graph_2", 1, "write", "AnimationGraphComponent2")
        program("static_collider_client", 9, "write", "StaticClientCollider")
        foot_program = program("client_generic_feet_ik_raycast", 0x201, "sys_read", "ecs::ColliderSystem")
        helper = call(foot_program + 0x96)
        at(helper + 0xea, "c7 44 24 20 03 00 00 00")  # bit indices 3, 0
        self.assertEqual(call(helper + 0x3e5) + 0x1d1, feet)
        update = program("collider_system_client", 0x405, "sys_write", "ecs::ColliderSystem")
        at(update + 0x2b, "e9")
        backend = rel(update + 0x2c)
        at(backend + 0x1f, "48 8b 89 a0 01 00 00")
        at(backend + 0x3e, "e9")
        writer = rel(backend + 0x3f)
        at(writer + 0x1d, "4c 8d 71 1c")
        at(writer + 0x2f, "f0 41 81 06 00 00 01 00")
        self.assertEqual(call(feet + 42), outer)
        self.assertEqual(call(outer + 79), nearest)
        self.assertEqual(call(nearest + 0x172), reader)
        self.assertEqual([call(reader + off) for off in (0x37, 0x84, 0xe8)], [lock, mask, cast])
        at(lock + 0x14, "a9 00 00 ff ff 75 12 41 8b 11 90 3b d0 75 0a 8d 48 01 f0 41 0f b1 09")
        at(reader + 0x1e2, "f0 ff 0e")  # release
        at(mask + 0x27, "4c 89 59 10")
        at(nearest + 0x2ee, "41 8b 47 f8 ff c8 3d fe 03 00 00")  # players 1..1023
        self.assertEqual(call(cast + 0x195), narrow)
        at(cast + 0x19a, "48 8b 45 68")  # returns the number seen
        self.assertEqual(struct.unpack_from("<Q", b, rel(cast + 0x19) + 0x28)[0], image.base + add)
        at(add + 0x11d, "48 8b 47 60 48 85 c0")
        at(add + 0x13e, "8b 40 60 89 45 04")  # entity from body user data
        at(add + 0x1b9, "49 ff 46 30 48 8b 53 08 48 ff c2 48 3b 53 10 76 20 48 8b 43 18 48 85 c0 0f 84")
        at(add + 0x1ea, "48 6b 53 08 78")  # 120-byte stride
        at(add + 0x263, "f3 0f 11 42 50")  # point
        at(add + 0x275, "f3 0f 11 72 5c")  # normal
        at(add + 0x290, "44 0f 11 52 08")  # layer bits
        at(add + 0x2aa, "89 42 6c")       # entity
        at(add + 0x2bb, "f3 44 0f 11 72 68")  # fraction
        step = call(int(record["symbols"]["SimStep"], 16) + 0x21a)
        wait = int(record["symbols"]["WaitWorldJobs"], 16)
        at(wait + 7, "e9")
        runner = int(record["symbols"]["types/ProgramRunner"], 16)
        jobs = [(pos, rel(pos + 1)) for pos in range(step, step + 0xb50) if b[pos] == 0xe8]
        self.assertLess(next(p for p, dest in jobs if dest == runner), next(p for p, dest in jobs if dest == rel(wait + 8)))
        for component in ("ClientActor", "MovementCollider", "DespawnLink", "StaticClientCollider", "ClientCollider"):
            self.assertIn(("ecs::" + component + "\0").encode(), b)
        bad = copy.copy(image)
        bad.img = bytearray(b)
        for pos in (outer, reader + 0x37, reader + 0x84, reader + 0xe8):
            bad.img[pos] ^= 1
            self.assertFalse(Resolver(bad, doc).run()[2][key])
            bad.img[pos] ^= 1
        print(f"PASS client {build} feet ray, worker join, reader, collector, 4 refusals")

    def test_clients(self):
        for build, sites in PINS.items():
            with self.subTest(build=build):
                self.check_build(build, sites)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binaries", type=Path, required=True)
    Ray.binaries = parser.parse_args().binaries
    unittest.main(argv=[sys.argv[0]])
