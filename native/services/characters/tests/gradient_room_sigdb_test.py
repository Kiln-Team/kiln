#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Static binary verification of body.gradient_room (LIMITS.md row 3) across all 7 clients and 6 servers.

python3 -I native/services/characters/tests/gradient_room_sigdb_test.py [--require-all] [--exe <path> ...]

Proves from the executables' own bytes:
  1. On all seven client builds (26404966..27410447), feature body.gradient_room resolves with every expected
     symbol and constant value.
  2. Capstone disassembly proves the exact 33rd-colour fault:
     - body/GradientMapInit allocates 0x78 bytes and calls body/GradientMapCreate with request=32 (0x20)
       and allowGrow=0 (xor r9d, r9d).
     - body/GradientInsert checks count >= threshold (+0x54 vs +0x50), calls body/GradientGrow (which
       immediately returns 0 when grow_allocator == NULL), and returns capacity (+0x10).
     - body/GradientRefill compares rax against capacity (+0x28), sets rdi = 0 (r12) when rax >= capacity,
       calls body/GradientTexAcquire, and writes through NULL (mov dword ptr [rdi], eax).
  3. On all six server builds (26404334..27410843), body.gradient_room is absent / server-excluded.
  4. Flipping one byte of each key captured operand or offset in memory turns body.gradient_room off.
