#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""LIMITS.md rows 128 (map.display.<kind>) and 129 (map.menu.<kind>), observation only
sigdb qualification & binary-invariant check across all 13 archived game builds.

Reads archived client and server PE images strictly as data (no game process,
no builds, no writes). Run with:
    python3 -I native/services/markers/tests/limits_5_map_sigdb_test.py --require-all

Checks:
  1. Static schema of sigdb/symbols/client.d/limits-map.json, side isolation in
     sigdb/symbols/{client,server}.json, and alignment with limits.def rows 128/129.
  2. Full resolution & qualification match across all 7 archived clients:
     26404966, 26430625, 27054636, 27063612, 27093864, 27234833, 27410447.
     Verifies strict uniqueness, mutual exclusion of 264 vs 270+ strategies,
     exact constant equations, exact vote counts, exact caller/LEA sets,
     selected direct inline-payload references, allowFail=1 vs allowFail=0 (0x2a trap) bytes,
     shared alloc/free helpers, and all 5 Row-129 warning strings.
  3. Complete absence on all 6 archived dedicated servers:
     26404334, 26430253, 27054986, 27094742, 27235125, 27410843.
     Verifies 0 unscoped matches, 0 map-UI warning
     strings, and three null ECS update pointers and no RIP LEAs of their names.
  4. Targeted single-byte in-memory negative mutations on both client eras
     (26404966 and 27410447): flipping a single fixed byte in EVERY matched
     strategy (and key captured immediates) must fail the owning feature or
     diverge from the qualified build record.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import struct
import sys
import time

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[4]
sys.path.insert(0, str(ROOT / "tools/sigport"))

from peimg import Image  # noqa: E402
from sides import merged  # noqa: E402
from sigdb_check import HOLE, WIDTH, Pdata, Resolver, parse  # noqa: E402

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

FEATURES = ("markers.map_lists", "markers.map_submenus")

REUSED_SYMBOLS = (
    "markers/Clear",
    "ui/MapRebuildMarkers",
    "@map/MarkerCacheDirty",
)

REUSED_CONSTANTS = (
    "map/cache.dirty",
    "markers/main.count",
    "markers/special.count",
    "markers/labels.count",
)

MAP_UI_WARNINGS = (
    b"submenuAltarMarkers",
    b"submenuTowerMarkers",
    b"submenuWaterSourcesMarkers",
    b"mapRelevantNpcs",
    b"Seen map marker array size exceeded",
    b"tombstoneIds",
)

ECS_NAMES = (
    b"clear_map_markers_for_ui\x00",
    b"replicate_map_markers_for_ui\x00",
    b"custom_map_markers_ui\x00",
)

CLEAN_DTOR_PROLOGUE = bytes.fromhex("48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20")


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
        Path.home() / "kiln-runner/game-exes/sfi-binaries",
    ]
    for parent in ROOT.parents:
        cand_root = parent / "sfi/out/binaries"
        if cand_root.is_dir():
            bins.append(cand_root)
            break
    for b in bins:
        if b:
            for cand in (b / f"{sha}.exe", b / f"{side}-{build}" / exe_name):
                if cand.is_file():
                    return cand
    return None


def find_rel32_targets(img: Image, target_rva: int, opcodes: tuple[int, ...]) -> list[tuple[int, int]]:
    """Return all (insn_rva, opcode) in .text with E8/E9/etc rel32 pointing to target_rva."""
    lo, hi = img.text_va, img.text_va + len(img.text)
    data = img.img
    out: list[tuple[int, int]] = []
    for op in opcodes:
        needle = bytes([op])
        i = lo
        while True:
            j = data.find(needle, i, hi - 4)
            if j < 0:
                break
            disp = struct.unpack_from("<i", data, j + 1)[0]
            if j + 5 + disp == target_rva:
                out.append((j, op))
            i = j + 1
    out.sort()
    return out


def find_rip_lea_refs(img: Image, target_rva: int) -> list[int]:
    """Return all LEA reg, [rip + disp32] sites in .text referencing target_rva."""
    lo, hi = img.text_va, img.text_va + len(img.text)
    data = img.img
    out: list[int] = []
    for rex in (0x48, 0x4C):
        needle = bytes([rex, 0x8D])
        i = lo
        while True:
            j = data.find(needle, i, hi - 6)
            if j < 0:
                break
            modrm = data[j + 2]
            if (modrm & 0xC7) == 0x05:
                disp = struct.unpack_from("<i", data, j + 3)[0]
                if j + 7 + disp == target_rva:
                    out.append(j)
            i = j + 1
    out.sort()
    return out


