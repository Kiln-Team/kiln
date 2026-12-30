#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Menus lane (LIMITS.md rows 39, 96, 40) static sigdb & binary proof test over all 13 builds.

Reads archived client and server PE images strictly as data (no game process, no capstone dependency).
Checks:
  1. Side composition & isolation via tools/sigport/sides.py:
     - sigdb/symbols/client.d/limits-menu.json composes into client with zero duplicate symbols/constants/features;
     - none of its symbols, constants, or features appear on the server side.
  2. All 7 client builds (26404966..27410447) and all 6 server builds (26404334..27410843):
     - under --require-all, fails if any of the 13 executables is absent;
     - Row 39 (ui.difficulty_steps): resolves uniquely on all 7 clients (0 matches on all 6 servers),
       verifies keen::FbUiBundle reflection (29 options: 27 traced readers into DifficultyStepsCopy,
       2 unread options durability and worldRefreshTime), verifies Resize's 'No allocator set in
       BaseDynamicArray' fatal string target, and confirms every caller of Resize is either GrowLeaf,
       CopyCtor, Assign, or a zero-capacity destructor.
  3. Negative byte-mutation checks (in-memory only, zero disk edits):
     - flipping a fixed byte or captured operand in each active strategy causes the feature to drop to False;
     - flipping the inline room constant (0x20 -> 0x21) in Resize causes constant mismatch -> False;
     - flipping the allocator vtable slot (+0x08 / +0x10) causes constant mismatch -> False.
