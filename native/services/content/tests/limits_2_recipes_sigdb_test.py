#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""LIMITS.md rows 9, 10, 11 (content.workshop_map, content.recipe_lists, content.recipe_ui_lists) static verification
across all 7 archived clients (26404966..27410447) and all 6 archived dedicated servers (26404334..27410843).

Read-only static PE analysis only; no game executable is ever executed. Verifies:
- Exact SHA-256 of every archived client and server executable.
- content.workshop_map and content.recipe_lists resolve uniquely on all 13 builds with exact stock constants.
- content.recipe_ui_lists resolves uniquely on all 7 clients and is explicitly absent on all 6 dedicated servers.
- WorkshopMapInitSite carries growth=1 (41 B1 01) + initial request 0x40 (41 B8 40 00 00 00) -> WorkshopMapCreate.
- Client UiPlayDataInitMapsSite carries growth=0 (45 33 C9) + initial request 0x40 for BOTH Map 1 (+0x2430) and Map 2
  (+0x2488) -> UiUnlockedMapCreate.
- Complete call-graph edges:
    RecipeFinishLoading -> WorkshopMapFindOrInsert -> WorkshopMapRehash -> {WorkshopMapRehashAlloc, WorkshopMapMigrate}
    UnlockedRecipeUpdate -> UiUnlockedMapFindOrInsert -> UiUnlockedMapRehash -> {UiUnlockedMapRehashAlloc, UiUnlockedMapMigrate}
- Independent full-.text sweep proving ZERO unaccounted `imul r64, r64, 0x1008` (workshop stride) on all 13 builds
  and ZERO unaccounted `imul r64, r64, 0x818` (client UI unlocked-list stride) on all 7 clients.
- Reflected TypeDb schemas for RecipeRegistryResource, RecipeInfo, WorkshopRegistryResource, and WorkshopResource.
- Negative in-memory mutation tests on newest client and newest server (corrupt stride, corrupt max, spoil workshop
  reader, spoil client external UI reader, inject duplicate anchor).

Usage: limits_2_recipes_sigdb_test.py [--require-all] [--compare-records]
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import struct
import subprocess
import sys

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[4]
sys.path.insert(0, str(ROOT / "tools/sigport"))
sys.path.insert(0, str(ROOT / "tools/kfc"))
from kfc.refl import TypeDb  # noqa: E402
from peimg import Image  # noqa: E402
from sides import merged  # noqa: E402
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

WS_CONSTS = {
    "content/recipes.workshops": 0xF8,
    "content/recipes.ws_init_req": 0x40,
    "content/recipes.ws_stride": 0x1008,
    "content/recipes.ws_count": 0x1000,
    "content/recipes.ws_max": 0x200,
}

UI_CONSTS = {
    "content/ui.unlocked_stride": 0x818,
    "content/ui.unlocked_count": 0x800,
    "content/ui.unlocked_flag": 0x804,
    "content/ui.unlocked_new": 0x808,
    "content/ui.unlocked_unread": 0x810,
    "content/ui.unlocked_max": 0x200,
    "content/ui.map_init_req": 0x40,
}

UI_RECIPE_MAP_CONSTS = {
    "content/ui.recipe_state_map": 0x21e0,
    "content/ui.recipe_seen_map": 0x2188,
    "content/ui.recipe_state_init_req": 2700,
    "content/ui.recipe_seen_init_req": 2700,
}

WS_STRIDE_SYMS = [
    ("content/WorkshopMapCreateStrideSite", 0),
    ("content/WorkshopLookupSpanStrideSite", 0),
    ("content/WorkshopMapInsertSlotStrideSite", 0),
    ("content/WorkshopMapMigrateStrideSite", 0),
    ("content/WorkshopMapMigrateStrideSite", 7),
    ("content/WorkshopMapRehashAllocStrideSite", 0),
    ("content/WorkshopMapRehashStrideSite", 0),
    ("content/RecipeFinishLoadingStrideSite", 0),
]