def find_disp32_refs_in_text(img: Image, disp: int) -> list[int]:
    """Find common direct disp32 MOV and LEA forms, including SIB addressing."""
    lo, hi = img.text_va, img.text_va + len(img.text)
    data = img.img
    needle = struct.pack("<I", disp)
    hits: list[int] = []
    i = lo
    while True:
        j = data.find(needle, i, hi)
        if j < 0:
            break
        # Check for common 64-bit LEA/MOV [reg+disp32] encodings before j.
        if j >= 3 and data[j - 3] in (0x48, 0x49, 0x4C, 0x4D) and data[j - 2] in (0x8D, 0x8B, 0x89):
            modrm = data[j - 1]
            if (modrm & 0xC0) == 0x80 and (modrm & 7) != 4:
                hits.append(j - 3)
        elif j >= 4 and data[j - 4] in (0x48, 0x49, 0x4C, 0x4D) and data[j - 3] in (0x8D, 0x8B, 0x89):
            modrm = data[j - 2]
            if (modrm & 0xC0) == 0x80 and (modrm & 7) == 4:
                hits.append(j - 4)
        i = j + 1
    return hits


def find_cstring_rvas(img: Image, needle: bytes) -> list[int]:
    """Return RVA of the start of each NUL-terminated .rdata string containing `needle`."""
    va, sz = img.sections[".rdata"]
    data = img.img
    out: list[int] = []
    i = va
    end = va + sz
    while True:
        j = data.find(needle, i, end)
        if j < 0:
            break
        nul = data.rfind(b"\x00", va, j)
        start = va if nul < 0 else nul + 1
        if start not in out:
            out.append(start)
        i = j + 1
    return out


def first_fixed_byte_offset(pattern: str) -> int:
    """Return byte offset of a fixed literal byte in pattern."""
    fixed_offsets: list[int] = []
    pos = 0
    for tok in re.findall(r"\{[^}]+\}|\?\?|\?|[0-9A-Fa-f]{2}", pattern):
        m = HOLE.fullmatch(tok)
        if m:
            pos += WIDTH[m.group(2)]
        elif tok.startswith("?"):
            pos += 1
        else:
            fixed_offsets.append(pos)
            pos += 1
    assert fixed_offsets, f"pattern has no fixed byte: {pattern}"
    return fixed_offsets[0]


def hole_byte_offset(pattern: str, hole_name: str) -> tuple[int, str]:
    """Return (byte_offset, kind) of the first occurrence of `hole_name` in pattern."""
    pos = 0
    for tok in re.findall(r"\{[^}]+\}|\?\?|\?|[0-9A-Fa-f]{2}", pattern):
        m = HOLE.fullmatch(tok)
        if m:
            if m.group(1) == hole_name:
                return pos, m.group(2)
            pos += WIDTH[m.group(2)]
        elif tok.startswith("?"):
            pos += 1
        else:
            pos += 1
    raise AssertionError(f"hole {hole_name} not found in pattern")


def mutate_image_bytes(base: Image, patch_at: int, patch: bytes) -> Image:
    """Create a lightweight in-memory mutated Image view without touching disk."""
    mut = object.__new__(Image)
    mut.base = base.base
    mut.sections = base.sections
    mut.text_va = base.text_va
    buf = bytearray(base.img)
    buf[patch_at:patch_at + len(patch)] = patch
    mut.img = bytes(buf)
    mut.text = mut.img[mut.text_va:mut.text_va + len(base.text)]
    return mut


# Three bytes immediately before each raw count displacement in .text, in RVA
# order. Covers SIB forms, including the water reader outside MapScreenCanvas.
# This is a regression inventory for these images, not an alias analysis.
COUNT_REFS = {
    "normal": "488988 4889bb 488b83 4c8b8b 4c8b81 488b87 488b87 4c39a7 483b97 4d8b88 4d8b88 498b93 8b9424 39b424 3bb424",
    "custom": "4c89bf 488b97 4889bb 488b83 482bbb 498b93 8b8c24 39bc24 4c3bb8",
    "labels": "488988 4889bb 4d8b88 4d8b88 498b93 8b8424 4c39a0 4c3ba0",
    "special": "488988 4889bb 498b85 498b85 4c8b80 4d8b88 4d8b88 498b93 4d39af 4d3ba7 8b9424 83bc24 483b88",
}


def count_refs(img: Image, offset: int) -> list[str]:
    needle = re.escape(struct.pack("<I", offset))
    return [img.text[m.start() - 3:m.start()].hex() for m in re.finditer(needle, img.text)]


def ecs_descriptor(img: Image, name: bytes) -> tuple[int, int]:
    """Find the actual {string, length, update} record, including a null server update."""
    assert img.img.count(name) == 1, name
    addr = struct.pack("<Q", img.base + img.img.index(name))
    assert img.img.count(addr) == 1, name
    slot = img.img.index(addr)
    length, update = struct.unpack_from("<QQ", img.img, slot + 8)
    assert length == len(name) - 1, (name, length)
    return slot, update


