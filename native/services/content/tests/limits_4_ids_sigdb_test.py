#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""LIMITS.md rows 192 (content.items / content.item_map) and 193 (content.recipes / content.recipe_map) static
verification across all 7 archived clients (26404966..27410447) and all 6 archived dedicated servers
(26404334..27410843).

Read-only static PE analysis only; no game executable is ever executed. Verifies:
- Exact SHA-256 of every archived client and server executable.
- Merged sigdb definitions (server.json + server.d/*, client.json + composed client.d/*) load with zero duplicate
  symbol, constant, or feature warnings.
- content.item_map and content.recipe_map resolve uniquely on all 13 builds with exact expected constants matching
  content/hmap.*, content/items.map, content/recipes.map, content/recipes.{bits,cap,keys,values,count}, and the
  qualification build tables.
- ABI proof on every build: ItemIdMapCreate, RecipeIdMapCreate, PerkMapCreate, and ProgramMapCreate have identical
  normalized machine code (0x20b B, fallible bool try_alloc); ItemIdMapDestroy, RecipeIdMapDestroy, PerkMapDestroy,
  and ProgramMapDestroy have identical normalized machine code (0x90 B) calling the exact same free helper; and
  ItemIdMapInit (0x1a5 B, void aborting with 0x2a trap) is distinct from ItemIdMapCreate.
- Complete full-.text caller audit across all 13 builds:
    ItemIdMapFind: 17 callers (every caller immediately dereferences [rax] or tests rax != 0; zero cached bucket ptrs)
    ItemIdMapInit: 1 caller (ItemRegistryUpdate)
    ItemIdMapCreate: 1 caller (ItemIdMapRehash)
    ItemIdMapDestroy: 4 callers (ItemIdMapInit, ItemIdMapCreate, ItemRegistry::destroy, ItemIdMapDtor)
    ItemIdMapInsert: 3 callers (ItemRegistryUpdate, ItemIdMapMigrate, 1 unreferenced dead function)
    ItemIdMapRehash: 1 caller (ItemIdMapInsert); ItemIdMapMigrate: 1 caller (ItemIdMapRehash)
    RecipeIdMapCreate: 2 callers (RecipeFinishLoading, RecipeIdMapRehash)
    RecipeIdMapDestroy: 3 callers (RecipeIdMapCreate, RecipeRegistry::destroy, RecipeIdMapDtor)
    RecipeIdMapInsert: 3 callers (RecipeFinishLoading, RecipeIdMapMigrate, 1 unreferenced dead function)
    RecipeIdMapRehash: 1 caller (RecipeIdMapInsert); RecipeIdMapMigrate: 1 caller (RecipeIdMapRehash)
- Reflected TypeDb schemas for keen::ItemRegistryResource, keen::RecipeRegistryResource, keen::ItemInfo, and
  keen::RecipeInfo on every build.
- Strict negative mutation and isolation tests on newest server and newest client:
    * Flipping 1 byte inside EVERY new probe/anchor fails the affected feature (or fails qualification constant checks)
      while sibling features (content.items, content.recipes, content.workshop_map, gamedata.perk_map_layout,
      abilities.program_map_layout) stay intact.
    * Deleting each new probe from the merged doc takes down ONLY its own feature.
    * Injecting a duplicate ItemRegistryDestroy or RecipeRegistryDestroy anchor into .text fails uniqueness.

Usage: limits_4_ids_sigdb_test.py [--require-all]
"""
import argparse
import copy
import hashlib
import io
import os
from pathlib import Path
import re
import struct
import sys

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

SIBLING_FEATS = [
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
    "@content/RecipeIdMapDestroy.body",
    "content/RecipeRegistryDestroy",
    "@content/RecipeRegistryDestroy.recipe_map",
    "@content/RecipeIdMapDtor.body",
]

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


def mask_calls(b):
    out = bytearray(b)
    i = 0
    while i < len(out) - 4:
        if out[i] == 0xE8:
            out[i + 1:i + 5] = b"\x00\x00\x00\x00"
            i += 5
        else:
            i += 1
    return bytes(out)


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


def verify_build(side, steam, sha, full_doc, sub_doc):
    path = find_exe(side, steam, sha)
    if path is None:
        return None
    raw = path.read_bytes()
    check(hashlib.sha256(raw).hexdigest() == sha, f"{side} {steam}: sha256 matches archive")

    verify_typedb(path, sha, side, steam)

    img = Image(str(path))
    syms, consts, feats = Resolver(img, sub_doc).run()
    for f in ["content.item_map", "content.recipe_map"] + SIBLING_FEATS:
        check(feats.get(f) is True, f"{side} {steam}: feature {f} resolves")

    # 1. Exact constant verification + cross-checks against content.json constants
    for k, want in ITEM_CONSTS.items():
        check(consts.get(k, {}).get("value") == want, f"{side} {steam}: {k} == {want:#x}")
    for k, want in RECIPE_CONSTS.items():
        check(consts.get(k, {}).get("value") == want, f"{side} {steam}: {k} == {want:#x}")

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
    for feat_name, expected_consts in [("content.item_map", ITEM_CONSTS), ("content.recipe_map", RECIPE_CONSTS)]:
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

    check(mask_calls(bytes(img.img[ic:ic + 0x20B])) ==
          mask_calls(bytes(img.img[rc:rc + 0x20B])) ==
          mask_calls(bytes(img.img[pc:pc + 0x20B])) ==
          mask_calls(bytes(img.img[ac:ac + 0x20B])),
          f"{side} {steam}: Item/Recipe/Perk/Program MapCreate normalized bodies are byte-identical")
    check(mask_calls(bytes(img.img[idst:idst + 0x90])) ==
          mask_calls(bytes(img.img[rdst:rdst + 0x90])) ==
          mask_calls(bytes(img.img[pd:pd + 0x90])) ==
          mask_calls(bytes(img.img[ad:ad + 0x90])),
          f"{side} {steam}: Item/Recipe/Perk/Program MapDestroy normalized bodies are byte-identical")

    free_targets = {call_target_at(img, fn + 0x4B) for fn in (idst, rdst, pd, ad)}
    free_targets2 = {call_target_at(img, fn + 0x69) for fn in (idst, rdst, pd, ad)}
    check(len(free_targets) == 1 and free_targets == free_targets2,
          f"{side} {steam}: all four MapDestroy functions call the exact same free helper")
    free_fn = next(iter(free_targets))
    check(bytes(img.img[free_fn:free_fn + 10]) == bytes.fromhex("48 8b 01 45 33 c0 48 ff 60 10"),
          f"{side} {steam}: free helper tail-jumps to allocator->vtable[2] (+0x10)")

    # 4. Complete full-.text caller invariants across all 13 builds
    ifind = rva("content/ItemIdMapFind")
    iins, ireh, imig = rva("content/ItemIdMapInsert"), rva("content/ItemIdMapRehash"), rva("content/ItemIdMapMigrate")
    idtor, irdest = rva("content/ItemIdMapDtor"), rva("content/ItemRegistryDestroy")
    rins, rreh, rmig = rva("content/RecipeIdMapInsert"), rva("content/RecipeIdMapRehash"), rva("content/RecipeIdMapMigrate")
    rdtor, rrdest = rva("content/RecipeIdMapDtor"), rva("content/RecipeRegistryDestroy")
    irupd, rfin = rva("content/ItemRegistryUpdate"), rva("content/RecipeFinishLoading")

    cmap = callers_of_many(img, [ifind, iinit, ic, idst, iins, ireh, imig, rc, rdst, rins, rreh, rmig])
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

    check({fr[0] for _, _, fr in cmap[iinit]} == {irupd}, f"{side} {steam}: ItemIdMapInit sole caller is ItemRegistryUpdate")
    check({fr[0] for _, _, fr in cmap[ic]} == {ireh}, f"{side} {steam}: ItemIdMapCreate sole caller is ItemIdMapRehash")
    check({fr[0] for _, _, fr in cmap[idst]} == {iinit, ic, irdest, idtor},
          f"{side} {steam}: ItemIdMapDestroy exact 4 callers")
    check({fr[0] for _, _, fr in cmap[ireh]} == {iins}, f"{side} {steam}: ItemIdMapRehash sole caller is ItemIdMapInsert")
    check({fr[0] for _, _, fr in cmap[imig]} == {ireh}, f"{side} {steam}: ItemIdMapMigrate sole caller is ItemIdMapRehash")
    iins_owners = {fr[0] for _, _, fr in cmap[iins]}
    check(len(cmap[iins]) == 3 and {irupd, imig} < iins_owners,
          f"{side} {steam}: ItemIdMapInsert has 3 callers (ItemRegistryUpdate, ItemIdMapMigrate, +1 dead)")
    dead_iins = next(iter(iins_owners - {irupd, imig}))
    check(len(callers_of_many(img, [dead_iins])[dead_iins]) == 0,
          f"{side} {steam}: 3rd ItemIdMapInsert caller {dead_iins:#x} is uncalled")

    check({fr[0] for _, _, fr in cmap[rc]} == {rfin, rreh},
          f"{side} {steam}: RecipeIdMapCreate exact 2 callers (RecipeFinishLoading, RecipeIdMapRehash)")
    check({fr[0] for _, _, fr in cmap[rdst]} == {rc, rrdest, rdtor},
          f"{side} {steam}: RecipeIdMapDestroy exact 3 callers")
    check({fr[0] for _, _, fr in cmap[rreh]} == {rins}, f"{side} {steam}: RecipeIdMapRehash sole caller is RecipeIdMapInsert")
    check({fr[0] for _, _, fr in cmap[rmig]} == {rreh}, f"{side} {steam}: RecipeIdMapMigrate sole caller is RecipeIdMapRehash")
    rins_owners = {fr[0] for _, _, fr in cmap[rins]}
    check(len(cmap[rins]) == 3 and {rfin, rmig} < rins_owners,
          f"{side} {steam}: RecipeIdMapInsert has 3 callers (RecipeFinishLoading, RecipeIdMapMigrate, +1 dead)")
    dead_rins = next(iter(rins_owners - {rfin, rmig}))
    check(len(callers_of_many(img, [dead_rins])[dead_rins]) == 0,
          f"{side} {steam}: 3rd RecipeIdMapInsert caller {dead_rins:#x} is uncalled")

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
    for own_feat, other_feat, probes in [
        ("content.item_map", "content.recipe_map", ITEM_NEW_PROBES),
        ("content.recipe_map", "content.item_map", RECIPE_NEW_PROBES),
    ]:
        for probe in probes:
            cut = copy.deepcopy(sub_doc)
            del cut["symbols"][probe]
            _, _, feats = Resolver(base_img, cut).run()
            check(feats.get(own_feat) is False, f"{side} {steam} drop {probe}: {own_feat} must fail")
            check(feats.get(other_feat) is True, f"{side} {steam} drop {probe}: {other_feat} must stay green")
            for sib in SIBLING_FEATS:
                check(feats.get(sib) is True, f"{side} {steam} drop {probe}: sibling {sib} must stay green")

    # B. Single-byte mutation in EVERY probe/anchor: locate each pattern's exact matched RVA, flip 1 fixed opcode byte,
    # and assert the affected feature fails while the sibling feature and pre-existing unrelated features stay green.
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
    for own_feat, other_feat, probes in [
        ("content.item_map", "content.recipe_map", ITEM_NEW_PROBES),
        ("content.recipe_map", "content.item_map", RECIPE_NEW_PROBES),
    ]:
        for probe in probes:
            n_strats = len(sub_doc["symbols"][probe]["find"])
            for si in range(n_strats):
                m = clone_img()
                if probe == "@content/ItemRegistryFind.map_find":
                    # Flip byte at +0x1d (48 8B 00 dereference past ItemRegistryFind's own anchor pattern)
                    at = base_syms["content/ItemRegistryFind"]["rva"] + 0x1D
                elif probe == "@content/RecipeFind.body":
                    # Flip byte at +0x93 (48 8B 00 dereference past RecipeFind's own anchor patterns)
                    at = base_syms["content/RecipeFind"]["rva"] + 0x93
                else:
                    at = find_match_rva(base_img, sub_doc, probe, si)
                m.img[at] ^= 0xFF
                _, _, feats = Resolver(m, sub_doc).run()
                check(feats.get(own_feat) is False,
                      f"{side} {steam} flip1B {probe}[{si}] @{at:#x}: {own_feat} must fail")
                check(feats.get(other_feat) is True,
                      f"{side} {steam} flip1B {probe}[{si}] @{at:#x}: {other_feat} must stay green")
                for sib in SIBLING_FEATS:
                    check(feats.get(sib) is True,
                          f"{side} {steam} flip1B {probe}[{si}] @{at:#x}: sibling {sib} must stay green")

    # C. Constant-operand drift tests: mutate one multi-vote offset operand in ItemIdMapDestroy (+0x50 limit) and
    # RecipeIdMapDestroy (+0x40 values) -> multi-vote disagreement fails only the affected feature; also mutate a
    # single-vote offset operand in RecipeFind (+0x88 reg_values) -> fails layout/qualification constant agreement.
    for own_feat, other_feat, sym_name, byte_off in [
        ("content.item_map", "content.recipe_map", "content/ItemIdMapDestroy", 0x7F),
        ("content.recipe_map", "content.item_map", "content/RecipeIdMapDestroy", 0x57),
    ]:
        m = clone_img()
        at = base_syms[sym_name]["rva"] + byte_off
        m.img[at] ^= 0x04
        _, _, feats = Resolver(m, sub_doc).run()
        check(feats.get(own_feat) is False, f"{side} {steam} const-drift {sym_name}+{byte_off:#x}: {own_feat} must fail")
        check(feats.get(other_feat) is True, f"{side} {steam} const-drift {sym_name}+{byte_off:#x}: {other_feat} stays green")

    m_rf = clone_img()
    at_rf = base_syms["content/RecipeFind"]["rva"] + 0x88  # d32 operand of mov rax, [r10+0x88]
    m_rf.img[at_rf] ^= 0x08
    _, consts_rf, feats_rf = Resolver(m_rf, sub_doc).run()
    check(consts_rf["content/recipemap.reg_values"]["value"] !=
          consts_rf["content/recipemap.reg_offset"]["value"] + consts_rf["content/recipemap.values"]["value"],
          f"{side} {steam} const-drift RecipeFind+0x88: layout invariant detects reg_values drift")
    check(feats_rf.get("content.item_map") is True, f"{side} {steam} const-drift RecipeFind+0x88: item_map stays green")

    # C2. Call-target (rel32) drift tests: corrupt 1 byte in rel32 operands for ItemIdMapCreate, ItemIdMapDestroy,
    # RecipeIdMapCreate, and RecipeIdMapDestroy -> capture disagreement or target body mismatch fails affected feature.
    for own_feat, other_feat, fn_sym, call_rel_off in [
        ("content.item_map", "content.recipe_map", "content/ItemIdMapRehash", 0x1A3),
        ("content.item_map", "content.recipe_map", "content/ItemRegistryDestroy", 0xC4),
        ("content.recipe_map", "content.item_map", "content/RecipeFinishLoading", 0xB4),
        ("content.recipe_map", "content.item_map", "content/RecipeRegistryDestroy", 0x41),
    ]:
        m = clone_img()
        at = base_syms[fn_sym]["rva"] + call_rel_off
        m.img[at] ^= 0x10
        _, _, feats = Resolver(m, sub_doc).run()
        check(feats.get(own_feat) is False, f"{side} {steam} rel32-drift {fn_sym}+{call_rel_off:#x}: {own_feat} must fail")
        check(feats.get(other_feat) is True, f"{side} {steam} rel32-drift {fn_sym}+{call_rel_off:#x}: {other_feat} stays green")
        for sib in SIBLING_FEATS:
            check(feats.get(sib) is True, f"{side} {steam} rel32-drift {fn_sym}+{call_rel_off:#x}: sibling {sib} stays green")

    # D. Uniqueness tests: inject duplicate anchor bytes for ItemRegistryDestroy and RecipeRegistryDestroy into .text tail.
    for own_feat, other_feat, sym_name in [
        ("content.item_map", "content.recipe_map", "content/ItemRegistryDestroy"),
        ("content.recipe_map", "content.item_map", "content/RecipeRegistryDestroy"),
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
    args = ap.parse_args()

    srv_full = merged_clean(ROOT / "sigdb/symbols/server.json")
    cli_full = merged_clean(ROOT / "sigdb/symbols/client.json")

    all_feats = ["content.item_map", "content.recipe_map"] + SIBLING_FEATS
    srv_sub = needed(srv_full, all_feats)
    cli_sub = needed(cli_full, all_feats)

    # Confirm zero constant/symbol cross-pollution: every new probe/constant in limits-ids.json belongs solely
    # to content.item_map or content.recipe_map.
    for side_lbl, doc in [("server", srv_full), ("client", cli_full)]:
        for feat_name, probes, consts_d in [
            ("content.item_map", ITEM_NEW_PROBES, ITEM_CONSTS),
            ("content.recipe_map", RECIPE_NEW_PROBES, RECIPE_CONSTS),
        ]:
            for n in list(probes) + list(consts_d):
                users = {f for f, d in doc["features"].items() if n in d.get("symbols", []) + d.get("constants", [])}
                check(users == {feat_name}, f"{side_lbl}: {n} must belong solely to {feat_name}, got {users}")

    seen_srv, seen_cli = 0, 0
    newest_srv, newest_cli = None, None

    for steam, sha in SERVERS.items():
        res = verify_build("server", steam, sha, srv_full, srv_sub)
        if res is None:
            if args.require_all:
                raise SystemExit(f"FAIL server {steam}: executable absent")
            print(f"SKIP server {steam}: executable absent")
            continue
        seen_srv += 1
        newest_srv = (steam, res[0], res[1])

    for steam, sha in CLIENTS.items():
        res = verify_build("client", steam, sha, cli_full, cli_sub)
        if res is None:
            if args.require_all:
                raise SystemExit(f"FAIL client {steam}: executable absent")
            print(f"SKIP client {steam}: executable absent")
            continue
        seen_cli += 1
        newest_cli = (steam, res[0], res[1])

    if newest_srv:
        run_negative_tests("server", newest_srv[0], newest_srv[1], newest_srv[2], srv_sub)
    if newest_cli:
        run_negative_tests("client", newest_cli[0], newest_cli[1], newest_cli[2], cli_sub)

    print(f"limits_4_ids_sigdb_test: PASS ({seen_cli} client(s), {seen_srv} server(s), {checks} checks)")


if __name__ == "__main__":
    main()