UI_STRIDE_SYMS = [
    ("content/UruMap2StrideSite", 0),
    ("content/UruMap1StrideSite", 0),
    ("content/UruLoopStrideSite", 0),
    ("content/UiUnlockedMapCreateStrideSite", 0),
    ("content/UiUnlockedMapRehashStrideSite", 0),
    ("content/UiUnlockedMapRehashAllocStrideSite", 0),
    ("content/UiUnlockedMapMigrateStrideSite", 0),
    ("content/UiUnlockedMapMigrateStrideSite", 7),
    ("content/UiUnlockedMapInsertSlotStrideSite", 0),
    ("content/UiUnlockedMapFindStrideSite", 0),
    ("content/UiStationSelectMap1Site", 0),
    ("content/UiStationSelectMap2Site", 0),
    ("content/UiJournalFlagSite", 0),
    ("content/UiJournalNewStrideSite", 0),
]

checks = 0


def check(ok, msg):
    global checks
    checks += 1
    if not ok:
        raise AssertionError(msg)


def needed(doc, features):
    names = set()
    for feat_name in features:
        feat = doc["features"][feat_name]
        names |= set(feat.get("symbols", [])) | set(feat.get("constants", []))
    symbols = {}
    grown = True
    while grown:
        grown = False
        for name, d in doc["symbols"].items():
            if name in symbols:
                continue
            if not (name in names or any(h[0] in names for f in d["find"] for h in parse(f["pattern"])[1])):
                continue
            symbols[name] = d
            for f in d["find"]:
                if "scope" in f:
                    names.add(f["scope"]["symbol"])
            grown = True
    return {
        "symbols": symbols,
        "constants": {n: d for n, d in doc.get("constants", {}).items() if n in names},
        "features": {f: doc["features"][f] for f in features},
    }


def find_exe(side, steam, sha):
    cache = Path(os.environ.get("KILN_GAME_EXES_CACHE", Path.home() / ".local/state/kiln/exe-cache"))
    cands = [
        cache / f"{sha}.exe",
        Path.home() / f"kiln-runner/game-exes/sfi-binaries/{side}-{steam}/" /
        ("enshrouded.exe" if side == "client" else "enshrouded_server.exe"),
        Path("/mnt/Dongus/kiln-wave/sfi/out/binaries") / f"{side}-{steam}" /
        ("enshrouded.exe" if side == "client" else "enshrouded_server.exe"),
    ]
    for p in cands:
        if p.is_file():
            return p
    return None


def sweep_imul_r64(img, imm32):
    """Find every `imul r64, r64, imm32` (REX.W 48/49/4C/4D + 69 + ModRM C0..FF + imm32) in .text."""
    pat = re.compile(rb"[\x48\x49\x4c\x4d]\x69[\xc0-\xff]" + struct.pack("<I", imm32))
    lo, size = img.sections[".text"]
    text = bytes(img.img[lo:lo + size])
    return {lo + m.start() for m in pat.finditer(text)}


def verify_typedb(path, sha, side, steam):
    db = TypeDb.from_exe(path, cache=False)
    check(db.dump["exe_sha256"] == sha, f"{side} {steam}: TypeDb exe sha256 match")
    rr = db.get("keen::RecipeRegistryResource")
    rr_fields = {f["name"]: f["offset"] for f in rr["fields"]}
    check("recipes" in rr_fields, f"{side} {steam}: RecipeRegistryResource.recipes present")

    ri = db.get("keen::RecipeInfo")
    ri_fields = {f["name"]: f["offset"] for f in ri["fields"]}
    check(all(k in ri_fields for k in ("recipeId", "workshopId", "debugName")),
          f"{side} {steam}: RecipeInfo fields present")

    wr = db.get("keen::WorkshopRegistryResource")
    wr_fields = {f["name"]: f["offset"] for f in wr["fields"]}
    check("workshops" in wr_fields, f"{side} {steam}: WorkshopRegistryResource.workshops present")

    ws = db.get("keen::WorkshopResource")
    ws_fields = {f["name"]: f["offset"] for f in ws["fields"]}
    check(ws["size"] == 0x38 and ws_fields.get("workshopId") == 0x14 and ws_fields.get("ignoreInJournalUi") == 1,
          f"{side} {steam}: WorkshopResource layout exact (0x38, id +0x14, ignoreInJournalUi +1)")