def check_replication(img: Image, build: int, start: int, call: int, normal: int, special: int) -> None:
    """Tie the four GUID comparisons and the silent skip to the scheduled update."""
    assert call == start + (0x181 if build < 27000000 else 0x17E), build
    data = img.img
    code = data[start:call]
    # The two eras load the two halves in opposite instruction order.
    refs = []
    for match in re.finditer(rb"[\x48\x4c][\x8b\x33][\x05\x0d\x15]", code[0xF3:]):
        at = start + 0xF3 + match.start()
        refs.append(at + 7 + struct.unpack_from("<i", data, at + 3)[0])
    guids = bytes.fromhex(
        "bc7d99774c4c4348a616107505e4512d"  # invisible
        "a51b048df74ac446b76b3751c8d5a4d8"  # Hollow Halls
        "b4c740ad9c76c04fb298b3787a45f87a"  # special
        "05fe816552f7404b9de12c647c451406"  # water
    )
    base = data.index(guids)
    assert len(refs) == 8, (build, refs)
    for i, off in enumerate((0, 48, 32, 16)):
        assert sorted(refs[2*i:2*i+2]) == [base + off, base + off + 8], (build, refs)
    for hdr in (normal, special):
        assert code.count(b"\xb9" + struct.pack("<I", hdr)) == 1, (build, hdr)
    assert code.endswith(bytes.fromhex("49 0F 44 C9 48 03 4D 90")), build
    assert data[call+5:call+11] == bytes.fromhex("48 8B F0 48 85 C0"), build
    # Hidden, invisible-type, conditional water and null-append branches
    # all skip to the same next-entry path.
    destinations = []
    for at in (start + 0xED, start + 0x117, start + 0x13A, call + 11):
        assert data[at:at+2] == b"\x0f\x84", (build, hex(at))
        destinations.append(at + 6 + struct.unpack_from("<i", data, at + 2)[0])
    assert len(set(destinations)) == 1 and destinations[0] > call + 17, (build, destinations)


def check_static_contract() -> tuple[dict, dict, dict]:
    frag_path = ROOT / "sigdb/symbols/client.d/limits-map.json"
    frag = json.loads(frag_path.read_text(encoding="utf-8"))
    assert frag["format"] == 1, frag.get("format")
    assert frag["side"] == "client", frag.get("side")
    assert "extends" not in frag, "limits-map.json must be standalone client-only"
    assert set(frag["features"]) == set(FEATURES), set(frag["features"])

    expected_builds = {(sha, build) for build, sha in CLIENTS.items()}
    for fname in FEATURES:
        f = frag["features"][fname]
        q = f["qualification"]
        assert q["side"] == "client", (fname, q["side"])
        assert q["level"] == "static", (fname, q["level"])
        got_builds = {(b["exe_sha256"], b["steam_build"]) for b in q["builds"]}
        assert got_builds == expected_builds, (fname, got_builds ^ expected_builds)
        fconsts = set(f["constants"])
        for b in q["builds"]:
            assert set(b["constants"]) == fconsts, (fname, b["steam_build"], set(b["constants"]) ^ fconsts)

    client_doc = merged(ROOT / "sigdb/symbols/client.json")
    server_doc = merged(ROOT / "sigdb/symbols/server.json")
    for fname in FEATURES:
        assert fname in client_doc["features"], f"{fname} missing from merged client.json"
        assert fname not in server_doc["features"], f"{fname} leaked into server.json"
    for sname in frag["symbols"]:
        assert sname in client_doc["symbols"], f"{sname} missing from merged client.json"
        assert sname not in server_doc["symbols"], f"{sname} leaked into server.json"
    for cname in frag["constants"]:
        assert cname in client_doc["constants"], f"{cname} missing from merged client.json"
        assert cname not in server_doc["constants"], f"{cname} leaked into server.json"

    # A disagreement in a new count or call target must never supply a vote
    # to an existing marker writer, dirty-byte guard or UI hook.
    for sdef in frag["symbols"].values():
        for strategy in sdef["find"]:
            for name in (*REUSED_CONSTANTS, *REUSED_SYMBOLS):
                assert "{" + name + ":" not in strategy["pattern"], name

    # Cross-check limits.def rows 128 and 129 alignment (read-only).
    def_text = (ROOT / "native/core/src/services/limits.def").read_text(encoding="utf-8")
    assert '128, "map.display.*"' in def_text, "limits.def missing row 128"
    assert '"sigdb:ui/MapListsInit", "markers.map_lists"' in def_text, "row 128 site_group mismatch"
    assert '129, "map.menu.*"' in def_text, "limits.def missing row 129"
    assert '"sigdb:ui/MapSubmenuBuild", "markers.map_submenus"' in def_text, "row 129 site_group mismatch"

    return frag, client_doc, server_doc


def build_subdoc(frag: dict, client_doc: dict) -> dict:
    need_s = set(frag["symbols"]) | set(REUSED_SYMBOLS)
    need_c = set(frag["constants"]) | set(REUSED_CONSTANTS)
    return {
        "symbols": {k: client_doc["symbols"][k] for k in need_s},
        "constants": {k: client_doc["constants"][k] for k in need_c},
        "features": {k: client_doc["features"][k] for k in FEATURES},
    }