"""
import argparse
import copy
import hashlib
import os
import sys
import unittest
from pathlib import Path

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[4]
sys.path.insert(0, str(ROOT / "tools" / "sigport"))
from capstone import CS_ARCH_X86, CS_MODE_64, Cs  # noqa: E402
from capstone.x86_const import X86_OP_IMM  # noqa: E402
from peimg import Image  # noqa: E402
from sides import merged  # noqa: E402
from sigdb_check import Resolver, parse  # noqa: E402

BIN = Path("/mnt/Dongus/kiln-wave/sfi/out/binaries")
CACHE = Path(os.environ.get("KILN_GAME_EXES_CACHE", Path.home() / ".local/state/kiln/exe-cache"))
CLIENT, SERVER = "client", "server"

CLIENTS = {
    "ce6fdba63e27744943b695921383a29133285d359e07671f6ca33a47e2147618": (26404966, {
        "body/GradientMapInit": 0x250E70, "body/GradientMapCreate": 0x250CD0,
        "body/GradientMapCreateFallible": 0x2515B0, "body/GradientMapDtor": 0x250B30,
        "body/GradientClear": 0x250BF0, "body/GradientDestroy": 0x250FE0,
        "body/GradientInsert": 0x2512C0, "body/GradientGrow": 0x2517C0,
        "body/GradientRefill": 0x251A40, "body/GradientGetRows": 0xE8E7A0,
        "body/GradientTexAcquire": 0x100C10, "body/GradientTexRelease": 0x107A70,
    }),
    "5d9ef2f140b8ed49e30dbee655841b89d08baec20f799a1817e171a18a850c77": (26430625, {
        "body/GradientMapInit": 0x250F50, "body/GradientMapCreate": 0x250DB0,
        "body/GradientMapCreateFallible": 0x251690, "body/GradientMapDtor": 0x250C10,
        "body/GradientClear": 0x250CD0, "body/GradientDestroy": 0x2510C0,
        "body/GradientInsert": 0x2513A0, "body/GradientGrow": 0x2518A0,
        "body/GradientRefill": 0x251B20, "body/GradientGetRows": 0xE8E880,
        "body/GradientTexAcquire": 0x100CE0, "body/GradientTexRelease": 0x107B40,
    }),
    "9dc2f50dbc4e1734e75bdfc1f76cba141e5013529fa2b6b3f1af04398470253c": (27054636, {
        "body/GradientMapInit": 0x253200, "body/GradientMapCreate": 0x253060,
        "body/GradientMapCreateFallible": 0x253940, "body/GradientMapDtor": 0x252EC0,
        "body/GradientClear": 0x252F80, "body/GradientDestroy": 0x253370,
        "body/GradientInsert": 0x253650, "body/GradientGrow": 0x253B50,
        "body/GradientRefill": 0x253DD0, "body/GradientGetRows": 0xEAE250,
        "body/GradientTexAcquire": 0x102500, "body/GradientTexRelease": 0x1093D0,
    }),
    "20f1d447dffba3f027295ce8923296305b3ca7cd3db7e582c6030b958c306e9d": (27063612, {
        "body/GradientMapInit": 0x253200, "body/GradientMapCreate": 0x253060,
        "body/GradientMapCreateFallible": 0x253940, "body/GradientMapDtor": 0x252EC0,
        "body/GradientClear": 0x252F80, "body/GradientDestroy": 0x253370,
        "body/GradientInsert": 0x253650, "body/GradientGrow": 0x253B50,
        "body/GradientRefill": 0x253DD0, "body/GradientGetRows": 0xEAED30,
        "body/GradientTexAcquire": 0x102500, "body/GradientTexRelease": 0x1093D0,
    }),
    "12360f808cd3116e4169269e7f8ffd012cdb37ed38956c8dbfebf3bc0bb4bc33": (27093864, {
        "body/GradientMapInit": 0x253330, "body/GradientMapCreate": 0x253190,
        "body/GradientMapCreateFallible": 0x253A70, "body/GradientMapDtor": 0x252FF0,
        "body/GradientClear": 0x2530B0, "body/GradientDestroy": 0x2534A0,
        "body/GradientInsert": 0x253780, "body/GradientGrow": 0x253C80,
        "body/GradientRefill": 0x253F00, "body/GradientGetRows": 0xEAF3C0,
        "body/GradientTexAcquire": 0x1023F0, "body/GradientTexRelease": 0x1092C0,
    }),
    "598f0973a2bc5752f0e9ce1f70a5fccbe1387f9b9a0a19100b8aa80dabdf21d6": (27234833, {
        "body/GradientMapInit": 0x253330, "body/GradientMapCreate": 0x253190,
        "body/GradientMapCreateFallible": 0x253A70, "body/GradientMapDtor": 0x252FF0,
        "body/GradientClear": 0x2530B0, "body/GradientDestroy": 0x2534A0,
        "body/GradientInsert": 0x253780, "body/GradientGrow": 0x253C80,
        "body/GradientRefill": 0x253F00, "body/GradientGetRows": 0xEAF6F0,
        "body/GradientTexAcquire": 0x102440, "body/GradientTexRelease": 0x109310,
    }),
    "189a2b130a91ebcd87a5735c48e54ec6f6e29f8c91db6d49c3fece672add8478": (27410447, {
        "body/GradientMapInit": 0x253330, "body/GradientMapCreate": 0x253190,
        "body/GradientMapCreateFallible": 0x253A70, "body/GradientMapDtor": 0x252FF0,
        "body/GradientClear": 0x2530B0, "body/GradientDestroy": 0x2534A0,
        "body/GradientInsert": 0x253780, "body/GradientGrow": 0x253C80,
        "body/GradientRefill": 0x253F00, "body/GradientGetRows": 0xEAF7C0,
        "body/GradientTexAcquire": 0x102440, "body/GradientTexRelease": 0x109310,
    }),
}

SERVERS = [
    (26404334, "c5c9fe50c6398d2adedd98923c2d04bf9d9b4af64c1447ac167cdf8f874ff84f"),
    (26430253, "f0d824be7fcd48ebfe2458ff5c28da26060c2074e3ec1fcac587e5a1d508aeb2"),
    (27054986, "d6037fd60049a7f4a596f8d5015441e27ffa8d607893ed57231d8cb1c08a3605"),
    (27094742, "3eda8e4e573afc5cea38620d1cc00edfc9944ccab1dc2a9fe8360dfe7c3ed956"),
    (27235125, "41bef0566eefafc2c40e44d40d3c95249c718958f11a4677980a063e9fa35ea3"),
    (27410843, "8fbc801bcbe6645cf0a37f8f98a7d9352e475506bb7118640f55e9037814a427"),
]

EXPECTED_CONSTS = {
    "body/gradient_reg.size": 0x78,
    "body/gradient_reg.render_system": 0x08,
    "body/gradient_reg.source": 0x10,
    "body/gradient_reg.map": 0x18,
    "body/gradient_reg.version": 0x70,
    "body/gradient_init.request": 32,
    "body/gradient_map.bits": 0x20,
    "body/gradient_map.capacity": 0x28,
    "body/gradient_map.keys": 0x40,
    "body/gradient_map.values": 0x58,
    "body/gradient_map.count": 0x6C,
    "body/gradient_map.cap_rel": 0x10,
    "body/gradient_map.threshold_rel": 0x50,
    "body/gradient_map.count_rel": 0x54,
    "body/gradient_row.stride": 0x24,
    "body/gradient_row.guid": 0x14,
    "body/gradient_row.type_hash": 0x3002D39D,
    "body/render.tex_loader": 0x16430,
    "body/render.tex_handles": 0x164D0,
    "body/tex_loader.free_count": 0x5A0,
    "body/tex_loader.map": 0x5D8,
    "body/tex_loader.key_shift": 5,
    "body/tex_pool.max_chunks": 0x18,
    "body/tex_pool.slots_per_chunk": 0x40,
    "body/tex_pool.live_count": 0x58,
}


def find_exe(side, steam, sha):
    if sha:
        p = CACHE / f"{sha}.exe"
        if p.is_file():
            return p
    name = "enshrouded.exe" if side == CLIENT else "enshrouded_server.exe"
    p = BIN / f"{side}-{steam}/{name}"
    if p.is_file():
        return p
    # Check build record for sha -> exe-cache (e.g. server 26404334).
    rec = ROOT / f"sigdb/builds/{side}/{steam}.json"
    if rec.is_file():
        import json
        d = json.loads(rec.read_text(encoding="utf-8"))
        bsha = d.get("exe_sha256")
        if bsha:
            p2 = CACHE / f"{bsha}.exe"
            if p2.is_file():
                return p2
    return None


def subdoc(doc, feature):
    symbols, pending, constants = {}, list(doc["features"][feature]["symbols"]), {}
    for c in doc["features"][feature]["constants"]:
        constants[c] = doc["constants"].get(c, {})
    while pending:
        name = pending.pop()
        if name in symbols:
            continue
        if name not in doc["symbols"]:
            hole = "{" + name + ":rel32}"
            pending += [n for n, d in doc["symbols"].items() if any(hole in f["pattern"] for f in d.get("find", []))]
            continue
        symbols[name] = doc["symbols"][name]
        pending += [f["scope"]["symbol"] for f in doc["symbols"][name]["find"] if "scope" in f]
    return {"symbols": symbols, "constants": constants, "features": {feature: doc["features"][feature]}}


def changed(image, at, data):
    raw = bytearray(image.img)
    raw[at:at + len(data)] = data
    out = copy.copy(image)
    out.img = bytes(raw)
    return out


def client_cases(path, sha):
    steam, pinned = CLIENTS[sha]

    class GradientRoomClientSigdb(unittest.TestCase):
        @classmethod
        def setUpClass(cls):
            cls.image = Image(path)
            cls.doc = subdoc(merged(ROOT / "sigdb/symbols/client.json"), "body.gradient_room")
            cls.symbols, cls.constants, cls.features = Resolver(cls.image, cls.doc).run()
            cls.cs = Cs(CS_ARCH_X86, CS_MODE_64)
            cls.cs.detail = True
            cls.cs.skipdata = True

        def decode(self, rva, size):
            return [i for i in self.cs.disasm(self.image.img[rva:rva + size], rva) if i.mnemonic != ".byte"]

        def test_feature_resolves_with_pinned_rvas_and_constants(self):
            self.assertTrue(
                self.features.get("body.gradient_room"),
                f"client {steam}: body.gradient_room off: "
                + str({k: v for k, v in self.symbols.items() if not v.get("ok")})
                + str({k: v for k, v in self.constants.items() if not v.get("ok")}),
            )
            for sym, want in pinned.items():
                got = self.symbols.get(sym, {})
                self.assertTrue(got.get("ok"), f"client {steam}: {sym}: {got}")
                self.assertEqual(got["rva"], want, f"client {steam}: {sym} expected {want:#x}, got {got['rva']:#x}")
            for c, want in EXPECTED_CONSTS.items():
                got = self.constants.get(c, {})
                self.assertTrue(got.get("ok"), f"client {steam}: const {c}: {got}")
                self.assertEqual(got["value"], want, f"client {steam}: const {c}")
            print(
                f"PASS client {steam}: init={self.symbols['body/GradientMapInit']['rva']:#x} "
                f"refill={self.symbols['body/GradientRefill']['rva']:#x} "
                f"fallible={self.symbols['body/GradientMapCreateFallible']['rva']:#x} "
                f"destroy={self.symbols['body/GradientDestroy']['rva']:#x} "
                f"acq={self.symbols['body/GradientTexAcquire']['rva']:#x} "
                f"rel={self.symbols['body/GradientTexRelease']['rva']:#x}"
            )

        def test_disassembly_proves_33rd_colour_null_write_fault(self):
            # 1. Init allocates 0x78 and constructs the embedded map with request=32 (0x20) and allowGrow=0 (xor r9d, r9d).
            init_ins = self.decode(self.symbols["body/GradientMapInit"]["rva"], 0xA0)
            init_txt = [(i.mnemonic, i.op_str) for i in init_ins]
            self.assertIn(("mov", "edx, 0x78"), init_txt, f"client {steam}: registry size")
            self.assertIn(("xor", "r9d, r9d"), init_txt, f"client {steam}: allowGrow=0")
            self.assertIn(("mov", "r8d, 0x20"), init_txt, f"client {steam}: request=32")
            init_calls = [i.operands[0].imm for i in init_ins if i.mnemonic == "call" and i.operands and i.operands[0].type == X86_OP_IMM]
            self.assertIn(self.symbols["body/GradientMapCreate"]["rva"], init_calls)

            # 2. GradientInsert checks count >= threshold (+0x54 vs +0x50), calls GradientGrow, returns capacity (+0x10) on false.
            ins_ins = self.decode(self.symbols["body/GradientInsert"]["rva"], 0x100)
            ins_txt = [(i.mnemonic, i.op_str) for i in ins_ins]
            self.assertIn(("mov", "ecx, dword ptr [rdi + 0x50]"), ins_txt)
            self.assertIn(("cmp", "dword ptr [rdi + 0x54], ecx"), ins_txt)
            self.assertIn(("mov", "r9, qword ptr [rdi + 0x10]"), ins_txt)
            ins_calls = [i.operands[0].imm for i in ins_ins if i.mnemonic == "call" and i.operands and i.operands[0].type == X86_OP_IMM]
            self.assertIn(self.symbols["body/GradientGrow"]["rva"], ins_calls)

            # 3. GradientGrow immediately returns 0 when [rcx] (grow_allocator) == 0.
            grow_ins = self.decode(self.symbols["body/GradientGrow"]["rva"], 0x40)
            grow_txt = [(i.mnemonic, i.op_str) for i in grow_ins]
            self.assertIn(("mov", "rdx, qword ptr [rcx]"), grow_txt)
            self.assertIn(("test", "rdx, rdx"), grow_txt)
            self.assertIn(("xor", "al, al"), grow_txt)

            # 4. GradientRefill sets rdi = r12 (0) when rax >= capacity, calls TexAcquire, then mov [rdi], eax (NULL write).
            ref_ins = self.decode(self.symbols["body/GradientRefill"]["rva"], 0x190)
            ref_txt = [(i.mnemonic, i.op_str) for i in ref_ins]
            self.assertIn(("xor", "r12d, r12d"), ref_txt)
            self.assertIn(("cmp", "rax, qword ptr [rbp + 0x28]"), ref_txt)
            self.assertIn(("mov", "rdi, r12"), ref_txt)
            self.assertIn(("mov", "dword ptr [rdi], eax"), ref_txt)
            # Verify mov [rdi], eax immediately follows call GradientTexAcquire.
            acq = self.symbols["body/GradientTexAcquire"]["rva"]
            found_null_store = False
            for idx, ins in enumerate(ref_ins[:-1]):
                if ins.mnemonic == "call" and ins.operands and ins.operands[0].type == X86_OP_IMM and ins.operands[0].imm == acq:
                    nxt = ref_ins[idx + 1]
                    if nxt.mnemonic == "mov" and nxt.op_str == "dword ptr [rdi], eax":
                        found_null_store = True
                        break
            self.assertTrue(found_null_store, f"client {steam}: expected mov [rdi], eax immediately after TexAcquire")

        def test_mutated_byte_turns_feature_off(self):
            for sym, strat_idx, capture in (
                ("body/GradientMapInit", 0, "body/gradient_init.request"),
                ("body/GradientMapInit", 0, "body/gradient_reg.size"),
                ("body/GradientRefill", 0, "body/gradient_reg.version"),
                ("@body/GradientRefill.loop", 0, "body/gradient_row.guid"),
                ("@body/GradientRefill.loop", 1, "body/gradient_map.values"),
                ("@body/GradientRefill.loop", 2, "body/gradient_row.stride"),
                ("@body/GradientInsert.grow", 0, "body/gradient_map.threshold_rel"),
                ("@body/GradientTexAcquire.pools", 0, "body/render.tex_loader"),
                ("@body/GradientTexPoolGetChunk.bounds", 0, "body/tex_pool.max_chunks"),
                ("@body/GradientTexLoaderLoad.room", 2, "body/tex_loader.free_count"),
            ):
                find = self.doc["symbols"][sym]["find"][strat_idx]
                rx, holes, _ = parse(find["pattern"])
                if "scope" in find:
                    lo = self.symbols[find["scope"]["symbol"]]["rva"]
                    hi = lo + find["scope"]["size"]
                else:
                    lo, hi = self.image.text_va, self.image.text_va + len(self.image.text)
                hits = Resolver(self.image, {}).scan(rx, lo, hi)
                self.assertEqual(len(hits), 1, f"client {steam}: {sym}[{strat_idx}] not unique")
                at = hits[0] + next(off for name, _, off in holes if name == capture)
                _, _, after = Resolver(changed(self.image, at, bytes([self.image.img[at] ^ 1])), self.doc).run()
                self.assertFalse(after.get("body.gradient_room"), f"client {steam}: mutating {capture} left feature on")

    GradientRoomClientSigdb.__name__ = f"GradientRoomClientSigdb_{steam}"
    GradientRoomClientSigdb.__qualname__ = GradientRoomClientSigdb.__name__
    return GradientRoomClientSigdb


def server_cases(path, steam):
    class GradientRoomServerAbsent(unittest.TestCase):
        def test_absent_on_server(self):
            # Server sigdb does not include client.d/body-gradient-room.json, and the client-only
            # ColorGradientRegistry functions are absent from dedicated server executables.
            sdoc = merged(ROOT / "sigdb/symbols/server.json")
            self.assertNotIn("body.gradient_room", sdoc.get("features", {}))
            image = Image(path)
            cdoc = subdoc(merged(ROOT / "sigdb/symbols/client.json"), "body.gradient_room")
            _, _, feats = Resolver(image, cdoc).run()
            self.assertFalse(feats.get("body.gradient_room"), f"server {steam}: client gradient feature unexpectedly resolved")
            print(f"PASS server {steam}: body.gradient_room absent (client-only)")

    GradientRoomServerAbsent.__name__ = f"GradientRoomServerAbsent_{steam}"
    GradientRoomServerAbsent.__qualname__ = GradientRoomServerAbsent.__name__
    return GradientRoomServerAbsent


def load(exes, require_all):
    suite = unittest.TestSuite()
    given = {hashlib.sha256(Path(e).read_bytes()).hexdigest(): Path(e) for e in exes}
    for sha, (steam, _) in CLIENTS.items():
        path = given.get(sha) if exes else find_exe(CLIENT, steam, sha)
        if path is None or not path.is_file():
            if require_all:
                raise SystemExit(f"missing required client build {steam} ({sha})")
            if not exes:
                suite.addTest(unittest.FunctionTestCase(lambda b=steam: (_ for _ in ()).throw(
                    unittest.SkipTest(f"client {b}: exe not on this host"))))
            continue
        suite.addTests(unittest.defaultTestLoader.loadTestsFromTestCase(client_cases(path, sha)))
    if not exes:
        for steam, sha in SERVERS:
            path = find_exe(SERVER, steam, sha)
            if path is None or not path.is_file():
                if require_all:
                    raise SystemExit(f"missing required server build {steam}")
                suite.addTest(unittest.FunctionTestCase(lambda b=steam: (_ for _ in ()).throw(
                    unittest.SkipTest(f"server {b}: exe not on this host"))))
                continue
            suite.addTests(unittest.defaultTestLoader.loadTestsFromTestCase(server_cases(path, steam)))
    return suite


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--require-all", action="store_true", help="fail if any of the 7 clients or 6 servers is missing")
    ap.add_argument("--exe", action="append", default=[], help="explicit client exe(s) to check")
    args = ap.parse_args()
    result = unittest.TextTestRunner(verbosity=1).run(load(args.exe, args.require_all))
    sys.exit(0 if result.wasSuccessful() else 1)
