#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""LIMITS.md row 127 (quests.item_knowledge / knowledge.items) static verification across all 7 archived clients
(26404966..27410447) and all 6 archived dedicated servers (26404334..27410843).

Read-only static PE analysis only; no game executable is ever executed. Verifies:
- Exact SHA-256 of every archived client and server executable.
- Feature quests.item_knowledge resolves uniquely on all 13 builds with quests/item_knowledge.init_req == 5000.
- Exact 26-byte ItemKnowledgeMapInitSite sequence:
    45 33 C9                    xor r9d, r9d              (allowGrow = 0)
    48 8D 4F 40                 lea rcx, [rdi+0x40]       (ItemKnowledgeDatabase+0x40)
    41 B8 88 13 00 00           mov r8d, 5000             (initial request = 5,000)
    8B 10                       mov edx, [rax]
    89 57 10                    mov [rdi+0x10], edx
    48 8B 17                    mov rdx, [rdi]            (allocator = ItemKnowledgeDatabase+0)
    E8 <rel32>                  call ItemKnowledgeMapCreate
- Exact allowGrow=1 branch inside ItemKnowledgeMapCreate:
    45 84 FF 74 0A D1 ED 89 6F 50 48 89 37 EB 04 44 89 77 50
  (stores [map+0]=rsi and raises [map+0x50] from 5,000 to buckets/2 = 8,192).
- Negative in-memory mutation tests on newest client (27410447) and newest server (27410843):
  - flipping 45 33 C9 -> 41 B1 01 fails quests/ItemKnowledgeMapInitSite and disables quests.item_knowledge;
  - changing request 5000 -> 5001 changes quests/item_knowledge.init_req away from 5000;
  - spoiling ItemKnowledgeMapCreate allowGrow branch fails @quests/ItemKnowledgeMapCreate.grow;
  - injecting duplicate ItemKnowledgeMapInitSite bytes in .text rejects the symbol as ambiguous.