def verify_client(
    build: int,
    sha: str,
    path: Path,
    frag: dict,
    subdoc: dict,
    run_negatives: bool,
) -> int:
    actual_sha = hashlib.sha256(path.read_bytes()).hexdigest()
    assert actual_sha == sha, (build, actual_sha, sha)

    img = Image(path)
    res = Resolver(img, subdoc)
    syms, consts, feats = res.run()

    for fname in FEATURES:
        assert feats[fname] is True, (
            build,
            fname,
            {k: v for k, v in syms.items() if not v.get("ok")},
            {k: v for k, v in consts.items() if not v.get("ok")},
        )

    # Verify qualification constants and exact vote minimums.
    for fname in FEATURES:
        qrow = [b for b in frag["features"][fname]["qualification"]["builds"] if b["exe_sha256"] == sha][0]
        for ck, want in qrow["constants"].items():
            assert consts[ck]["ok"] is True, (build, fname, ck, consts[ck])
            assert consts[ck]["value"] == want, (build, fname, ck, consts[ck]["value"], want)
            if ck in frag["constants"]:
                min_v = frag["constants"][ck].get("min_votes", 1)
                got_v = len(res.const_votes.get(ck, []))
                assert got_v == min_v, (build, ck, got_v, min_v)

    # Verify structural equations across all captured layout constants.
    cv = lambda k: consts[k]["value"]
    assert cv("maplist/stock.cap") == 1024
    assert cv("mapmenu/stock.cap") == 1024
    assert cv("mapmenu/seen.buckets") == 2 * cv("mapmenu/stock.cap")
    assert cv("mapmenu/seen.buckets_off") == 0x10
    assert cv("mapmenu/seen.count_off") == 0x38
    for kind, expected in COUNT_REFS.items():
        count = cv(f"maplist/{kind}.count")
        assert count == cv(f"maplist/{kind}.cap") - 8
        refs = count_refs(img, count)
        assert refs == expected.split(), (build, kind, refs)
    assert cv("maplist/normal.cap") - cv("markers/main.count") == 8
    assert cv("maplist/normal.inline") - cv("maplist/normal.cap") == 0x18
    assert cv("maplist/custom.cap") - cv("maplist/normal.cap") == 0x28028
    assert cv("maplist/labels.cap") - cv("maplist/custom.cap") == 0x28028
    assert cv("maplist/special.cap") - cv("maplist/labels.cap") == 0x28028
    assert cv("maplist/custom.cap") - cv("maplist/custom.count") == 8
    assert cv("maplist/custom.alloc") - cv("maplist/custom.cap") == 0x10
    assert cv("maplist/labels.cap") - cv("markers/labels.count") == 8
    assert cv("maplist/labels.alloc") - cv("maplist/labels.cap") == 0x10
    assert cv("maplist/special.cap") - cv("markers/special.count") == 8
    assert cv("maplist/special.alloc") - cv("maplist/special.cap") == 0x10
    assert cv("maplayer/custom.hdr") - cv("maplayer/normal.hdr") == 0x12028
    assert cv("maplayer/special.hdr") - cv("maplayer/custom.hdr") == 0x12028
    assert cv("maplayer/labels.hdr") - cv("maplayer/special.hdr") == 0x12028
    assert cv("mapmenu/towers.hdr") - cv("mapmenu/altars.hdr") == 0x2028
    assert cv("mapmenu/water.hdr") - cv("mapmenu/towers.hdr") == 0x2028
    assert cv("mapmenu/npcs.hdr") - cv("mapmenu/water.hdr") == 0x2028
    assert cv("mapmenu/seen.gameui_off") - cv("mapmenu/seen.uidata_off") == 0x730
    assert cv("mapmenu/seen.uidata_off") - cv("mapmenu/seen.play_off") == 0x10
    assert cv("map/uiapp.data_off") == 0xD0
    assert cv("map/play.uidata_off") == 0x38

    # Cross-check ui/MapUiApp against committed build record's ui/UiApp.
    rec_path = ROOT / f"sigdb/builds/client/{sha}.json"
    rec = json.loads(rec_path.read_text(encoding="utf-8"))
    assert syms["ui/MapUiApp"]["rva"] == int(rec["symbols"]["ui/UiApp"], 0), (
        build,
        hex(syms["ui/MapUiApp"]["rva"]),
        rec["symbols"]["ui/UiApp"],
    )

    # Strict uniqueness & mutual exclusion on EVERY symbol/probe in limits-map.json.
    matched_sites: list[tuple[str, int, int, str]] = []
    for sname, sdef in frag["symbols"].items():
        probe = sname.startswith("@")
        strategy_hits: list[int] = []
        for idx, f in enumerate(sdef["find"]):
            lo, hi = res.text_lo, res.text_hi
            if "scope" in f:
                base = syms[f["scope"]["symbol"]]["rva"]
                lo, hi = base, min(res.text_hi, base + f["scope"]["size"])
            rx, _, _ = parse(f["pattern"])
            hits = res.scan(rx, lo, hi, limit=3)
            strategy_hits.append(len(hits))
            if len(hits) == 1:
                matched_sites.append((sname, idx, hits[0], f["pattern"]))
        if probe:
            assert all(h == 1 for h in strategy_hits), (build, sname, strategy_hits)
        else:
            assert sum(strategy_hits) == 1 and max(strategy_hits) == 1, (
                build,
                sname,
                "must match exactly one strategy once:",
                strategy_hits,
            )

    # Independent deep binary invariants on every client build.
    pdata = Pdata(img)
    rva = lambda k: syms[k]["rva"]

    # 1. Exact caller/LEA inventories.
    lists_dtor = rva("ui/MapListsDtor")
    entry_grow = rva("ui/MapEntryGrow")
    entry_resize = rva("ui/MapEntryResize")
    entry_append = rva("ui/MapEntryAppend")
    screen_ctor = rva("ui/MapScreenInit")
    screen_dtor = rva("ui/MapScreenDtor")
    layer_grow = rva("ui/MarkerLayerGrow")
    layer_resize = rva("ui/MarkerLayerResize")
    norm_append = rva("ui/NormalLayerAppend")
    rebuild = rva("ui/MapRebuildMarkers")
    screen_canvas = rva("ui/MapScreenCanvas")

    assert rva("ui/MapCanvasRebuild") == rebuild, build
    sync = rva("ui/MapSeenSync")
    for offset, kind in zip((0x23, 0x2F, 0x3B), ("normal", "special", "labels")):
        assert struct.unpack_from("<I", img.img, sync + offset)[0] == cv(f"maplist/{kind}.count") - 8
    # Check the normal count used to refresh seen independently of the UI hook.
    canvas_hit = next(h for s, _, h, _ in matched_sites if s == "@ui/MapScreenCanvas.seen_sync")
    assert struct.unpack_from("<I", img.img, canvas_hit + 33)[0] == cv("maplist/normal.count")

    # Both destructors retain their measured 15-byte prologues.
    assert img.img[lists_dtor:lists_dtor + len(CLEAN_DTOR_PROLOGUE)] == CLEAN_DTOR_PROLOGUE, build
    assert img.img[screen_dtor:screen_dtor + len(CLEAN_DTOR_PROLOGUE)] == CLEAN_DTOR_PROLOGUE, build

    mer_refs = find_rel32_targets(img, entry_resize, (0xE8, 0xE9))
    assert len(mer_refs) == 5, (build, "MapEntryResize callers", [(hex(a), hex(o)) for a, o in mer_refs])
    assert sum(1 for a, o in mer_refs if o == 0xE8 and pdata.begin(a) == lists_dtor) == 4, build
    assert sum(1 for a, o in mer_refs if o == 0xE9 and entry_grow <= a < entry_grow + 80) == 1, build

    assert find_rip_lea_refs(img, entry_grow) == [rva("ui/MapListsGrowRef")], build
    assert find_rel32_targets(img, entry_grow, (0xE8, 0xE9)) == [], build
    append_refs = find_rel32_targets(img, entry_append, (0xE8, 0xE9))
    assert len(append_refs) == 1 and append_refs[0][1] == 0xE8, build
    clear, replicate, custom = [ecs_descriptor(img, name)[1] - img.base for name in ECS_NAMES]
    assert clear == rva("markers/Clear"), build
    check_replication(img, build, replicate, append_refs[0][0],
                      cv("maplist/normal.count") - 8, cv("maplist/special.count") - 8)
    custom_count = struct.pack("<I", cv("maplist/custom.count"))
    custom_cap = struct.pack("<I", cv("maplist/custom.cap"))
    assert img.img[custom + 0x47:custom + 0x4E] == b"\x4c\x89\xbf" + custom_count, build
    copy = (b"\x48\x8b\x97" + custom_count + bytes.fromhex("48 FF C2 48 3B 97") + custom_cap
            + bytes.fromhex("76 20 48 8B 46 18 48 85 C0 0F 84 0F 01 00 00 48 F7 DA 41 B0 01 48 8B CE FF D0"))
    assert img.img[custom + 0x90:custom + 0x90 + len(copy)] == copy, build
    assert len(find_rel32_targets(img, lists_dtor, (0xE8, 0xE9))) == 1, build

    mlr_refs = find_rel32_targets(img, layer_resize, (0xE8, 0xE9))
    assert len(mlr_refs) == 5, (build, "MarkerLayerResize callers", [(hex(a), hex(o)) for a, o in mlr_refs])
    assert sum(1 for a, o in mlr_refs if o == 0xE8 and pdata.begin(a) == screen_dtor) == 4, build
    assert sum(1 for a, o in mlr_refs if o == 0xE9 and layer_grow <= a < layer_grow + 80) == 1, build

    lg_leas = find_rip_lea_refs(img, layer_grow)
    assert len(lg_leas) == 1 and screen_ctor <= lg_leas[0] < screen_ctor + 736, (build, lg_leas)
    assert find_rel32_targets(img, layer_grow, (0xE8, 0xE9)) == [], build

    na_calls = find_rel32_targets(img, norm_append, (0xE8, 0xE9))
    assert len(na_calls) == 1 and rebuild <= na_calls[0][0] < rebuild + 3840, (build, na_calls)

    sc_calls = find_rel32_targets(img, screen_ctor, (0xE8, 0xE9))
    assert len(sc_calls) == 1 and rva("ui/MapScreenHolderCtor") <= sc_calls[0][0] < rva("ui/MapScreenHolderCtor") + 64, build
    assert find_rip_lea_refs(img, screen_dtor) == [rva("ui/MapScreenHolderCtor")], build
    assert find_rel32_targets(img, screen_dtor, (0xE8, 0xE9)) == [], build

    rb_calls = find_rel32_targets(img, rebuild, (0xE8, 0xE9))
    assert len(rb_calls) == 1 and pdata.begin(rb_calls[0][0]) == screen_canvas, (build, rb_calls)

    # 2. Check direct inline references. Also tie the zero-allocator branch
    # to the actual fatal block in each resize helper, not just a nearby string.
    for resize in (entry_resize, layer_resize):
        branch = resize + 0xA3
        assert img.img[branch:branch + 2] == b"\x0f\x84"
        assert branch + 6 + struct.unpack_from("<i", img.img, branch + 2)[0] == resize + 0x190
        assert img.img[resize + 0x1A5:resize + 0x1AB] == bytes.fromhex("C7 00 2A 00 00 00")
    ctor_fn = pdata.begin(rva("ui/MapListsGrowRef"))
    assert ctor_fn is not None
    norm_inline = cv("maplist/normal.inline")
    for k in range(4):
        off = norm_inline + k * 0x28028
        refs = find_disp32_refs_in_text(img, off)
        assert refs and all(pdata.begin(a) == ctor_fn for a in refs), (
            build,
            f"display inline escape k={k} off={off:#x}",
            [hex(a) for a in refs],
        )

    for lname, lhdr in (
        ("normal", cv("maplayer/normal.hdr")),
        ("custom", cv("maplayer/custom.hdr")),
        ("special", cv("maplayer/special.hdr")),
        ("labels", cv("maplayer/labels.hdr")),
    ):
        off = lhdr + 0x28
        refs = find_disp32_refs_in_text(img, off)
        # MapScreenCtor is a leaf (no .pdata entry); its refs lie within [screen_ctor, screen_ctor + 736).
        # On 270+ clients, one unrelated UI bundle field also sits at offset 0xc208 (base != MapScreenCtor).
        unexpected = [
            a for a in refs
            if not (screen_ctor <= a < screen_ctor + 736)
            and not (lname == "normal" and img.img[a:a + 3] == bytes.fromhex("48 8B 80"))
        ]
        assert any(screen_ctor <= a < screen_ctor + 736 for a in refs), (build, lname)
        assert not unexpected, (build, f"layer inline escape {lname} off={off:#x}", [hex(a) for a in unexpected])

    # 3. Verify all 5 Row-129 warning strings are referenced by the exact resolved functions.
    seen_item_hit = [h for s, _i, h, _f in matched_sites if s == "@ui/MapCanvasItemDraw.seen"][0]
    warn_expect = {
        b"submenuAltarMarkers": (rebuild, 3840),
        b"submenuTowerMarkers": (rebuild, 3840),
        b"submenuWaterSourcesMarkers": (rebuild, 3840),
        b"mapRelevantNpcs": (screen_canvas, 0x1D00),
        b"Seen map marker array size exceeded": (seen_item_hit, 0x80),
    }
    for sbytes, (lo_fn, span) in warn_expect.items():
        srvas = find_cstring_rvas(img, sbytes)
        assert len(srvas) == 1, (build, sbytes, srvas)
        refs = find_rip_lea_refs(img, srvas[0])
        assert refs, (build, sbytes, "unreferenced")
        assert any(lo_fn <= a < lo_fn + span for a in refs), (
            build,
            sbytes,
            [hex(a) for a in refs],
            hex(lo_fn),
        )

    # 4. Targeted single-byte negative mutation suite (both eras: 26404966 & 27410447).
    neg_count = 0
    if run_negatives:
        # Map each symbol/probe to the feature(s) that depend on it.
        sym_to_feats: dict[str, list[str]] = {}
        for sname in frag["symbols"]:
            owners = [fn for fn in FEATURES if sname in frag["features"][fn]["symbols"]]
            assert owners, sname
            sym_to_feats[sname] = owners

        for sname, sidx, hit_rva, pat in matched_sites:
            byte_off = first_fixed_byte_offset(pat)
            abs_off = hit_rva + byte_off
            orig = img.img[abs_off]
            flipped = bytes([0x90 if orig != 0x90 else 0xCC])
            mut = mutate_image_bytes(img, abs_off, flipped)
            _, _, mut_feats = Resolver(mut, subdoc).run()
            owners = sym_to_feats[sname]
            assert all(mut_feats[fn] is False for fn in owners), (
                build,
                f"single-byte mutation on {sname}.find[{sidx}]@{abs_off:#x} did not fail {owners}",
                mut_feats,
            )
            neg_count += 1

        # Constant/immediate single-byte mutations.
        # (a) Flip stock.cap immediate (0x400 -> 0x401) in ui/MapListsInit -> vote conflict -> markers.map_lists False.
        init_rva = next(h for s, _, h, _ in matched_sites if s == "ui/MapListsInit")
        assert init_rva + 7 == rva("ui/MapListsInit")
        init_strat = [f for s, i, h, f in matched_sites if s == "ui/MapListsInit"][0]
        off_cap, _ = hole_byte_offset(init_strat, "maplist/stock.cap")
        mut_cap = mutate_image_bytes(img, init_rva + off_cap, struct.pack("<I", 0x401))
        _, mc, mf = Resolver(mut_cap, subdoc).run()
        assert not mc["maplist/stock.cap"]["ok"] and mf["markers.map_lists"] is False, (build, "cap mutation")
        neg_count += 1

        # (b) Flip MapScreenState size (0x58318 -> 0x58319) -> fixed value fails -> markers.map_lists False.
        h_hit = [h for s, i, h, f in matched_sites if s == "ui/MapScreenHolderCtor"][0]
        h_pat = [f for s, i, h, f in matched_sites if s == "ui/MapScreenHolderCtor"][0]
        off_sz, _ = hole_byte_offset(h_pat, "mapscreen/state.size")
        mut_sz = mutate_image_bytes(img, h_hit + off_sz, struct.pack("<I", 0x58319))
        _, mc, mf = Resolver(mut_sz, subdoc).run()
        assert not mc["mapscreen/state.size"]["ok"] and mf["markers.map_lists"] is False, (build, "size mutation")
        neg_count += 1

        # (c) Flip SeenMapMarkers bucket count (0x800 -> 0x801) -> fixed value fails -> markers.map_submenus False.
        si_hit = [h for s, i, h, f in matched_sites if s == "@ui/MapSeenInit"][0]
        si_pat = [f for s, i, h, f in matched_sites if s == "@ui/MapSeenInit"][0]
        off_bk, _ = hole_byte_offset(si_pat, "mapmenu/seen.buckets")
        mut_bk = mutate_image_bytes(img, si_hit + off_bk, struct.pack("<I", 0x801))
        _, mc, mf = Resolver(mut_bk, subdoc).run()
        assert not mc["mapmenu/seen.buckets"]["ok"] and mf["markers.map_submenus"] is False, (build, "buckets mutation")
        neg_count += 1

        # (d) Flip seen.uidata_off in @ui/MapCanvasItemDraw.seen -> votes disagree -> markers.map_submenus False.
        sc_hit = [h for s, i, h, f in matched_sites if s == "@ui/MapCanvasItemDraw.seen"][0]
        sc_pat = [f for s, i, h, f in matched_sites if s == "@ui/MapCanvasItemDraw.seen"][0]
        off_ui, _ = hole_byte_offset(sc_pat, "mapmenu/seen.uidata_off")
        mut_ui = mutate_image_bytes(img, sc_hit + off_ui, struct.pack("<I", cv("mapmenu/seen.uidata_off") + 4))
        _, mc, mf = Resolver(mut_ui, subdoc).run()
        assert not mc["mapmenu/seen.uidata_off"]["ok"] and mf["markers.map_submenus"] is False, (build, "uidata mutation")
        neg_count += 1

        # (e) Flip maplist/normal.cap displacement -> captured value diverges from qualified build record.
        off_nc, _ = hole_byte_offset(init_strat, "maplist/normal.cap")
        mut_nc = mutate_image_bytes(img, init_rva + off_nc, struct.pack("<I", cv("maplist/normal.cap") + 0x10))
        _, mc, _ = Resolver(mut_nc, subdoc).run()
        assert mc["maplist/normal.cap"]["value"] != cv("maplist/normal.cap"), (build, "normal.cap mutation")
        neg_count += 1

        # Regressions that used to pass even with a changed read, branch or write.
        for at, owner in (
            (rebuild + 0x38, "markers.map_lists"),
            (layer_resize + 0xA3, "markers.map_lists"),
            (layer_resize + 0x1A7, "markers.map_lists"),
            (rva("ui/MapSeenInsert") + 0x18E, "markers.map_submenus"),
        ):
            changed = mutate_image_bytes(img, at, bytes([img.img[at] ^ 1]))
            _, _, mf = Resolver(changed, subdoc).run()
            assert not mf[owner], (build, owner, hex(at))
            neg_count += 1

        # An extra reader is outside the scoped probes.
        normal = cv("maplist/normal.count")
        extra = mutate_image_bytes(img, img.text_va + len(img.text) - 7, b"\x48\x8b\x83" + struct.pack("<I", normal))
        assert count_refs(extra, normal) != COUNT_REFS["normal"].split()
        neg_count += 1

        # (f) Inject a synthetic 6th call to MapEntryResize -> caller audit detects it.
        fake_at = img.text_va + len(img.text) - 5
        fake_call = b"\xe8" + struct.pack("<i", entry_resize - (fake_at + 5))
        mut_call = mutate_image_bytes(img, fake_at, fake_call)
        assert len(find_rel32_targets(mut_call, entry_resize, (0xE8, 0xE9))) == 6, (build, "fake caller audit")
        neg_count += 1

    print(
        f"PASS client {build} ({sha[:8]}): lists=on submenus=on "
        f"normal={cv('maplist/normal.cap') - 0x10:#x} seen={cv('mapmenu/seen.uidata_off'):#x} "
        f"MapEntryResize={entry_resize:#x} MarkerLayerResize={layer_resize:#x} "
        f"(5+5 callers, 45 count references, 5/5 warnings)"
        + (f" [{neg_count} negative mutations ok]" if run_negatives else ""),
        flush=True,
    )
    return neg_count


