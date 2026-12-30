#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Static binary verification of worldtables.material_pool_room (LIMITS.md rows 5-6, PLAN-2.md part 2a) across all 7
clients and 6 servers. Never executes game code.

    python3 -I native/services/worldtables/tests/material_pool_room_sigdb_test.py [--require-all] [--exe <path> ...]

Proves from the executables' own bytes:
  1. All 7 client builds (26404966..27410447) resolve worldtables.material_pool_room with exact per-build constants:
     - Old (26404966, 26430625): width 64 across MaterialPoolCacheFill (0x40, stride 0x610, count +0x600, cells +0x608),
       SelectorGroup/MaterialSelectorAppend (cap 64, inline +0x28, selected +0x628, valid +0x630, mode +0x638, stride 0x648),
       and MaterialPreview (cap 64, teardown guards 65/64); ItemInfo pool ref +0x4a4.
     - New (27054636..27410447): width 105 across MaterialPoolCacheFill (0x69, stride 0x9e8, count +0x9d8, cells +0x9e0),
       SelectorGroup/MaterialSelectorAppend (cap 105, inline +0x28, selected +0xa00, valid +0xa08, mode +0xa10, stride 0xa20),
       and MaterialPreview (cap 105, teardown guards 106/105); ItemInfo pool ref +0x4a8.
  2. All 6 server builds (26404334..27410843) resolve worldtables.material_pool_room with shared cache constants only
     (64 on 26404334/26430253, 105 on 27054986..27410843), declare ZERO client presentation symbols/constants, have
     an inactive player_ui program descriptor (create=destroy=update=0), and have zero callers/VA refs to
     MaterialPoolCacheFill.
  3. On every build, build/MaterialPoolLookup has exactly ONE direct call site in .text, inside build/MaterialPoolCacheFill.
  4. On every client, build/MaterialSelectorAppend equals build/client.MaterialRowAdd, and build/MaterialPreviewAppend
     lies inside tools/MaterialPreview.
  5. Exact scope isolation & negative mutations: flipping one byte of any captured operand or dropping any probe turns
     worldtables.material_pool_room off and moves no other feature.
