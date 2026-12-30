#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""VFX mesh memory (vfx.mesh_room, LIMITS.md row 1) static verification on all 7 archived clients and 6 archived servers.

Read-only static PE analysis only; no executable is ever run. Checks:
- All 7 supported clients (26404966..27410447) resolve vfx.mesh_room uniquely with exact expected RVAs and constants.
- Complete data flow: VfxCreateSystem -> GpuBufferCreate (0x1100000 imm32 at +5, ret -> MeshBufferReturn, store sys+0x618)
  -> MeshStoreInit (0x1100000 imm32 at +4, 0x400 blocks, &sys+0x630, ret -> MeshStoreReturn);
  MeshLoad -> MeshAllocate (&sys+0x630, size=[r15+8], align=1, nonzero -> "out of vfx mesh memory") -> transfer to [sys+0x618].
- vfx/OffsetAllocatorInit is excluded from vfx.mesh_room.
- Independent sweep of .text near VfxCreateSystem confirms exactly two 0x1100000 operands (no third unpatched copy).
- Negative mutation tests on the newest client image in memory:
  1. Mutating either 0x1100000 operand fails qualification (constant mismatch).
  2. Spoiling one reader/probe (@vfx/MeshLoad.alloc or @vfx/MeshLoad.transfer) fails vfx.mesh_room.
  3. Injecting an extra duplicate anchor pattern into fixture bytes causes non-unique resolution and fails vfx.mesh_room.
- All 6 supported dedicated servers (26404334..27410843) are validated explicitly as inactive/absent (no VFX mesh memory
  strings or vfx.mesh_room feature on server).

