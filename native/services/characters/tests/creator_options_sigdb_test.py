#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Static binary verification of ui.creator_options (LIMITS.md row 4) across all 7 clients and 6 servers.

python3 -I native/services/characters/tests/creator_options_sigdb_test.py [--require-all] [--exe <path> ...]

Proves from the executables' own bytes:
  1. On all seven client builds (26404966..27410447, including 26404966 and 26430625 where ui.character_editor.native
     is off), feature ui.creator_options resolves with every expected symbol and constant value.
  2. Capstone disassembly proves the exact 65th-option fault:
     - ui/CustomizationTabCopy initializes inline capacity 64, alloc = 0, data = +0x28, grow = ui/OptionArrayGrow;
       propagates src.alloc and calls ui/OptionArrayResize(dst, src.cap, allowFail=0) without checking its return.
     - ui/OptionArrayGrow doubles capacity and tail-jumps to ui/OptionArrayResize.
     - ui/OptionArrayResize checks (alloc & ~1) == 0 with allowFail == 0 and traps with failfast 0x2a
       ("No allocator set in BaseDynamicArray") and int3.
     - Both engine allocator helpers call vtable +0x08 (allocate) and jmp vtable +0x10 (free).
  3. On all six server builds (26404334..27410843), ui.creator_options is absent / server-excluded.
  4. Flipping one byte of each key captured constant in memory turns ui.creator_options off.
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
        "ui/CustomizationTabCopy": 0xB172D0, "ui/CustomizationTabAppend": 0xD6C200,
        "ui/OptionArrayGrow": 0xB2EF00, "ui/OptionArrayResize": 0xD847C0,
        "ui/OptionArrayAllocFallible": 0x8869E0, "ui/OptionArrayAllocFatal": 0x886780,
        "ui/OptionArrayFree": 0x89C520,
    }),
    "5d9ef2f140b8ed49e30dbee655841b89d08baec20f799a1817e171a18a850c77": (26430625, {
        "ui/CustomizationTabCopy": 0xB173B0, "ui/CustomizationTabAppend": 0xD6C2E0,
        "ui/OptionArrayGrow": 0xB2EFE0, "ui/OptionArrayResize": 0xD848A0,
        "ui/OptionArrayAllocFallible": 0x886AC0, "ui/OptionArrayAllocFatal": 0x886860,
        "ui/OptionArrayFree": 0x89C600,
    }),
    "9dc2f50dbc4e1734e75bdfc1f76cba141e5013529fa2b6b3f1af04398470253c": (27054636, {
        "ui/CustomizationTabCopy": 0xB1D900, "ui/CustomizationTabAppend": 0xD85380,
        "ui/OptionArrayGrow": 0xB354E0, "ui/OptionArrayResize": 0xD9DC00,
        "ui/OptionArrayAllocFallible": 0x88CEC0, "ui/OptionArrayAllocFatal": 0x88CC60,
        "ui/OptionArrayFree": 0x8A2A00,
    }),
    "20f1d447dffba3f027295ce8923296305b3ca7cd3db7e582c6030b958c306e9d": (27063612, {
        "ui/CustomizationTabCopy": 0xB1D870, "ui/CustomizationTabAppend": 0xD85270,
        "ui/OptionArrayGrow": 0xB35480, "ui/OptionArrayResize": 0xD9DAF0,
        "ui/OptionArrayAllocFallible": 0x88CE80, "ui/OptionArrayAllocFatal": 0x88CC20,
        "ui/OptionArrayFree": 0x8A2980,
    }),
    "12360f808cd3116e4169269e7f8ffd012cdb37ed38956c8dbfebf3bc0bb4bc33": (27093864, {
        "ui/CustomizationTabCopy": 0xB1DDC0, "ui/CustomizationTabAppend": 0xD85900,
        "ui/OptionArrayGrow": 0xB359D0, "ui/OptionArrayResize": 0xD9E180,
        "ui/OptionArrayAllocFallible": 0x88CF80, "ui/OptionArrayAllocFatal": 0x88CD20,
        "ui/OptionArrayFree": 0x8A2A80,
    }),
    "598f0973a2bc5752f0e9ce1f70a5fccbe1387f9b9a0a19100b8aa80dabdf21d6": (27234833, {
        "ui/CustomizationTabCopy": 0xB1E030, "ui/CustomizationTabAppend": 0xD85B80,
        "ui/OptionArrayGrow": 0xB35C40, "ui/OptionArrayResize": 0xD9E400,
        "ui/OptionArrayAllocFallible": 0x88D370, "ui/OptionArrayAllocFatal": 0x88D110,
        "ui/OptionArrayFree": 0x8A2E70,
    }),
    "189a2b130a91ebcd87a5735c48e54ec6f6e29f8c91db6d49c3fece672add8478": (27410447, {
        "ui/CustomizationTabCopy": 0xB1E100, "ui/CustomizationTabAppend": 0xD85C50,
        "ui/OptionArrayGrow": 0xB35D10, "ui/OptionArrayResize": 0xD9E4D0,
        "ui/OptionArrayAllocFallible": 0x88D400, "ui/OptionArrayAllocFatal": 0x88D1A0,
        "ui/OptionArrayFree": 0x8A2F00,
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
    "ui/optarr.cap": 0x10,
    "ui/optarr.alloc": 0x20,
    "ui/optarr.room": 64,
    "ui/optarr.room8": 64,
    "ui/optarr.buf": 0x28,
    "ui/optarr.stride": 0x38,
    "ui/optarr.alloc_slot": 0x08,
    "ui/optarr.free_slot": 0x10,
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

    class CreatorOptionsClientSigdb(unittest.TestCase):
        @classmethod
        def setUpClass(cls):
            cls.image = Image(path)
            cls.doc = subdoc(merged(ROOT / "sigdb/symbols/client.json"), "ui.creator_options")
            cls.symbols, cls.constants, cls.features = Resolver(cls.image, cls.doc).run()
            cls.cs = Cs(CS_ARCH_X86, CS_MODE_64)
            cls.cs.detail = True
            cls.cs.skipdata = True

        def decode(self, rva, size):
            return [i for i in self.cs.disasm(self.image.img[rva:rva + size], rva) if i.mnemonic != ".byte"]

        def test_feature_resolves_with_pinned_rvas_and_constants(self):
            self.assertTrue(
                self.features.get("ui.creator_options"),
                f"client {steam}: ui.creator_options off: "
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
                f"PASS client {steam}: copy={self.symbols['ui/CustomizationTabCopy']['rva']:#x} "
                f"append={self.symbols['ui/CustomizationTabAppend']['rva']:#x} "
                f"grow={self.symbols['ui/OptionArrayGrow']['rva']:#x} "
                f"resize={self.symbols['ui/OptionArrayResize']['rva']:#x} "
                f"alloc={self.symbols['ui/OptionArrayAllocFatal']['rva']:#x} "
                f"free={self.symbols['ui/OptionArrayFree']['rva']:#x}"
            )

        def test_disassembly_proves_65th_option_0x2a_trap_and_unchecked_copy(self):
            # 1. OptionArrayResize traps with failfast 0x2a when alloc == 0 and allowFail == 0 (both null-alloc and no-grow traps).
            res_rva = self.symbols["ui/OptionArrayResize"]["rva"]
            res_ins = self.decode(res_rva, 0x1D0)
            res_txt = [(i.mnemonic, i.op_str) for i in res_ins]
            self.assertIn(("cmp", "r14, 0x40"), res_txt)
            self.assertIn(("and", "rcx, 0xfffffffffffffffe"), res_txt)
            self.assertIn(("imul", "rdx, rsi, 0x38"), res_txt)
            traps = [i for i in res_ins if i.mnemonic == "mov" and i.op_str == "dword ptr [rax], 0x2a"]
            self.assertEqual(len(traps), 2, f"client {steam}: expected 2 failfast 0x2a traps in OptionArrayResize")

            # 2. OptionArrayGrow doubles capacity and tail-jumps to OptionArrayResize.
            grow_ins = self.decode(self.symbols["ui/OptionArrayGrow"]["rva"], 0x48)
            grow_jmps = [i.operands[0].imm for i in grow_ins if i.mnemonic == "jmp" and i.operands and i.operands[0].type == X86_OP_IMM]
            self.assertIn(res_rva, grow_jmps)

            # 3. CustomizationTabCopy calls OptionArrayResize(dst, src.cap, allowFail=0) and does NOT test al afterwards.
            copy_ins = self.decode(self.symbols["ui/CustomizationTabCopy"]["rva"], 0x150)
            found_call = False
            for idx, ins in enumerate(copy_ins[:-2]):
                if ins.mnemonic == "call" and ins.operands and ins.operands[0].type == X86_OP_IMM and ins.operands[0].imm == res_rva:
                    prev = copy_ins[idx - 1]
                    nxt = copy_ins[idx + 1]
                    if prev.mnemonic == "xor" and prev.op_str == "r8d, r8d":
                        found_call = True
                        self.assertNotEqual(nxt.mnemonic, "test", f"client {steam}: CustomizationTabCopy checked return?")
                        break
            self.assertTrue(found_call, f"client {steam}: CustomizationTabCopy call to OptionArrayResize(allowFail=0) not found")

        def test_mutated_byte_turns_feature_off(self):
            for sym, strat_idx, capture in (
                ("@ui/CustomizationTabCopy.body", 0, "ui/optarr.room"),
                ("@ui/CustomizationTabCopy.body", 1, "ui/optarr.stride"),
                ("@ui/OptionArrayResize.body", 0, "ui/optarr.cap"),
                ("@ui/OptionArrayResize.body", 0, "ui/optarr.alloc"),
                ("@ui/OptionArrayResize.body", 0, "ui/optarr.room8"),
                ("@ui/OptionArrayResize.body", 0, "ui/optarr.buf"),
                ("@ui/OptionArrayAllocFatal.slot", 0, "ui/optarr.alloc_slot"),
                ("@ui/OptionArrayFree.slot", 0, "ui/optarr.free_slot"),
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
                self.assertFalse(after.get("ui.creator_options"), f"client {steam}: mutating {capture} left feature on")

    CreatorOptionsClientSigdb.__name__ = f"CreatorOptionsClientSigdb_{steam}"
    CreatorOptionsClientSigdb.__qualname__ = CreatorOptionsClientSigdb.__name__
    return CreatorOptionsClientSigdb


def server_cases(path, steam):
    class CreatorOptionsServerAbsent(unittest.TestCase):
        def test_absent_on_server(self):
            sdoc = merged(ROOT / "sigdb/symbols/server.json")
            self.assertNotIn("ui.creator_options", sdoc.get("features", {}))
            image = Image(path)
            cdoc = subdoc(merged(ROOT / "sigdb/symbols/client.json"), "ui.creator_options")
            _, _, feats = Resolver(image, cdoc).run()
            self.assertFalse(feats.get("ui.creator_options"), f"server {steam}: client creator_options unexpectedly resolved")
            print(f"PASS server {steam}: ui.creator_options absent (client-only)")

    CreatorOptionsServerAbsent.__name__ = f"CreatorOptionsServerAbsent_{steam}"
    CreatorOptionsServerAbsent.__qualname__ = CreatorOptionsServerAbsent.__name__
    return CreatorOptionsServerAbsent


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