def compare_build_record(side, sha, syms, consts, feats, full_doc):
    rec_path = ROOT / "sigdb/builds" / side / f"{sha}.json"
    if not rec_path.is_file():
        raise AssertionError(f"missing build record {rec_path}")
    rec = json.loads(rec_path.read_text(encoding="utf-8"))
    for f in feats:
        check(rec.get("features", {}).get(f) is True, f"{side} {sha[:12]}: record feature {f} is True")
        # Proven on this build by the definition's own list, or by the build record (sigdb.cpp qualified()).
        q = rec.get("qualified", {}).get(f)
        listed = any(b["exe_sha256"] == sha for b in full_doc["features"][f]["qualification"]["builds"])
        check(listed or isinstance(q, dict) and q.get("level") in ("static", "lab", "seen"),
              f"{side} {sha[:12]}: {f} is qualified by its definition or the build record")
    for k, v in syms.items():
        if k.startswith("@"):
            continue
        rec_sym = rec.get("symbols", {}).get(k)
        got = int(rec_sym, 16) if isinstance(rec_sym, str) else (rec_sym.get("rva") if isinstance(rec_sym, dict) else None)
        check(got == v["rva"], f"{side} {sha[:12]}: record symbol {k} matches {hex(v['rva'])} (got {rec_sym})")
    for k, v in consts.items():
        rec_c = rec.get("constants", {}).get(k)
        got = int(rec_c, 16) if isinstance(rec_c, str) else (rec_c.get("value") if isinstance(rec_c, dict) else None)
        check(got == v["value"], f"{side} {sha[:12]}: record constant {k} matches {v['value']} (got {rec_c})")


def exercise_layouts(program, img, syms, side, steam):
    # Feed bytes as data, never a game file path. Run all four plans through the actual C++ writer.
    payload = "".join(f"{name} {at} {img.img[at:at+400].hex()}\n" for name, sym in syms.items()
                      if name.startswith("content/") for at in [sym["rva"]])
    proc = subprocess.run([program, side], input=payload, text=True, stdout=subprocess.PIPE, check=True)
    written = {int(addr) for addr in proc.stdout.split()}
    counts = {k: 0 for k in (0x1008, 0x1000, 0x818, 0x800, 0x804, 0x808, 0x810)}
    for at in written:
        v = struct.unpack_from("<I", img.img, at)[0]
        if v in counts:
            counts[v] += 1
    check((counts[0x1008], counts[0x1000]) == (8, 10), f"{side} {steam}: workshop strides and counts")
    if side == "client":
        check([counts[k] for k in (0x818, 0x800, 0x804, 0x808, 0x810)] == [14, 18, 7, 11, 5],
              f"client {steam}: all UI strides and tail fields {counts}")
        check(syms["content/UiPlayDataInitRecipeStateSite"]["rva"] + 10 in written and
              syms["content/UiPlayDataInitRecipeSeenSite"]["rva"] + 10 in written,
              f"client {steam}: both UI recipe state/seen growth sites written in combined transaction")
        # Independent sweep of 16-bit list length reads and writes. Exclude the two standalone
        # reset stubs (xor eax,eax / mov [rcx+800],ax / ret) and rbp-relative stack locals.
        pattern = re.compile(rb"(?:\x66[\x40-\x47]?[\x39\x3b\x83\x89\xff]|[\x40-\x47]?\x0f\xb7)"
                             rb"[\x80-\xbf]\x00\x08\x00\x00")
        fields = {img.text_va + m.end() - 4 for m in pattern.finditer(img.text)
                  if (img.text[m.end()-5] & 7) != 5 and
                  img.text[m.end()-9:m.end()+1] != bytes.fromhex("33 c0 66 89 81 00 08 00 00 c3")}
        check(len(fields) == 18 and fields <= written,
              f"client {steam}: unaccounted count operands {sorted(hex(x) for x in fields - written)}")
        # Both extra reads bracket a recipe-ID loop, independently of how the symbols were located.
        start = syms["content/UiExtKnowledgeCount0Site"]["rva"]
        end = syms["content/UiExtKnowledgeCount1Site"]["rva"]
        check(start < end and end - start < 256 and
              any(img.img[x] == 0xe8 and x + 5 + struct.unpack_from("<i", img.img, x+1)[0] ==
                  syms["content/RecipeFind"]["rva"] for x in range(start, end)),
              f"client {steam}: knowledge loop calls RecipeFind")
    print(f"PASS layouts {side} {steam}: stock / map / lists / both restored, {len(written)} combined sites",
          flush=True)


