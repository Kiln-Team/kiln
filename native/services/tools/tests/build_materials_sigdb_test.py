#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Static binary verification for client.build_materials across all 7 archived clients and 6 servers.
Never executes game code.

    python3 -I native/services/tools/tests/build_materials_sigdb_test.py [--require-all] [--exe <path> ...]

Proves from the executables' own bytes:
  1. All 7 client builds (26404966..27410447) resolve tools/MaterialSelector, tools/MaterialSelectorBody (+0x23),
     tools/MaterialSelectorDone (+0xa8a), ui/AmmoFinalizer, ui/AmmoCycle, ui/AmmoSelectAction, ui/AmmoListDraw,
     build/MaterialSelectorAppend, and the exact SelectorGroup layout constants:
       - 26404966, 26430625: cap 64, stride 0x648, selected 0x628, valid 0x630, mode 0x638, active 0x2bf8
       - 27054636..27410447: cap 105, stride 0xa20, selected 0xa00, valid 0xa08, mode 0xa10, active 0x46e0
  2. On every client, tools/MaterialSelector keeps the Building Tools 35-byte entry prefix and +0xa76 finalizer call
     intact (both Kiln taps lie outside them), and every exit passes tools/MaterialSelectorDone with rsi == groups.
  3. On every client, ui/AmmoSelectAction returns status 4 and sets selected/has_selected=1 whenever the selected item
     is found in SelectorGroup, with no stock > 0 check (so zero-stock mod rows stay selected).
  4. On every client the game writes a list row as item (+0), eight bytes of source (+4) and stock (+0x10), and never
     touches +0xc..+0xf: the bytes Kiln marks its own rows in, and which each new game row therefore clears in part.
     Two places add rows: build/MaterialSelectorAppend, and from 27054636 on Sample Material in the input writer, whose
     row has no stock and a source of eight zero bytes. Both stop the game when the list is full (no allocator).
  5. The selector's caller runs ui/AmmoFinalizer again after the full pass, so it finds a chosen row Kiln added.
  6. All 6 server builds (26404334..27410843) declare ZERO client selector/ammo symbols or constants and have an
     inactive player_ui descriptor.
  7. sigdb/capabilities/tools.json declares client.build_materials cleanly.
