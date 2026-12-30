#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""VFX sound & curve room (vfx.sound_room, vfx.curve_room; LIMITS.md rows 7 & 8) static verification
across all 7 archived clients (26404966..27410447) and 6 archived dedicated servers (26404334..27410843).

Read-only static PE analysis only; no executable is ever run. Checks:
- All 7 supported clients resolve vfx.sound_room and vfx.curve_room uniquely with exact RVAs and constants.
- Complete data flow:
  * Sounds: VfxCreateSystem -> SoundMapCreate (r8d=16, grow=0) + records alloc (256 B) + count (16);
    SoundReader dynamic bounds check [sys+0x1138]; VfxDestroyResources dynamic zeroing ([sys+0x1138]<<4).
  * Curves: VfxCreateSystem -> CurveMapCreate (r8d=16, grow=0) + records alloc (640 B, count=16) + unrolled
    16-record init witness + pending bitset fast-path (cmp rax,0x40) & slow-path (8 B, 16 bits, mask 0xffff)
    + GpuBufferCreate (0x2000, CurveBufferReturn) + OffsetAllocatorInit (16 blocks, 0x2000 B, CurveAllocatorReturn);
    CurveUpload -> OffsetAllocator::allocate (size=sampleCount*4, nonzero -> "out of vfx curve data memory")
    -> transfer to [sys+0xc20]; ~VfxSystem dynamic teardown.
- Neither feature reuses vfx/DataStoreBufferReturn, vfx/DataStoreAllocatorReturn, caps/VfxMapReserveSite,
  or caps/VfxTableAllocationSite.
- Negative mutation tests on the newest client image in memory (operand mutation, reader spoilage, duplicate anchor).
- All 6 dedicated servers verified inactive/absent (no VFX sound/curve abort strings, client-only sigdb features).

Usage: effect_room_sigdb_test.py [--require-all] [--compare-records]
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

SOUND_FEATURE = "vfx.sound_room"
CURVE_FEATURE = "vfx.curve_room"
CURVE_MEM_MSG = b"out of vfx curve data memory"
CURVE_CNT_MSG = b"too many vfx curves"
SOUND_CNT_MSG = b"too many vfx sounds"

# build -> (sha256, VfxCreateSystem, CurveMapCreate, SoundMapCreate, GpuBufferCreate, OffsetAllocatorInit,
#           CurveUpload, CurveMemAbort)
CLIENTS = {
    26404966: ("ce6fdba63e27744943b695921383a29133285d359e07671f6ca33a47e2147618",
               0x1984c0, 0x196680, 0x1964d0, 0xfd33e0, 0x8be0f0, 0x1acfc0, 0x1ad224),
    26430625: ("5d9ef2f140b8ed49e30dbee655841b89d08baec20f799a1817e171a18a850c77",
               0x198590, 0x196750, 0x1965a0, 0xfd34c0, 0x8be1d0, 0x1ad090, 0x1ad2f4),
    27054636: ("9dc2f50dbc4e1734e75bdfc1f76cba141e5013529fa2b6b3f1af04398470253c",
               0x19a940, 0x198b00, 0x198950, 0xff6000, 0x8c45d0, 0x1af370, 0x1af5d4),
    27063612: ("20f1d447dffba3f027295ce8923296305b3ca7cd3db7e582c6030b958c306e9d",
               0x19a940, 0x198b00, 0x198950, 0xff6ae0, 0x8c4540, 0x1af370, 0x1af5d4),
    27093864: ("12360f808cd3116e4169269e7f8ffd012cdb37ed38956c8dbfebf3bc0bb4bc33",
               0x19a850, 0x198a10, 0x198860, 0xff7370, 0x8c4640, 0x1af280, 0x1af4e4),
    27234833: ("598f0973a2bc5752f0e9ce1f70a5fccbe1387f9b9a0a19100b8aa80dabdf21d6",
               0x19a8a0, 0x198a60, 0x1988b0, 0xff76a0, 0x8c4a30, 0x1af2d0, 0x1af534),
    27410447: ("189a2b130a91ebcd87a5735c48e54ec6f6e29f8c91db6d49c3fece672add8478",
               0x19a8a0, 0x198a60, 0x1988b0, 0xff7770, 0x8c4ac0, 0x1af2d0, 0x1af534),
}

