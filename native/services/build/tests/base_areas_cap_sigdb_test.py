#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Read-only guard for PlayerBasesSystem's 16-zone cap (row 94 safety invariant).

PlayerBasesSystem stores 16 base-area records of 0x130 bytes at +0x30..+0x132f, immediately followed by the collected
base-zone array at +0x1330 (SmallDynamicArray<AABB32, 16>). BaseAreaSeed increments area_count (+0x24) without a
capacity check, so reaching a 17th seed would write at +0x30 + 16 * 0x130 = +0x1330 over the zone array.

Across all supported Enshrouded builds (7 clients, 6 servers), the game already prevents a 17th area from ever being
seeded—even when Kiln (limits.maxAltars, balance.altarsPerFlameLevel, build/regions fallback) or a mod places >16
Flame Altars or base zones in ECS (ecs+0x15fa278, inline capacity 255):
  1. PlayerBasesSystem's leaf constructor initializes +0x1330 with data = &inline[0] (+0x1360), count (+0x1338) = 0,
     capacity (+0x1340) = 16, grow (+0x1348) = SmallDynamicArray<AABB32, 16>::grow, and tagged allocator (+0x1350) = 0
     (null allocator, growable bit 0 clear). Its four callers (Alloc/Create Client/Server) never touch +0x1330..+0x1358.
  2. Within PlayerBasesSystem's translation unit, +0x1340 is written only once (0x10 in the constructor) and +0x1350 is
     written only to 0 (the constructor and four teardown paths that first call resize(&zones, 0, 0)).
  3. SmallDynamicArray<AABB32, 16>::grow tail-jumps to resize, which checks ([this+0x20] & ~1) == 0 and on allowFail=1
     returns false cleanly (xor al, al) without trapping or mutating data, count, or capacity.
  4. BaseGroupBuild zeroes area_count (+0x24) and zones.count (+0x1338), then calls BaseGroupCollect -> CollectInner.
     CollectInner checks count + 1 > capacity before writing and calls grow with allowFail = 1 (r8b = 1); on false it
     returns false at once with count == 16 intact.
  5. BaseGroupBuild returns on count == 0, seeds zone 0, forms remaining mask edi = ((1u << count) - 1) & ~1u (at most
     15 bits for count <= 16), and every loop step strictly lowers popcnt(edi) via either merge (no seed) or one seed
     (BaseAreaSeed, whose only two call sites in the entire image are inside BaseGroupBuild). Hence area_count <=
     zones.count <= 16 and BaseAreaSeed never writes at +0x1330.