"""
from __future__ import annotations

import argparse
import copy
import json
import os
from pathlib import Path
import struct
import sys

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[4]
sys.path.insert(0, str(ROOT / "tools/sigport"))

from peimg import Image  # noqa: E402
from sides import compose, merged  # noqa: E402
from sigdb_check import Resolver, parse  # noqa: E402

CLIENTS = {
    26404966: "ce6fdba63e27744943b695921383a29133285d359e07671f6ca33a47e2147618",
    26430625: "5d9ef2f140b8ed49e30dbee655841b89d08baec20f799a1817e171a18a850c77",
    27054636: "9dc2f50dbc4e1734e75bdfc1f76cba141e5013529fa2b6b3f1af04398470253c",
    27063612: "20f1d447dffba3f027295ce8923296305b3ca7cd3db7e582c6030b958c306e9d",
    27093864: "12360f808cd3116e4169269e7f8ffd012cdb37ed38956c8dbfebf3bc0bb4bc33",
    27234833: "598f0973a2bc5752f0e9ce1f70a5fccbe1387f9b9a0a19100b8aa80dabdf21d6",
    27410447: "189a2b130a91ebcd87a5735c48e54ec6f6e29f8c91db6d49c3fece672add8478",
}

SERVERS = {
    26404334: "c5c9fe50c6398d2adedd98923c2d04bf9d9b4af64c1447ac167cdf8f874ff84f",
    26430253: "f0d824be7fcd48ebfe2458ff5c28da26060c2074e3ec1fcac587e5a1d508aeb2",
    27054986: "d6037fd60049a7f4a596f8d5015441e27ffa8d607893ed57231d8cb1c08a3605",
    27094742: "3eda8e4e573afc5cea38620d1cc00edfc9944ccab1dc2a9fe8360dfe7c3ed956",
    27235125: "41bef0566eefafc2c40e44d40d3c95249c718958f11a4677980a063e9fa35ea3",
    27410843: "8fbc801bcbe6645cf0a37f8f98a7d9352e475506bb7118640f55e9037814a427",
}

ARCHIVE = Path("/mnt/Dongus/kiln-wave/sfi/out/binaries")
LIMITS_MENU_JSON = ROOT / "sigdb/symbols/client.d/limits-menu.json"
ALTAR_GUARD_JSON = ROOT / "sigdb/symbols/client.d/altar-ui-guard.json"
ENTITY_NAV_JSON = ROOT / "sigdb/symbols/client.d/ui-entity-nav.json"
UNREAD_DIFFICULTY = {"durability", "worldRefreshTime"}
NO_ALLOCATOR = b"No allocator set in BaseDynamicArray"


def fnv1a32(b: bytes) -> int:
    h = 0x811C9DC5
    for c in b:
        h = ((h ^ c) * 0x01000193) & 0xFFFFFFFF
    return h


def find_exe(side: str, build: int, sha: str) -> Path | None:
    exe_name = "enshrouded.exe" if side == "client" else "enshrouded_server.exe"
    caches = [
        Path(os.environ["KILN_GAME_EXES_CACHE"]) if os.environ.get("KILN_GAME_EXES_CACHE") else None,
        Path.home() / ".local/state/kiln/exe-cache",
    ]
    for c in caches:
        if c:
            p = c / f"{sha}.exe"
            if p.is_file():
                return p
    bins = [
        Path(os.environ["KILN_GAME_EXES"]) if os.environ.get("KILN_GAME_EXES") else None,
        Path(os.environ["KILN_BINARIES_DIR"]) if os.environ.get("KILN_BINARIES_DIR") else None,
        ARCHIVE,
        Path.home() / "kiln-runner/game-exes/sfi-binaries",
    ]
    for b in bins:
        if b:
            for cand in (b / f"{sha}.exe", b / f"{side}-{build}" / exe_name):
                if cand.is_file():
                    return cand
    return None


def refl_record(im: Image, name: str) -> int:
    raw = name.encode()
    h = fnv1a32(raw)
    img = im.img
    at = img.find(raw)
    while at >= 0:
        ptr = struct.pack("<QQ", im.base + at, len(raw))
        for sec in (".rdata", ".data"):
            va, vsz = im.sections[sec]
            o = img.find(ptr, va, va + vsz)
            while o >= 0:
                rec = o - 0x20
                if rec % 8 == 0 and struct.unpack_from("<I", img, rec + 0x50)[0] == h:
                    return rec
                o = img.find(ptr, o + 1, va + vsz)
        at = img.find(raw, at + 1)
    raise AssertionError(f"missing reflection record {name}")


def refl_fields(im: Image, rec: int) -> dict[str, tuple[int, int]]:
    img = im.img
    count = struct.unpack_from("<I", img, rec + 0x48)[0]
    fp = struct.unpack_from("<Q", img, rec + 0x58)[0]
    if count == 0:
        return {}
    fr = fp - im.base
    out = {}
    for k in range(count):
        e = fr + k * 0x30
        n, ln = struct.unpack_from("<QQ", img, e)
        name = img[n - im.base : n - im.base + ln].decode()
        ftype, foff = struct.unpack_from("<QQ", img, e + 0x10)
        out[name] = (foff, ftype - im.base)
    return out


def check_side_isolation(doc: dict) -> None:
    # Verify limits-menu.json appears in client composition and merges cleanly with zero clashes.
    client_parts = {name for name, _, _ in compose("client")}
    assert "limits-menu.json" in client_parts, "limits-menu.json missing from client composition"
    server_parts = {name for name, _, _ in compose("server")}
    assert "limits-menu.json" not in server_parts, "limits-menu.json leaked to server composition"

    # Check duplicate-free merge on client and absence on server.
    c_merged = merged(ROOT / "sigdb/symbols/client.json")
    s_merged = merged(ROOT / "sigdb/symbols/server.json")
    for sec in ("symbols", "constants", "features"):
        for k in doc.get(sec, {}):
            assert k in c_merged[sec], f"missing {sec}:{k} in merged client.json"
            assert k not in s_merged.get(sec, {}), f"{sec}:{k} leaked into server.json"
    print("OK    side composition & isolation (client-only, zero duplicates)")


def audit_row39_client(im: Image, build: int, syms: dict, consts: dict) -> None:
    expected_cfg = 0x88 if build in (26404966, 26430625) else 0x78
    assert consts["ui/diffarr.cfg_steps"]["value"] == expected_cfg, (
        f"client-{build}: cfg_steps={consts['ui/diffarr.cfg_steps']['value']:#x}, expected {expected_cfg:#x}"
    )

    # 1. Verify keen::FbUiBundle reflection has 29 step options: 27 traced + 2 unread.
    bundle = refl_fields(im, refl_record(im, "keen::FbUiBundle"))
    ds_off, ds_rec = bundle["difficultySettings"]
    sv_off, sv_rec = refl_fields(im, ds_rec)["settingValues"]
    values = refl_fields(im, sv_rec)
    step_headers: dict[str, int] = {}
    for name, (off, rec) in values.items():
        sub = refl_fields(im, rec)
        if "steps" in sub:
            step_headers[name] = ds_off + sv_off + off + sub["steps"][0]
    assert len(step_headers) == 29, f"client-{build}: expected 29 step options, got {len(step_headers)}"

    # Confirm 27 options are addressed by `add ecx, <hdr>` (81 C1 <imm32>) or `lea ..., [r..+<hdr>]`
    # followed within 96 bytes by a direct `call ui/DifficultyStepsCopy`, and the 2 unread options have 0 hits.
    copy_rva = syms["ui/DifficultyStepsCopy"]["rva"]
    tva = im.text_va
    txt = im.text
    traced = set()
    unread = set()
    for name, hdr in step_headers.items():
        raw = struct.pack("<I", hdr)
        pos = 0
        found_copy = False
        while True:
            i = txt.find(raw, pos)
            if i < 0:
                break
            rva = tva + i
            # Search forward up to 96 bytes for E8 <rel32> targeting copy_rva.
            win_end = min(len(txt), i + 100)
            j = i + 4
            while j + 5 <= win_end:
                if txt[j] == 0xE8:
                    rel = struct.unpack_from("<i", txt, j + 1)[0]
                    if (tva + j + 5 + rel) == copy_rva:
                        found_copy = True
                        break
                j += 1
            if found_copy:
                break
            pos = i + 1
        if found_copy:
            traced.add(name)
        else:
            unread.add(name)
    assert unread == UNREAD_DIFFICULTY, f"client-{build}: unexpected unread options {sorted(unread)}"
    assert len(traced) == 27, f"client-{build}: expected 27 traced options, got {len(traced)}"

    # 2. Confirm Resize references the exact 'No allocator set in BaseDynamicArray' string in its cold tail.
    resize_rva = syms["ui/DifficultyStepsResize"]["rva"]
    # Scan Resize body (up to 560 B) for 48 8D 15 <disp32> pointing to NO_ALLOCATOR.
    found_msg = False
    for off in range(resize_rva, min(resize_rva + 560, tva + len(txt) - 7)):
        if im.img[off : off + 3] == b"\x48\x8d\x15":
            disp = struct.unpack_from("<i", im.img, off + 3)[0]
            tgt = off + 7 + disp
            if 0 <= tgt < len(im.img) - len(NO_ALLOCATOR) and im.img[tgt : tgt + len(NO_ALLOCATOR)] == NO_ALLOCATOR:
                found_msg = True
                break
    assert found_msg, f"client-{build}: Resize @ {resize_rva:#x} does not reference '{NO_ALLOCATOR.decode()}'"

    # 3. Confirm every direct call/jmp to Resize in .text is either GrowLeaf, CopyCtor, Assign, or a dtor(0) (xor edx, edx).
    grow_rva = syms["ui/DifficultyStepsGrow"]["rva"]
    copyctor_rva = syms["ui/DifficultyStepsCopyCtor"]["rva"]
    assign_rva = syms["ui/DifficultyStepsAssign"]["rva"]
    allowed_ranges = [
        (grow_rva, grow_rva + 80),
        (copyctor_rva, copyctor_rva + 400),
        (assign_rva, assign_rva + 140),
    ]
    n_total = 0
    n_dtor = 0
    for op in (0xE8, 0xE9):
        pos = 0
        while True:
            i = txt.find(bytes([op]), pos)
            if i < 0 or i + 5 > len(txt):
                break
            rva = tva + i
            rel = struct.unpack_from("<i", txt, i + 1)[0]
            if rva + 5 + rel == resize_rva:
                n_total += 1
                in_known = any(lo <= rva < hi for lo, hi in allowed_ranges)
                if not in_known:
                    # Must be a zero-capacity destructor: `33 D2` (xor edx, edx) in preceding 20 bytes.
                    prev = im.img[max(tva, rva - 20) : rva]
                    assert b"\x33\xd2" in prev, (
                        f"client-{build}: unexpected non-dtor caller of Resize at {rva:#x}: {prev.hex()}"
                    )
                    n_dtor += 1
            pos = i + 1
    assert n_total >= 50 and n_dtor == n_total - 3, (
        f"client-{build}: unexpected Resize caller breakdown total={n_total}, dtor={n_dtor}"
    )


def audit_row39_server(im: Image, build: int) -> None:
    rec = refl_record(im, "keen::FbUiBundle")
    fields = refl_fields(im, rec)
    assert len(fields) == 0, f"server-{build}: expected empty FbUiBundle, got {len(fields)} fields"


def audit_row96_client(im: Image, build: int, syms: dict, consts: dict, guard_doc: dict) -> None:
    # 1. Cross-verify against altar-ui-guard.json: Grow and Resize match limits/AltarUiGrow & limits/AltarUiGrowTail.
    gsyms, gconsts, gfeats = Resolver(im, guard_doc).run()
    assert gfeats["limits.altar_ui_layout"], f"client-{build}: limits.altar_ui_layout failed"
    assert syms["ui/AltarRowsGrow"]["rva"] == gsyms["limits/AltarUiGrow"]["rva"], (
        f"client-{build}: AltarRowsGrow != limits/AltarUiGrow"
    )
    assert syms["ui/AltarRowsResize"]["rva"] == gsyms["limits/AltarUiGrowTail"]["rva"], (
        f"client-{build}: AltarRowsResize != limits/AltarUiGrowTail"
    )
    assert gconsts["limits/ui.allocator"]["value"] == consts["ui/altararr.alloc"]["value"] == 0x20

    # 2. Cross-verify engine allocator helpers agree with Row 39.
    assert syms["ui/AltarRowsAllocFallible"]["rva"] == syms["ui/DifficultyStepsAllocFallible"]["rva"]
    assert syms["ui/AltarRowsAllocFatal"]["rva"] == syms["ui/DifficultyStepsAllocFatal"]["rva"]
    assert syms["ui/AltarRowsFree"]["rva"] == syms["ui/DifficultyStepsFree"]["rva"]

    # 3. Verify AltarRowsResize references 'No allocator set in BaseDynamicArray' in its cold tail.
    res_rva = syms["ui/AltarRowsResize"]["rva"]
    grow_rva = syms["ui/AltarRowsGrow"]["rva"]
    tva, txt = im.text_va, im.text
    found_msg = False
    for off in range(res_rva, min(res_rva + 560, tva + len(txt) - 7)):
        if im.img[off : off + 3] == b"\x48\x8d\x15":
            disp = struct.unpack_from("<i", im.img, off + 3)[0]
            tgt = off + 7 + disp
            if 0 <= tgt < len(im.img) - len(NO_ALLOCATOR) and im.img[tgt : tgt + len(NO_ALLOCATOR)] == NO_ALLOCATOR:
                found_msg = True
                break
    assert found_msg, f"client-{build}: AltarRowsResize @ {res_rva:#x} missing No allocator string"

    # 4. Verify exact caller count (17) of AltarRowsResize: 1 GrowLeaf, 8 dtor(0), 8 copy/assign sites.
    n_grow = 0
    n_dtor = 0
    n_copy = 0
    for op in (0xE8, 0xE9):
        pos = 0
        while True:
            i = txt.find(bytes([op]), pos)
            if i < 0 or i + 5 > len(txt):
                break
            rva = tva + i
            rel = struct.unpack_from("<i", txt, i + 1)[0]
            if rva + 5 + rel == res_rva:
                if grow_rva <= rva < grow_rva + 80:
                    n_grow += 1
                elif b"\x33\xd2" in im.img[max(tva, rva - 22) : rva]:
                    n_dtor += 1
                else:
                    n_copy += 1
            pos = i + 1
    assert (n_grow, n_dtor, n_copy) == (1, 8, 8), (
        f"client-{build}: AltarRowsResize caller breakdown {(n_grow, n_dtor, n_copy)} != (1, 8, 8)"
    )

    # 5. Verify AltarBorderFill GPU buffer ABI constants: 1024 B = 512 B + 512 B = 2 * 32 * float4.
    assert consts["ui/border.gpu_bytes"]["value"] == 0x400
    assert consts["ui/border.extents_off"]["value"] == 0x200
    assert consts["ui/border.cap"]["value"] == 32
    assert consts["ui/border.gpu_bytes"]["value"] == consts["ui/border.extents_off"]["value"] * 2
    assert consts["ui/border.extents_off"]["value"] == consts["ui/border.cap"]["value"] * 16


def check_negative_mutations(im: Image, doc: dict, build: int) -> None:
    """In-memory byte mutations: every critical byte / constant must fail its owning feature."""
    base_syms, base_consts, base_feats = Resolver(im, doc).run()
    assert base_feats["ui.difficulty_steps"], f"baseline ui.difficulty_steps failed on client-{build}"
    assert base_feats["ui.altar_paging"], f"baseline ui.altar_paging failed on client-{build}"

    def mutate_and_check(feat: str, label: str, offset: int, new_byte: int) -> None:
        buf = bytearray(im.img)
        assert buf[offset] != new_byte, f"no-op mutation for {label}"
        buf[offset] = new_byte
        fake = copy.copy(im)
        fake.img = bytes(buf)
        fake.text = fake.img[im.text_va : im.text_va + len(im.text)]
        _, _, feats = Resolver(fake, doc).run()
        assert not feats[feat], f"mutation '{label}' at {offset:#x} did NOT fail {feat}"

    # --- Row 39 (ui.difficulty_steps) mutations ---
    for sym_name in (
        "ui/DifficultyStepsCopyCtor",
        "ui/DifficultyStepsCopy",
        "ui/DifficultyStepsGrow",
        "ui/DifficultyStepsResize",
        "ui/DifficultyStepsAssign",
        "ui/DifficultyStepsAllocFatal",
        "ui/DifficultyStepsFree",
    ):
        rva = base_syms[sym_name]["rva"]
        mutate_and_check("ui.difficulty_steps", f"opcode:{sym_name}", rva, im.img[rva] ^ 0xFF)

    res_rva = base_syms["ui/DifficultyStepsResize"]["rva"]
    room32_off = im.img.find(b"\xba\x20\x00\x00\x00", res_rva, res_rva + 120)
    assert room32_off > 0
    mutate_and_check("ui.difficulty_steps", "const:diff_room32", room32_off + 1, 0x21)

    room8_off = im.img.find(b"\x49\x83\xfe\x20", res_rva, res_rva + 160)
    assert room8_off > 0
    mutate_and_check("ui.difficulty_steps", "const:diff_room8", room8_off + 3, 0x21)

    af_rva = base_syms["ui/DifficultyStepsAllocFatal"]["rva"]
    aslot_off = im.img.find(b"\x41\xff\x52\x08", af_rva, af_rva + 48)
    assert aslot_off > 0
    mutate_and_check("ui.difficulty_steps", "const:diff_alloc_slot", aslot_off + 3, 0x18)

    fr_rva = base_syms["ui/DifficultyStepsFree"]["rva"]
    fslot_off = im.img.find(b"\x48\xff\x60\x10", fr_rva, fr_rva + 16)
    assert fslot_off > 0
    mutate_and_check("ui.difficulty_steps", "const:diff_free_slot", fslot_off + 3, 0x18)

    tail_rva = base_syms["ui/DifficultyStepsCopyCtorTail"]["rva"]
    if im.img[tail_rva + 6] == 0x78:
        mutate_and_check("ui.difficulty_steps", "const:cfg_steps_disagree_d8", tail_rva + 6, 0x7C)
    else:
        off88 = im.img.find(b"\x48\x8b\x97\x88\x00\x00\x00", tail_rva, tail_rva + 80)
        assert off88 > 0
        mutate_and_check("ui.difficulty_steps", "const:cfg_steps_disagree_d32", off88 + 3, 0x8C)

    # --- Row 96 (ui.altar_paging) mutations ---
    for sym_name in (
        "ui/AltarRowsInit",
        "ui/AltarRowsGrow",
        "ui/AltarRowsResize",
        "ui/AltarRowsAllocFatal",
        "ui/AltarRowsFree",
        "ui/AltarBorderUpload",
    ):
        rva = base_syms[sym_name]["rva"]
        mutate_and_check("ui.altar_paging", f"opcode:{sym_name}", rva, im.img[rva] ^ 0xFF)

    ar_rva = base_syms["ui/AltarRowsResize"]["rva"]
    ar_room32 = im.img.find(b"\xba\x20\x00\x00\x00", ar_rva, ar_rva + 120)
    assert ar_room32 > 0
    mutate_and_check("ui.altar_paging", "const:altar_room32", ar_room32 + 1, 0x21)

    ar_room8 = im.img.find(b"\x49\x83\xff\x20", ar_rva, ar_rva + 160)
    assert ar_room8 > 0
    mutate_and_check("ui.altar_paging", "const:altar_room8", ar_room8 + 3, 0x21)

    bu_rva = base_syms["ui/AltarBorderUpload"]["rva"]
    gpu400 = im.img.find(b"\x41\xb9\x00\x04\x00\x00", bu_rva, bu_rva + 1350)
    assert gpu400 > 0
    mutate_and_check("ui.altar_paging", "const:border_gpu_bytes", gpu400 + 3, 0x08)

    bf_rva = base_syms["ui/AltarBorderFill"]["rva"]
    ext200 = im.img.find(b"\x48\x8d\x87\x00\x02\x00\x00", bf_rva, bf_rva + 300)
    assert ext200 > 0
    mutate_and_check("ui.altar_paging", "const:border_extents_off", ext200 + 4, 0x04)

    bcap = im.img.find(b"\x48\xc7\x44\x24\x30\x20\x00\x00\x00", bf_rva, bf_rva + 400)
    assert bcap > 0
    mutate_and_check("ui.altar_paging", "const:border_cap", bcap + 5, 0x21)

    ba_rva = base_syms["ui/AltarBorderAppend"]["rva"]
    bcall = im.img.find(b"\x44\x8b\xcd\x4d\x8b\xc6\x48\x8b\xd7\x48\x8b\xcb\xe8", ba_rva, ba_rva + 220)
    assert bcall > 0
    mutate_and_check("ui.altar_paging", "rel32:AltarBorderPack", bcall + 13, im.img[bcall + 13] ^ 0x01)

    print(f"OK    negative byte-mutation checks on client-{build} (24/24 mutations dropped owning feature to False)")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--require-all", action="store_true", help="Fail if any of the 13 game executables is missing")
    args = ap.parse_args()

    doc = json.loads(LIMITS_MENU_JSON.read_text(encoding="utf-8"))
    guard_doc = json.loads(ALTAR_GUARD_JSON.read_text(encoding="utf-8"))
    nav_doc = json.loads(ENTITY_NAV_JSON.read_text(encoding="utf-8"))
    check_side_isolation(doc)

    checked_clients = 0
    checked_servers = 0
    earliest_client = None
    latest_client = None

    for build, sha in sorted(CLIENTS.items()):
        p = find_exe("client", build, sha)
        if p is None:
            if args.require_all:
                raise SystemExit(f"FAIL  missing client-{build} ({sha})")
            print(f"SKIP  client-{build} (not cached)")
            continue
        im = Image(p)
        syms, consts, feats = Resolver(im, doc).run()
        assert feats["ui.difficulty_steps"], (
            f"FAIL  client-{build}: ui.difficulty_steps=False syms={syms} consts={consts}"
        )
        assert feats["ui.altar_paging"], (
            f"FAIL  client-{build}: ui.altar_paging=False syms={syms} consts={consts}"
        )
        audit_row39_client(im, build, syms, consts)
        audit_row96_client(im, build, syms, consts, guard_doc)
        nsyms, nconsts, nfeats = Resolver(im, nav_doc).run()
        assert nfeats["ui.entity_screens.nav"], f"FAIL  client-{build}: ui.entity_screens.nav=False"
        # Confirm Row 40 header stack array inline capacity == 10 (`48 C7 85 D0 01 00 00 0A 00 00 00`).
        hdr_rva = nsyms["ui/EntityNavHeader"]["rva"]
        assert b"\x48\xc7\x85\xd0\x01\x00\x00\x0a\x00\x00\x00" in im.img[hdr_rva - 24 : hdr_rva], (
            f"FAIL  client-{build}: missing 10-tab inline capacity init before ui/EntityNavHeader"
        )
        checked_clients += 1
        if earliest_client is None:
            earliest_client = (build, im)
        latest_client = (build, im)
        print(
            f"OK    client-{build}: diff={feats['ui.difficulty_steps']} altar={feats['ui.altar_paging']} "
            f"nav10={nfeats['ui.entity_screens.nav']} "
            f"DiffResize={syms['ui/DifficultyStepsResize']['rva']:#x} "
            f"AltarResize={syms['ui/AltarRowsResize']['rva']:#x} "
            f"BorderFill={syms['ui/AltarBorderFill']['rva']:#x} "
            f"NavTabs={nsyms['ui/EntityNavTabs']['rva']:#x}"
        )

    for build, sha in sorted(SERVERS.items()):
        p = find_exe("server", build, sha)
        if p is None:
            if args.require_all:
                raise SystemExit(f"FAIL  missing server-{build} ({sha})")
            print(f"SKIP  server-{build} (not cached)")
            continue
        im = Image(p)
        syms, consts, feats = Resolver(im, doc).run()
        assert not feats["ui.difficulty_steps"], f"FAIL  server-{build}: ui.difficulty_steps unexpectedly True"
        assert not feats["ui.altar_paging"], f"FAIL  server-{build}: ui.altar_paging unexpectedly True"
        matched = [k for k, v in syms.items() if v.get("ok")]
        assert not matched, f"FAIL  server-{build}: unexpected matched symbols {matched}"
        _, _, nfeats = Resolver(im, nav_doc).run()
        assert not nfeats["ui.entity_screens.nav"], f"FAIL  server-{build}: ui.entity_screens.nav unexpectedly True"
        audit_row39_server(im, build)
        checked_servers += 1
        print(f"OK    server-{build}: diff=False altar=False nav10=False (0 symbols matched, empty FbUiBundle)")

    if earliest_client is not None:
        check_negative_mutations(earliest_client[1], doc, earliest_client[0])
    if latest_client is not None and (earliest_client is None or latest_client[0] != earliest_client[0]):
        check_negative_mutations(latest_client[1], doc, latest_client[0])

    print(f"PASS  menus sigdb proof ({checked_clients}/7 clients, {checked_servers}/6 servers)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