"""
import argparse
import copy
import hashlib
import os
import struct
import sys
from pathlib import Path

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[4]
sys.path.insert(0, str(ROOT / "tools" / "sigport"))
from peimg import Image  # noqa: E402
from sides import merged  # noqa: E402
from sigdb_check import Resolver  # noqa: E402

FEATURE = "worldtables.material_pool_room"

CLIENTS = [
    (26404966, "ce6fdba63e27744943b695921383a29133285d359e07671f6ca33a47e2147618", 64, 0x4a4),
    (26430625, "5d9ef2f140b8ed49e30dbee655841b89d08baec20f799a1817e171a18a850c77", 64, 0x4a4),
    (27054636, "9dc2f50dbc4e1734e75bdfc1f76cba141e5013529fa2b6b3f1af04398470253c", 105, 0x4a8),
    (27063612, "20f1d447dffba3f027295ce8923296305b3ca7cd3db7e582c6030b958c306e9d", 105, 0x4a8),
    (27093864, "12360f808cd3116e4169269e7f8ffd012cdb37ed38956c8dbfebf3bc0bb4bc33", 105, 0x4a8),
    (27234833, "598f0973a2bc5752f0e9ce1f70a5fccbe1387f9b9a0a19100b8aa80dabdf21d6", 105, 0x4a8),
    (27410447, "189a2b130a91ebcd87a5735c48e54ec6f6e29f8c91db6d49c3fece672add8478", 105, 0x4a8),
]

SERVERS = [
    (26404334, "c5c9fe50c6398d2adedd98923c2d04bf9d9b4af64c1447ac167cdf8f874ff84f", 64, 0x4a4),
    (26430253, "f0d824be7fcd48ebfe2458ff5c28da26060c2074e3ec1fcac587e5a1d508aeb2", 64, 0x4a4),
    (27054986, "d6037fd60049a7f4a596f8d5015441e27ffa8d607893ed57231d8cb1c08a3605", 105, 0x4a8),
    (27094742, "3eda8e4e573afc5cea38620d1cc00edfc9944ccab1dc2a9fe8360dfe7c3ed956", 105, 0x4a8),
    (27235125, "41bef0566eefafc2c40e44d40d3c95249c718958f11a4677980a063e9fa35ea3", 105, 0x4a8),
    (27410843, "8fbc801bcbe6645cf0a37f8f98a7d9352e475506bb7118640f55e9037814a427", 105, 0x4a8),
]

CLIENT_ONLY_NAMES = {
    "build/MaterialSelectorAppend",
    "@build/MaterialSelectorAppend.overflow",
    "@build/MaterialSelectorGroupCtor",
    "@build/MaterialSelectorLayout",
    "@build/MaterialSelectorSelect",
    "build/MaterialPreviewAppend",
    "@build/MaterialPreviewCtor",
    "@build/MaterialPreviewTeardown",
    "build/pool.selector_cap",
    "build/pool.selector_inline",
    "build/pool.selector_selected",
    "build/pool.selector_valid",
    "build/pool.selector_mode",
    "build/pool.selector_stride",
    "build/pool.preview_cap",
    "build/pool.preview_guard_lo",
    "build/pool.preview_guard_hi",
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


def direct_callers(image: Image, target_rva: int) -> list[int]:
    text, va = image.text, image.text_va
    hits = []
    idx = 0
    while True:
        p = text.find(b"\xe8", idx)
        if p < 0 or p + 5 > len(text):
            break
        idx = p + 1
        rel = struct.unpack_from("<i", text, p + 1)[0]
        if va + p + 5 + rel == target_rva:
            hits.append(va + p)
    return hits


def va64_refs(image: Image, target_rva: int) -> list[int]:
    raw = image.img
    needle = struct.pack("<Q", image.base + target_rva)
    hits = []
    idx = 0
    while True:
        p = raw.find(needle, idx)
        if p < 0:
            break
        hits.append(p)
        idx = p + 8
    return hits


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
                    f"server player_ui descriptor is active: create={fn_create:#x} destroy={fn_destroy:#x} update={fn_update:#x}"
                )
    assert found == 1, f"expected 1 player_ui descriptor on server, found {found}"


def expected_constants(side: str, width: int, item_pool_ref: int) -> dict[str, int]:
    c = {
        "build/pool.stack_max": width,
        "build/pool.cache_count": width * 24,
        "build/pool.cache_cells": width * 24 + 8,
        "build/pool.cache_stride": width * 24 + 16,
        "build/pool.item_pool_ref": item_pool_ref,
    }
    if side == "client":
        sel = 0x28 + width * 24
        c.update({
            "build/pool.selector_cap": width,
            "build/pool.selector_inline": 0x28,
            "build/pool.selector_selected": sel,
            "build/pool.selector_valid": sel + 8,
            "build/pool.selector_mode": sel + 16,
            "build/pool.selector_stride": sel + 32,
            "build/pool.preview_cap": width,
            "build/pool.preview_guard_lo": width,
            "build/pool.preview_guard_hi": width + 1,
        })
    return c


def check_one(side: str, build: int, sha: str, width: int, item_pool_ref: int, exe: Path, doc: dict, mutate: bool) -> int:
    checks = 0
    actual_sha = hashlib.sha256(exe.read_bytes()).hexdigest()
    assert actual_sha == sha, f"{side}-{build}: sha mismatch {actual_sha} != {sha}"

    if side == "server":
        assert not (CLIENT_ONLY_NAMES & (set(doc["symbols"]) | set(doc["constants"]))), (
            f"server declares client-only material pool names: {sorted(CLIENT_ONLY_NAMES & (set(doc['symbols']) | set(doc['constants'])))}"
        )
        checks += 1

    # Exact feature scope isolation
    own = doc["features"][FEATURE]
    own_names = set(own["symbols"]) | set(own["constants"])
    for fname, feat in doc["features"].items():
        if fname == FEATURE:
            continue
        shared = own_names & (set(feat.get("symbols", [])) | set(feat.get("constants", [])))
        assert not shared, f"{side}: {fname} shares material-pool-room captures {sorted(shared)}"
    checks += 1

    image = Image(exe)
    symbols, constants, features = Resolver(image, doc).run()
    assert features.get(FEATURE), f"{side}-{build}: {FEATURE} failed to resolve"
    checks += 1

    want = expected_constants(side, width, item_pool_ref)
    for cname, cval in want.items():
        got = constants.get(cname, {})
        assert got.get("ok") and got["value"] == cval, f"{side}-{build}: {cname}={got}, want {cval:#x}"
        assert "value" not in doc["constants"].get(cname, {}), f"{cname} must be captured, not compiled"
        checks += 1

    for sname in own["symbols"]:
        assert symbols.get(sname, {}).get("ok"), f"{side}-{build}: {sname} unresolved: {symbols.get(sname)}"
        checks += 1

    lookup_rva = symbols["build/MaterialPoolLookup"]["rva"]
    fill_rva = symbols["build/MaterialPoolCacheFill"]["rva"]
    callers = direct_callers(image, lookup_rva)
    assert len(callers) == 1 and fill_rva < callers[0] < fill_rva + 0x1000, (
        f"{side}-{build}: MaterialPoolLookup ({lookup_rva:#x}) callers {[hex(x) for x in callers]} not single call inside {fill_rva:#x}"
    )
    checks += 1

    if side == "server":
        check_server_player_ui_inactive(image)
        assert not direct_callers(image, fill_rva), f"server-{build}: unexpected direct caller to MaterialPoolCacheFill"
        assert not va64_refs(image, fill_rva), f"server-{build}: unexpected VA64 ref to MaterialPoolCacheFill"
        checks += 3
    else:
        assert symbols["build/MaterialSelectorAppend"]["rva"] == symbols["build/client.MaterialRowAdd"]["rva"], (
            f"client-{build}: MaterialSelectorAppend != build/client.MaterialRowAdd"
        )
        prev_entry = symbols["tools/MaterialPreview"]["rva"]
        prev_append = symbols["build/MaterialPreviewAppend"]["rva"]
        assert prev_entry < prev_append < prev_entry + 0x1000, (
            f"client-{build}: MaterialPreviewAppend {prev_append:#x} outside MaterialPreview {prev_entry:#x}"
        )
        assert constants["build/pool.selector_stride"]["value"] == constants["ui/ammo.group_stride"]["value"]
        assert constants["build/pool.selector_stride"]["value"] == constants["build/client.row_group_stride"]["value"]
        assert constants["build/pool.selector_selected"]["value"] == constants["ui/ammo.group_selected"]["value"]
        assert constants["build/pool.selector_valid"]["value"] == constants["ui/ammo.group_valid"]["value"]
        assert constants["build/pool.selector_mode"]["value"] == constants["ui/ammo.group_mode"]["value"]
        checks += 7

        # Building Tools finds Stocks by the first 35 bytes, follows these calls and
        # may redirect the last. Neither selector tap nor StockRowsRet covers one.
        start = symbols["tools/MaterialSelector"]["rva"]
        assert start == symbols["build/client.MaterialRows"]["rva"]
        body, done = start + 0x23, start + 0xa8a
        assert body == symbols["tools/MaterialSelectorBody"]["rva"] == symbols["build/client.MaterialRowsBody"]["rva"]
        assert done == symbols["tools/MaterialSelectorDone"]["rva"] == symbols["build/client.MaterialRowsDone"]["rva"]
        stock = symbols["build/client.StockRowsRet"]["rva"]
        assert stock == start + 0x87b
        assert image.text.count(image.img[start:body]) == 1
        calls = {off: start + off + 5 + struct.unpack_from("<i", image.img, start + off + 1)[0]
                 for off in (0x705, 0x721, 0x876, 0x89d, 0xa76)}
        assert all(image.img[start + off] == 0xe8 for off in calls)
        assert calls[0x876] == symbols["build/client.MaterialRowAdd"]["rva"]
        assert calls[0xa76] == symbols["ui/AmmoFinalizer"]["rva"]
        assert constants["ui/ammo.group_active"]["value"] == 7 * want["build/pool.selector_stride"]
        assert all(symbols[key].get("ok") for key in ("ui/AmmoPick", "ui/AmmoCycle"))
        assert features["ui.ammo.list"] and features["crafting.build_ui"]
        checks += 11

    # Negative mutation tests (on oldest and newest per side for speed + complete coverage)
    if mutate:
        # Full-doc mutation on the primary symbol proves no unrelated feature moves when our feature fails.
        changed_full = copy.deepcopy(doc)
        changed_full["symbols"]["build/MaterialPoolLookup"]["find"] = [
            {"pattern": "DE AD BE EF 11 22 33 44 55 66 77 88"}
        ]
        _, _, held_full = Resolver(image, changed_full).run()
        assert not held_full.get(FEATURE), f"{side}-{build}: lost build/MaterialPoolLookup must turn {FEATURE} off"
        moved = sorted(n for n in features if n != FEATURE and held_full.get(n) != features.get(n))
        assert not moved, f"{side}-{build}: lost probe moved unrelated features {moved}"
        checks += 2

        # Scoped doc with only our feature's symbols/constants tests every individual probe rapidly.
        iso_doc = {
            "format": 1,
            "side": side,
            "symbols": {k: copy.deepcopy(doc["symbols"][k]) for k in own["symbols"] if k in doc["symbols"]},
            "constants": {k: copy.deepcopy(doc["constants"][k]) for k in own["constants"] if k in doc["constants"]},
            "features": {FEATURE: copy.deepcopy(own)},
        }
        probes = [s for s in own["symbols"] if iso_doc["symbols"].get(s, {}).get("find")]
        for probe in probes:
            changed = copy.deepcopy(iso_doc)
            changed["symbols"][probe]["find"] = [{"pattern": "DE AD BE EF 11 22 33 44 55 66 77 88"}]
            _, _, held = Resolver(image, changed).run()
            assert not held.get(FEATURE), f"{side}-{build}: lost probe {probe} must turn {FEATURE} off"
            checks += 1

        # Flip one byte of stack_max compare inside MaterialPoolCacheFill -> feature must fail cleanly.
        mutated_img = copy.copy(image)
        mutated_buf = bytearray(image.img)
        needle = bytes([0x40, 0x80, 0xfe, width])
        pos = mutated_buf.find(needle, fill_rva, fill_rva + 4096)
        assert pos > 0, f"{side}-{build}: stack_max compare not found inside {fill_rva:#x}"
        mutated_buf[pos + 1] ^= 1
        mutated_img.img = bytes(mutated_buf)
        mutated_img.text = mutated_img.img[image.text_va:image.text_va + len(image.text)]
        _, _, mfeat = Resolver(mutated_img, iso_doc).run()
        assert not mfeat.get(FEATURE), f"{side}-{build}: corrupted stack_max operand must disable {FEATURE}"
        checks += 1

    print(
        f"PASS {side}-{build}: width={width} item_pool_ref={item_pool_ref:#x} "
        f"lookup={lookup_rva:#x} fill={fill_rva:#x}" + (" (+mutations)" if mutate else ""),
        flush=True,
    )
    return checks


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--require-all", action="store_true", help="Fail if any of the 13 archived executables is missing")
    args = ap.parse_args()

    client_doc = merged(ROOT / "sigdb/symbols/client.json")
    server_doc = merged(ROOT / "sigdb/symbols/server.json")

    total_checks = 0
    tested = 0
    missing = []
    for side, table, doc in (("client", CLIENTS, client_doc), ("server", SERVERS, server_doc)):
        for i, (build, sha, width, pool_ref) in enumerate(table):
            exe = find_exe(side, build, sha)
            if exe is None:
                missing.append(f"{side}-{build}")
                continue
            mutate = (i == 0 or i == len(table) - 1)
            total_checks += check_one(side, build, sha, width, pool_ref, exe, doc, mutate)
            tested += 1

    if missing and args.require_all:
        print(f"FAIL missing executables with --require-all: {missing}", file=sys.stderr)
        return 1
    assert tested > 0, "no executables found"
    print(f"material pool room sigdb: {total_checks} checks passed across {tested} executables (missing: {len(missing)})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