This test keeps that invariant locked on every pinned build (with in-memory mutation checks, a static source check on
Kiln's own services, and a canary-checked grouping simulation for 0..255 zones). If a future game build gives +0x1330
an allocator or raises its capacity without widening the 16-slot area array and masks (Batch 4), this test fails.

  python3 -I base_areas_cap_sigdb_test.py [--require-all] [--cache DIR] [--binaries-dir DIR]
"""
import argparse
import copy
import json
import os
from pathlib import Path
import re
import struct
import sys

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[4]
sys.path.insert(0, str(ROOT / "tools/sigport"))
from peimg import Image  # noqa: E402
from sides import compose  # noqa: E402
from sigdb_check import Resolver  # noqa: E402

# Pinned supported builds (7 clients, 6 servers) and verified RVAs:
# (exe_sha256, ctor, build, cnt_load, seed, area_cnt_load, grow, resize, collect, collect_inner)
PINNED = {
    "client": {
        26404966: (
            "ce6fdba63e27744943b695921383a29133285d359e07671f6ca33a47e2147618",
            0x46D0B0, 0x46DCC0, 0x46DDDD, 0x46EA50, 0x46EA68, 0xFF090, 0x111370, 0x9BBEC0, 0x971980,
        ),
        26430625: (
            "5d9ef2f140b8ed49e30dbee655841b89d08baec20f799a1817e171a18a850c77",
            0x46D190, 0x46DDA0, 0x46DEBD, 0x46EB30, 0x46EB48, 0xFF160, 0x111440, 0x9BBFA0, 0x971A60,
        ),
        27054636: (
            "9dc2f50dbc4e1734e75bdfc1f76cba141e5013529fa2b6b3f1af04398470253c",
            0x472D60, 0x473970, 0x473A8D, 0x474700, 0x474718, 0x100980, 0x112BC0, 0x9C26E0, 0x9781C0,
        ),
        27063612: (
            "20f1d447dffba3f027295ce8923296305b3ca7cd3db7e582c6030b958c306e9d",
            0x472D60, 0x473970, 0x473A8D, 0x474700, 0x474718, 0x100980, 0x112BC0, 0x9C2650, 0x978130,
        ),
        27093864: (
            "12360f808cd3116e4169269e7f8ffd012cdb37ed38956c8dbfebf3bc0bb4bc33",
            0x472E90, 0x473AA0, 0x473BBD, 0x474830, 0x474848, 0x100870, 0x112AB0, 0x9C2990, 0x978280,
        ),
        27234833: (
            "598f0973a2bc5752f0e9ce1f70a5fccbe1387f9b9a0a19100b8aa80dabdf21d6",
            0x473540, 0x474150, 0x47426D, 0x474EE0, 0x474EF8, 0x1008C0, 0x112B00, 0x9C2CF0, 0x9785E0,
        ),
        27410447: (
            "189a2b130a91ebcd87a5735c48e54ec6f6e29f8c91db6d49c3fece672add8478",
            0x473540, 0x474150, 0x47426D, 0x474EE0, 0x474EF8, 0x1008C0, 0x112B00, 0x9C2DC0, 0x9786B0,
        ),
    },
    "server": {
        26404334: (
            "c5c9fe50c6398d2adedd98923c2d04bf9d9b4af64c1447ac167cdf8f874ff84f",
            0x205900, 0x206510, 0x20662D, 0x2072E0, 0x2072F8, 0xAD820, 0xBA230, 0x657E30, 0x60D8F0,
        ),
        26430253: (
            "f0d824be7fcd48ebfe2458ff5c28da26060c2074e3ec1fcac587e5a1d508aeb2",
            0x205900, 0x206510, 0x20662D, 0x2072E0, 0x2072F8, 0xAD820, 0xBA230, 0x657E30, 0x60D8F0,
        ),
        27054986: (
            "d6037fd60049a7f4a596f8d5015441e27ffa8d607893ed57231d8cb1c08a3605",
            0x209470, 0x20A080, 0x20A19D, 0x20AE50, 0x20AE68, 0xAF1E0, 0xBBBD0, 0x65BA40, 0x611520,
        ),
        27094742: (
            "3eda8e4e573afc5cea38620d1cc00edfc9944ccab1dc2a9fe8360dfe7c3ed956",
            0x209470, 0x20A080, 0x20A19D, 0x20AE50, 0x20AE68, 0xAF1E0, 0xBBBD0, 0x65BBE0, 0x6114D0,
        ),
        27235125: (
            "41bef0566eefafc2c40e44d40d3c95249c718958f11a4677980a063e9fa35ea3",
            0x209460, 0x20A070, 0x20A18D, 0x20AE40, 0x20AE58, 0xAF1D0, 0xBBBC0, 0x65BB60, 0x611450,
        ),
        27410843: (
            "8fbc801bcbe6645cf0a37f8f98a7d9352e475506bb7118640f55e9037814a427",
            0x2094B0, 0x20A0C0, 0x20A1DD, 0x20AE90, 0x20AEA8, 0xAF220, 0xBBC10, 0x65BBC0, 0x6114B0,
        ),
    },
}

CAP16 = bytes.fromhex("48 c7 81 40 13 00 00 10 00 00 00")  # mov qword [rcx+0x1340], 0x10
CTOR_SIG = bytes.fromhex("45 33 d2 48 8d 51 30")           # xor r10d, r10d; lea rdx, [rcx+0x30]
ALLOC0 = bytes.fromhex("4c 89 91 50 13 00 00")             # mov [rcx+0x1350], r10
DATA_INLINE = bytes.fromhex("48 8d 81 60 13 00 00 48 89 81 30 13 00 00")  # lea rax,[rcx+0x1360]; mov [rcx+0x1330],rax
GROW_ST = bytes.fromhex("48 89 81 48 13 00 00")            # mov [rcx+0x1348], rax
CNT0 = bytes.fromhex("4c 89 91 38 13 00 00")               # mov [rcx+0x1338], r10

# Normalized Ctor body from xor r10d, r10d through mov qword [rcx+0x1340], 0x10 with the two RIP-rel disp32s zeroed.
# Proves r10 is zeroed once and untouched across the entire 16-slot init loop and +0x1350/+0x1338 stores.
CTOR_TEMPLATE_LEN = 323

# resize: mov rax,[rcx+0x20]; mov rcx,rax; and rcx,-2; jne +0xb; test r8b,r8b; je trap
RESIZE_NULL_ALLOC = bytes.fromhex("48 8b 41 20 48 8b c8 48 83 e1 fe 75 0b 45 84 c0 0f 84")
# BaseGroupCollectInner append capacity check + allowFail=1 grow call + fail exit
APPEND_GROW_RE = re.compile(
    rb"\x48\x8b\x53\x08\x48\xff\xc2\x48\x3b\x53\x10\x76\x1c"
    rb"\x48\x8b\x43\x18\x48\x85\xc0\x0f\x84(....)"
    rb"\x48\xf7\xda\x41\xb0\x01\x48\x8b\xcb\xff\xd0\x84\xc0\x74(.)",
    re.S,
)
# BaseGroupBuild mask + merge bounds + seed/clear ops
MASK_BUILD = bytes.fromhex("8b cb bf 01 00 00 00 d3 e7 4d 8b f4 ff cf 83 e7 fe")
MERGE_CAP_BYTES = bytes.fromhex("49 81 f9 00 02 00 00")    # cmp r9, 0x200
MERGE_CAP_IDX = bytes.fromhex("41 83 fb 10")               # cmp r11d, 0x10
SEED_GUARD = bytes.fromhex("40 84 f6 75 27 0f bc c7")      # test sil,sil; jne +0x27; bsf eax,edi
SEED_BTR = bytes.fromhex("0f b3 df 85 ff")                 # btr edi, ebx; test edi, edi
MERGE_BTR = bytes.fromhex("40 b6 01 44 0f ab d8 44 0f b3 df")  # mov sil,1; bts eax,r11d; btr edi,r11d
# Teardown sequence before each destructor's +0x1350 zero store:
# xor r8d, r8d; lea rcx, [reg+0x1330]; xor edx, edx; call rel32
TEARDOWN_RESIZE_RE = re.compile(
    rb"\x45\x33\xc0[\x48\x49]\x8d[\x88-\x8f]\x30\x13\x00\x00\x33\xd2\xe8(....)",
    re.S,
)


def _pdata(img):
    s, sz = img.sections[".pdata"]
    raw = img.img
    return [struct.unpack_from("<III", raw, p) for p in range(s, s + sz - 11, 12)]


def _fn_full(raw, pdata, rva):
    idx = next((i for i, (b, e, _) in enumerate(pdata) if b <= rva < e), None)
    if idx is None:
        return None
    while idx > 0 and (raw[pdata[idx][2]] & 0x20):
        idx -= 1
    b, e = pdata[idx][0], pdata[idx][1]
    j = idx + 1
    while j < len(pdata) and pdata[j][0] == e and (raw[pdata[j][2]] & 0x20):
        e = pdata[j][1]
        j += 1
    return (b, e)


def _direct_refs(img, target):
    text, tv, raw = img.text, img.text_va, bytes(img.img)
    calls, jmps, leas = [], [], []
    for m in re.finditer(rb"[\xe8\xe9]", text):
        o = m.start()
        if o + 5 <= len(text) and tv + o + 5 + struct.unpack_from("<i", text, o + 1)[0] == target:
            (calls if text[o] == 0xE8 else jmps).append(tv + o)
    for m in re.finditer(rb"[\x48\x4c]\x8d[\x05\x0d\x15\x1d\x25\x2d\x35\x3d]", text):
        o = m.start()
        if o + 7 <= len(text) and tv + o + 7 + struct.unpack_from("<i", text, o + 3)[0] == target:
            leas.append(tv + o)
    abs_hits = []
    pat = struct.pack("<Q", img.base + target)
    pos = 0
    while True:
        i = raw.find(pat, pos)
        if i < 0:
            break
        abs_hits.append(i)
        pos = i + 1
    return calls, jmps, leas, abs_hits


def _altered(img, rva, patch):
    out = copy.copy(img)
    buf = bytearray(img.img)
    buf[rva:rva + len(patch)] = patch
    out.img = bytes(buf)
    out.text = out.img[img.text_va:img.text_va + len(img.text)]
    return out


def verify_image(side, build, img, check_expected=True):
    """Verify every link of the 16-zone / 16-area safety invariant on one PE image.

    Returns a dict of discovered RVAs and mutation sites. Raises AssertionError on any violation.
    """
    raw = bytes(img.img)
    text, tv = img.text, img.text_va
    pdata = _pdata(img)
    tag = f"{side} {build}"

    # 1. PlayerBasesSystem leaf constructor: +0x1330 is SmallDynamicArray<AABB32, 16> with allocator = 0.
    cap_hits = [tv + m.start() for m in re.finditer(re.escape(CAP16), text)]
    assert len(cap_hits) == 1, f"{tag}: expected 1 capacity=16 store at +0x1340, got {[hex(x) for x in cap_hits]}"
    cap_at = cap_hits[0]
    ctor_b = raw.rfind(CTOR_SIG, cap_at - 0x300, cap_at)
    assert ctor_b >= 0 and raw[ctor_b - 1] == 0xCC, f"{tag}: ctor start not found before {cap_at:#x}"
    ret_at = raw.find(b"\xc3\xcc", cap_at, cap_at + 0x200)
    assert ret_at >= 0, f"{tag}: ctor ret not found"
    ctor_e = ret_at + 1
    ctor = raw[ctor_b:ctor_e]

    # Area count (+0x24) zeroed via mov qword [rcx+0x20], r10; 16-slot loop uses r8d = 0x10 and stride 0x130.
    assert bytes.fromhex("4c 89 51 20") in ctor[:0x40], f"{tag}: ctor does not zero +0x20/+0x24"
    assert bytes.fromhex("41 b8 10 00 00 00") in ctor[:0x40], f"{tag}: ctor 16-slot loop count moved"
    a_off = ctor.find(ALLOC0)
    d_off = ctor.find(DATA_INLINE)
    c_off = ctor.find(CNT0)
    assert a_off > 0 and d_off == a_off + len(ALLOC0), f"{tag}: ctor allocator/data sequence drifted"
    g_lea_off = d_off + len(DATA_INLINE)
    assert ctor[g_lea_off:g_lea_off + 3] == b"\x48\x8d\x05", f"{tag}: ctor grow lea missing"
    grow_rva = ctor_b + g_lea_off + 7 + struct.unpack_from("<i", ctor, g_lea_off + 3)[0]
    assert ctor[g_lea_off + 7:g_lea_off + 14] == GROW_ST, f"{tag}: ctor grow store missing"
    assert g_lea_off + 14 < c_off < (cap_at - ctor_b), f"{tag}: ctor count=0 store misplaced"
    norm = bytearray(ctor[:cap_at - ctor_b + len(CAP16)])
    assert len(norm) == CTOR_TEMPLATE_LEN, f"{tag}: ctor length {len(norm)} != {CTOR_TEMPLATE_LEN}"
    assert norm[0x12:0x15] == b"\x4c\x8d\x1d", f"{tag}: ctor lea r11 moved"
    norm[0x15:0x19] = b"\x00\x00\x00\x00"
    norm[g_lea_off + 3:g_lea_off + 7] = b"\x00\x00\x00\x00"

    # Exactly 4 direct callers of Ctor (AllocClient/Server, CreateClient/Server), no jumps/LEAs/table pointers.
    c_calls, c_jmps, c_leas, c_abs = _direct_refs(img, ctor_b)
    assert len(c_calls) == 4 and not c_jmps and not c_leas and not c_abs, (
        f"{tag}: ctor refs calls={[hex(x) for x in c_calls]} jmps={c_jmps} leas={c_leas} abs={c_abs}"
    )
    for site in c_calls:
        fn = _fn_full(raw, pdata, site)
        assert fn is not None, f"{tag}: ctor caller {site:#x} has no .pdata"
        body = raw[fn[0]:fn[1]]
        for disp in (b"\x30\x13\x00\x00", b"\x38\x13\x00\x00", b"\x40\x13\x00\x00", b"\x48\x13\x00\x00", b"\x50\x13\x00\x00"):
            assert disp not in body, f"{tag}: ctor caller {fn[0]:#x} touches +0x{struct.unpack('<I', disp)[0]:x}"

    # 2. SmallDynamicArray<AABB32, 16>::grow (leaf) -> resize (.pdata chained):
    # null allocator + allowFail=1 returns false cleanly without trapping or mutating the array.
    assert raw[grow_rva - 1] == 0xCC, f"{tag}: grow {grow_rva:#x} not at function start"
    grow_end = next(
        (grow_rva + off + 5 for off in range(0x28, 0x60) if raw[grow_rva + off] == 0xE9 and raw[grow_rva + off + 5] == 0xCC),
        None,
    )
    assert grow_end is not None, f"{tag}: grow tail jump to resize not found"
    resize_rva = grow_end + struct.unpack_from("<i", raw, grow_end - 4)[0]
    rs_fn = _fn_full(raw, pdata, resize_rva)
    assert rs_fn is not None and rs_fn[0] == resize_rva, f"{tag}: resize {resize_rva:#x} not a .pdata function start"
    rs_b, rs_e = rs_fn
    rs_code = raw[rs_b:rs_e]
    rz_i = rs_code.find(RESIZE_NULL_ALLOC)
    assert rz_i >= 0, f"{tag}: resize missing null-allocator soft-fail branch"
    assert rs_code[rz_i + 22] == 0xEB, f"{tag}: resize soft-fail jump missing"
    fail_off = rz_i + 24 + struct.unpack_from("<b", rs_code, rz_i + 23)[0]
    assert rs_code[fail_off:fail_off + 3] == b"\x32\xc0\xe9", f"{tag}: resize fail path not xor al,al; jmp epilogue"
    epi_off = fail_off + 7 + struct.unpack_from("<i", rs_code, fail_off + 3)[0]
    ret_off = rs_code.find(b"\xc3", epi_off, epi_off + 0x30)
    assert ret_off >= 0, f"{tag}: resize epilogue ret not found"
    epi = rs_code[epi_off:ret_off + 1]
    assert b"\x48\x89\x1f" not in epi and b"\x4c\x89\x7f\x08" not in epi and b"\x48\x89\x6f\x10" not in epi, (
        f"{tag}: resize fail epilogue mutates array header"
    )

    # 3. BaseGroupBuild zeroes +0x24 and +0x1338, calls BaseGroupCollect -> CollectInner.
    bg_hits = [tv + m.start() for m in re.finditer(re.escape(bytes.fromhex("4d 89 a5 38 13 00 00")), text)]
    assert len(bg_hits) == 1, f"{tag}: expected 1 BaseGroupBuild +0x1338 zero store, got {[hex(x) for x in bg_hits]}"
    bg_fn = _fn_full(raw, pdata, bg_hits[0])
    assert bg_fn is not None, f"{tag}: BaseGroupBuild has no .pdata"
    bg_b, bg_e = bg_fn
    bg_code = raw[bg_b:bg_e]
    assert bytes.fromhex("45 33 e4") in bg_code[:0x40], f"{tag}: BaseGroupBuild missing xor r12d, r12d"
    assert bytes.fromhex("45 89 65 24") in bg_code[:0x140], f"{tag}: BaseGroupBuild missing +0x24 zero store"
    lz_i = bg_code.find(bytes.fromhex("49 8d 8d 30 13 00 00"))
    assert lz_i >= 0, f"{tag}: BaseGroupBuild missing lea rcx, [r13+0x1330]"
    call_off = bg_code.find(b"\xe8", lz_i, lz_i + 32)
    assert call_off >= 0, f"{tag}: BaseGroupBuild missing call to BaseGroupCollect"
    collect_rva = bg_b + call_off + 5 + struct.unpack_from("<i", bg_code, call_off + 1)[0]
    col_fn = _fn_full(raw, pdata, collect_rva)
    assert col_fn is not None and col_fn[0] == collect_rva, f"{tag}: BaseGroupCollect not a .pdata start"
    col_code = raw[col_fn[0]:col_fn[1]]
    col_targets = []
    for m in re.finditer(rb"[\xe8\xe9]", col_code):
        o = m.start()
        if o + 5 <= len(col_code):
            t = collect_rva + o + 5 + struct.unpack_from("<i", col_code, o + 1)[0]
            ft = _fn_full(raw, pdata, t)
            if ft and ft[0] == t:
                col_targets.append(t)
    assert len(col_targets) == 1, f"{tag}: BaseGroupCollect targets {[hex(t) for t in col_targets]}"
    inner_rva = col_targets[0]
    in_fn = _fn_full(raw, pdata, inner_rva)
    assert in_fn is not None and in_fn[0] == inner_rva, f"{tag}: CollectInner not a .pdata start"
    in_code = raw[in_fn[0]:in_fn[1]]

    # CollectInner checks count + 1 > capacity, calls grow with allowFail = 1 (r8b = 1), exits false on failure.
    m_app = APPEND_GROW_RE.search(in_code)
    assert m_app is not None, f"{tag}: CollectInner missing allowFail=1 capacity guard"
    fail1 = m_app.start() + 26 + struct.unpack("<i", m_app.group(1))[0]
    fail2 = m_app.end() + struct.unpack("<b", m_app.group(2))[0]
    assert fail1 == fail2 and in_code[fail1:fail1 + 3] == b"\x32\xc0\xeb", f"{tag}: CollectInner fail exit drifted"
    assert in_code.count(b"\x48\xff\x43\x08") == 1, f"{tag}: CollectInner has extra count increments"
    allow_fail_rva = inner_rva + m_app.start() + 29 + 2  # immediate 0x01 byte of `41 b0 01`

    # 4. BaseGroupBuild grouping loop + BaseAreaSeed isolation:
    # Mask = ((1u << count) - 1) & ~1u; merges clear bits with sil=1; seed runs only when sil==0 and clears one bit.
    cnt_load_off = bg_code.find(bytes.fromhex("49 8b 9d 38 13 00 00"), call_off)
    assert cnt_load_off >= 0, f"{tag}: BaseGroupBuild missing [r13+0x1338] load"
    cnt_load_rva = bg_b + cnt_load_off
    assert MASK_BUILD in bg_code[cnt_load_off:cnt_load_off + 0x60], f"{tag}: BaseGroupBuild mask construction drifted"
    m_idx_off = bg_code.find(MERGE_CAP_IDX, cnt_load_off)
    assert m_idx_off >= 0 and MERGE_CAP_BYTES in bg_code[cnt_load_off:m_idx_off], f"{tag}: merge 16-zone bounds drifted"
    assert SEED_GUARD in bg_code[m_idx_off:] and SEED_BTR in bg_code[m_idx_off:], f"{tag}: seed guard/btr drifted"
    assert MERGE_BTR in bg_code[m_idx_off:], f"{tag}: merge sil=1/btr drifted"

    bg_calls = {}
    for m in re.finditer(rb"\xe8", bg_code[call_off + 5:]):
        o = call_off + 5 + m.start()
        if o + 5 <= len(bg_code):
            t = bg_b + o + 5 + struct.unpack_from("<i", bg_code, o + 1)[0]
            bg_calls.setdefault(t, []).append(bg_b + o)
    seed_cands = [t for t, sites in bg_calls.items() if len(sites) == 2]
    assert len(seed_cands) == 1, f"{tag}: BaseAreaSeed candidates {[hex(t) for t in seed_cands]}"
    seed_rva = seed_cands[0]
    s_calls, s_jmps, s_leas, s_abs = _direct_refs(img, seed_rva)
    assert len(s_calls) == 2 and all(bg_b <= c < bg_e for c in s_calls) and not s_jmps and not s_leas and not s_abs, (
        f"{tag}: BaseAreaSeed has unexpected references calls={[hex(x) for x in s_calls]}"
    )
    seed_code = raw[seed_rva:seed_rva + 0x80]
    acnt_off = seed_code.find(bytes.fromhex("44 8b 49 24"))
    assert acnt_off >= 0 and bytes.fromhex("89 41 24") in seed_code[acnt_off:acnt_off + 0x30], (
        f"{tag}: BaseAreaSeed +0x24 read/increment moved"
    )
    assert bytes.fromhex("30 01 00 00") in seed_code[:0x40], f"{tag}: BaseAreaSeed 0x130 stride moved"
    area_cnt_rva = seed_rva + acnt_off

    # 5. TU-wide audit: +0x1340 written only in Ctor; +0x1350 touched only in Ctor and the 4 resize(0,0) teardowns.
    tu_lo = min(ctor_b, bg_b) - 0x800
    tu_hi = max(ctor_e, bg_e, seed_rva) + 0x3000
    tu_bytes = raw[tu_lo:tu_hi]
    hits_1340 = [tu_lo + m.start() for m in re.finditer(re.escape(b"\x40\x13\x00\x00"), tu_bytes)]
    assert len(hits_1340) == 1 and ctor_b <= hits_1340[0] < ctor_e, (
        f"{tag}: unexpected +0x1340 reference in TU: {[hex(x) for x in hits_1340]}"
    )
    hits_1350 = [tu_lo + m.start() for m in re.finditer(re.escape(b"\x50\x13\x00\x00"), tu_bytes)]
    assert len(hits_1350) == 5, f"{tag}: expected 5 +0x1350 refs in TU (ctor + 4 teardowns), got {[hex(x) for x in hits_1350]}"
    ctor_1350 = [h for h in hits_1350 if ctor_b <= h < ctor_e]
    dtor_1350 = [h for h in hits_1350 if not (ctor_b <= h < ctor_e)]
    assert len(ctor_1350) == 1 and len(dtor_1350) == 4, f"{tag}: +0x1350 split drifted"
    for h in dtor_1350:
        win = raw[h - 32:h + 12]
        m_td = TEARDOWN_RESIZE_RE.search(win)
        assert m_td is not None, f"{tag}: +0x1350 at {h:#x} not preceded by resize(0, 0) teardown"
        call_rva = (h - 32) + m_td.end()
        target = call_rva + struct.unpack("<i", m_td.group(1))[0]
        assert target == resize_rva, f"{tag}: teardown at {h:#x} calls {target:#x}, expected resize {resize_rva:#x}"
        # Followed immediately by identical store to +0x1348 (clearing grow callback alongside allocator),
        # and the stored register is zeroed in the teardown function (xor eax/r12d/r15d).
        assert raw[h + 4:h + 11].endswith(b"\x48\x13\x00\x00"), f"{tag}: teardown at {h:#x} missing +0x1348 zero store"
        st_prefix = raw[h - 3:h]
        if st_prefix[0] == 0x48 and st_prefix[1] == 0x89 and (st_prefix[2] & 0x38) == 0x00:
            assert b"\x33\xc0" in raw[h - 16:h], f"{tag}: teardown at {h:#x} rax not zeroed"
        else:
            td_fn = _fn_full(raw, pdata, h)
            assert td_fn is not None, f"{tag}: teardown at {h:#x} has no .pdata"
            td_head = raw[td_fn[0]:h]
            assert (b"\x45\x33\xe4" in td_head) or (b"\x45\x33\xff" in td_head), (
                f"{tag}: teardown at {h:#x} register not zeroed before +0x1350 store"
            )

    if check_expected and build in PINNED[side]:
        _, e_ctor, e_bg, e_cnt, e_seed, e_acnt, e_grow, e_rs, e_col, e_in = PINNED[side][build]
        got = (ctor_b, bg_b, cnt_load_rva, seed_rva, area_cnt_rva, grow_rva, resize_rva, collect_rva, inner_rva)
        exp = (e_ctor, e_bg, e_cnt, e_seed, e_acnt, e_grow, e_rs, e_col, e_in)
        assert got == exp, f"{tag}: RVA drift got={[hex(x) for x in got]} exp={[hex(x) for x in exp]}"

    return {
        "ctor": ctor_b, "build": bg_b, "cnt_load": cnt_load_rva, "seed": seed_rva, "area_cnt": area_cnt_rva,
        "grow": grow_rva, "resize": resize_rva, "collect": collect_rva, "inner": inner_rva,
        "norm_ctor": bytes(norm),
        "cap_imm_rva": cap_at + 7,
        "alloc0_rva": ctor_b + a_off,
        "allow_fail_rva": allow_fail_rva,
        "resize_null_rva": rs_b + rz_i,
        "merge_idx_rva": bg_b + m_idx_off + 3,
        "extra_seed_pad_rva": bg_e,  # first int3 byte after BaseGroupBuild
    }


def check_sigdb_constants(side, build, img):
    """Cross-check that existing sigdb stations constants match the layout verified above."""
    doc = {name: d for name, d, _ in compose(side)}["stations.json"]
    _, fields, _ = Resolver(img, doc).run()
    for name, want in (("stations/bases.count", 0x24), ("stations/bases.stride", 0x130), ("stations/bases.zones", 0x1330)):
        assert fields[name]["ok"] and fields[name]["value"] == want, (
            f"{side} {build}: sigdb constant {name} drifted: {fields[name]}"
        )


def check_mutations(side, build, img, info):
    """In-memory mutation tests: breaking any single link of the safety chain must fail verify_image."""
    cases = [
        ("capacity 16 -> 32 in Ctor", info["cap_imm_rva"], b"\x20"),
        ("null-allocator store in Ctor", info["alloc0_rva"], b"\x90" * 7),
        ("allowFail 1 -> 0 in CollectInner", info["allow_fail_rva"], b"\x00"),
        ("null-allocator check in resize", info["resize_null_rva"], b"\x90" * 4),
        ("merge index bound 16 -> 32 in BaseGroupBuild", info["merge_idx_rva"], b"\x20"),
    ]
    # Also inject a synthetic 3rd direct call to BaseAreaSeed in .text padding to verify caller-exclusivity fails.
    pad = info["extra_seed_pad_rva"]
    while pad + 5 <= img.text_va + len(img.text) and img.img[pad:pad + 5] != b"\xcc\xcc\xcc\xcc\xcc":
        pad += 1
    assert pad + 5 <= img.text_va + len(img.text), f"{side} {build}: no 5-byte int3 padding for extra-caller test"
    rel = info["seed"] - (pad + 5)
    cases.append(("extra direct call to BaseAreaSeed", pad, b"\xe8" + struct.pack("<i", rel)))

    for label, at, patch in cases:
        mut = _altered(img, at, patch)
        try:
            verify_image(side, build, mut, check_expected=False)
        except AssertionError:
            continue
        raise AssertionError(f"{side} {build}: mutation '{label}' unexpectedly passed verify_image")


def check_kiln_sources():
    """Verify Kiln's own runtime services never set an allocator or capacity on PlayerBasesSystem+0x1330."""
    # Guard against accidentally writing to PlayerBasesSystem's SmallDynamicArray capacity (+0x1340),
    # grow callback (+0x1348), or tagged allocator (+0x1350) outside a full Batch 4 replacement.
    bad = re.compile(r"bases\.zones\s*\+\s*(?:0x10|0x18|0x20|16|24|32)\b|G\.zones\s*\+\s*(?:0x10|0x18|0x20|16|24|32)\b")
    roots = [
        ROOT / "native/services/build",
        ROOT / "native/services/items",
        ROOT / "native/services/rules",
        ROOT / "native/services/content",
    ]
    scanned = 0
    for root in roots:
        for path in sorted(root.rglob("*")):
            if path.suffix not in (".cpp", ".h", ".hpp") or "tests" in path.parts:
                continue
            text = path.read_text(encoding="utf-8", errors="ignore")
            assert not bad.search(text), f"unexpected write near stations/bases.zones in {path}"
            scanned += 1
    assert scanned > 0


def simulate_grouping_invariant():
    """Exact model of PlayerBasesSystem +0x30..+0x1560 with a canary at +0x1330 for 0..255 zones."""
    CANARY = 0xDEADBEEFCAFEBABE

    def boxes_overlap(a, b):
        return (
            a[3] >= b[0] and b[3] >= a[0]
            and a[4] >= b[1] and b[4] >= a[1]
            and a[5] >= b[2] and b[5] >= a[2]
        )

    def run_grouping(ecs_zones):
        # SmallDynamicArray<AABB32, 16> with allocator = None, capacity = 16
        inline_zones = []
        capacity = 16
        allocator = None
        for z in ecs_zones:
            if len(inline_zones) + 1 > capacity:
                # grow(allowFail=True) -> resize -> allocator is None -> returns False, array untouched
                if allocator is None:
                    break
            inline_zones.append(z)

        # 16 area slots (0..15) + canary at slot 16 (+0x1330)
        areas = [None] * 16
        canary_slot = CANARY
        area_count = 0

        def seed(zone_idx):
            nonlocal area_count, canary_slot
            if area_count >= 16:
                canary_slot = 0  # would corrupt +0x1330!
                raise AssertionError(f"17th BaseAreaSeed reached (area_count={area_count})")
            z = inline_zones[zone_idx]
            areas[area_count] = [list(z), 1 << zone_idx]
            area_count += 1

        n = len(inline_zones)
        if n > 0:
            seed(0)
            remaining = ((1 << n) - 1) & ~1
            prev_pop = 0
            while remaining != 0:
                pop = remaining.bit_count()
                if pop == prev_pop:
                    break
                prev_pop = pop
                merged = False
                for a_idx in range(area_count):
                    aabb, mask = areas[a_idx]
                    zi = 0
                    while zi < 16:
                        if (remaining >> zi) & 1:
                            z = inline_zones[zi]
                            if boxes_overlap(aabb, z):
                                hit = (mask.bit_count() == 1) or any(
                                    ((mask >> k) & 1) and boxes_overlap(inline_zones[k], z)
                                    for k in range(16)
                                )
                                if hit:
                                    aabb[0] = min(aabb[0], z[0])
                                    aabb[1] = min(aabb[1], z[1])
                                    aabb[2] = min(aabb[2], z[2])
                                    aabb[3] = max(aabb[3], z[3])
                                    aabb[4] = max(aabb[4], z[4])
                                    aabb[5] = max(aabb[5], z[5])
                                    mask |= 1 << zi
                                    areas[a_idx][1] = mask
                                    remaining &= ~(1 << zi)
                                    merged = True
                                    zi = 1
                                    continue
                        zi += 1
                if not merged:
                    low = (remaining & -remaining).bit_length() - 1
                    seed(low)
                    remaining &= ~(1 << low)

        assert canary_slot == CANARY
        assert len(inline_zones) == min(len(ecs_zones), 16)
        assert area_count <= len(inline_zones) <= 16
        return area_count, inline_zones

    # Disjoint zones across every critical boundary, including KR-CF53 (21) and KR-J8C6 (35) and ECS max (255).
    for total in (0, 1, 15, 16, 17, 21, 31, 32, 33, 35, 255):
        ecs_disjoint = [(i * 100.0, 0.0, 0.0, i * 100.0 + 40.0, 40.0, 40.0) for i in range(total)]
        areas, kept = run_grouping(ecs_disjoint)
        assert areas == min(total, 16), (total, areas)
        assert kept == ecs_disjoint[:16]
        assert len(ecs_disjoint) == total  # authoritative ECS list untouched

    # Overlapping pairs + disjoint tail (17..35 zones): all merges succeed cleanly, extra zones ignored without overwrite.
    for total in (16, 17, 32, 35):
        ecs_mix = [((i // 2) * 100.0 + (i % 2) * 10.0, 0.0, 0.0, (i // 2) * 100.0 + 40.0, 40.0, 40.0) for i in range(total)]
        areas, kept = run_grouping(ecs_mix)
        assert areas == 8 and len(kept) == 16, (total, areas, len(kept))


def _find_exe(side, build, sha, search_dirs):
    exe_name = "enshrouded.exe" if side == "client" else "enshrouded_server.exe"
    for d in search_dirs:
        p = d / f"{sha}.exe"
        if p.is_file():
            return p
        p = d / f"{side}-{build}" / exe_name
        if p.is_file():
            return p
    return None


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--require-all", action="store_true")
    parser.add_argument("--cache", type=Path, default=None)
    parser.add_argument("--binaries-dir", type=Path, default=None)
    args = parser.parse_args()

    # Every build record committed in sigdb/builds/{client,server} must be accounted for in PINNED.
    for side in ("client", "server"):
        recorded = {
            json.loads(p.read_text())["steam_build"]: p.stem
            for p in (ROOT / f"sigdb/builds/{side}").glob("*.json")
        }
        pinned = {b: v[0] for b, v in PINNED[side].items()}
        assert recorded == pinned, f"{side} build records drifted: recorded={sorted(recorded)} pinned={sorted(pinned)}"

    check_kiln_sources()
    simulate_grouping_invariant()

    search_dirs = []
    if args.cache is not None:
        search_dirs.append(args.cache)
    if args.binaries_dir is not None:
        search_dirs.append(args.binaries_dir)
    if "KILN_GAME_EXES_CACHE" in os.environ:
        search_dirs.append(Path(os.environ["KILN_GAME_EXES_CACHE"]))
    if "KILN_BINARIES_DIR" in os.environ:
        search_dirs.append(Path(os.environ["KILN_BINARIES_DIR"]))
    search_dirs.extend([
        Path.home() / ".local/state/kiln/exe-cache",
        Path.home() / "kiln-runner/game-exes/sfi-binaries",
    ])

    checked = 0
    missing = []
    templates = set()
    mutated = 0
    for side in ("client", "server"):
        newest = max(PINNED[side])
        for build in sorted(PINNED[side]):
            sha = PINNED[side][build][0]
            path = _find_exe(side, build, sha, search_dirs)
            if path is None:
                missing.append(f"{side} {build}")
                if not args.require_all:
                    print(f"SKIP {side:6s} {build}: archived executable absent", flush=True)
                continue
            img = Image(path)
            info = verify_image(side, build, img, check_expected=True)
            check_sigdb_constants(side, build, img)
            templates.add(info["norm_ctor"])
            if build == newest:
                check_mutations(side, build, img, info)
                mutated += 1
            print(
                f"PASS {side:6s} {build}: ctor={info['ctor']:#x} build={info['build']:#x} "
                f"(cnt={info['cnt_load']:#x}) seed={info['seed']:#x} (acnt={info['area_cnt']:#x}) "
                f"grow={info['grow']:#x} resize={info['resize']:#x} "
                f"collect={info['collect']:#x}->{info['inner']:#x}",
                flush=True,
            )
            checked += 1

    if missing and args.require_all:
        raise SystemExit(f"FAIL missing archived executables ({len(missing)}): {', '.join(missing)}")
    if checked > 0:
        assert len(templates) == 1, f"expected 1 normalized Ctor template across builds, got {len(templates)}"
    print(
        f"base_areas_cap_sigdb_test: PASS ({checked} build(s) verified, "
        f"{mutated} negative-mutation suite(s), source guard + 0..255 zone canary simulation)",
        flush=True,
    )


if __name__ == "__main__":
    main()