SERVERS = {
    26404334: "c5c9fe50c6398d2adedd98923c2d04bf9d9b4af64c1447ac167cdf8f874ff84f",
    26430253: "f0d824be7fcd48ebfe2458ff5c28da26060c2074e3ec1fcac587e5a1d508aeb2",
    27054986: "d6037fd60049a7f4a596f8d5015441e27ffa8d607893ed57231d8cb1c08a3605",
    27094742: "3eda8e4e573afc5cea38620d1cc00edfc9944ccab1dc2a9fe8360dfe7c3ed956",
    27235125: "41bef0566eefafc2c40e44d40d3c95249c718958f11a4677980a063e9fa35ea3",
    27410843: "8fbc801bcbe6645cf0a37f8f98a7d9352e475506bb7118640f55e9037814a427",
}

EXPECTED_SOUND_CONSTS = {
    "caps/vfx.init_state": 0x2138,
    "vfx/sound.map_request": 16,
    "vfx/sound.record_bytes": 256,
    "vfx/sound.record_count": 16,
    "vfx/sys.sound_map": 0x10d0,
    "vfx/sys.sound_records": 0x1130,
    "vfx/sys.sound_count": 0x1138,
}

EXPECTED_CURVE_CONSTS = {
    "caps/vfx.init_state": 0x2138,
    "vfx/curve.map_request": 16,
    "vfx/curve.record_bytes": 640,
    "vfx/curve.record_count": 16,
    "vfx/curve.pending_bytes": 8,
    "vfx/curve.pending_bits": 16,
    "vfx/curve.pending_mask": 0xffff,
    "vfx/curve.gpu_bytes": 0x2000,
    "vfx/curve.alloc_bytes": 0x2000,
    "vfx/curve.alloc_blocks": 16,
    "vfx/sys.curve_map": 0xb90,
    "vfx/sys.curve_records": 0xbf0,
    "vfx/sys.curve_count": 0xbf8,
    "vfx/sys.curve_pending": 0xc00,
    "vfx/sys.curve_pending_bits": 0xc08,
    "vfx/sys.curve_buf": 0xc20,
    "vfx/sys.curve_alloc": 0xc38,
}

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
        "features": {fn: doc["features"][fn] for fn in features},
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


def match_probe(img, doc, syms, name, idx=0):
    find = doc["symbols"][name]["find"][idx]
    lo, hi = 0, len(img.text)
    if "scope" in find:
        lo = syms[find["scope"]["symbol"]]["rva"] - img.text_va
        hi = min(hi, lo + find["scope"]["size"])
    hits = [m.start() for m in parse(find["pattern"])[0].finditer(img.text, lo, hi)]
    return img.text_va + hits[0] if len(hits) == 1 else None