Usage: mesh_room_sigdb_test.py [--require-all] [--compare-records]
"""
import argparse
import hashlib
import json
from pathlib import Path
import struct
import sys

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[4]
sys.path.insert(0, str(ROOT / "tools/sigport"))
from peimg import Image  # noqa: E402
from sides import merged  # noqa: E402
from sigdb_check import Resolver, parse  # noqa: E402

FEATURE = "vfx.mesh_room"
NEEDLE_MSG = b"out of vfx mesh memory"

# Exact verified RVAs across all 7 archived clients:
# build -> (sha256, VfxCreateSystem, MeshGpuBytesSite, GpuBufferCreate, MeshBufferReturn,
#           MeshStoreBytesSite, MeshStoreInit, MeshStoreReturn, MeshLoad, MeshAllocate, abort_rva)
CLIENTS = {
    26404966: ("ce6fdba63e27744943b695921383a29133285d359e07671f6ca33a47e2147618",
               0x1984c0, 0x198cd6, 0xfd33e0, 0x198d1b, 0x198d53, 0xfd0b40, 0x198d76, 0x1ae020, 0xfc5d30, 0x1ae544),
    26430625: ("5d9ef2f140b8ed49e30dbee655841b89d08baec20f799a1817e171a18a850c77",
               0x198590, 0x198da6, 0xfd34c0, 0x198deb, 0x198e23, 0xfd0c20, 0x198e46, 0x1ae0f0, 0xfc5e10, 0x1ae614),
    27054636: ("9dc2f50dbc4e1734e75bdfc1f76cba141e5013529fa2b6b3f1af04398470253c",
               0x19a940, 0x19b156, 0xff6000, 0x19b19b, 0x19b1d3, 0xff3540, 0x19b1f6, 0x1b03d0, 0xfe87c0, 0x1b08f4),
    27063612: ("20f1d447dffba3f027295ce8923296305b3ca7cd3db7e582c6030b958c306e9d",
               0x19a940, 0x19b156, 0xff6ae0, 0x19b19b, 0x19b1d3, 0xff4020, 0x19b1f6, 0x1b03d0, 0xfe92a0, 0x1b08f4),
    27093864: ("12360f808cd3116e4169269e7f8ffd012cdb37ed38956c8dbfebf3bc0bb4bc33",
               0x19a850, 0x19b066, 0xff7370, 0x19b0ab, 0x19b0e3, 0xff48b0, 0x19b106, 0x1b02e0, 0xfe9b30, 0x1b0804),
    27234833: ("598f0973a2bc5752f0e9ce1f70a5fccbe1387f9b9a0a19100b8aa80dabdf21d6",
               0x19a8a0, 0x19b0b6, 0xff76a0, 0x19b0fb, 0x19b133, 0xff4be0, 0x19b156, 0x1b0330, 0xfe9e60, 0x1b0854),
    27410447: ("189a2b130a91ebcd87a5735c48e54ec6f6e29f8c91db6d49c3fece672add8478",
               0x19a8a0, 0x19b0b6, 0xff7770, 0x19b0fb, 0x19b133, 0xff4cb0, 0x19b156, 0x1b0330, 0xfe9f30, 0x1b0854),
}

# All 6 archived dedicated servers: must explicitly have NO VFX mesh memory site/feature.
SERVERS = {
    26404334: "c5c9fe50c6398d2adedd98923c2d04bf9d9b4af64c1447ac167cdf8f874ff84f",
    26430253: "f0d824be7fcd48ebfe2458ff5c28da26060c2074e3ec1fcac587e5a1d508aeb2",
    27054986: "d6037fd60049a7f4a596f8d5015441e27ffa8d607893ed57231d8cb1c08a3605",
    27094742: "3eda8e4e573afc5cea38620d1cc00edfc9944ccab1dc2a9fe8360dfe7c3ed956",
    27235125: "41bef0566eefafc2c40e44d40d3c95249c718958f11a4677980a063e9fa35ea3",
    27410843: "8fbc801bcbe6645cf0a37f8f98a7d9352e475506bb7118640f55e9037814a427",
}

EXPECTED_CONSTS = {
    "caps/vfx.init_state": 0x2138,
    "vfx/mesh.gpu_bytes": 0x1100000,
    "vfx/mesh.store_bytes": 0x1100000,
    "vfx/mesh.blocks": 0x400,
    "vfx/sys.mesh_buf": 0x618,
    "vfx/sys.mesh_store": 0x630,
    "vfx/mesh_store.base_offset": 0x4a0,
    "vfx/mesh_store.alloc_offset": 0x08,
}

checks = 0


def check(ok, msg):
    global checks
    checks += 1
    if not ok:
        raise AssertionError(msg)


def needed(doc, feature):
    feat = doc["features"][feature]
    names = set(feat.get("symbols", [])) | set(feat.get("constants", []))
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
        "features": {feature: feat},
    }


def find_exe(side, steam, sha):
    cands = [
        Path.home() / f".local/state/kiln/exe-cache/{sha}.exe",
        Path.home() / f"kiln-runner/game-exes/sfi-binaries/{side}-{steam}/" /
        ("enshrouded.exe" if side == "client" else "enshrouded_server.exe"),
    ]
    for p in cands:
        if p.is_file():
            return p
    return None


def called_target(img, ret_rva):
    if img.img[ret_rva - 5] != 0xE8:
        return None
    return ret_rva + struct.unpack_from("<i", img.img, ret_rva - 4)[0]


def match_probe(img, doc, syms, name):
    find = doc["symbols"][name]["find"][0]
    lo, hi = 0, len(img.text)
    if "scope" in find:
        lo = syms[find["scope"]["symbol"]]["rva"] - img.text_va
        hi = min(hi, lo + find["scope"]["size"])
    hits = [m.start() for m in parse(find["pattern"])[0].finditer(img.text, lo, hi)]
    return img.text_va + hits[0] if len(hits) == 1 else None


def verify_client(steam, spec, doc, compare_records):
    (sha, vcs, gpu_site, buf_create, buf_ret, store_site, store_init, store_ret, mesh_load, mesh_alloc, abort_rva) = spec
    path = find_exe("client", steam, sha)
    if path is None:
        return False
    raw = path.read_bytes()
    check(hashlib.sha256(raw).hexdigest() == sha, f"client {steam}: sha256 matches archive")

    img = Image(str(path))
    syms, consts, feats = Resolver(img, doc).run()
    check(feats.get(FEATURE) is True, f"client {steam}: {FEATURE} resolves")

    want_syms = {
        "caps/VfxCreateSystem": vcs,
        "vfx/MeshGpuBytesSite": gpu_site,
        "vfx/GpuBufferCreate": buf_create,
        "vfx/MeshBufferReturn": buf_ret,
        "vfx/MeshStoreBytesSite": store_site,
        "vfx/MeshStoreInit": store_init,
        "vfx/MeshStoreReturn": store_ret,
        "vfx/MeshLoad": mesh_load,
        "vfx/MeshAllocate": mesh_alloc,
    }
    for name, rva in want_syms.items():
        check(syms.get(name, {}).get("ok") and syms[name]["rva"] == rva,
              f"client {steam}: {name} == {rva:#x} (got {syms.get(name)})")

    for name, val in EXPECTED_CONSTS.items():
        check(consts.get(name, {}).get("ok") and consts[name]["value"] == val,
              f"client {steam}: {name} == {val:#x} (got {consts.get(name)})")

    # Verify exact instruction boundaries and paired immediate bytes.
    check(img.img[gpu_site:gpu_site + 9] == bytes.fromhex("48 c7 44 24 78 00 00 10 01"),
          f"client {steam}: MeshGpuBytesSite instruction bytes")
    check(img.img[store_site:store_site + 8] == bytes.fromhex("c7 44 24 7c 00 00 10 01"),
          f"client {steam}: MeshStoreBytesSite instruction bytes")
    check(struct.unpack_from("<I", img.img, gpu_site + 5)[0] == 0x1100000,
          f"client {steam}: gpu_bytes imm32 == 0x1100000")
    check(struct.unpack_from("<I", img.img, store_site + 4)[0] == 0x1100000,
          f"client {steam}: store_bytes imm32 == 0x1100000")

    # Verify call targets & return addresses.
    check(called_target(img, buf_ret) == buf_create, f"client {steam}: MeshBufferReturn calls GpuBufferCreate")
    check(called_target(img, store_ret) == store_init, f"client {steam}: MeshStoreReturn calls MeshStoreInit")

    # Verify MeshLoad error branch reaches "out of vfx mesh memory".
    alloc_probe = match_probe(img, doc, syms, "@vfx/MeshLoad.alloc")
    check(alloc_probe is not None, f"client {steam}: @vfx/MeshLoad.alloc matches uniquely")
    # Locate 0F 85 in the 64 bytes following alloc_probe.
    win = img.img[alloc_probe:alloc_probe + 64]
    jne_off = win.find(b"\x0f\x85")
    check(jne_off >= 0, f"client {steam}: MeshLoad.alloc has JNE to abort")
    jne_target = alloc_probe + jne_off + 6 + struct.unpack_from("<i", img.img, alloc_probe + jne_off + 2)[0]
    check(jne_target == abort_rva, f"client {steam}: MeshLoad failure branch targets {abort_rva:#x} (got {jne_target:#x})")
    # Verify abort site references "out of vfx mesh memory".
    check(img.img[abort_rva:abort_rva + 3] == b"\x48\x8d\x15", f"client {steam}: abort site loads string via LEA RDX, [RIP+disp32]")
    str_rva = abort_rva + 7 + struct.unpack_from("<i", img.img, abort_rva + 3)[0]
    check(img.img[str_rva:str_rva + len(NEEDLE_MSG)] == NEEDLE_MSG, f"client {steam}: abort string is 'out of vfx mesh memory'")

    # Follow MeshStoreInit's own call. Its allocator stores the size and blocks + 2
    # where the state-zero hook checks them. This is independent of the effect data store.
    allocator = called_target(img, store_init + 63)
    check(allocator is not None and img.img[allocator + 35:allocator + 44] ==
          bytes.fromhex("8d 47 02 89 5e 08 89 46 0c"), f"client {steam}: mesh allocator header")
    check(img.img[store_site + 15:store_site + 22] == bytes.fromhex("c7 45 80 00 04 00 00"),
          f"client {steam}: block descriptor write")
    check(match_probe(img, doc, syms, "@vfx/MeshLoad.transfer") is not None,
          f"client {steam}: unique mesh transfer destination")

    # Search all of .text. The other raw matches straddle a disp32 and the following
    # imm16 (0x110) or imm32 (0x110). Fail on any new unaccounted-for occurrence.
    overlaps = [bytes.fromhex(x) for x in (
        "66 c7 85 d4 00 00 00 10 01", "48 81 ad 68 02 00 00 10 01 00 00",
        "48 81 ad 58 02 00 00 10 01 00 00", "48 c7 81 70 07 00 00 10 01 00 00",
        "48 c7 83 70 07 00 00 10 01 00 00")]
    needle = struct.pack("<I", 0x1100000)
    hits = []
    pos = 0
    while (i := img.text.find(needle, pos)) >= 0:
        if not any(img.text.startswith(pattern, i - 5) for pattern in overlaps):
            hits.append(img.text_va + i)
        pos = i + 1
    check(hits == [gpu_site + 5, store_site + 4], f"client {steam}: full .text byte operands {hits}")

    # Check qualification entry in sigdb matches measured constants.
    qbuilds = {b["exe_sha256"]: b for b in doc["features"][FEATURE]["qualification"]["builds"]}
    check(sha in qbuilds and qbuilds[sha]["steam_build"] == steam, f"client {steam}: listed in vfx.mesh_room qualification")
    check(qbuilds[sha]["constants"] == EXPECTED_CONSTS, f"client {steam}: qualification constants match measured values")

    # Optionally compare against the newest committed client build record (record format 2).
    rec_path = ROOT / f"sigdb/builds/client/{sha}.json"
    check(rec_path.is_file(), f"client {steam}: build record exists")
    rec = json.loads(rec_path.read_text(encoding="utf-8"))
    check(rec["steam_build"] == steam, f"client {steam}: build record steam_build matches")
    if compare_records and steam == max(CLIENTS):
        vfx_svc = rec.get("services", {}).get("vfx", {})
        good_levels = {"static", "lab", "seen"}
        check(vfx_svc.get("features", {}).get(FEATURE) in good_levels,
              f"client {steam}: build record lists {FEATURE} resolved")
        for name in want_syms:
            check(vfx_svc.get("symbols", {}).get(name) in good_levels,
                  f"client {steam}: build record lists symbol {name} resolved")
        for name in EXPECTED_CONSTS:
            check(vfx_svc.get("constants", {}).get(name) in good_levels,
                  f"client {steam}: build record lists constant {name} resolved")

    # Negative mutation tests on the newest client image in memory (read-only fixture).
    if steam == max(CLIENTS):
        # 1. Mutate gpu_bytes operand -> resolved constant differs from qualification!
        mut1 = bytearray(img.img)
        struct.pack_into("<I", mut1, gpu_site + 5, 0x1200000)
        img1 = Image.__new__(Image)
        img1.img, img1.text_va = bytes(mut1), img.text_va
        img1.text = img1.img[img.text_va:img.text_va + len(img.text)]
        _, c1, _ = Resolver(img1, doc).run()
        check(c1["vfx/mesh.gpu_bytes"]["value"] != qbuilds[sha]["constants"]["vfx/mesh.gpu_bytes"],
              f"client {steam}: negative mutation (gpu_bytes operand) breaks qualification constant match")

        # 2. Mutate store_bytes operand -> resolved constant differs from qualification!
        mut2 = bytearray(img.img)
        struct.pack_into("<I", mut2, store_site + 4, 0x1200000)
        img2 = Image.__new__(Image)
        img2.img, img2.text_va = bytes(mut2), img.text_va
        img2.text = img2.img[img.text_va:img.text_va + len(img.text)]
        _, c2, _ = Resolver(img2, doc).run()
        check(c2["vfx/mesh.store_bytes"]["value"] != qbuilds[sha]["constants"]["vfx/mesh.store_bytes"],
              f"client {steam}: negative mutation (store_bytes operand) breaks qualification constant match")

        # 3. Spoil one reader (@vfx/MeshLoad.alloc) -> feature resolves False!
        mut3 = bytearray(img.img)
        mut3[alloc_probe] = 0x90
        img3 = Image.__new__(Image)
        img3.img, img3.text_va = bytes(mut3), img.text_va
        img3.text = img3.img[img.text_va:img.text_va + len(img.text)]
        _, _, f3 = Resolver(img3, doc).run()
        check(f3.get(FEATURE) is False, f"client {steam}: negative mutation (spoiled reader) disables {FEATURE}")

        # 4. Inject a duplicate MeshStoreInit prologue (80 bytes > 70-byte pattern) into .text ->
        #    non-unique anchor loses its min_votes=2 captures and disables the feature!
        mut4 = bytearray(img.img)
        dup_rva = img.text_va + 0x1000
        check(abs(dup_rva - store_init) > 0x10000 and abs(dup_rva - vcs) > 0x10000 and abs(dup_rva - mesh_load) > 0x10000,
              f"client {steam}: duplicate anchor injection address is disjoint from VFX functions")
        mut4[dup_rva:dup_rva + 80] = img.img[store_init:store_init + 80]
        img4 = Image.__new__(Image)
        img4.img, img4.text_va = bytes(mut4), img.text_va
        img4.text = img4.img[img.text_va:img.text_va + len(img.text)]
        _, _, f4 = Resolver(img4, doc).run()
        check(f4.get(FEATURE) is False, f"client {steam}: negative mutation (duplicate MeshStoreInit anchor) disables {FEATURE}")

        # 5. Inject a duplicate MeshLoad prologue (64 bytes > 55-byte pattern) into .text ->
        #    non-unique MeshLoad anchor directly disables the feature!
        mut5 = bytearray(img.img)
        mut5[dup_rva:dup_rva + 64] = img.img[mesh_load:mesh_load + 64]
        img5 = Image.__new__(Image)
        img5.img, img5.text_va = bytes(mut5), img.text_va
        img5.text = img5.img[img.text_va:img.text_va + len(img.text)]
        _, _, f5 = Resolver(img5, doc).run()
        check(f5.get(FEATURE) is False, f"client {steam}: negative mutation (duplicate MeshLoad anchor) disables {FEATURE}")

    print(f"PASS mesh_room client {steam}: all symbols, constants, data flow, and bounds verified", flush=True)
    return True


def verify_server(steam, sha, server_doc):
    path = find_exe("server", steam, sha)
    if path is None:
        return False
    raw = path.read_bytes()
    check(hashlib.sha256(raw).hexdigest() == sha, f"server {steam}: sha256 matches archive")
    check(NEEDLE_MSG not in raw, f"server {steam}: dedicated server has no 'out of vfx mesh memory'")
    check(FEATURE not in server_doc.get("features", {}), f"server {steam}: {FEATURE} is client-only (absent from server sigdb)")
    rec_path = ROOT / f"sigdb/builds/server/{sha}.json"
    check(rec_path.is_file(), f"server {steam}: build record exists")
    rec = json.loads(rec_path.read_text(encoding="utf-8"))
    check(rec["steam_build"] == steam and FEATURE not in rec.get("services", {}).get("vfx", {}).get("features", {}),
          f"server {steam}: build record confirms {FEATURE} inactive on server")
    print(f"PASS mesh_room server {steam}: verified inactive (dedicated server has no VFX mesh store)", flush=True)
    return True


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--require-all", action="store_true", help="Fail if any of the 7 clients or 6 servers is missing")
    ap.add_argument("--compare-records", action="store_true", help="Also assert refreshed build records contain vfx.mesh_room")
    args = ap.parse_args()

    full_client = merged(str(ROOT / "sigdb/symbols/client.json"))
    full_server = merged(str(ROOT / "sigdb/symbols/server.json"))

    # Verify vfx/OffsetAllocatorInit is explicitly excluded from vfx.mesh_room (PLAN-1 1b).
    feat_syms = set(full_client["features"][FEATURE].get("symbols", []))
    check("vfx/OffsetAllocatorInit" not in feat_syms, "vfx/OffsetAllocatorInit must be excluded from vfx.mesh_room")
    doc = needed(full_client, FEATURE)
    check("vfx/OffsetAllocatorInit" not in doc["symbols"], "vfx/OffsetAllocatorInit must not be required by vfx.mesh_room")

    seen_clients, seen_servers = [], []
    missing_clients, missing_servers = [], []

    for steam, spec in sorted(CLIENTS.items()):
        if verify_client(steam, spec, doc, args.compare_records):
            seen_clients.append(steam)
        else:
            missing_clients.append(steam)

    for steam, sha in sorted(SERVERS.items()):
        if verify_server(steam, sha, full_server):
            seen_servers.append(steam)
        else:
            missing_servers.append(steam)

    if args.require_all:
        check(len(seen_clients) == 7 and not missing_clients, f"missing clients: {missing_clients}")
        check(len(seen_servers) == 6 and not missing_servers, f"missing servers: {missing_servers}")
    elif not seen_clients and not seen_servers:
        print("mesh_room_sigdb_test: no archived executables here; static definition checks passed")
        return 0

    print(f"mesh_room_sigdb_test: {checks} checks passed across {len(seen_clients)}/7 clients and {len(seen_servers)}/6 servers", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