def verify_build(side, steam, sha, full_doc, sub_doc, feats, compare_records, layout_test):
    path = find_exe(side, steam, sha)
    if path is None:
        return None
    raw = path.read_bytes()
    check(hashlib.sha256(raw).hexdigest() == sha, f"{side} {steam}: sha256 matches archive")

    verify_typedb(path, sha, side, steam)

    img = Image(str(path))
    syms, consts, feat_ok = Resolver(img, sub_doc).run()
    for f in feats:
        check(feat_ok.get(f) is True, f"{side} {steam}: feature {f} resolves")

    for k, want in WS_CONSTS.items():
        check(consts.get(k, {}).get("value") == want, f"{side} {steam}: {k} == {want}")

    # Verify WorkshopMapInitSite growth=1 and request=0x40
    release = syms["content/WorkshopMapRelease"]["rva"]
    rehash = syms["content/WorkshopMapRehash"]["rva"]
    check(img.img[release:release+32] == bytes.fromhex(
            "48 89 5c 24 08 48 89 74 24 10 57 48 83 ec 20 33 f6 48 8b d9 39 71 54 74 03 89 71 54 48 8b 51 08")
          and img.img[release+0x7a:release+0x80] == bytes.fromhex("48 89 33 89 73 50"),
          f"{side} {steam}: WorkshopMapRelease clears count, storage, allocator and threshold")
    check(img.img[rehash:rehash+17] == bytes.fromhex("40 55 57 41 57 48 8d 6c 24 b9 48 81 ec 90 00 00 00"),
          f"{side} {steam}: WorkshopMapRehash entry")
    ws_init = syms["content/WorkshopMapInitSite"]["rva"]
    check(bytes(img.img[ws_init:ws_init + 3]) == b"\x41\xb1\x01", f"{side} {steam}: WorkshopMapInitSite growth=1")
    check(struct.unpack_from("<I", img.img, ws_init + 10)[0] == 0x40, f"{side} {steam}: WorkshopMapInitSite req=0x40")

    # Full .text sweep: ZERO unaccounted imul r64, r64, 0x1008!
    expected_ws_imuls = {syms[name]["rva"] + off for name, off in WS_STRIDE_SYMS}
    found_ws_imuls = sweep_imul_r64(img, 0x1008)
    check(found_ws_imuls == expected_ws_imuls,
          f"{side} {steam}: 0x1008 imul sweep mismatch: extra={[hex(x) for x in found_ws_imuls - expected_ws_imuls]} "
          f"missing={[hex(x) for x in expected_ws_imuls - found_ws_imuls]}")

    if side == "client":
        for k, want in UI_CONSTS.items():
            check(consts.get(k, {}).get("value") == want, f"{side} {steam}: {k} == {want}")
        for k, want in UI_RECIPE_MAP_CONSTS.items():
            check(consts.get(k, {}).get("value") == want, f"{side} {steam}: {k} == {want}")
        # Verify UiPlayDataInitMapsSite Map 1 & Map 2 growth=0 and request=0x40
        ui_init = syms["content/UiPlayDataInitMapsSite"]["rva"]
        check(bytes(img.img[ui_init + 7:ui_init + 10]) == b"\x45\x33\xc9", f"client {steam}: Map 1 stock growth OFF")
        check(bytes(img.img[ui_init + 31:ui_init + 34]) == b"\x45\x33\xc9", f"client {steam}: Map 2 stock growth OFF")
        check(struct.unpack_from("<I", img.img, ui_init + 12)[0] == 0x40, f"client {steam}: Map 1 req=0x40")
        check(struct.unpack_from("<I", img.img, ui_init + 36)[0] == 0x40, f"client {steam}: Map 2 req=0x40")

        # Verify UiPlayDataInitRecipeStateSite (+0x23d0 / +0x21e0) and RecipeSeenSite (+0x2378 / +0x2188):
        # each names one unique site with mov rdx,[rdi], lea rcx,[rdi+off], xor r9d,r9d, mov r8d,2700, call ctor.
        st_site = syms["content/UiPlayDataInitRecipeStateSite"]["rva"]
        sn_site = syms["content/UiPlayDataInitRecipeSeenSite"]["rva"]
        st_bytes = bytes.fromhex("48 8b 17 48 8d 8f d0 23 00 00 45 33 c9 41 b8 8c 0a 00 00 e8")
        sn_bytes = bytes.fromhex("48 8b 17 48 8d 8f 78 23 00 00 45 33 c9 41 b8 8c 0a 00 00 e8")
        check(bytes(img.img[st_site:st_site + 20]) == st_bytes, f"client {steam}: RecipeStateSite bytes exact")
        check(bytes(img.img[sn_site:sn_site + 20]) == sn_bytes, f"client {steam}: RecipeSeenSite bytes exact")
        check(bytes(img.text).count(st_bytes) == 1, f"client {steam}: RecipeStateSite unique in .text")
        check(bytes(img.text).count(sn_bytes) == 1, f"client {steam}: RecipeSeenSite unique in .text")
        check(syms["content/UiRecipeStateMapCreate"]["rva"] != syms["content/UiRecipeSeenMapCreate"]["rva"],
              f"client {steam}: state and seen constructors are distinct functions")

        # The live verifier checks the branch at the exact offset, not just anywhere in the constructor.
        for site, name, off, grow in (
                (st_site, "State", 338, "45 84 ff 74 0a d1 ed 89 6f 50 48 89 37"),
                (sn_site, "Seen", 342, "45 84 ff 74 0c 41 d1 ee 44 89 77 50 48 89 37")):
            ctor = syms[f"content/UiRecipe{name}MapCreate"]["rva"]
            check(site + 24 + struct.unpack_from("<i", img.img, site + 20)[0] == ctor and
                  img.img.startswith(bytes.fromhex(grow), ctor + off), f"client {steam}: {name} live probe")
        # The two unlocked-recipe writes find a slot using the same state helper. Pin the rehash
        # and migration paths, including the value width and post-call reloads in both helpers.
        def call(at):
            check(img.img[at] == 0xe8, f"client {steam}: expected call at {at:#x}")
            return at + 5 + struct.unpack_from("<i", img.img, at + 1)[0]

        update = syms["content/UnlockedRecipeUpdate"]["rva"]
        state = call(update + 0x2c7)
        check(call(update + 0x3f7) == state, f"client {steam}: both state inserts")
        seen = call(call(update + 0x210) + 0x87)
        for helper, migration, copy in ((state, state + 0x74e, "41 0f b6 0c 0c 88 0c 10"),
                                        (seen, state + 0xd5e, "0f b7 0c 69 66 89 0c 42")):
            grow = call(helper + 0xb5)
            check(img.img.startswith(bytes.fromhex("48 8b 11 48 85 d2 75 0e"), grow + 23) and
                  img.img.startswith(bytes.fromhex("4c 8b 4f 10 84 c0"), helper + 0xba),
                  f"client {steam}: grow uses the saved allocator, then reloads capacity")
            check(call(migration) == helper and
                  img.img.startswith(bytes.fromhex("48 8b 4b 40 4c 8b c8 48 8b 56 40 " + copy), migration + 5),
                  f"client {steam}: migration copies corresponding value after insert")

        # Full .text sweep: ZERO unaccounted imul r64, r64, 0x818!
        expected_ui_imuls = {syms[name]["rva"] + off for name, off in UI_STRIDE_SYMS}
        found_ui_imuls = sweep_imul_r64(img, 0x818)
        check(found_ui_imuls == expected_ui_imuls,
              f"client {steam}: 0x818 imul sweep mismatch: extra={[hex(x) for x in found_ui_imuls - expected_ui_imuls]} "
              f"missing={[hex(x) for x in expected_ui_imuls - found_ui_imuls]}")
    else:
        check("content.recipe_ui_lists" not in full_doc["features"],
              f"server {steam}: content.recipe_ui_lists explicitly absent on server")
        check("content.recipe_ui_state_maps" not in full_doc["features"],
              f"server {steam}: content.recipe_ui_state_maps explicitly absent on server")
        text_bytes = bytes(img.text)
        check(bytes.fromhex("48 8b 17 48 8d 8f d0 23 00 00 45 33 c9 41 b8 8c 0a 00 00 e8") not in text_bytes and
              bytes.fromhex("48 8b 17 48 8d 8f 78 23 00 00 45 33 c9 41 b8 8c 0a 00 00 e8") not in text_bytes,
              f"server {steam}: UI recipe state/seen init sites absent from server .text")

    if layout_test:
        exercise_layouts(layout_test, img, syms, side, steam)

    # Verify qualification table records this build
    for f in feats:
        q = full_doc["features"][f].get("qualification", {})
        builds = {b["exe_sha256"]: b for b in q.get("builds", [])}
        check(sha in builds and builds[sha]["steam_build"] == steam,
              f"{side} {steam}: qualified in {f}")

    rec_path = ROOT / "sigdb/builds" / side / f"{sha}.json"
    check(rec_path.is_file(), f"{side} {steam}: build record exists")
    rec_meta = json.loads(rec_path.read_text(encoding="utf-8"))
    check(rec_meta.get("steam_build") == steam, f"{side} {steam}: build record steam_build matches")
    newest_steam = max(CLIENTS if side == "client" else SERVERS)
    if compare_records and steam == newest_steam:
        compare_build_record(side, sha, syms, consts, feats, full_doc)

    print(f"PASS {side} {steam}: RFL={syms['content/RecipeFinishLoading']['rva']:#x} "
          f"Rehash={syms['content/WorkshopMapRehash']['rva']:#x} "
          f"ws_imuls={len(found_ws_imuls)}/8" +
          (f" URU={syms['content/UnlockedRecipeUpdate']['rva']:#x} ui_imuls={len(found_ui_imuls)}/14" if side == "client" else " ui=absent"),
          flush=True)
    return img, syms