def verify_server(build: int, sha: str, path: Path, frag: dict) -> None:
    actual_sha = hashlib.sha256(path.read_bytes()).hexdigest()
    assert actual_sha == sha, (build, actual_sha, sha)

    img = Image(path)
    srv_subdoc = {
        "symbols": dict(frag["symbols"]),
        "constants": dict(frag["constants"]),
        "features": dict(frag["features"]),
    }
    res = Resolver(img, srv_subdoc)
    syms, _, feats = res.run()
    assert feats["markers.map_lists"] is False, (build, "markers.map_lists unexpectedly on")
    assert feats["markers.map_submenus"] is False, (build, "markers.map_submenus unexpectedly on")
    assert not any(v.get("ok") for v in syms.values()), (
        build,
        "unexpected symbol matches on server:",
        [k for k, v in syms.items() if v.get("ok")],
    )

    # Confirm 0 matches on every individual unscoped strategy as well.
    for sname, sdef in frag["symbols"].items():
        for idx, f in enumerate(sdef["find"]):
            if "scope" in f:
                continue
            rx, _, _ = parse(f["pattern"])
            hits = res.scan(rx, res.text_lo, res.text_hi, limit=1)
            assert not hits, (build, f"server matched {sname}.find[{idx}] at {hits[0]:#x}")

    # Confirm 0 map-UI warning strings exist anywhere in server .rdata.
    for sbytes in MAP_UI_WARNINGS:
        assert not find_cstring_rvas(img, sbytes), (build, "unexpected map UI string on server", sbytes)

    # Names survive as metadata. Check the scheduled update itself.
    for name in ECS_NAMES:
        slot, update = ecs_descriptor(img, name)
        assert update == 0, (build, name, hex(slot), hex(update))
        assert not find_rip_lea_refs(img, img.img.index(name)), (build, name)

    print(
        f"PASS server {build} ({sha[:8]}): lists=off submenus=off "
        f"(0/{len(frag['symbols'])} symbols, 0/6 UI strings, 3 null ECS updates)",
        flush=True,
    )