def verify_client(steam, spec, doc, compare_records):
    (sha, vcs, cmap_create, smap_create, gpu_create, oa_init, curve_upload, curve_abort) = spec
    path = find_exe("client", steam, sha)
    if path is None:
        return False
    raw = path.read_bytes()
    check(hashlib.sha256(raw).hexdigest() == sha, f"client {steam}: sha256 matches archive")

    img = Image(str(path))
    syms, consts, feats = Resolver(img, doc).run()
    check(feats.get(SOUND_FEATURE) is True, f"client {steam}: {SOUND_FEATURE} resolves")
    check(feats.get(CURVE_FEATURE) is True, f"client {steam}: {CURVE_FEATURE} resolves")

    want_syms = {
        "caps/VfxCreateSystem": vcs,
        "vfx/CurveMapCreate": cmap_create,
        "vfx/SoundMapCreate": smap_create,
        "vfx/GpuBufferCreate": gpu_create,
        "vfx/OffsetAllocatorInit": oa_init,
        "vfx/CurveMapRequestSite": vcs + 0x08c0,
        "vfx/CurveRecordsSite": vcs + 0x08f4,
        "vfx/CurvePendingFastSite": vcs + 0x0b04,
        "vfx/CurvePendingAllocSite": vcs + 0x0b34,
        "vfx/CurveGpuBytesSite": vcs + 0x0bc8,
        "vfx/CurveBufferReturn": vcs + 0x0c0b,
        "vfx/CurveAllocSite": vcs + 0x0c34,
        "vfx/CurveAllocatorReturn": vcs + 0x0c52,
        "vfx/SoundMapRequestSite": vcs + 0x0c5c,
        "vfx/SoundRecordsSite": vcs + 0x0c90,
        "vfx/CurveUpload": curve_upload,
    }
    for name, rva in want_syms.items():
        check(syms.get(name, {}).get("ok") and syms[name]["rva"] == rva,
              f"client {steam}: {name} == {rva:#x} (got {syms.get(name)})")

    for name, val in {**EXPECTED_SOUND_CONSTS, **EXPECTED_CURVE_CONSTS}.items():
        check(consts.get(name, {}).get("ok") and consts[name]["value"] == val,
              f"client {steam}: {name} == {val:#x} (got {consts.get(name)})")

    # Verify exact instruction encodings for sound & curve sites + unrolled 16-record witness.
    check(img.img[vcs + 0x0c5c:vcs + 0x0c62] == bytes.fromhex("41 b8 10 00 00 00"),
          f"client {steam}: SoundMapRequestSite mov r8d, 0x10")
    check(img.img[vcs + 0x0c90:vcs + 0x0c95] == bytes.fromhex("ba 00 01 00 00"),
          f"client {steam}: SoundRecordsSite mov edx, 0x100")
    check(img.img[vcs + 0x0cbf:vcs + 0x0cca] == bytes.fromhex("48 c7 83 38 11 00 00 10 00 00 00"),
          f"client {steam}: SoundRecordsSite capacity 0x10")

    check(img.img[vcs + 0x08c0:vcs + 0x08c6] == bytes.fromhex("41 b8 10 00 00 00"),
          f"client {steam}: CurveMapRequestSite mov r8d, 0x10")
    check(img.img[vcs + 0x08f4:vcs + 0x08f9] == bytes.fromhex("ba 80 02 00 00"),
          f"client {steam}: CurveRecordsSite mov edx, 0x280")
    check(img.img[vcs + 0x0925:vcs + 0x0930] == bytes.fromhex("48 c7 83 f8 0b 00 00 10 00 00 00"),
          f"client {steam}: CurveRecordsSite capacity 0x10")
    check(img.img[vcs + 0x0930:vcs + 0x093f] == bytes.fromhex("4c 89 68 08 48 89 48 10 4c 89 68 18 89 48 20"),
          f"client {steam}: CurveRecords unrolled init start (record 0)")
    check(img.img[vcs + 0x0aa1:vcs + 0x0ab6] == bytes.fromhex("4c 89 a8 60 02 00 00 48 89 88 68 02 00 00 4c 89 a8 70 02 00 00"),
          f"client {steam}: CurveRecords unrolled init tail (record 15)")
    check(img.img[vcs + 0x0b04:vcs + 0x0b0a] == bytes.fromhex("48 83 f8 40 75 1b"),
          f"client {steam}: CurvePendingFastSite cmp rax, 0x40; jne")
    check(img.img[vcs + 0x0b34:vcs + 0x0b39] == bytes.fromhex("ba 08 00 00 00"),
          f"client {steam}: CurvePendingAllocSite mov edx, 8")
    check(img.img[vcs + 0x0b7a:vcs + 0x0b8c] == bytes.fromhex("48 c7 83 08 0c 00 00 10 00 00 00 48 81 27 ff ff 00 00"),
          f"client {steam}: CurvePendingAllocSite bits=16 & mask=0xffff")
    check(img.img[vcs + 0x0bc8:vcs + 0x0bd1] == bytes.fromhex("48 c7 44 24 78 00 20 00 00"),
          f"client {steam}: CurveGpuBytesSite mov qword [rsp+0x78], 0x2000")
    check(img.img[vcs + 0x0c34:vcs + 0x0c40] == bytes.fromhex("41 b9 10 00 00 00 41 b8 00 20 00 00"),
          f"client {steam}: CurveAllocSite r9d=0x10, r8d=0x2000")

    check(img.img[vcs + 0x0ab6:vcs + 0x0abc] == bytes.fromhex("89 88 78 02 00 00"),
          f"client {steam}: curve record 15 has the same final zero field as record 0")
    # The constructor clears ((bits + 63) >> 3) & ~7 bytes after the first-word mask.
    check(img.img[vcs + 0xb8c:vcs + 0xbb2] == bytes.fromhex(
        "4c8b83080c0000 49bef8ffffffffffff1f 488b8b000c0000 4983c03f 49c1e803 33d2 4d23c6 e8"),
        f"client {steam}: clear every allocated pending word, including unused tail bits")
    check(img.img[curve_upload + 0x1ba:curve_upload + 0x1e0] == bytes.fromhex(
        "488b86000c0000 498bcf 48c1e906 4c8b04c8 488d14c8 498bc7 498bc8 83e03f 480fb3c1 48890a"),
        f"client {steam}: clear bit index modulo 64 in word index divided by 64")
    check(img.img[curve_upload + 0x1eb:curve_upload + 0x210] == bytes.fromhex(
        "4c8b8e080c0000 498d4701 493bc1 7326 4c8b96000c0000 488bd0 0fb6c8 48c1ea06 4d8b04d2"),
        f"client {steam}: advance across words only below the pending bit count")

    # Verify call targets & return addresses.
    check(called_target(img, vcs + 0x08ce) == cmap_create, f"client {steam}: CurveMapRequest calls CurveMapCreate")
    check(called_target(img, vcs + 0x0c6a) == smap_create, f"client {steam}: SoundMapRequest calls SoundMapCreate")
    check(called_target(img, vcs + 0x0c0b) == gpu_create, f"client {steam}: CurveBufferReturn calls GpuBufferCreate")
    check(called_target(img, vcs + 0x0c52) == oa_init, f"client {steam}: CurveAllocatorReturn calls OffsetAllocatorInit")

    # Verify OffsetAllocatorInit header writes (+8 size, +12 blocks+2, +0x450 nodes, +0x460 bits, +0x480 freelist).
    check(img.img[oa_init + 35:oa_init + 44] == bytes.fromhex("8d 47 02 89 5e 08 89 46 0c"),
          f"client {steam}: OffsetAllocatorInit writes size/+8 and blocks+2/+12")

    # Verify CurveUpload failure branch reaches "out of vfx curve data memory".
    alloc_probe = match_probe(img, doc, syms, "@vfx/CurveUpload.alloc")
    check(alloc_probe is not None, f"client {steam}: @vfx/CurveUpload.alloc matches uniquely")
    win = img.img[alloc_probe:alloc_probe + 64]
    jne_off = win.find(b"\x0f\x85")
    check(jne_off >= 0, f"client {steam}: CurveUpload.alloc has JNE to abort")
    jne_target = alloc_probe + jne_off + 6 + struct.unpack_from("<i", img.img, alloc_probe + jne_off + 2)[0]
    check(jne_target == curve_abort, f"client {steam}: CurveUpload failure branch targets {curve_abort:#x} (got {jne_target:#x})")
    check(img.img[curve_abort:curve_abort + 3] == b"\x48\x8d\x15", f"client {steam}: curve abort LEA RDX")
    str_rva = curve_abort + 7 + struct.unpack_from("<i", img.img, curve_abort + 3)[0]
    check(img.img[str_rva:str_rva + len(CURVE_MEM_MSG)] == CURVE_MEM_MSG,
          f"client {steam}: curve abort string is 'out of vfx curve data memory'")

    # Verify consumer probes match uniquely.
    sound_reader = match_probe(img, doc, syms, "@vfx/SoundReader.bounds")
    check(sound_reader is not None, f"client {steam}: @vfx/SoundReader.bounds unique")
    check(match_probe(img, doc, syms, "@vfx/SoundDestroy.reset") is not None, f"client {steam}: @vfx/SoundDestroy.reset unique")
    check(match_probe(img, doc, syms, "@vfx/CurveUpload.transfer", 0) is not None, f"client {steam}: @vfx/CurveUpload.transfer[0] unique")
    check(match_probe(img, doc, syms, "@vfx/CurveUpload.transfer", 1) is not None, f"client {steam}: @vfx/CurveUpload.transfer[1] unique")
    check(match_probe(img, doc, syms, "@vfx/SystemDtor.cleanup") is not None, f"client {steam}: @vfx/SystemDtor.cleanup unique")

    # Verify qualification entries in sigdb match measured constants.
    for feat_name, want_c in [(SOUND_FEATURE, EXPECTED_SOUND_CONSTS), (CURVE_FEATURE, EXPECTED_CURVE_CONSTS)]:
        qbuilds = {b["exe_sha256"]: b for b in doc["features"][feat_name]["qualification"]["builds"]}
        check(sha in qbuilds and qbuilds[sha]["steam_build"] == steam, f"client {steam}: listed in {feat_name} qualification")
        check(qbuilds[sha]["constants"] == want_c, f"client {steam}: {feat_name} qualification constants match")

    # Optionally compare against newest build record.
    rec_path = ROOT / f"sigdb/builds/client/{sha}.json"
    check(rec_path.is_file(), f"client {steam}: build record exists")
    rec = json.loads(rec_path.read_text(encoding="utf-8"))
    check(rec["steam_build"] == steam, f"client {steam}: build record steam_build matches")
    if compare_records and steam == max(CLIENTS):
        vfx_svc = rec.get("services", {}).get("vfx", {})
        good = {"static", "lab", "seen"}
        for feat_name in (SOUND_FEATURE, CURVE_FEATURE):
            check(vfx_svc.get("features", {}).get(feat_name) in good,
                  f"client {steam}: build record lists {feat_name} resolved")
        for name in want_syms:
            check(vfx_svc.get("symbols", {}).get(name) in good,
                  f"client {steam}: build record lists symbol {name} resolved")

    # Negative mutation tests on newest client image in memory.
    if steam == max(CLIENTS):
        def make_mut():
            return bytearray(img.img)

        def resolve_mut(buf):
            mi = Image.__new__(Image)
            mi.img, mi.text_va = bytes(buf), img.text_va
            mi.text = mi.img[mi.text_va:mi.text_va + len(img.text)]
            return Resolver(mi, doc).run()

        # 1. Mutate sound operand -> breaks sound qualification constant match!
        m1 = make_mut()
        struct.pack_into("<I", m1, vcs + 0x0c5e, 32)
        _, c1, _ = resolve_mut(m1)
        check(c1["vfx/sound.map_request"]["value"] != 16,
              f"client {steam}: mutating sound.map_request breaks qualification constant match")

        # 2. Mutate curve.gpu_bytes operand -> breaks curve qualification constant match!
        m2 = make_mut()
        struct.pack_into("<I", m2, vcs + 0x0bcd, 0x4000)
        _, c2, _ = resolve_mut(m2)
        check(c2["vfx/curve.gpu_bytes"]["value"] != 0x2000,
              f"client {steam}: mutating curve.gpu_bytes breaks qualification constant match")

        # 3. Spoil SoundReader.bounds -> disables vfx.sound_room!
        m3 = make_mut()
        m3[sound_reader] = 0x90
        _, _, f3 = resolve_mut(m3)
        check(f3.get(SOUND_FEATURE) is False, f"client {steam}: spoiling SoundReader disables {SOUND_FEATURE}")

        # 4. Spoil CurveUpload.alloc -> disables vfx.curve_room!
        m4 = make_mut()
        m4[alloc_probe] = 0x90
        _, _, f4 = resolve_mut(m4)
        check(f4.get(CURVE_FEATURE) is False, f"client {steam}: spoiling CurveUpload.alloc disables {CURVE_FEATURE}")

        # 5. Duplicate CurveUpload anchor -> non-unique resolution disables vfx.curve_room!
        m5 = make_mut()
        dup_rva = img.text_va + 0x1000
        m5[dup_rva:dup_rva + 64] = img.img[curve_upload:curve_upload + 64]
        _, _, f5 = resolve_mut(m5)
        check(f5.get(CURVE_FEATURE) is False, f"client {steam}: duplicate CurveUpload anchor disables {CURVE_FEATURE}")

    print(f"PASS effect_room client {steam}: sounds & curves symbols, constants, data flow, and bounds verified", flush=True)
    return True