def run_negative_mutations(side, steam, base_img, base_syms, sub_doc):
    def clone_img():
        c = object.__new__(Image)
        c.img = bytearray(base_img.img)
        c.sections = dict(base_img.sections)
        c.text_va = base_img.text_va
        c.base = base_img.base
        lo, sz = c.sections[".text"]
        c.text = memoryview(c.img)[lo:lo + sz]
        return c

    # 1. Corrupt ws_stride in RecipeFinishLoadingStrideSite -> constant disagreement fails content.recipe_lists
    m1 = clone_img()
    at = base_syms["content/RecipeFinishLoadingStrideSite"]["rva"] + 3
    struct.pack_into("<I", m1.img, at, 0x1010)
    _, _, f1 = Resolver(m1, sub_doc).run()
    check(f1.get("content.recipe_lists") is False, f"{side} {steam} neg1: corrupt ws_stride fails content.recipe_lists")

    # 2. Corrupt ws_max in RecipeFinishLoadingMaxSite -> constant disagrees with stock 0x200
    m2 = clone_img()
    at = base_syms["content/RecipeFinishLoadingMaxSite"]["rva"] + 8
    struct.pack_into("<I", m2.img, at, 0x400)
    _, c2, _ = Resolver(m2, sub_doc).run()
    check(c2.get("content/recipes.ws_max", {}).get("value") != 0x200,
          f"{side} {steam} neg2: corrupt ws_max detected")

    # 3. Spoil WorkshopLookupSpanCountSite opcode -> fails content.recipe_lists
    m3 = clone_img()
    at = base_syms["content/WorkshopLookupSpanCountSite"]["rva"]
    m3.img[at] ^= 0xFF
    _, _, f3 = Resolver(m3, sub_doc).run()
    check(f3.get("content.recipe_lists") is False, f"{side} {steam} neg3: spoiled lookup count fails content.recipe_lists")

    # 4. Inject duplicate WorkshopLookupSpan prologue into end of .text -> non-unique fails content.recipe_lists!
    m4 = clone_img()
    lo, sz = m4.sections[".text"]
    pad = lo + sz - 64
    src = base_syms["content/WorkshopLookupSpan"]["rva"]
    check(pad > lo and abs(pad - src) > 64, f"{side} {steam} neg4: valid duplicate injection slot in .text")
    m4.img[pad:pad + 32] = m4.img[src:src + 32]
    _, _, f4 = Resolver(m4, sub_doc).run()
    check(f4.get("content.recipe_lists") is False, f"{side} {steam} neg4: duplicate WorkshopLookupSpan fails uniquely")

    # 5. Client-only: spoil external UI reader UiExtActiveCount2Site -> fails content.recipe_ui_lists
    if side == "client":
        m5 = clone_img()
        at = base_syms["content/UiExtActiveCount2Site"]["rva"]
        m5.img[at] ^= 0xFF
        _, _, f5 = Resolver(m5, sub_doc).run()
        check(f5.get("content.recipe_ui_lists") is False,
              f"client {steam} neg5: spoiled external UI reader fails content.recipe_ui_lists")

        # 6. Spoil UiPlayDataInitRecipeStateSite growth-off opcode -> fails content.recipe_ui_state_maps
        m6 = clone_img()
        at = base_syms["content/UiPlayDataInitRecipeStateSite"]["rva"] + 10
        m6.img[at] ^= 0xFF
        _, _, f6 = Resolver(m6, sub_doc).run()
        check(f6.get("content.recipe_ui_state_maps") is False,
              f"client {steam} neg6: spoiled RecipeStateSite fails content.recipe_ui_state_maps")

        # 7. Spoil UiPlayDataInitRecipeSeenSite growth-off opcode -> fails content.recipe_ui_state_maps
        m7 = clone_img()
        at = base_syms["content/UiPlayDataInitRecipeSeenSite"]["rva"] + 10
        m7.img[at] ^= 0xFF
        _, _, f7 = Resolver(m7, sub_doc).run()
        check(f7.get("content.recipe_ui_state_maps") is False,
              f"client {steam} neg7: spoiled RecipeSeenSite fails content.recipe_ui_state_maps")

        # 8. Corrupt 2,700 immediate in RecipeStateSite -> captured constant disagrees with 2700
        m8 = clone_img()
        at = base_syms["content/UiPlayDataInitRecipeStateSite"]["rva"] + 15
        struct.pack_into("<I", m8.img, at, 3000)
        _, c8, _ = Resolver(m8, sub_doc).run()
        check(c8.get("content/ui.recipe_state_init_req", {}).get("value") != 2700,
              f"client {steam} neg8: corrupt 2,700 request detected")

        # 9. Spoil @content/UiRecipeStateMapCreate.grow branch -> fails content.recipe_ui_state_maps
        m9 = clone_img()
        ctor = base_syms["content/UiRecipeStateMapCreate"]["rva"]
        grow_off = bytes(m9.img[ctor:ctor + 420]).find(bytes.fromhex("45 84 ff 74 0a d1 ed"))
        check(grow_off >= 0, f"client {steam} neg9: located UiRecipeStateMapCreate allowGrow branch")
        m9.img[ctor + grow_off] ^= 0xFF
        _, _, f9 = Resolver(m9, sub_doc).run()
        check(f9.get("content.recipe_ui_state_maps") is False,
              f"client {steam} neg9: spoiled constructor allowGrow branch fails content.recipe_ui_state_maps")

        # 10. Inject duplicate UiPlayDataInitRecipeSeenSite bytes into .text -> non-unique fails feature
        m10 = clone_img()
        lo, sz = m10.sections[".text"]
        pad = lo + sz - 64
        src = base_syms["content/UiPlayDataInitRecipeSeenSite"]["rva"]
        check(pad > lo and abs(pad - src) > 64, f"client {steam} neg10: valid duplicate injection slot")
        m10.img[pad:pad + 24] = m10.img[src:src + 24]
        _, _, f10 = Resolver(m10, sub_doc).run()
        check(f10.get("content.recipe_ui_state_maps") is False,
              f"client {steam} neg10: duplicate RecipeSeenSite fails uniquely")

    print(f"PASS {side} {steam}: negative mutation tests passed", flush=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--require-all", action="store_true")
    ap.add_argument("--compare-records", action="store_true")
    ap.add_argument("--layout-test", help="host recipe-room-test binary built by recipe_room_test.sh")
    args = ap.parse_args()

    srv_full = merged(ROOT / "sigdb/symbols/server.json")
    cli_full = merged(ROOT / "sigdb/symbols/client.json")
    srv_feats = ["content.workshop_map", "content.recipe_lists"]
    cli_feats = ["content.workshop_map", "content.recipe_lists", "content.recipe_ui_lists", "content.recipe_ui_state_maps"]
    srv_sub = needed(srv_full, srv_feats)
    cli_sub = needed(cli_full, cli_feats)

    seen_srv, seen_cli = 0, 0
    newest_srv = None
    newest_cli = None

    for steam, sha in SERVERS.items():
        res = verify_build("server", steam, sha, srv_full, srv_sub, srv_feats, args.compare_records, args.layout_test)
        if res is None:
            if args.require_all:
                raise SystemExit(f"FAIL server {steam}: executable absent")
            print(f"SKIP server {steam}: executable absent")
            continue
        seen_srv += 1
        newest_srv = (steam, res[0], res[1])

    for steam, sha in CLIENTS.items():
        res = verify_build("client", steam, sha, cli_full, cli_sub, cli_feats, args.compare_records, args.layout_test)
        if res is None:
            if args.require_all:
                raise SystemExit(f"FAIL client {steam}: executable absent")
            print(f"SKIP client {steam}: executable absent")
            continue
        seen_cli += 1
        newest_cli = (steam, res[0], res[1])

    if newest_srv:
        run_negative_mutations("server", newest_srv[0], newest_srv[1], newest_srv[2], srv_sub)
    if newest_cli:
        run_negative_mutations("client", newest_cli[0], newest_cli[1], newest_cli[2], cli_sub)

    print(f"limits_2_recipes_sigdb_test: PASS ({seen_cli} client(s), {seen_srv} server(s), {checks} checks)")


if __name__ == "__main__":
    main()
