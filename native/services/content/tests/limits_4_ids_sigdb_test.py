#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""LIMITS.md rows 192 (content.items / content.item_map) and 193 (content.recipes / content.recipe_map) and the
random-loot map that belongs to them (content.loot_map, content.loot_candidates): static verification across all 7 archived clients (26404966..27410447) and all 6 archived dedicated servers
(26404334..27410843).

Read-only static PE analysis only; no game executable is ever executed. Verifies:
- Exact SHA-256 of every archived client and server executable.
- Merged sigdb definitions (server.json + server.d/*, client.json + composed client.d/*) load with zero duplicate
  symbol, constant, or feature warnings.
- content.item_map, content.recipe_map and content.loot_map resolve uniquely on all 13 builds with exact expected constants matching
  content/hmap.*, content/items.map, content/recipes.map, content/recipes.{bits,cap,keys,values,count}, and the
  qualification build tables.
- ABI proof on every build: ItemIdMapCreate, RecipeIdMapCreate, PerkMapCreate, and ProgramMapCreate have identical
  normalized machine code (0x20b B, fallible bool try_alloc); ItemIdMapDestroy, RecipeIdMapDestroy, PerkMapDestroy,
  and ProgramMapDestroy have identical normalized machine code (0x90 B) calling the exact same free helper; and
  ItemIdMapInit (0x1a5 B, void aborting with 0x2a trap) is distinct from ItemIdMapCreate.
- The loot map's init and destroy are the item map's, byte for byte; its registry alone makes it (not growable) and frees it.
- A random-loot roll's list and the shuffle bags' scratch (content.loot_candidates): who makes, grows and frees them, so that
  the two hooks of loot_candidates.h are on every way past 1,024 candidates.
- Direct .text call/jump inventory, including item slot consumers, loader contexts, unused wrappers,
  recipe iterators and both member destructor paths. This does not establish runtime reader exclusion.
- Reflected TypeDb schemas for keen::ItemRegistryResource, keen::RecipeRegistryResource, keen::ItemInfo, and
  keen::RecipeInfo on every build.
- Negative checks for both newest images. Probe deletion, byte drift, lost/extra callers and duplicate anchors.
  A change in an allocator helper shared by the two maps must invalidate both layout features.

Usage: limits_4_ids_sigdb_test.py [--require-all] [--compare-records]
"""
import argparse
import copy
import hashlib
import io
import json
import os
from pathlib import Path
import re
import struct
import sys
import traceback

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[4]
sys.path.insert(0, str(ROOT / "tools/sigport"))
sys.path.insert(0, str(ROOT / "tools/kfc"))
from kfc.refl import TypeDb  # noqa: E402
from peimg import Image  # noqa: E402
import sides  # noqa: E402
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

ITEM_CONSTS = {
    "content/itemmap.reg_offset": 0x38,
    "content/itemmap.bits": 0x08,
    "content/itemmap.cap": 0x10,
    "content/itemmap.keys": 0x28,
    "content/itemmap.values": 0x40,
    "content/itemmap.limit": 0x50,
    "content/itemmap.count": 0x54,
}

RECIPE_CONSTS = {
    "content/recipemap.reg_offset": 0x48,
    "content/recipemap.reg_bits": 0x50,
    "content/recipemap.reg_cap": 0x58,
    "content/recipemap.reg_keys": 0x70,
    "content/recipemap.reg_values": 0x88,
    "content/recipemap.reg_count": 0x9C,
    "content/recipemap.bits": 0x08,
    "content/recipemap.cap": 0x10,
    "content/recipemap.keys": 0x28,
    "content/recipemap.values": 0x40,
    "content/recipemap.limit": 0x50,
    "content/recipemap.count": 0x54,
}

LOOT_CONSTS = {k.replace("itemmap", "lootmap"): v for k, v in ITEM_CONSTS.items()} | {"content/lootmap.reg_offset": 0x40}

SIBLING_FEATS = [
    "content.loot",
    "content.items",
    "content.recipes",
    "content.workshop_map",
    "gamedata.perk_map_layout",
    "gamedata.perk_map_free",
    "abilities.program_map_layout",
]

ITEM_NEW_PROBES = [
    "@content/ItemRegistryFind.map_find",
    "@content/ItemIdMapFind.body",
    "@content/ItemRegistryUpdate.item_map_init",
    "@content/ItemIdMapInit.entry",
    "@content/ItemIdMapInit.tail",
    "@content/ItemRegistryUpdate.item_map_insert",
    "@content/ItemIdMapInsert.rehash",
    "@content/ItemIdMapRehash.helpers",
    "@content/ItemIdMapMigrate.body",
    "@content/ItemIdMapCreate.entry",
    "@content/ItemIdMapCreate.arrays",
    "@content/ItemIdMapCreate.allocator",
    "@content/ItemIdMapDestroy.body",
    "content/ItemRegistryDestroy",
    "@content/ItemRegistryDestroy.item_map",
    "@content/ItemIdMapDtor.body",
]

RECIPE_NEW_PROBES = [
    "@content/RecipeFind.body",
    "@content/RecipeFinishLoading.recipe_map_create",
    "@content/RecipeFinishLoading.recipe_map_insert",
    "@content/RecipeIdMapInsert.rehash",
    "@content/RecipeIdMapRehash.helpers",
    "@content/RecipeIdMapMigrate.body",
    "@content/RecipeIdMapCreate.entry",
    "@content/RecipeIdMapCreate.arrays",
    "@content/RecipeIdMapCreate.allocator",
    "@content/RecipeIdMapDestroy.body",
    "content/RecipeRegistryDestroy",
    "@content/RecipeRegistryDestroy.recipe_map",
    "@content/RecipeIdMapDtor.body",
]

LOOT_NEW_PROBES = [
    "@content/LootRegistryCreate.loot_map",
    "@content/LootIdMapInit.entry",
    "@content/LootIdMapInit.tail",
    "@content/LootIdMapDestroy.body",
    "content/LootRegistryDestroy",
    "@content/LootRegistryDestroy.loot_map",
    "@content/LootIdMapDtor.body",
]

CAND_NEW_PROBES = [
    "@content/LootSingleRoll.candidates",
    "@content/LootContainerFill.candidates",
    "@content/LootSingleRoll.release",
    "@content/LootCandidatesPolicy.tail",
    "@content/LootCandidatesGrow.body",
    "@content/LootCandidatesGrow.free",
    "@content/LootCandidatesAlloc.slot",
    "@content/LootCandidatesFree.slot",
    "content/LootShufflePick",
    "@content/LootShufflePick.set4",
    "content/LootShuffleCreate",
    "@content/LootShuffleCreate.set4",
    "@content/LootShuffleCreate.allocator",
    "@content/LootBitsResize.allocator",
    "@content/LootBitsResize.room",
    "@content/LootBitsResize.inline",
    "content/LootShuffleDtor",
]

CAND_CONSTS = {
    "content/lootcand.cap": 0x10,
    "content/lootcand.alloc": 0x20,
    "content/lootcand.room": 1024,
    "content/lootcand.buf": 0x28,
    "content/lootcand.alloc_slot": 0x08,
    "content/lootcand.free_slot": 0x10,
    "content/lootpick.count": 0x10,
    "content/lootpick.set4": 0x1F8,
    "content/lootbits.alloc": 0x10,
    "content/lootbits.room": 1024,
    "content/lootbits.buf": 0x18,
}

# feature -> (its own probes, its constants)
OWN = {
    "content.item_map": (ITEM_NEW_PROBES, ITEM_CONSTS),
    "content.recipe_map": (RECIPE_NEW_PROBES, RECIPE_CONSTS),
    "content.loot_map": (LOOT_NEW_PROBES, LOOT_CONSTS),
    "content.loot_candidates": (CAND_NEW_PROBES, CAND_CONSTS),
}

checks = 0


def check(ok, msg):
    global checks
    checks += 1
    if not ok:
        raise AssertionError(msg)


def merged_clean(path):
    """Load merged sigdb doc and assert zero duplicate-name FAIL lines printed by sides.merged()."""
    buf = io.StringIO()
    old = sys.stdout
    sys.stdout = buf
    try:
        doc = sides.merged(path)
    finally:
        sys.stdout = old
    out = buf.getvalue()
    check("FAIL" not in out, f"{path}: sides.merged reported duplicates:\n{out}")
    return doc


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
    exe = "enshrouded.exe" if side == "client" else "enshrouded_server.exe"
    cands = [
        cache / f"{sha}.exe",
        Path.home() / f"kiln-runner/game-exes/sfi-binaries/{side}-{steam}" / exe,
        Path("/mnt/Dongus/kiln-wave/sfi/out/binaries") / f"{side}-{steam}" / exe,
    ]
    for p in cands:
        if p.is_file():
            return p
    return None


def full_fn_range(img, rva):
    lo, sz = img.sections[".pdata"]
    data = memoryview(img.img)[lo:lo + sz]
    n = sz // 12
    l, h = 0, n - 1
    idx = None
    while l <= h:
        mid = (l + h) // 2
        s, e, u = struct.unpack_from("<III", data, mid * 12)
        if rva < s:
            h = mid - 1
        elif rva >= e:
            l = mid + 1
        else:
            idx = mid
            break
    if idx is None:
        return None
    while idx > 0:
        _, _, u = struct.unpack_from("<III", data, idx * 12)
        if (img.img[u] >> 3) & 4:
            idx -= 1
        else:
            break
    start, end, _ = struct.unpack_from("<III", data, idx * 12)
    j = idx + 1
    while j < n:
        ns, ne, nu = struct.unpack_from("<III", data, j * 12)
        if ((img.img[nu] >> 3) & 4) and ns <= end + 16:
            end = max(end, ne)
            j += 1
        else:
            break
    return (start, end)


def map_body(img, start, length, calls):
    """Mask only the displacements of decoded CALL instructions, never a stray E8 (e.g. SHR)."""
    out = bytearray(img.img[start:start + length])
    for off in calls:
        call_target_at(img, start + off)
        out[off + 1:off + 5] = bytes(4)
    return out


def recipe_iterators(img, migrate):
    """The three extra readers walk bits, load a RecipeInfo*, then advance using the bucket index."""
    first = call_target_at(img, migrate + 0x23)
    advance = call_target_at(img, migrate + 0xb8)
    starts = []
    for anchor, at, step, size, result in [
        ("49 8B 85 88 00 00 00 48 8B 2C D8 48 85 ED 0F 84 7E 00 00 00 45 33 FF 44 39 7D 34",
         0x40, 0xd9, 0x10e, "48 89 2C C8"),
        ("49 8B 85 88 00 00 00 48 8B 2C D8 48 85 ED 0F 84 7E 00 00 00 45 33 FF 44 39 7D 2C",
         0x40, 0xd9, 0x10e, "48 89 2C C8"),
        ("48 8B 8F 88 00 00 00 48 8B 0C C1 48 85 C9 74 1F 80 B9 A0 00 00 00 00 74 16 39 59 24",
         0x30, 0x66, 0x8d, "48 8B C1 EB E6"),
    ]:
        hits = img.find(anchor)
        check(len(hits) == 1, f"recipe iterator at +{at:#x} must be unique")
        start = hits[0] - at
        check(full_fn_range(img, start) == (start, start + size), f"recipe iterator extent at {start:#x}")
        check(call_target_at(img, start + at - (0x18 if at == 0x40 else 0x10)) == first and
              call_target_at(img, start + step) == advance, f"recipe bit walk at {start:#x}")
        check(bytes.fromhex(result) in img.img[start:start + size], f"recipe pointer use at {start:#x}")
        starts.append(start)
    return starts


def lookup_counts(side, steam):
    # Counts include direct tail jumps. They say nothing about indirect calls or thread exclusion.
    if side == "server":
        return (235 if steam in (26404334, 26430253) else 241), 8
    return {26404966: (482, 46), 26430625: (482, 45)}.get(steam, (487, 43))


def compare_record(side, sha, doc, syms, consts):
    record = json.loads((ROOT / "sigdb/builds" / side / f"{sha}.json").read_text(encoding="utf-8"))
    for name in OWN:
        check(record["features"].get(name) is True, f"{sha}: record lacks {name}")
        for section, field, resolved in (("symbols", "rva", syms), ("constants", "value", consts)):
            for key in doc["features"][name][section]:
                if key.startswith("@"):
                    continue
                value = record[section].get(key)
                if isinstance(value, str):
                    value = int(value, 0)
                elif isinstance(value, dict):
                    value = value.get(field)
                check(value == resolved[key][field], f"{sha}: record differs for {key}")


def call_target_at(img, rva):
    check(img.img[rva] == 0xE8, f"expected E8 call at {rva:#x}")
    return rva + 5 + struct.unpack_from("<i", img.img, rva + 1)[0]


def callers_of_many(img, targets):
    """Single linear scan over .text collecting all E8/E9 callers for every target RVA in `targets`."""
    tset = set(targets)
    found = {t: [] for t in tset}
    lo, sz = img.sections[".text"]
    tdata = bytes(img.img[lo:lo + sz])
    for m in re.finditer(rb"[\xe8\xe9]", tdata):
        i = m.start()
        if i + 5 > sz:
            continue
        rel = struct.unpack_from("<i", tdata, i + 1)[0]
        dst = lo + i + 5 + rel
        if dst in tset:
            found[dst].append((lo + i, m.group(0)[0], full_fn_range(img, lo + i)))
    return found


def verify_typedb(path, sha, side, steam):
    db = TypeDb.from_exe(path, cache=False)
    check(db.dump["exe_sha256"] == sha, f"{side} {steam}: TypeDb exe sha256 matches")

    irr = db.get("keen::ItemRegistryResource")
    irr_f = {f["name"]: f["offset"] for f in irr["fields"]}
    check(irr_f.get("itemRefs") == 0x0, f"{side} {steam}: ItemRegistryResource.itemRefs at +0x0")

    ii = db.get("keen::ItemInfo")
    ii_f = {f["name"]: f["offset"] for f in ii["fields"]}
    check(ii_f.get("itemId") == 0x0 and ii_f.get("objectId") == 0x4,
          f"{side} {steam}: ItemInfo.itemId=+0x0, objectId=+0x4")

    rrr = db.get("keen::RecipeRegistryResource")
    rrr_f = {f["name"]: f["offset"] for f in rrr["fields"]}
    check(rrr_f.get("inputCategories") == 0x0 and rrr_f.get("recipes") == 0x8,
          f"{side} {steam}: RecipeRegistryResource.inputCategories=+0x0, recipes=+0x8")

    ri = db.get("keen::RecipeInfo")
    ri_f = {f["name"]: f["offset"] for f in ri["fields"]}
    check(ri_f.get("recipeId") == 0x10 and ri_f.get("workshopId") == 0x24,
          f"{side} {steam}: RecipeInfo.recipeId=+0x10, workshopId=+0x24")


def verify_build(side, steam, sha, full_doc, sub_doc, compare_records):
    path = find_exe(side, steam, sha)
    if path is None:
        return None
    raw = path.read_bytes()
    check(hashlib.sha256(raw).hexdigest() == sha, f"{side} {steam}: sha256 matches archive")

    verify_typedb(path, sha, side, steam)

    img = Image(str(path))
    syms, consts, feats = Resolver(img, sub_doc).run()
    for f in [*OWN, *SIBLING_FEATS]:
        check(feats.get(f) is True, f"{side} {steam}: feature {f} resolves")

    # 1. Exact constant verification + cross-checks against content.json constants
    for k, want in ITEM_CONSTS.items():
        check(consts.get(k, {}).get("value") == want, f"{side} {steam}: {k} == {want:#x}")
    for k, want in (RECIPE_CONSTS | LOOT_CONSTS | CAND_CONSTS).items():
        check(consts.get(k, {}).get("value") == want, f"{side} {steam}: {k} == {want:#x}")
    for field in ("count", "cap", "bits", "keys", "values"):  # what the game's own find reads, content.loot
        check(consts["content/lootreg." + field]["value"] == LOOT_CONSTS["content/lootmap.reg_offset"] + LOOT_CONSTS["content/lootmap." + field],
              f"{side} {steam}: lootreg.{field} == lootmap.reg_offset + lootmap.{field}")

    check(consts["content/itemmap.reg_offset"]["value"] == consts["content/items.map"]["value"],
          f"{side} {steam}: itemmap.reg_offset == content/items.map")
    check(consts["content/itemmap.bits"]["value"] == consts["content/hmap.bits"]["value"] and
          consts["content/itemmap.cap"]["value"] == consts["content/hmap.capacity"]["value"] and
          consts["content/itemmap.keys"]["value"] == consts["content/hmap.keys"]["value"] and
          consts["content/itemmap.values"]["value"] == consts["content/hmap.values"]["value"] and
          consts["content/itemmap.count"]["value"] == consts["content/hmap.count"]["value"],
          f"{side} {steam}: itemmap.* agrees with content/hmap.*")
    check(consts["content/recipemap.reg_offset"]["value"] == consts["content/recipes.map"]["value"],
          f"{side} {steam}: recipemap.reg_offset == content/recipes.map")
    reg_off = consts["content/recipemap.reg_offset"]["value"]
    for fld, abs_k, existing_k in [
        ("bits", "reg_bits", "content/recipes.bits"),
        ("cap", "reg_cap", "content/recipes.cap"),
        ("keys", "reg_keys", "content/recipes.keys"),
        ("values", "reg_values", "content/recipes.values"),
        ("count", "reg_count", "content/recipes.count"),
    ]:
        val = consts[f"content/recipemap.{abs_k}"]["value"]
        check(val == reg_off + consts[f"content/recipemap.{fld}"]["value"] == consts[existing_k]["value"],
              f"{side} {steam}: recipemap.{abs_k} == reg_offset + {fld} == {existing_k}")

    # 2. Qualification table check (every build listed with exact matching constants)
    for feat_name, (_, expected_consts) in OWN.items():
        q = full_doc["features"][feat_name].get("qualification", {})
        check(q.get("side") == side and q.get("level") == "static", f"{side} {steam}: {feat_name} qualification header")
        builds = {b["exe_sha256"]: b for b in q.get("builds", [])}
        check(sha in builds and builds[sha].get("steam_build") == steam, f"{side} {steam}: qualified in {feat_name}")
        check(builds[sha].get("constants") == expected_consts, f"{side} {steam}: {feat_name} qualification constants match")

    # 3. Byte-level ABI proof against PerkMap{Create,Destroy} and ProgramMap{Create,Destroy}
    rva = lambda n: syms[n]["rva"]
    ic, rc = rva("content/ItemIdMapCreate"), rva("content/RecipeIdMapCreate")
    idst, rdst = rva("content/ItemIdMapDestroy"), rva("content/RecipeIdMapDestroy")
    iinit = rva("content/ItemIdMapInit")
    pc, pd = rva("gamedata/PerkMapCreate"), rva("gamedata/PerkMapDestroy")
    ac, ad = rva("abilities/ProgramMapCreate"), rva("abilities/ProgramMapDestroy")

    check(ic != iinit, f"{side} {steam}: ItemIdMapCreate != aborting ItemIdMapInit")
    for lbl, fn, want_len in [
        ("ItemIdMapCreate", ic, 0x20B),
        ("RecipeIdMapCreate", rc, 0x20B),
        ("PerkMapCreate", pc, 0x20B),
        ("ProgramMapCreate", ac, 0x20B),
        ("ItemIdMapInit", iinit, 0x1A5),
        ("ItemIdMapDestroy", idst, 0x90),
        ("RecipeIdMapDestroy", rdst, 0x90),
        ("PerkMapDestroy", pd, 0x90),
        ("ProgramMapDestroy", ad, 0x90),
    ]:
        fr = full_fn_range(img, fn)
        check(fr == (fn, fn + want_len), f"{side} {steam}: {lbl} range {fr} != ({fn:#x}, {fn+want_len:#x})")

    # Check the call targets too. A normalized opcode match alone accepts a change
    # from try_alloc to the aborting allocator, or a different release function.
    create_calls = (0x24, 0x8d, 0xb9, 0xd3, 0x108, 0x12f, 0x160, 0x1bd, 0x1db)
    destroy_calls = (0x4b, 0x69)
    creators = (ic, rc, pc, ac)
    destroyers = (idst, rdst, pd, ad)
    for start, drop in zip(creators, destroyers):
        check(map_body(img, start, 0x20b, create_calls) == map_body(img, pc, 0x20b, create_calls) and
              call_target_at(img, start + 0x24) == drop, f"{side} {steam}: creator layout/reset {start:#x}")
        check(map_body(img, drop, 0x90, destroy_calls) == map_body(img, pd, 0x90, destroy_calls),
              f"{side} {steam}: destroy layout {drop:#x}")
        for off in create_calls[1:]:
            check(call_target_at(img, start + off) == call_target_at(img, pc + off),
                  f"{side} {steam}: creator helper {start:#x}+{off:#x} matches PerkMapCreate")
    helpers = {"Free": 0xd3, "TryAlloc": 0x108, "ResizeBits": 0x8d, "ZeroBits": 0xb9}
    for suffix, off in helpers.items():
        check(rva("content/ItemIdMap" + suffix) == rva("content/RecipeIdMap" + suffix) == call_target_at(img, pc + off),
              f"{side} {steam}: both maps use the same {suffix} as PerkMapCreate")
    free_fn = rva("content/ItemIdMapFree")
    check(all(call_target_at(img, fn + off) == free_fn for fn in destroyers for off in destroy_calls),
          f"{side} {steam}: all four destroyers release through the same allocator helper")
    check(call_target_at(img, iinit + 0xfa) == call_target_at(img, iinit + 0x14d) != rva("content/ItemIdMapTryAlloc"),
          f"{side} {steam}: Init uses the separate non-fallible allocator")

    # The loot map: made by the item map's init and freed by its destroy, in copies of their own.
    linit, ldst, ldtor = rva("content/LootIdMapInit"), rva("content/LootIdMapDestroy"), rva("content/LootIdMapDtor")
    lreg = rva("content/LootRegistryDestroy")
    made = callers_of_many(img, [linit])[linit]
    check(len(made) == 1, f"{side} {steam}: the loot registry alone makes its map")
    lmade, lcreate = made[0][0] - 0x2b, made[0][2][0]  # where @content/LootRegistryCreate.loot_map matches
    syms["@content/LootRegistryCreate.loot_map"]["rva"] = lmade
    check(lmade == lcreate + 0x102 and full_fn_range(img, lreg)[0] == lreg, f"{side} {steam}: loot registry's create and destroy")
    for lbl, mine, item, size, calls in [
        ("init", linit, iinit, 0x1A5, (0x23, 0x87, 0xab, 0xc5, 0xfa, 0x11c, 0x14d, 0x18d, 0x19f)),
        ("destroy", ldst, idst, 0x90, destroy_calls),
        ("member destructor", ldtor, rva("content/ItemIdMapDtor"), 0x7D, (0xd, 0x1f, 0x3f)),
    ]:
        bodies = [map_body(img, fn, size, calls) for fn in (mine, item)]
        for body in bodies if lbl == "init" else ():  # its two loads of an address (the error's text, the trap's errno)
            for off in (0x184, 0x192):
                check(body[off] == 0x48 and body[off + 2] in (0x05, 0x15), f"{side} {steam}: init's load at +{off:#x}")
                body[off + 3:off + 7] = bytes(4)
        check(full_fn_range(img, mine) == (mine, mine + size) and bodies[0] == bodies[1], f"{side} {steam}: the loot map's {lbl} is the item map's")
        for off in calls:
            a, b = call_target_at(img, mine + off), call_target_at(img, item + off)
            check((a, b) == (ldst, idst) if off in (0x23, 0xd) and lbl != "destroy" else a == b,
                  f"{side} {steam}: the loot map's {lbl} calls what the item map's does at +{off:#x}")
    lmap = callers_of_many(img, [ldst, ldtor, lcreate])
    check(len(lmap[lcreate]) == 1, f"{side} {steam}: one place makes the loot registry")
    check({linit + 0x23, lreg + 0x2a, ldtor + 0xd} < {a for a, _, _ in lmap[ldst]} and len(lmap[ldst]) == 4,
          f"{side} {steam}: who empties the loot map")
    check(len(lmap[ldtor]) == 2 and call_target_at(img, lreg + 0x8b) == ldtor, f"{side} {steam}: the loot registry frees its map")

    # A roll's list of candidates: two rolls make it, its callback and the single roll's release change its capacity, and the
    # shuffle scratch's sets are made by its create and resized by the draw alone.
    grow, pick, make, bits = (rva("content/Loot" + n) for n in ("CandidatesGrow", "ShufflePick", "ShuffleCreate", "BitsResize"))
    policy, free = rva("content/LootCandidatesPolicy"), rva("content/LootShuffleDtor")
    lmap = callers_of_many(img, [grow, pick, make, bits, free])
    picks = sorted(fr[0] for _, _, fr in lmap[pick])
    lo, size = img.sections[".text"]
    at = [lo + m.start() for m in re.finditer(rb"\x48\x8d\x05", bytes(img.img[lo:lo + size]))]
    makers = [full_fn_range(img, a)[0] for a in at if a + 7 + struct.unpack_from("<i", img.img, a + 3)[0] == policy]
    check(len(makers) == 2 and len(picks) == 2 and len(set(picks)) == 2, f"{side} {steam}: two rolls make the list, two places draw again")
    single, = set(makers) & set(picks)
    check([(a, op) for a, op, _ in lmap[grow]] == [(policy + 0x3E, 0xE9), (single + 0x4F6, 0xE8)],
          f"{side} {steam}: the callback and the single roll's release change the list's capacity")
    check(len(lmap[make]) == 1 and len(lmap[free]) == 2, f"{side} {steam}: who makes and frees the shuffle scratch")
    check([(a, full_fn_range(img, a)[0]) for a, _, _ in lmap[bits] if full_fn_range(img, a)[0] in (make, pick)] ==
          [(make + off, make) for off in (0x149, 0x185, 0x1B4)] + [(pick + off, pick) for off in (0x94, 0xEB, 0x13E, 0x1A1)],
          f"{side} {steam}: three sets get the allocator when they are made, all four are resized by the draw")

    # 4. Direct .text call and jump invariants across all 13 builds
    ifind = rva("content/ItemIdMapFind")
    iins, ireh, imig = rva("content/ItemIdMapInsert"), rva("content/ItemIdMapRehash"), rva("content/ItemIdMapMigrate")
    idtor, irdest = rva("content/ItemIdMapDtor"), rva("content/ItemRegistryDestroy")
    rins, rreh, rmig = rva("content/RecipeIdMapInsert"), rva("content/RecipeIdMapRehash"), rva("content/RecipeIdMapMigrate")
    rdtor, rrdest = rva("content/RecipeIdMapDtor"), rva("content/RecipeRegistryDestroy")
    irupd, rfin = rva("content/ItemRegistryUpdate"), rva("content/RecipeFinishLoading")

    item_find, recipe_find = rva("content/ItemRegistryFind"), rva("content/RecipeFind")
    iters = recipe_iterators(img, rmig)
    cmap = callers_of_many(img, [ifind, iinit, ic, idst, iins, ireh, imig, rc, rdst, rins, rreh, rmig,
                                 item_find, recipe_find, irupd, rfin, idtor, rdtor, irdest, rrdest, *iters])
    check((len(cmap[item_find]), len(cmap[recipe_find])) == lookup_counts(side, steam),
          f"{side} {steam}: unexpected item/recipe lookup reference count")

    # Match the two loader calls by their context fields, including the process-long
    # menu registry on clients. A hosted world uses the dedicated world's layout.
    def contexts(fn):
        return sorted(struct.unpack_from("<I", img.img, site - 4)[0] for site, _, _ in cmap[fn])

    cw = 0x3e20 if steam in (26404966, 26430625) else 0x3e70
    client = side == "client"
    check(contexts(irupd) == ([0x1d8, 0x238, cw] if client else [0x1d8]), f"{side} {steam}: item contexts")
    check(contexts(rfin) == ([0x1e0, cw + 8] if client else [0x1e0]), f"{side} {steam}: recipe contexts")
    check({fr[0] for _, _, fr in cmap[rfin]} <= {fr[0] for _, _, fr in cmap[irupd]},
          f"{side} {steam}: every recipe loader shares a world with an item loader")
    wrappers = []
    for reg, dtor, location, extra, field, callers in [
        (irdest, idtor, 0x1ce, 0x65, 0x38, 4 if client else 2),
        (rrdest, rdtor, 0xe9, 0x31, 0x48, 3 if client else 2),
    ]:
        check(len(cmap[reg]) == callers, f"{side} {steam}: registry teardown count at {reg:#x}")
        check(len(cmap[dtor]) == 2 and call_target_at(img, reg + location) == dtor,
              f"{side} {steam}: member destructor has two paths")
        site, = [at for at, _, _ in cmap[dtor] if at != reg + location]
        check(full_fn_range(img, site)[0] == site - extra and
              img.img[site - 4:site] == bytes([0x48, 0x8d, 0x4b, field]),
              f"{side} {steam}: second member destruction uses the same embedded map")
        wrappers.append(site - extra)

    check(len(cmap[ifind]) == 17, f"{side} {steam}: ItemIdMapFind caller count == 17 (got {len(cmap[ifind])})")
    # Every caller of ItemIdMapFind immediately tests rax (48 85 C0) and either loads [rax] or branches on bool
    for site, op, fr in cmap[ifind]:
        check(op == 0xE8 and bytes(img.img[site + 5:site + 8]) == b"\x48\x85\xc0",
              f"{side} {steam}: ItemIdMapFind caller at {site:#x} immediately tests rax")
        post = bytes(img.img[site + 8:site + 20])
        deref_or_bool = (
            (post[0] == 0x74 and post[2:5] in (b"\x48\x8b\x00", b"\x48\x8b\x18", b"\x48\x8b\x08")) or
            (post[:2] == b"\x0f\x84" and post[6:9] in (b"\x48\x8b\x00", b"\x48\x8b\x18", b"\x48\x8b\x08")) or
            post[:2] == b"\x0f\x95" or              # setne al
            post[:2] == b"\x75\x5d" or              # jne (bool check)
            post[:5] == b"\x74\x0f\x83\x7f\x08" or  # je + cmp [rdi+8], 0
            post[:5] == b"\x74\x0b\x83\x7f\x08" or
            post[:4] == b"\x74\x07\x32\xc0"         # je + xor al, al
        )
        check(deref_or_bool, f"{side} {steam}: ItemIdMapFind caller {site:#x} caches bucket ptr? post={post.hex(' ')}")

    # Check call sites as well as their owners. Two calls in the same function
    # would be invisible in a set of caller starts.
    for target, expected in [
        (iinit, [irupd + 0x2f5]), (ic, [ireh + 0x1a2]),
        (idst, [iinit + 0x23, ic + 0x24, irdest + 0xc3, idtor + 0xd]),
        (ireh, [iins + 0xb5]), (imig, [ireh + 0x1b7]),
        (rc, [rfin + 0xb3, rreh + 0x1a2]), (rdst, [rc + 0x24, rrdest + 0x40, rdtor + 0xd]),
        (rreh, [rins + 0xb5]), (rmig, [rreh + 0x1b7]),
    ]:
        check([(a, op) for a, op, _ in cmap[target]] == [(a, 0xe8) for a in sorted(expected)],
              f"{side} {steam}: unexpected call to {target:#x}")
    for insert, loader, migrate in [(iins, irupd + 0xea, imig), (rins, rfin + 0x13f, rmig)]:
        sites = cmap[insert]
        check(len(sites) == 3 and {loader, migrate + 0x4e} < {a for a, _, _ in sites},
              f"{side} {steam}: expected loader, migration and one insert wrapper")
        wrapper, = [fr[0] for a, _, fr in sites if a not in (loader, migrate + 0x4e)]
        check(call_target_at(img, wrapper + 0x18) == insert, f"{side} {steam}: insert wrapper")
        wrappers.append(wrapper)

    lo, size = img.sections[".rdata"]
    unused = callers_of_many(img, wrappers)
    for target in wrappers + iters:
        refs = unused[target] if target in unused else cmap[target]
        check(not refs and img.img.find(struct.pack("<Q", img.base + target), lo, lo + size) < 0,
              f"{side} {steam}: new reference to wrapper or iterator {target:#x}")

    if compare_records:
        compare_record(side, sha, full_doc, syms, consts)

    print(f"PASS {side:6s} {steam}: Item[Cr={ic:#x} Dst={idst:#x} Find={ifind:#x}(17) Init={iinit:#x} RegDest={irdest:#x}] "
          f"Rec[Cr={rc:#x} Dst={rdst:#x} RegDest={rrdest:#x}] free={free_fn:#x}",
          flush=True)
    return img, syms


def run_negative_tests(side, steam, base_img, base_syms, sub_doc):
    def clone_img():
        c = object.__new__(Image)
        c.img = bytearray(base_img.img)
        c.sections = dict(base_img.sections)
        c.text_va = base_img.text_va
        c.base = base_img.base
        lo, sz = c.sections[".text"]
        c.text = memoryview(c.img)[lo:lo + sz]
        return c

    # A. Probe deletion isolation: deleting any single probe fails ONLY its own feature, leaving the sibling
    # feature and all pre-existing features green.
    for own_feat, (probes, _) in OWN.items():
        others = [f for f in OWN if f != own_feat]
        for probe in probes:
            cut = copy.deepcopy(sub_doc)
            del cut["symbols"][probe]
            _, _, feats = Resolver(base_img, cut).run()
            check(feats.get(own_feat) is False, f"{side} {steam} drop {probe}: {own_feat} must fail")
            for sib in others + SIBLING_FEATS:
                check(feats.get(sib) is True, f"{side} {steam} drop {probe}: sibling {sib} must stay green")

    # B. Change a fixed byte in each pattern. Shared allocator code must disable
    # both ID features. All pre-existing features must keep resolving.
    def find_match_rva(img, doc, sym_name, strat_idx=0):
        f = doc["symbols"][sym_name]["find"][strat_idx]
        lo, hi = img.text_va, img.text_va + len(img.text)
        if "scope" in f:
            lo = base_syms[f["scope"]["symbol"]]["rva"]
            hi = min(hi, lo + f["scope"]["size"])
        rx, _, _ = parse(f["pattern"])
        hits = Resolver(img, doc).scan(rx, lo, hi)
        check(len(hits) == 1, f"{side} {steam}: locate {sym_name}[{strat_idx}] uniquely")
        # Return first fixed literal byte index within pattern
        toks = re.findall(r"\{[^}]+\}|\?\?|\?|[0-9A-Fa-f]{2}", f["pattern"])
        off = 0
        for tok in toks:
            if tok.startswith("{"):
                kind = tok.split(":")[1].rstrip("}")
                off += {"d8": 1, "d16": 2, "d32": 4, "s32": 4, "rel32": 4}[kind]
            elif tok.startswith("?"):
                off += 1
            else:
                return hits[0] + off
        raise AssertionError(f"no literal byte in {sym_name}")

    # Test 1-byte flip on every probe/anchor (skip shared prologues of ItemRegistryFind/RecipeFind where flipping byte 0
    # would naturally also affect content.items/content.recipes; pick a non-shared byte inside those two probes).
    for own_feat, (probes, _) in OWN.items():
        others = [f for f in OWN if f != own_feat]
        for probe in probes:
            n_strats = len(sub_doc["symbols"][probe]["find"])
            for si in range(n_strats):
                m = clone_img()
                if probe == "@content/ItemRegistryFind.map_find":
                    # Flip byte at +0x1f (48 8B 00 dereference past ItemRegistryFind's own anchor pattern)
                    at = base_syms["content/ItemRegistryFind"]["rva"] + 0x1F
                elif probe == "@content/RecipeFind.body":
                    # Flip byte at +0x95 (48 8B 00 dereference past RecipeFind's own anchor patterns)
                    at = base_syms["content/RecipeFind"]["rva"] + 0x95
                else:
                    at = find_match_rva(base_img, sub_doc, probe, si)
                m.img[at] ^= 0xFF
                _, _, feats = Resolver(m, sub_doc).run()
                check(feats.get(own_feat) is False,
                      f"{side} {steam} flip1B {probe}[{si}] @{at:#x}: {own_feat} must fail")
                shared = ("content.item_map", "content.recipe_map") if probe.endswith("IdMapCreate.allocator") else ()
                if 0 <= at - base_syms["content/LootCandidatesFree"]["rva"] < 16:  # the engine's free helper, which all three read
                    shared = ("content.item_map", "content.recipe_map", "content.loot_candidates")
                for other in others:
                    check(feats.get(other) is (other not in shared),
                          f"{side} {steam} flip1B {probe}[{si}] @{at:#x}: unexpected {other} status")
                for sib in SIBLING_FEATS:
                    check(feats.get(sib) is True,
                          f"{side} {steam} flip1B {probe}[{si}] @{at:#x}: sibling {sib} must stay green")

    # C. Drift in a captured field, in the spelling of a loader store,
    # in target addresses, or on the creator's partial-OOM path must fail.
    for kind in ("Item", "Recipe"):
        own = "content." + kind.lower() + "_map"
        other = "content.recipe_map" if kind == "Item" else "content.item_map"
        changes = [
            ("IdMapDestroy", 0x7f), ("IdMapDestroy", 0x4c), ("IdMapCreate", 0x8e),
            ("IdMapCreate", 0x109), ("IdMapCreate", 0x161), ("IdMapCreate", 0x1e4),
            ("IdMapInsert", 0xb6), ("IdMapRehash", 0x1a3), ("IdMapRehash", 0x1b8),
            ("IdMapMigrate", 0xb5), ("RegistryDestroy", 0xc4 if kind == "Item" else 0x41),
        ]
        if kind == "Recipe":
            changes += [("FinishLoading", 0xb4), ("FinishLoading", 0x190), ("IdMapDestroy", 0x57)]
            changes += [("Find", off) for off in (0x15, 0x1d, 0x23, 0x46, 0x88)]
        else:
            changes += [("RegistryUpdate", 0x13d)]
        for suffix, off in changes:
            sym = "content/" + kind + suffix
            m = clone_img()
            m.img[base_syms[sym]["rva"] + off] ^= 1
            _, _, feats = Resolver(m, sub_doc).run()
            check(feats.get(own) is False and feats.get(other) is True,
                  f"{side} {steam}: drift in {sym}+{off:#x} must fail {own} only of the pair")
            for sib in SIBLING_FEATS:
                check(feats.get(sib) is True, f"{side} {steam}: drift in {sym}+{off:#x} changed {sib}")

    # The loot map's own copies: another destroy, a registry that hands over another field or makes a growable map.
    for sym, off in [("content/LootIdMapDestroy", 0x7f), ("content/LootIdMapDestroy", 0x4c), ("content/LootIdMapInit", 0x24),
                     ("content/LootIdMapDtor", 0xe), ("content/LootRegistryDestroy", 0x2b), ("content/LootRegistryDestroy", 0x8a),
                     ("@content/LootRegistryCreate.loot_map", 0x17), ("@content/LootRegistryCreate.loot_map", 0x2a)]:
        m = clone_img()
        m.img[base_syms[sym]["rva"] + off] ^= 1
        _, _, feats = Resolver(m, sub_doc).run()
        check(feats.get("content.loot_map") is False, f"{side} {steam}: drift in {sym}+{off:#x} must fail content.loot_map")
        for sib in ["content.item_map", "content.recipe_map", *SIBLING_FEATS]:
            check(feats.get(sib) is True, f"{side} {steam}: drift in {sym}+{off:#x} changed {sib}")

    # A roll whose list goes through another function, a fourth set that gets an allocator or another inline room.
    create4 = find_match_rva(base_img, sub_doc, "@content/LootShuffleCreate.set4")
    for what, at in [("the callback's jump", base_syms["content/LootCandidatesPolicy"]["rva"] + 0x3F),
                     ("the draw's fourth resize", base_syms["content/LootShufflePick"]["rva"] + 0x1A2),
                     ("the fourth set's allocator", create4 + 1), ("the fourth set's room", create4 + 24)]:
        m = clone_img()
        m.img[at] ^= 1
        _, _, feats = Resolver(m, sub_doc).run()
        check(feats.get("content.loot_candidates") is False, f"{side} {steam}: drift in {what} must fail content.loot_candidates")
        for sib in ["content.item_map", "content.recipe_map", "content.loot_map", *SIBLING_FEATS]:
            check(feats.get(sib) is True, f"{side} {steam}: drift in {what} changed {sib}")

    # The caller inventory is part of the offline check. A probe can keep
    # resolving even after a new caller appears outside the captured function.
    target = base_syms["content/ItemIdMapFind"]["rva"]
    reader = base_syms["content/ItemRegistryFind"]["rva"] + 0x15
    for missing in (True, False):
        m = clone_img()
        if missing:
            m.img[reader] = 0x90
        else:
            lo, size = m.sections[".text"]
            site = lo + size - 32
            m.img[site:site + 5] = b"\xe8" + struct.pack("<i", target - site - 5)
        check(len(callers_of_many(m, [target])[target]) == (16 if missing else 18),
              f"{side} {steam}: missing or extra bucket reader must break the 17-site inventory")

    # D. Uniqueness tests: inject duplicate anchor bytes for ItemRegistryDestroy and RecipeRegistryDestroy into .text tail.
    for own_feat, other_feat, sym_name in [
        ("content.item_map", "content.recipe_map", "content/ItemRegistryDestroy"),
        ("content.recipe_map", "content.item_map", "content/RecipeRegistryDestroy"),
        ("content.loot_map", "content.item_map", "content/LootRegistryDestroy"),
        ("content.loot_candidates", "content.loot_map", "content/LootShufflePick"),
    ]:
        m = clone_img()
        lo, sz = m.sections[".text"]
        pad = lo + sz - 96
        src = base_syms[sym_name]["rva"]
        check(pad > lo and abs(pad - src) > 96, f"{side} {steam}: valid .text tail slot for duplicate {sym_name}")
        m.img[pad:pad + 64] = m.img[src:src + 64]
        _, _, feats = Resolver(m, sub_doc).run()
        check(feats.get(own_feat) is False, f"{side} {steam} dup {sym_name}: non-unique anchor must fail {own_feat}")
        check(feats.get(other_feat) is True, f"{side} {steam} dup {sym_name}: {other_feat} stays green")

    print(f"PASS {side:6s} {steam}: negative mutation, drift, isolation, and uniqueness tests passed", flush=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--require-all", action="store_true")
    ap.add_argument("--compare-records", action="store_true", help="require refreshed build records")
    args = ap.parse_args()

    srv_full = merged_clean(ROOT / "sigdb/symbols/server.json")
    cli_full = merged_clean(ROOT / "sigdb/symbols/client.json")

    all_feats = [*OWN, *SIBLING_FEATS]
    srv_sub = needed(srv_full, all_feats)
    cli_sub = needed(cli_full, all_feats)

    # Every new probe and constant in limits-ids.json belongs to one of the four features alone.
    for side_lbl, doc in [("server", srv_full), ("client", cli_full)]:
        for feat_name, (probes, consts_d) in OWN.items():
            for n in list(probes) + list(consts_d):
                users = {f for f, d in doc["features"].items() if n in d.get("symbols", []) + d.get("constants", [])}
                check(users == {feat_name}, f"{side_lbl}: {n} must belong solely to {feat_name}, got {users}")

    # A process per build, a few at a time; the newest server's and the newest client's also run the negative checks.
    jobs = [("server", steam, sha) for steam, sha in SERVERS.items()] + [("client", steam, sha) for steam, sha in CLIENTS.items()]
    newest = {}
    for side, steam, sha in jobs:
        if find_exe(side, steam, sha):
            newest[side] = steam
        elif args.require_all:
            raise SystemExit(f"FAIL {side} {steam}: executable absent")
        else:
            print(f"SKIP {side} {steam}: executable absent")
    jobs = sorted((j for j in jobs if find_exe(*j)), key=lambda j: newest[j[0]] != j[1])  # the long ones first
    docs = {"server": (srv_full, srv_sub), "client": (cli_full, cli_sub)}

    def one(side, steam, sha):
        global checks
        checks = 0
        img, syms = verify_build(side, steam, sha, *docs[side], args.compare_records)
        if newest[side] == steam:
            run_negative_tests(side, steam, img, syms, docs[side][1])
        return checks

    failed, running = [], {}
    total = checks
    todo = list(jobs)
    while todo or running:
        while todo and len(running) < 4:
            job = todo.pop(0)
            r, w = os.pipe()
            sys.stdout.flush()
            pid = os.fork()
            if not pid:
                rc = 1
                try:
                    os.write(w, str(one(*job)).encode())
                    rc = 0
                except BaseException:  # its own process: the trace is the failure
                    traceback.print_exc()
                finally:
                    sys.stdout.flush()
                    os._exit(rc)
            os.close(w)
            running[pid] = (job, r)
        pid, status = os.wait()
        job, r = running.pop(pid)
        n = os.read(r, 32)
        os.close(r)
        if status or not n:
            failed.append(f"{job[0]} {job[1]}")
        else:
            total += int(n)
    if failed:
        raise SystemExit("limits_4_ids_sigdb_test: FAIL " + ", ".join(failed))
    seen = [sum(j[0] == side for j in jobs) for side in ("client", "server")]
    print(f"limits_4_ids_sigdb_test: PASS ({seen[0]} client(s), {seen[1]} server(s), {total} checks)")


if __name__ == "__main__":
    main()