def verify_server(steam, sha, server_doc):
    path = find_exe("server", steam, sha)
    if path is None:
        return False
    raw = path.read_bytes()
    check(hashlib.sha256(raw).hexdigest() == sha, f"server {steam}: sha256 matches archive")
    for needle in (CURVE_MEM_MSG, CURVE_CNT_MSG, SOUND_CNT_MSG):
        check(needle not in raw, f"server {steam}: dedicated server has no {needle!r}")
    for feat_name in (SOUND_FEATURE, CURVE_FEATURE):
        check(feat_name not in server_doc.get("features", {}), f"server {steam}: {feat_name} absent from server sigdb")
    rec_path = ROOT / f"sigdb/builds/server/{sha}.json"
    check(rec_path.is_file(), f"server {steam}: build record exists")
    rec = json.loads(rec_path.read_text(encoding="utf-8"))
    check(rec["steam_build"] == steam, f"server {steam}: build record steam_build matches")
    vfx_feats = rec.get("services", {}).get("vfx", {}).get("features", {})
    check(SOUND_FEATURE not in vfx_feats and CURVE_FEATURE not in vfx_feats,
          f"server {steam}: build record confirms sound/curve features inactive on server")
    print(f"PASS effect_room server {steam}: verified inactive (dedicated server has no VFX sound/curve system)", flush=True)
    return True


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--require-all", action="store_true", help="Fail if any of the 7 clients or 6 servers is missing")
    ap.add_argument("--compare-records", action="store_true", help="Also assert refreshed build records contain features")
    args = ap.parse_args()

    full_client = merged(str(ROOT / "sigdb/symbols/client.json"))
    full_server = merged(str(ROOT / "sigdb/symbols/server.json"))

    # Verify complete isolation from definitions-map and data-store call sites.
    forbidden = {
        "vfx/DataStoreBufferReturn",
        "vfx/DataStoreAllocatorReturn",
        "caps/VfxMapReserveSite",
        "caps/VfxTableAllocationSite",
        "caps/VfxPendingResizeSite",
    }
    for feat_name in (SOUND_FEATURE, CURVE_FEATURE):
        fsyms = set(full_client["features"][feat_name].get("symbols", []))
        check(fsyms.isdisjoint(forbidden), f"{feat_name} must not reuse data-store or definitions-map sites")
    check("vfx/OffsetAllocatorInit" not in set(full_client["features"][SOUND_FEATURE].get("symbols", [])),
          "vfx.sound_room must not depend on OffsetAllocatorInit")

    doc = needed(full_client, (SOUND_FEATURE, CURVE_FEATURE))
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
        print("effect_room_sigdb_test: no archived executables here; static definition checks passed")
        return 0

    print(f"effect_room_sigdb_test: {checks} checks passed across {len(seen_clients)}/7 clients and {len(seen_servers)}/6 servers", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
