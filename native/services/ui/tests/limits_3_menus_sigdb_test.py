#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Menus lane (LIMITS.md rows 39, 96, 40) static sigdb & binary proof test over all 13 builds.

Reads archived client and server PE images strictly as data (no game process, no capstone dependency).
Verifies client-only composition, image identities, the 27 slider call paths and presets,
the merged-base writer and owned copies, and the separate fixed border upload. Cross-checks
session settings, BuildingZones and the existing 10-tab guard. Mutates in-memory copies of
the oldest and newest client to check rejection of changed instructions and operands.
"""
from __future__ import annotations

import argparse
import copy
import hashlib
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
from sigdb_check import ANCHORS, Resolver  # noqa: E402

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


def rel32(im: Image, operand: int) -> int:
    return operand + 4 + struct.unpack_from("<i", im.img, operand)[0]


def sites(im: Image, pattern: bytes, lo=None, hi=None):
    lo = im.text_va if lo is None else lo
    hi = im.text_va + len(im.text) if hi is None else hi
    while (lo := im.img.find(pattern, lo, hi)) != -1:
        yield lo
        lo += 1


def direct_refs(im: Image, targets: dict) -> dict:
    # Census of direct E8 calls and E9 tail jumps. Grow callbacks are indirect.
    result = {key: [] for key in targets}
    names = {addr: key for key, addr in targets.items()}
    for opcode in (b"\xe8", b"\xe9"):
        for site in sites(im, opcode):
            name = names.get(rel32(im, site + 1))
            if name:
                result[name].append(site)
    return {k: sorted(v) for k, v in result.items()}


def check_fatal(im: Image, resize: int) -> None:
    # Check the null-allocator branch itself, not just a string in a nearby function.
    assert im.img[resize + 160:resize + 162] == b"\x0f\x84"
    cold = rel32(im, resize + 162)
    assert im.img[cold:cold + 3] == b"\x48\x8d\x15"
    assert im.img.startswith(NO_ALLOCATOR, rel32(im, cold + 3))


def u32(n: int) -> bytes:
    return struct.pack("<I", n)


# Resource option -> byte offset of the corresponding scalar in GameSettings.
# Section order here is the order of the four calls in the panel.
READERS = {
    "Production": {"productionTime": 60, "plantGrowTime": 52, "weaponUpgradeCost": 68,
                   "perkUpgradeRecyclingFactor": 64, "miningDamage": 48, "dropAmount": 56},
    "World": {"starvingTime": 32, "shroudTime": 40, "flameLevelFogRemoval": 137,
              "dayTime": 120, "nightTime": 128, "foodDuration": 24},
    "Player": {"playerHealth": 0, "playerMana": 4, "playerStamina": 8, "bodyHeat": 12,
               "playerDivingTime": 16, "miningXp": 76, "questXp": 80, "combatXp": 72},
    "Enemy": {"enemyDamage": 88, "bossDamage": 104, "enemyHealth": 92, "bossHealth": 108,
              "enemyStamina": 96, "enemyPerceptionRange": 100, "enemyAttackFrequency": 112},
}


def audit_settings(im: Image, build: int, client: bool) -> None:
    rec = refl_record(im, "keen::ecs::GameSettings")
    assert im.img[rec + 0x40:rec + 0x44] == u32(144)
    fields = refl_fields(im, rec)
    assert len(fields) == (38 if build < 27000000 else 37)
    offsets = {off for off, _ in fields.values()}
    assert all(set(group.values()) <= offsets for group in READERS.values())
    # Session settings publish: nine 16-byte loads/stores. Client receive copies the same 144 bytes.
    send = bytes.fromhex(
        "48 8b 83 58 17 00 00 0f 10 00 0f 11 45 48 0f 10 48 10 0f 11 4d 58 0f 10 40 20 0f 11 45 68 "
        "0f 10 48 30 0f 11 4d 78 0f 10 40 40 0f 11 85 88 00 00 00 0f 10 48 50 0f 11 8d 98 00 00 00 "
        "0f 10 40 60 0f 11 85 a8 00 00 00 0f 10 48 70 0f 11 8d b8 00 00 00 0f 10 80 80 00 00 00 b0 "
        "01 88 45 40 0f 11 85 c8 00 00 00"
    )
    assert im.text.count(send) == 1
    if client:
        receive = bytes.fromhex(
            "0f 11 02 0f 10 85 28 02 00 00 0f 11 4a 10 0f 10 8d 38 02 00 00 0f 11 42 20 0f 10 85 "
            "48 02 00 00 0f 11 4a 30 0f 10 8d 58 02 00 00 0f 11 42 40 0f 10 85 68 02 00 00 0f 11 "
            "4a 50 0f 10 8d 78 02 00 00 0f 11 42 60 0f 10 85 88 02 00 00 0f 11 4a 70 0f 11 82 80 00 00 00"
        )
        assert im.text.count(receive) == 1


def audit_row39_client(im: Image, build: int, syms: dict, consts: dict) -> None:
    d = im.img
    old = build in (26404966, 26430625)
    assert consts["ui/diffarr.cfg_steps"]["value"] == (0x88 if old else 0x78)
    addr = {k.removeprefix("ui/DifficultySteps"): v["rva"] for k, v in syms.items()
            if k.startswith("ui/DifficultySteps") and "rva" in v}
    calls = direct_refs(im, {k: v for k, v in addr.items() if not k.endswith("Body")})
    for k, expected in {
        "Copy": 34 if old else 33, "CopyCtor": 19, "Assign": 18, "OptAssign": 13,
        "ItemInit": 21 if old else 20, "ItemAssign": 38 if old else 37, "Default": 24 if old else 23,
        "Widget": 57 if old else 53, "Float": 26, "Int": 1, "Resize": 91,
    }.items():
        assert len(calls[k]) == expected, (build, k, calls[k])
    assert addr["System"] - addr["Session"] == (246 if old else 207)
    assert calls["Panel"] == sorted(addr[k] for k in ("Edit", "System", "View"))
    for i, section in enumerate(READERS):
        assert calls[section] == [addr["Dispatch"] + 13 + 20 * i]
    for k, frame in {"Panel": (7544, 7560), "Enemy": (43928, 43688), "Player": (27528, 27304),
                     "Production": (19704, 19544), "World": (70696, 63672)}.items():
        assert b"\xb8" + u32(frame[0 if old else 1]) + b"\xe8" in d[addr[k]:addr[k] + 40], k
    for k in ("Widget", "Float", "Int"):
        frame = (1592 if old else 1640) if k == "Widget" else 984
        assert b"\x48\x81\xec" + u32(frame) in d[addr[k]:addr[k] + 32]
    present = u32(5984 if old else 6000)
    assert b"\x44\x88\xad" + present in d[addr["Panel"]:addr["Dispatch"]]
    assert d.startswith(b"\x80\xbd" + present + b"\0", addr["PanelEnd"])
    assert addr["PanelEnd"] + 21 in calls["Resize"]

    ds, ds_rec = refl_fields(im, refl_record(im, "keen::FbUiBundle"))["difficultySettings"]
    assert ds == (0x13420 if old else 0x13A78)
    difficulty = refl_fields(im, ds_rec)
    sv, sv_rec = difficulty["settingValues"]
    values = refl_fields(im, sv_rec)
    assert sv == 0 and len(values) == 40
    presets = ("presetDefault", "presetBuilder", "presetSurvivalist", "presetCombatChallenge", "custom")
    for i, name in enumerate(presets):
        off, rec = difficulty[name]
        assert off == 360 + i * 232 and refl_fields(im, rec)["settings"][0] == 88
    headers = {}
    for name, (off, rec) in values.items():
        sub = refl_fields(im, rec)
        if "steps" in sub:
            assert sub["isAvailable"][0] == 0 and sub["steps"][0] == 4
            headers[name] = ds + off + 4
    assert sorted(headers.values()) == [ds + 4 + i * 12 for i in range(29)]
    readers = {k for group in READERS.values() for k in group}
    assert set(headers) == readers | UNREAD_DIFFICULTY
    assert {k.split(".")[1] for k in syms if k.startswith("ui/DifficultyRead.")} == readers
    starts = {k: list(sites(im, b"\x48\x81\xc1" + u32(off))) for k, off in headers.items()}
    assert all(not starts[name] for name in UNREAD_DIFFICULTY)

    # Follow every individual resource read through item construction, four presets, the
    # widget, optional focus assignment, then both destructors. Treat a changed path as drift.
    flow = ("Assign", "CopyCtor", "ItemInit", "OptAssign", "Float", "Int", "ItemAssign", "Resize", "Free")
    events = sorted((site, k) for k in flow for site in calls[k])
    seen = set()
    slider_focus = set()
    for section, group in READERS.items():
        for i, (name, scalar) in enumerate(group.items()):
            site = syms["ui/DifficultyRead." + name]["rva"]
            assert len(starts[name]) == 1 and 44 <= site - starts[name][0] <= 50, name
            assert site in calls["Copy"] and d[site] == 0xE8 and site not in seen
            seen.add(site)
            inline = i < (3 if section == "World" else 4)
            if inline or (name == "miningDamage" and not old):
                assert any(rel32(im, x + 3) == addr["Grow"]
                           for x in sites(im, b"\x48\x8d\x05", site - 300, site)), name
                assert any(d.startswith(struct.pack("<QQ", 0, 32), rel32(im, x + 4))
                           for x in sites(im, b"\x66\x0f\x6f\x05", site - 300, site)), name
            else:
                assert any(site - 150 < x < site for x in calls["Default"]), name
            path = [(p, k) for p, k in events if site < p < site + 1600][:6]
            init = ["Assign", "CopyCtor"] if inline else ["ItemInit", "OptAssign"]
            widget = "Int" if name == "flameLevelFogRemoval" else "Float"
            drop = "Free" if i < (2 if section == "World" else 3) else "Resize"
            assert [k for _, k in path] == init + [widget, "ItemAssign", "Resize", drop], (name, path)
            slider_focus.add(path[3][0])
            if inline:
                flag = path[3][0] + 5
                assert d.startswith(b"\x80\xbd", flag)
                assert b"\xc6\x85" + d[flag + 2:flag + 6] + b"\0" in d[site:path[0][0]], name
            before_widget = d[site:path[2][0]]
            for i_preset in range(4):
                settings = ds + 448 + 232 * i_preset
                assert u32(settings + scalar) in before_widget, (name, i_preset)
                if name == "starvingTime":
                    assert u32(settings + 21) in before_widget
            assert path[5][0] - path[4][0] <= 110
            if drop == "Free":
                assert d[path[5][0] - 4:path[5][0]] == b"\x48\x83\xe1\xfe"

    # A checkbox/enum can also replace the panel's slider. Verify that each such
    # source starts disengaged, and account for the two out-of-line old destructors.
    assert len(slider_focus) == 27
    others = set(calls["ItemAssign"]) - slider_focus
    helpers = []
    for site in others:
        flag = site + 5
        if d.startswith(b"\x80\xbd", flag):
            cleared = b"\xc6\x85" + d[flag + 2:flag + 6] + b"\0" in d[site - 800:site]
            assert any(flag < x < flag + 30 for x in calls["Resize"])
        else:
            assert old
            cleared = False
            helper = next(sites(im, b"\xe8", flag, flag + 24))
            target = rel32(im, helper + 1)
            assert d.startswith(b"\x48\x83\xec\x28\x80\xb9" + u32(304) + b"\0", target)
            assert target + 33 in calls["Resize"]
            helpers.append(target)
        assert cleared or any(site - 650 < x < site for x in calls["ItemInit"]), hex(site)
    assert len(helpers) == (2 if old else 0) and len(set(helpers)) <= 1

    check_fatal(im, addr["Resize"])
    resizes = calls["Resize"]
    assert [x for x in resizes if d[x] == 0xE9] == [addr["Grow"] + 62]
    nonzero = [x for x in resizes if b"\x33\xd2" not in d[x - 22:x]]
    assert len(nonzero) == 3 and addr["Grow"] + 62 in nonzero
    assert addr["CopyCtorTail"] + (6 if old else 7) in nonzero and addr["Assign"] + 83 in nonzero
    assert all(b"\x45\x33\xc0" in d[x - 42:x] for x in resizes if x not in nonzero)


def audit_row39_server(im: Image, build: int) -> None:
    rec = refl_record(im, "keen::FbUiBundle")
    assert im.img[rec + 0x40:rec + 0x44] == u32(1)
    fields = refl_fields(im, rec)
    assert len(fields) == 0, f"server-{build}: expected empty FbUiBundle, got {len(fields)} fields"


def audit_zones(im: Image) -> None:
    # BuildingZones sizes 7 + 24 * sum before the 0x400 comparison. It writes
    # three separate byte counts. This is independent of the UI and GPU buffer.
    size, = sites(im, bytes.fromhex("8d 04 40 8d 04 c5 07 00 00 00 89 84 24 d8 00 00 00 3d 00 04 00 00"))
    for delta in (0x2E5, 0x331, 0x37D):
        assert im.img.startswith(b"\x40\x88\x3c\x01", size - 0x81 + delta)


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

    # The guard intercepts before the row is loaded. A failed native grow still reaches
    # the ID store with a null destination. A full owned row must take the guard skip.
    d = im.img
    addr = {k.removeprefix("ui/AltarRows"): v["rva"] for k, v in syms.items()
            if k.startswith("ui/AltarRows") and "rva" in v}
    assert addr["Write"] == gsyms["limits/AltarUiFill"]["rva"]
    assert gsyms["limits/AltarUiNext"]["rva"] == addr["Write"] + 0x25E
    outer = 0x44B810 if build in (26404966, 26430625) else 0x44EDE0
    for key, value in {"array": outer, "count": outer + 8, "stride": 0xBC8,
                       "list": 40, "used": 48, "capacity": 56, "grow": 64}.items():
        assert gconsts["limits/ui." + key]["value"] == value
    assert im.text.count(u32(outer)) == 18 and im.text.count(u32(outer + 8)) == 20
    check_fatal(im, addr["Resize"])
    refs = direct_refs(im, {k: addr[k] for k in ("Copy", "Assign", "Sort", "Swap", "Resize", "Free")})
    assert refs["Copy"] == [addr["Journal"] + 23]
    assert len(refs["Sort"]) == 3 and addr["Journal"] + 90 in refs["Sort"]
    assert len(refs["Swap"]) == 2 and addr["Move"] + 32 in refs["Swap"]
    assert len(refs["Assign"]) == 12
    assert sum(d[x] == 0xE9 for x in refs["Assign"]) == 1
    # These are direct references, counted separately from the 16 RIP-relative Grow pointers.
    grow = [i for i in sites(im, b"\x8d") if d[i + 1] & 0xC7 == 5 and rel32(im, i + 2) == addr["Grow"]]
    assert len(grow) == 16 and addr["Init"] + 1 in grow
    resize = refs["Resize"]
    assert len(resize) == 17
    assert [x for x in resize if d[x] == 0xE9] == [addr["Grow"] + 62]
    drops = [x for x in resize if b"\x33\xd2" in d[x - 22:x]]
    copies = [x for x in resize if d[x] == 0xE8 and x not in drops]
    assert len(drops) == len(copies) == 8
    assert copies[0] == addr["Pivot"] + 80 and copies[3] == addr["Assign"] + 83
    assert copies[4] == addr["CopyBody"] + 53 and copies[-1] == addr["Lookup"] + 55
    # Every copy constructor calls Assign after Resize. Assign itself keeps the
    # destination tag, and may have to grow a row which was previously inline.
    for site in copies:
        if site != copies[3]:
            assert any(site < x <= site + 64 for x in refs["Assign"]), hex(site)
    # Inline destructor exits bypass Resize(0). The two sort exits are on different
    # sides of the 16-base insertion/partition branch. The lookups each copy one base.
    frees = []
    for site, window, expected in ((copies[0], 0x800, 2), (copies[5], 0x300, 1),
                                   (copies[6], 0x200, 2), (copies[7], 0x220, 2)):
        found = [x for x in refs["Free"] if site < x < site + window and d[x - 4:x] == b"\x48\x83\xe1\xfe"]
        assert len(found) == expected, (hex(site), found)
        assert all(b"\x20" in d[x - 21:x - 8] for x in found)
        frees.extend(found)
    assert frees[:2] == [addr["PivotDrop"] + 29, addr["PartitionDrop"] + 29]
    assert frees[-2:] == [addr["MissDrop"] + 31, addr["HitDrop"] + 31]


def audit_borders(consts: dict) -> None:
    # Verify AltarBorderFill CPU upload constants: 1024 B = 512 B + 512 B = 2 * 32 * float4.
    assert consts["ui/border.gpu_bytes"]["value"] == 0x400
    assert consts["ui/border.extents_off"]["value"] == 0x200
    assert consts["ui/border.cap"]["value"] == 32
    assert consts["ui/border.gpu_bytes"]["value"] == consts["ui/border.extents_off"]["value"] * 2
    assert consts["ui/border.extents_off"]["value"] == consts["ui/border.cap"]["value"] * 16


def check_negative_mutations(im: Image, doc: dict, build: int) -> None:
    """In-memory byte mutations: every critical byte / constant must fail its owning feature."""
    base_syms, _, base_feats = Resolver(im, doc).run()
    assert base_feats["ui.difficulty_steps"], f"baseline ui.difficulty_steps failed on client-{build}"
    assert base_feats["ui.altar_paging"], f"baseline ui.altar_paging failed on client-{build}"

    assert base_feats["ui.altar_borders"]

    # One byte changes. Reuse baseline matches outside its possible overlap and rescan
    # the full overlap (including newly created matches). Ambiguous baseline scans
    # are truncated by Resolver, so always run those again over their entire range.
    original = Resolver(im, doc)
    cache = {}

    class SingleByteResolver(Resolver):
        def scan(self, rx, lo, hi, limit=2):
            if rx.pattern not in ANCHORS:
                return super().scan(rx, lo, hi, limit)
            key = rx.pattern, lo, hi, limit
            if key not in cache:
                cache[key] = original.scan(rx, lo, hi, limit)
            hits = cache[key]
            if not lo <= self.changed < hi:
                return hits
            if len(hits) == limit:
                return super().scan(rx, lo, hi, limit)
            width = ANCHORS[rx.pattern][2]
            keep = [x for x in hits if not x <= self.changed < x + width]
            overlap = super().scan(rx, max(lo, self.changed - width + 1), min(hi, self.changed + width), limit)
            return sorted(keep + overlap)[:limit]

    checked = 0

    def mutate_and_check(feat: str, label: str, offset: int, new_byte: int) -> None:
        nonlocal checked
        checked += 1
        buf = bytearray(im.img)
        assert buf[offset] != new_byte, f"no-op mutation for {label}"
        buf[offset] = new_byte
        fake = copy.copy(im)
        fake.img = bytes(buf)
        fake.text = fake.img[im.text_va : im.text_va + len(im.text)]
        resolver = SingleByteResolver(fake, doc)
        resolver.changed = offset
        _, _, feats = resolver.run()
        assert not feats[feat], f"mutation '{label}' at {offset:#x} did NOT fail {feat}"

        if feat == "ui.altar_borders":
            assert feats["ui.altar_paging"], label
        elif feat == "ui.altar_paging":
            assert feats["ui.altar_borders"], label

    # --- Row 39 (ui.difficulty_steps) mutations ---
    for sym_name in (
        *(k for k in base_syms if k.startswith("ui/DifficultyRead.")),
        "ui/DifficultyStepsDefaultTail",
        "ui/DifficultyStepsSession",
        "ui/DifficultyStepsCopyEnd",
        "ui/DifficultyStepsPointer",
        "ui/DifficultyStepsTag",
        "ui/DifficultyStepsOptTail",
        "ui/DifficultyStepsPanelEnd",
        "ui/DifficultyStepsSystem",
        "ui/DifficultyStepsRight",
        "ui/DifficultyStepsAllocFallible",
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

    empty = base_syms["ui/DifficultyStepsItemInit"]["rva"] + 159
    mutate_and_check("ui.difficulty_steps", "initial has_value", empty, 1)
    read = base_syms["ui/DifficultyRead.starvingTime"]["rva"]
    mutate_and_check("ui.difficulty_steps", "rel32:Copy", read + 1, im.img[read + 1] ^ 1)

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
        "ui/AltarRowsAssignBody",
        "ui/AltarRowsCopyBody",
        "ui/AltarRowsPivotDrop",
        "ui/AltarRowsPartitionDrop",
        "ui/AltarRowsLookupBody",
        "ui/AltarRowsMissDrop",
        "ui/AltarRowsHitDrop",
        "ui/AltarRowsSwapTag",
        "ui/AltarRowsGuidStore",
        "ui/AltarRowsTitle",
        "ui/AltarRowsMap",
        "ui/AltarRowsCount",
        "ui/AltarRowsAllocFallible",
        "ui/AltarRowsInit",
        "ui/AltarRowsGrow",
        "ui/AltarRowsResize",
        "ui/AltarRowsAllocFatal",
        "ui/AltarRowsFree",
    ):
        rva = base_syms[sym_name]["rva"]
        mutate_and_check("ui.altar_paging", f"opcode:{sym_name}", rva, im.img[rva] ^ 0xFF)

    write = base_syms["ui/AltarRowsWrite"]["rva"] + 0x93
    mutate_and_check("ui.altar_paging", "ID store", write, im.img[write] ^ 1)

    ar_rva = base_syms["ui/AltarRowsResize"]["rva"]
    ar_room32 = im.img.find(b"\xba\x20\x00\x00\x00", ar_rva, ar_rva + 120)
    assert ar_room32 > 0
    mutate_and_check("ui.altar_paging", "const:altar_room32", ar_room32 + 1, 0x21)

    ar_room8 = im.img.find(b"\x49\x83\xff\x20", ar_rva, ar_rva + 160)
    assert ar_room8 > 0
    mutate_and_check("ui.altar_paging", "const:altar_room8", ar_room8 + 3, 0x21)

    for key in ("Upload", "Gate", "Inputs", "First", "Second", "Viz", "VizSecond", "Count"):
        rva = base_syms["ui/AltarBorder" + key]["rva"]
        mutate_and_check("ui.altar_borders", "opcode:" + key, rva, im.img[rva] ^ 0xFF)

    bu_rva = base_syms["ui/AltarBorderUpload"]["rva"]
    gpu400 = im.img.find(b"\x41\xb9\x00\x04\x00\x00", bu_rva, bu_rva + 1350)
    assert gpu400 > 0
    mutate_and_check("ui.altar_borders", "const:border_gpu_bytes", gpu400 + 3, 0x08)

    bf_rva = base_syms["ui/AltarBorderFill"]["rva"]
    ext200 = im.img.find(b"\x48\x8d\x87\x00\x02\x00\x00", bf_rva, bf_rva + 300)
    assert ext200 > 0
    mutate_and_check("ui.altar_borders", "const:border_extents_off", ext200 + 4, 0x04)

    bcap = im.img.find(b"\x48\xc7\x44\x24\x30\x20\x00\x00\x00", bf_rva, bf_rva + 400)
    assert bcap > 0
    mutate_and_check("ui.altar_borders", "const:border_cap", bcap + 5, 0x21)

    ba_rva = base_syms["ui/AltarBorderAppend"]["rva"]
    bcall = im.img.find(b"\x44\x8b\xcd\x4d\x8b\xc6\x48\x8b\xd7\x48\x8b\xcb\xe8", ba_rva, ba_rva + 220)
    assert bcall > 0
    mutate_and_check("ui.altar_borders", "rel32:AltarBorderPack", bcall + 13, im.img[bcall + 13] ^ 0x01)

    print(f"OK    negative byte-mutation checks on client-{build} ({checked} mutations dropped owning feature to False)")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--require-all", action="store_true", help="Fail if any of the 13 game executables is missing")
    args = ap.parse_args()

    doc = json.loads(LIMITS_MENU_JSON.read_text(encoding="utf-8"))
    guard_doc = json.loads(ALTAR_GUARD_JSON.read_text(encoding="utf-8"))
    nav_doc = json.loads(ENTITY_NAV_JSON.read_text(encoding="utf-8"))
    check_side_isolation(doc)
    for feature in doc["features"].values():
        qual = feature["qualification"]
        assert qual["side"] == "client" and qual["level"] == "static"
        assert {b["steam_build"]: b["exe_sha256"] for b in qual["builds"]} == CLIENTS
    slider_symbols = doc["features"]["ui.difficulty_steps"]["symbols"]
    assert all(k in slider_symbols for k in doc["symbols"] if k.startswith("ui/DifficultyRead."))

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
        assert hashlib.sha256(p.read_bytes()).hexdigest() == sha, p
        im = Image(p)
        audit_settings(im, build, build in CLIENTS)
        audit_zones(im)
        syms, consts, feats = Resolver(im, doc).run()
        assert feats["ui.difficulty_steps"], (
            f"FAIL  client-{build}: ui.difficulty_steps=False syms={syms} consts={consts}"
        )
        assert feats["ui.altar_paging"], (
            f"FAIL  client-{build}: ui.altar_paging=False syms={syms} consts={consts}"
        )
        audit_row39_client(im, build, syms, consts)
        audit_row96_client(im, build, syms, consts, guard_doc)
        assert feats["ui.altar_borders"], f"FAIL  client-{build}: ui.altar_borders=False"
        audit_borders(consts)
        nsyms, _, nfeats = Resolver(im, nav_doc).run()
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
            f"borders={feats['ui.altar_borders']} nav10={nfeats['ui.entity_screens.nav']} "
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
        assert hashlib.sha256(p.read_bytes()).hexdigest() == sha, p
        im = Image(p)
        audit_settings(im, build, build in CLIENTS)
        audit_zones(im)
        syms, consts, feats = Resolver(im, doc).run()
        assert not feats["ui.difficulty_steps"], f"FAIL  server-{build}: ui.difficulty_steps unexpectedly True"
        assert not feats["ui.altar_paging"], f"FAIL  server-{build}: ui.altar_paging unexpectedly True"
        assert not feats["ui.altar_borders"]
        matched = [k for k, v in syms.items() if v.get("ok")]
        assert not matched, f"FAIL  server-{build}: unexpected matched symbols {matched}"
        _, _, nfeats = Resolver(im, nav_doc).run()
        assert not nfeats["ui.entity_screens.nav"], f"FAIL  server-{build}: ui.entity_screens.nav unexpectedly True"
        audit_row39_server(im, build)
        checked_servers += 1
        print(f"OK    server-{build}: diff=False altar=False borders=False nav10=False (0 symbols matched, empty FbUiBundle)")

    if earliest_client is not None:
        check_negative_mutations(earliest_client[1], doc, earliest_client[0])
    if latest_client is not None and (earliest_client is None or latest_client[0] != earliest_client[0]):
        check_negative_mutations(latest_client[1], doc, latest_client[0])

    print(f"PASS  menus sigdb proof ({checked_clients}/7 clients, {checked_servers}/6 servers)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