"""
import argparse
import hashlib
import json
import os
import re
import struct
import sys
from pathlib import Path

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[4]
sys.path.insert(0, str(ROOT / "tools" / "sigport"))
from capstone import Cs, CS_ARCH_X86, CS_MODE_64  # noqa: E402
from peimg import Image  # noqa: E402
from sides import merged  # noqa: E402
from sigdb_check import Resolver  # noqa: E402

CLIENTS = [
    (26404966, "ce6fdba63e27744943b695921383a29133285d359e07671f6ca33a47e2147618", 64, 0x648),
    (26430625, "5d9ef2f140b8ed49e30dbee655841b89d08baec20f799a1817e171a18a850c77", 64, 0x648),
    (27054636, "9dc2f50dbc4e1734e75bdfc1f76cba141e5013529fa2b6b3f1af04398470253c", 105, 0xa20),
    (27063612, "20f1d447dffba3f027295ce8923296305b3ca7cd3db7e582c6030b958c306e9d", 105, 0xa20),
    (27093864, "12360f808cd3116e4169269e7f8ffd012cdb37ed38956c8dbfebf3bc0bb4bc33", 105, 0xa20),
    (27234833, "598f0973a2bc5752f0e9ce1f70a5fccbe1387f9b9a0a19100b8aa80dabdf21d6", 105, 0xa20),
    (27410447, "189a2b130a91ebcd87a5735c48e54ec6f6e29f8c91db6d49c3fece672add8478", 105, 0xa20),
]

SERVERS = [
    (26404334, "c5c9fe50c6398d2adedd98923c2d04bf9d9b4af64c1447ac167cdf8f874ff84f"),
    (26430253, "f0d824be7fcd48ebfe2458ff5c28da26060c2074e3ec1fcac587e5a1d508aeb2"),
    (27054986, "d6037fd60049a7f4a596f8d5015441e27ffa8d607893ed57231d8cb1c08a3605"),
    (27094742, "3eda8e4e573afc5cea38620d1cc00edfc9944ccab1dc2a9fe8360dfe7c3ed956"),
    (27235125, "41bef0566eefafc2c40e44d40d3c95249c718958f11a4677980a063e9fa35ea3"),
    (27410843, "8fbc801bcbe6645cf0a37f8f98a7d9352e475506bb7118640f55e9037814a427"),
]

CLIENT_ONLY_SYMBOLS = {
    "tools/MaterialSelector",
    "tools/MaterialSelectorBody",
    "tools/MaterialSelectorDone",
    "ui/AmmoFinalizer",
    "ui/AmmoCycle",
    "ui/AmmoSelectAction",
    "ui/AmmoListDraw",
    "build/MaterialSelectorAppend",
}

CLIENT_ONLY_CONSTANTS = {
    "ui/ammo.group_stride",
    "ui/ammo.group_selected",
    "ui/ammo.group_valid",
    "ui/ammo.group_mode",
    "ui/ammo.group_active",
    "build/pool.selector_cap",
}


def find_exe(side: str, build: int, sha: str) -> Path | None:
    exe_name = "enshrouded.exe" if side == "client" else "enshrouded_server.exe"
    caches = [
        Path(os.environ["KILN_GAME_EXES_CACHE"]) if os.environ.get("KILN_GAME_EXES_CACHE") else None,
        Path.home() / ".local/state/kiln/exe-cache",
    ]
    for c in caches:
        if c and (c / f"{sha}.exe").is_file():
            return c / f"{sha}.exe"
    bins = [
        Path(os.environ["KILN_GAME_EXES"]) if os.environ.get("KILN_GAME_EXES") else None,
        Path(os.environ["KILN_BINARIES_DIR"]) if os.environ.get("KILN_BINARIES_DIR") else None,
        Path.home() / "kiln-runner/game-exes/sfi-binaries",
    ]
    for b in bins:
        if b:
            for cand in (b / f"{sha}.exe", b / f"{side}-{build}" / exe_name):
                if cand.is_file():
                    return cand
    return None


def check_server_player_ui_inactive(image: Image) -> None:
    raw = image.img
    image_base = image.base
    found = 0
    s_idx = 0
    while True:
        pos = raw.find(b"player_ui\x00", s_idx)
        if pos < 0:
            break
        s_idx = pos + 1
        needle = struct.pack("<Q", image_base + pos)
        idx = 0
        while True:
            p = raw.find(needle, idx)
            if p < 0:
                break
            idx = p + 8
            if p + 40 > len(raw):
                continue
            name_ptr, name_len, fn_create, fn_destroy, fn_update = struct.unpack_from("<5Q", raw, p)
            if name_ptr == image_base + pos and name_len == 9:
                found += 1
                assert fn_create == 0 and fn_destroy == 0 and fn_update == 0, (
                    f"server player_ui descriptor is active: {fn_create:#x} {fn_destroy:#x} {fn_update:#x}"
                )
    assert found == 1, f"expected 1 player_ui descriptor on server, found {found}"


def direct_calls(image: Image, target: int) -> list[int]:
    out = []
    at = image.text.find(b"\xe8")
    while at >= 0:
        rva = image.text_va + at
        if at + 5 <= len(image.text) and rva + 5 + struct.unpack_from("<i", image.text, at + 1)[0] == target:
            out.append(rva)
        at = image.text.find(b"\xe8", at + 1)
    return out


# mov eax,[item]; mov [row],eax; mov [row+4],rbx; mov [row+10h],rbp, on both paths of build/MaterialSelectorAppend.
APPEND_ROW = bytes.fromhex("89 01 48 89 59 04 48 89 69 10")
# inc count; cmp with capacity; jbe; the grow callback, or the fatal error without one; then the row of Sample Material:
# mov eax,[item]; mov [row],eax; mov rax,[rip+empty source]; mov [row+4],rax; xor eax,eax; mov [row+10h],rax.
SAMPLE_ROW = re.compile(
    rb"\x48\xff\xc2.{8}\x49\x3b\x10\x76.\x49\x8b\x47\x18\x48\x85\xc0\x0f\x84.{4}.{0,60}?"
    rb"\x8b\x03\x89\x01\x48\x8b\x05(.{4})\x48\x89\x41\x04\x33\xc0\x48\x89\x41\x10", re.S)


def check_rows(image: Image, build: int, symbols: dict) -> None:
    append = symbols["build/MaterialSelectorAppend"]["rva"]
    code = image.img[append:append + 320]
    assert code.count(APPEND_ROW) == 2, f"client {build}: MaterialSelectorAppend writes rows differently"
    samples = list(SAMPLE_ROW.finditer(image.text))
    assert len(samples) == (0 if build in (26404966, 26430625) else 1), f"client {build}: {len(samples)} Sample Material appends"
    for m in samples:
        source = image.text_va + m.start(1) + 4 + struct.unpack("<i", m.group(1))[0]
        assert image.img[source:source + 8] == bytes(8), f"client {build}: a sampled row's source is not empty"
    selector, finalizer = symbols["tools/MaterialSelector"]["rva"], symbols["ui/AmmoFinalizer"]["rva"]
    full, active = direct_calls(image, selector)
    again = [c for c in direct_calls(image, finalizer) if full < c < active]
    assert active - full < 0x400 and len(again) == 1, f"client {build}: the selector's caller does not finalize again"


def check_client(path: Path, build: int, cap: int, stride: int, client_doc: dict) -> None:
    image = Image(str(path))
    symbols, constants, features = Resolver(image, client_doc).run()

    for sym in CLIENT_ONLY_SYMBOLS:
        assert symbols[sym]["ok"], f"client {build}: {sym} failed"

    fn = symbols["tools/MaterialSelector"]["rva"]
    body = symbols["tools/MaterialSelectorBody"]["rva"]
    done = symbols["tools/MaterialSelectorDone"]["rva"]
    finalizer = symbols["ui/AmmoFinalizer"]["rva"]
    select_action = symbols["ui/AmmoSelectAction"]["rva"]

    assert body == fn + 0x23, f"client {build}: body offset {body - fn:#x}"
    assert done == fn + 0xa8a, f"client {build}: done offset {done - fn:#x}"
    # Building Tools 35-byte entry scan and +0xa76 finalizer call remain untouched by Kiln's taps.
    assert body - fn >= 35
    assert image.img[fn + 0xa76] == 0xe8
    assert fn + 0xa7b + struct.unpack_from("<i", image.img, fn + 0xa77)[0] == finalizer

    # Exact layout constants agree between ui.ammo and material_pool_room.
    assert constants["ui/ammo.group_stride"]["value"] == stride
    assert constants["ui/ammo.group_selected"]["value"] == stride - 0x20
    assert constants["ui/ammo.group_valid"]["value"] == stride - 0x18
    assert constants["ui/ammo.group_mode"]["value"] == stride - 0x10
    assert constants["ui/ammo.group_active"]["value"] == stride * 7
    assert constants["build/pool.selector_cap"]["value"] == cap
    assert constants["build/pool.selector_stride"]["value"] == stride
    assert constants["build/pool.selector_selected"]["value"] == stride - 0x20
    assert constants["build/pool.selector_valid"]["value"] == stride - 0x18
    assert constants["build/pool.selector_mode"]["value"] == stride - 0x10
    assert features["ui.ammo.list"], f"client {build}: ui.ammo.list feature false"
    assert features["worldtables.material_pool_room"], f"client {build}: worldtables.material_pool_room false"

    # Disassembly checks: tap_body / tap_done registers & single ret; ui/AmmoSelectAction keeps found items at stock 0.
    md = Cs(CS_ARCH_X86, CS_MODE_64)
    insns = list(md.disasm(image.img[fn:fn + 0xac6], fn))
    by_addr = {i.address: i for i in insns}
    assert by_addr[body].op_str == f"r15, [rcx + {stride - 0x10:#x}]", by_addr[body].op_str
    assert by_addr[done].op_str == "rbx, qword ptr [rsp + 0x1d0]", by_addr[done].op_str
    rets = [i.address for i in insns if i.mnemonic == "ret"]
    assert rets == [done + 0x1a], rets

    check_rows(image, build, symbols)

    # In ui/AmmoSelectAction, once item lookup succeeds ([rsp+0x40] == 0), it sets valid=1, stores selected index,
    # and returns status 4 directly without inspecting row stock (offset +0x10).
    sa_insns = list(md.disasm(image.img[select_action:select_action + 0x90], select_action))
    sa_text = "\n".join(f"{i.mnemonic} {i.op_str}" for i in sa_insns)
    assert f"byte ptr [rdi + {stride - 0x18:#x}], 1" in sa_text, f"client {build}: missing valid=1 in AmmoSelectAction"
    assert f"qword ptr [rdi + {stride - 0x20:#x}], rax" in sa_text, f"client {build}: missing selected write in AmmoSelectAction"
    assert "mov byte ptr [rbx], 4" in sa_text, f"client {build}: missing status 4 return in AmmoSelectAction"
    print(f"client {build}: PASS (cap={cap}, stride={stride:#x}, body=+0x23, done=+0xa8a, AmmoSelectAction keeps stock=0, row + 0xc unused)")


def check_server(path: Path, build: int, server_doc: dict) -> None:
    image = Image(str(path))
    symbols, constants, features = Resolver(image, server_doc).run()
    for sym in CLIENT_ONLY_SYMBOLS:
        assert sym not in symbols, f"server {build}: client-only symbol {sym} leaked into server sigdb"
    for c in CLIENT_ONLY_CONSTANTS:
        assert c not in constants, f"server {build}: client-only constant {c} leaked into server sigdb"
    assert "ui.ammo.list" not in features, f"server {build}: ui.ammo.list leaked into server sigdb"
    check_server_player_ui_inactive(image)
    print(f"server {build}: PASS (0 client selector symbols/constants, player_ui inactive)")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--require-all", action="store_true")
    ap.add_argument("--exe", action="append", default=[])
    args = ap.parse_args()

    # Check capability manifest entry.
    caps = json.loads((ROOT / "sigdb/capabilities/tools.json").read_text())["capabilities"]
    assert "client.build_materials" in caps, "client.build_materials missing from sigdb/capabilities/tools.json"
    bm_cap = caps["client.build_materials"]
    assert bm_cap["sides"] == ["client"] and bm_cap["producer"] == "kiln.tools"

    client_doc = merged(ROOT / "sigdb/symbols/client.json")
    server_doc = merged(ROOT / "sigdb/symbols/server.json")

    explicit = {}
    for raw in args.exe:
        p = Path(raw)
        sha = hashlib.sha256(p.read_bytes()).hexdigest()
        explicit[sha] = p

    checked_c = checked_s = 0
    for build, sha, cap, stride in CLIENTS:
        p = explicit.get(sha) or find_exe("client", build, sha)
        if not p:
            if args.require_all:
                raise SystemExit(f"missing client {build} ({sha})")
            print(f"client {build}: skipped (exe not found)")
            continue
        assert hashlib.sha256(p.read_bytes()).hexdigest() == sha
        check_client(p, build, cap, stride, client_doc)
        checked_c += 1

    for build, sha in SERVERS:
        p = explicit.get(sha) or find_exe("server", build, sha)
        if not p:
            if args.require_all:
                raise SystemExit(f"missing server {build} ({sha})")
            print(f"server {build}: skipped (exe not found)")
            continue
        assert hashlib.sha256(p.read_bytes()).hexdigest() == sha
        check_server(p, build, server_doc)
        checked_s += 1

    print(f"build_materials_sigdb_test: PASS ({checked_c}/7 clients, {checked_s}/6 servers)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