def main() -> int:
    t0 = time.time()
    parser = argparse.ArgumentParser()
    parser.add_argument(
        "--require-all",
        action="store_true",
        help="Fail if any of the 7 archived clients or 6 archived servers is absent",
    )
    args = parser.parse_args()

    frag, client_doc, _server_doc = check_static_contract()
    subdoc = build_subdoc(frag, client_doc)

    checked_clients = 0
    checked_servers = 0
    total_negatives = 0
    missing: list[str] = []

    for build, sha in sorted(CLIENTS.items()):
        path = find_exe("client", build, sha)
        if path is None:
            missing.append(f"client-{build}")
            if args.require_all:
                raise SystemExit(f"FAIL client {build}: archived executable absent ({sha}.exe)")
            print(f"SKIP client {build}: archived executable absent", flush=True)
            continue
        # Run targeted single-byte negative mutations on both build eras (26404966 and 27410447).
        total_negatives += verify_client(
            build, sha, path, frag, subdoc, run_negatives=(build in (26404966, 27410447))
        )
        checked_clients += 1

    for build, sha in sorted(SERVERS.items()):
        path = find_exe("server", build, sha)
        if path is None:
            missing.append(f"server-{build}")
            if args.require_all:
                raise SystemExit(f"FAIL server {build}: archived executable absent ({sha}.exe)")
            print(f"SKIP server {build}: archived executable absent", flush=True)
            continue
        verify_server(build, sha, path, frag)
        checked_servers += 1

    print(
        f"limits_5_map_sigdb_test: OK ({checked_clients}/{len(CLIENTS)} clients, "
        f"{checked_servers}/{len(SERVERS)} servers, {total_negatives} negative mutations, "
        f"{time.time() - t0:.2f}s"
        + (f", missing: {', '.join(missing)}" if missing else "")
        + ")",
        flush=True,
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