Usage: item_knowledge_room_sigdb_test.py [--require-all]
"""
import argparse
import hashlib
import os
from pathlib import Path
import struct
import sys

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[4]
sys.path.insert(0, str(ROOT / "tools/sigport"))
from peimg import Image  # noqa: E402
from sides import merged  # noqa: E402
from sigdb_check import Resolver, parse  # noqa: E402

FEATURE = "quests.item_knowledge"
INIT_PREFIX = bytes.fromhex("45 33 C9 48 8D 4F 40 41 B8 88 13 00 00 8B 10 89 57 10 48 8B 17 E8")
GROW_BRANCH = bytes.fromhex("45 84 FF 74 0A D1 ED 89 6F 50 48 89 37 EB 04 44 89 77 50")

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

checks = 0


def check(cond, msg):
    global checks
    checks += 1
    if not cond:
        raise AssertionError(msg)


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        while chunk := f.read(1 << 20):
            h.update(chunk)
    return h.hexdigest()


def find_exe(side: str, build: int, sha: str) -> Path | None:
    cache = Path(os.environ.get("KILN_GAME_EXES_CACHE", Path.home() / ".local/state/kiln/exe-cache"))
    p = cache / f"{sha}.exe"
    if p.is_file():
        return p
    bins = Path(os.environ.get("KILN_BINARIES_DIR", "/mnt/Dongus/kiln-wave/sfi/out/binaries"))
    sub = f"client-{build}/enshrouded.exe" if side == "client" else f"server-{build}/enshrouded_server.exe"
    p = bins / sub
    return p if p.is_file() else None


def needed(doc: dict, features: list[str]) -> dict:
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


def resolve_one(image: Image, doc: dict):
    return Resolver(image, doc).run()


def check_build(side: str, build: int, sha: str, path: Path, doc: dict, run_negatives: bool):
    check(sha256_file(path) == sha, f"{side} {build}: SHA-256 mismatch")
    image = Image(path)
    syms, consts, features = resolve_one(image, doc)
    check(features.get(FEATURE), f"{side} {build}: feature {FEATURE} is OFF")
    check(syms["quests/ItemKnowledgeMapInitSite"]["ok"], f"{side} {build}: InitSite missing")
    check(syms["quests/ItemKnowledgeMapCreate"]["ok"], f"{side} {build}: MapCreate missing")
    check(syms["@quests/ItemKnowledgeMapCreate.grow"]["ok"], f"{side} {build}: MapCreate.grow missing")
    check(consts["quests/item_knowledge.init_req"]["ok"] and consts["quests/item_knowledge.init_req"]["value"] == 5000,
          f"{side} {build}: init_req != 5000")

    site_rva = syms["quests/ItemKnowledgeMapInitSite"]["rva"]
    ctor_rva = syms["quests/ItemKnowledgeMapCreate"]["rva"]
    img = bytes(image.img)
    check(img[site_rva:site_rva + len(INIT_PREFIX)] == INIT_PREFIX, f"{side} {build}: InitSite prefix mismatch")
    rel32 = struct.unpack_from("<i", img, site_rva + 22)[0]
    check(site_rva + 26 + rel32 == ctor_rva, f"{side} {build}: call rel32 does not target ItemKnowledgeMapCreate")

    # Independent uniqueness check across all of .text
    lo, sz = image.sections[".text"]
    text = img[lo:lo + sz]
    check(text.count(INIT_PREFIX) == 1, f"{side} {build}: InitSite prefix is not unique in .text")
    grow_off = img.find(GROW_BRANCH, ctor_rva, ctor_rva + 512)
    check(grow_off != -1, f"{side} {build}: allowGrow branch missing in ItemKnowledgeMapCreate")

    # Verify qualification table lists this exact build + SHA
    qual = doc["features"][FEATURE]["qualification"]
    check(qual["side"] == side and qual["level"] == "static", f"{side} {build}: bad qualification header")
    entry = next((b for b in qual["builds"] if b["steam_build"] == build), None)
    check(entry is not None and entry["exe_sha256"] == sha and entry["constants"]["quests/item_knowledge.init_req"] == 5000,
          f"{side} {build}: missing/mismatched qualification entry")

    neg_tag = ""
    if run_negatives:
        def clone_img():
            c = Image.__new__(Image)
            c.__dict__.update(image.__dict__)
            c.sections = dict(image.sections)
            c.img = bytearray(image.img)
            return c

        # Neg 1: flip 45 33 C9 -> 41 B1 01 (foreign/already-patched allowGrow)
        m1 = clone_img()
        m1.img[site_rva:site_rva + 3] = bytes.fromhex("41 B1 01")
        s1, _, f1 = resolve_one(m1, doc)
        check(not s1["quests/ItemKnowledgeMapInitSite"]["ok"] and not f1[FEATURE],
              f"{side} {build}: neg1 patched grow must disable {FEATURE}")

        # Neg 2: change immediate 5000 -> 5001 (drifted stock request)
        m2 = clone_img()
        m2.img[site_rva + 9:site_rva + 13] = struct.pack("<I", 5001)
        _, c2, _ = resolve_one(m2, doc)
        check(c2["quests/item_knowledge.init_req"]["ok"] and c2["quests/item_knowledge.init_req"]["value"] == 5001,
              f"{side} {build}: neg2 drifted request must be captured as 5001")

        # Neg 3: spoil allowGrow branch inside ItemKnowledgeMapCreate
        m3 = clone_img()
        m3.img[grow_off:grow_off + 3] = b"\x90\x90\x90"
        s3, _, f3 = resolve_one(m3, doc)
        check(not s3["@quests/ItemKnowledgeMapCreate.grow"]["ok"] and not f3[FEATURE],
              f"{side} {build}: neg3 spoiled grow branch must disable {FEATURE}")

        # Neg 4: inject duplicate InitSite in .text -> ambiguity must fail
        m4 = clone_img()
        dup_rva = lo + 0x100 if site_rva >= lo + 0x200 else lo + 0x300
        m4.img[dup_rva:dup_rva + 26] = m4.img[site_rva:site_rva + 26]
        s4, _, f4 = resolve_one(m4, doc)
        check(not s4["quests/ItemKnowledgeMapInitSite"]["ok"] and not f4[FEATURE],
              f"{side} {build}: neg4 duplicate InitSite must disable {FEATURE}")

        neg_tag = " [negatives ok]"

    print(f"PASS {side} {build}: site={site_rva:#x} ctor={ctor_rva:#x} init_req=5000{neg_tag}", flush=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--require-all", action="store_true")
    args = ap.parse_args()

    client_doc = needed(merged(ROOT / "sigdb/symbols/client.json"), [FEATURE])
    server_doc = needed(merged(ROOT / "sigdb/symbols/server.json"), [FEATURE])
    newest_client = max(CLIENTS)
    newest_server = max(SERVERS)

    seen_c = seen_s = 0
    for build, sha in CLIENTS.items():
        p = find_exe("client", build, sha)
        if not p:
            if args.require_all:
                raise SystemExit(f"FAIL client {build}: executable absent")
            print(f"SKIP client {build}: archived executable absent")
            continue
        check_build("client", build, sha, p, client_doc, build == newest_client)
        seen_c += 1

    for build, sha in SERVERS.items():
        p = find_exe("server", build, sha)
        if not p:
            if args.require_all:
                raise SystemExit(f"FAIL server {build}: executable absent")
            print(f"SKIP server {build}: archived executable absent")
            continue
        check_build("server", build, sha, p, server_doc, build == newest_server)
        seen_s += 1

    print(f"item_knowledge_room_sigdb_test: PASS ({seen_c} client(s), {seen_s} server(s), {checks} checks)")


if __name__ == "__main__":
    main()
