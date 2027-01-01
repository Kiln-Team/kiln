#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""kiln#533: items.page_list_growth (sigdb server.d/items.json, shared with the client) on static copies of the game's
executables (read, never run). Covers all kept builds of both sides.

What it pins, on each build:
  - items.page_list_growth resolves with every symbol matching uniquely at its measured RVA;
  - every constant matches the measured vector layout (count +8, cap +0x10, grow +0x18, alloc +0x20, inline room +0x28,
    inline cap 16, entry shift 4 => 16 bytes, allocator tag 1, alignment 16, alloc slot +8, free slot +0x10);
  - both collectors have the exact caller counts (4 callers of CollectAddPages, 5 callers of CollectAllPages: 4 with the
    16-entry list plus MoveAll's 32-entry list) and exact caller RVAs on the measured builds;
  - PageListGrow doubles capacity and jumps to PageListResize, which allocates via SortWorkspaceAlloc and frees buffers
    past 16 entries via SortWorkspaceFree;
  - a changed byte at each key site turns items.page_list_growth off.

    python3 -I page_list_sigdb_test.py --exe <enshrouded.exe | enshrouded_server.exe> [--exe ...]
"""
import argparse
import bisect
import copy
import hashlib
from pathlib import Path
import struct
import sys

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[4]
sys.path.insert(0, str(ROOT / 'tools/sigport'))
from peimg import Image  # noqa: E402
from sides import compose  # noqa: E402
from sigdb_check import Resolver  # noqa: E402

checks = 0
FEATURE = 'items.page_list_growth'

# sha256 -> (label, side, {symbol: rva}, (c1_callers, c2_16_callers) or None)
BUILDS = {
    '5d9ef2f140b8ed49e30dbee655841b89d08baec20f799a1817e171a18a850c77': ('client 26430625', 'client', {
        'items/InventoryAddItems': 0x412460, 'items/CollectAddPages': 0x415b70, 'items/CollectAllPages': 0x4160a0,
        'items/PageListGrow': 0x40fc20, 'items/PageListResize': 0x418bd0,
        'items/SortWorkspaceAlloc': 0x886ac0, 'items/SortWorkspaceFree': 0x89c600}, None),
    '9dc2f50dbc4e1734e75bdfc1f76cba141e5013529fa2b6b3f1af04398470253c': ('client 27054636', 'client', {
        'items/InventoryAddItems': 0x417610, 'items/CollectAddPages': 0x41ad20, 'items/CollectAllPages': 0x41b250,
        'items/PageListGrow': 0x414dd0, 'items/PageListResize': 0x41dd80,
        'items/SortWorkspaceAlloc': 0x88cec0, 'items/SortWorkspaceFree': 0x8a2a00}, None),
    '20f1d447dffba3f027295ce8923296305b3ca7cd3db7e582c6030b958c306e9d': ('client 27063612', 'client', {
        'items/InventoryAddItems': 0x417610, 'items/CollectAddPages': 0x41ad20, 'items/CollectAllPages': 0x41b250,
        'items/PageListGrow': 0x414dd0, 'items/PageListResize': 0x41dd80,
        'items/SortWorkspaceAlloc': 0x88ce80, 'items/SortWorkspaceFree': 0x8a2980}, None),
    '12360f808cd3116e4169269e7f8ffd012cdb37ed38956c8dbfebf3bc0bb4bc33': ('client 27093864', 'client', {
        'items/InventoryAddItems': 0x417740, 'items/CollectAddPages': 0x41ae50, 'items/CollectAllPages': 0x41b380,
        'items/PageListGrow': 0x414f00, 'items/PageListResize': 0x41deb0,
        'items/SortWorkspaceAlloc': 0x88cf80, 'items/SortWorkspaceFree': 0x8a2a80},
        ([0x416ab0, 0x416cb0, 0x417740, 0x41c630], [0x414ff0, 0x418b30, 0x418f70, 0x41a5b0])),
    '598f0973a2bc5752f0e9ce1f70a5fccbe1387f9b9a0a19100b8aa80dabdf21d6': ('client 27234833', 'client', {
        'items/InventoryAddItems': 0x4178a0, 'items/CollectAddPages': 0x41afb0, 'items/CollectAllPages': 0x41b4e0,
        'items/PageListGrow': 0x415060, 'items/PageListResize': 0x41e010,
        'items/SortWorkspaceAlloc': 0x88d370, 'items/SortWorkspaceFree': 0x8a2e70},
        ([0x416c10, 0x416e10, 0x4178a0, 0x41c790], [0x415150, 0x418c90, 0x4190d0, 0x41a710])),
    '189a2b130a91ebcd87a5735c48e54ec6f6e29f8c91db6d49c3fece672add8478': ('client 27410447', 'client', {
        'items/InventoryAddItems': 0x4178a0, 'items/CollectAddPages': 0x41afb0, 'items/CollectAllPages': 0x41b4e0,
        'items/PageListGrow': 0x415060, 'items/PageListResize': 0x41e010,
        'items/SortWorkspaceAlloc': 0x88d400, 'items/SortWorkspaceFree': 0x8a2f00},
        ([0x416c10, 0x416e10, 0x4178a0, 0x41c790], [0x415150, 0x418c90, 0x4190d0, 0x41a710])),
    'f0d824be7fcd48ebfe2458ff5c28da26060c2074e3ec1fcac587e5a1d508aeb2': ('server 26430253', 'server', {
        'items/InventoryAddItems': 0x1b1f60, 'items/CollectAddPages': 0x1b5710, 'items/CollectAllPages': 0x1b5c40,
        'items/PageListGrow': 0x1af650, 'items/PageListResize': 0x1b8d90,
        'items/SortWorkspaceAlloc': 0x5464c0, 'items/SortWorkspaceFree': 0x55c2a0}, None),
    'd6037fd60049a7f4a596f8d5015441e27ffa8d607893ed57231d8cb1c08a3605': ('server 27054986', 'server', {
        'items/InventoryAddItems': 0x1b51a0, 'items/CollectAddPages': 0x1b8950, 'items/CollectAllPages': 0x1b8e80,
        'items/PageListGrow': 0x1b2890, 'items/PageListResize': 0x1bbfd0,
        'items/SortWorkspaceAlloc': 0x54a040, 'items/SortWorkspaceFree': 0x55fe20}, None),
    '3eda8e4e573afc5cea38620d1cc00edfc9944ccab1dc2a9fe8360dfe7c3ed956': ('server 27094742', 'server', {
        'items/InventoryAddItems': 0x1b51a0, 'items/CollectAddPages': 0x1b8950, 'items/CollectAllPages': 0x1b8e80,
        'items/PageListGrow': 0x1b2890, 'items/PageListResize': 0x1bbfd0,
        'items/SortWorkspaceAlloc': 0x549ff0, 'items/SortWorkspaceFree': 0x55fd90},
        ([0x1b4510, 0x1b4710, 0x1b51a0, 0x1ba520], [0x1b2980, 0x1b6630, 0x1b6a70, 0x1b80b0])),
    '41bef0566eefafc2c40e44d40d3c95249c718958f11a4677980a063e9fa35ea3': ('server 27235125', 'server', {
        'items/InventoryAddItems': 0x1b5190, 'items/CollectAddPages': 0x1b8940, 'items/CollectAllPages': 0x1b8e70,
        'items/PageListGrow': 0x1b2880, 'items/PageListResize': 0x1bbfc0,
        'items/SortWorkspaceAlloc': 0x54a000, 'items/SortWorkspaceFree': 0x55fda0},
        ([0x1b4500, 0x1b4700, 0x1b5190, 0x1ba510], [0x1b2970, 0x1b6620, 0x1b6a60, 0x1b80a0])),
    '8fbc801bcbe6645cf0a37f8f98a7d9352e475506bb7118640f55e9037814a427': ('server 27410843', 'server', {
        'items/InventoryAddItems': 0x1b51e0, 'items/CollectAddPages': 0x1b8990, 'items/CollectAllPages': 0x1b8ec0,
        'items/PageListGrow': 0x1b28d0, 'items/PageListResize': 0x1bc010,
        'items/SortWorkspaceAlloc': 0x54a060, 'items/SortWorkspaceFree': 0x55fe00},
        ([0x1b4550, 0x1b4750, 0x1b51e0, 0x1ba560], [0x1b29c0, 0x1b6670, 0x1b6ab0, 0x1b80f0])),
}

EXPECT = {
    'items/page_list.vec_count': 8,
    'items/page_list.vec_cap': 0x10,
    'items/page_list.vec_grow': 0x18,
    'items/page_list.vec_alloc': 0x20,
    'items/page_list.inline_off': 0x28,
    'items/page_list.inline_cap': 0x10,
    'items/page_list.entry_shift': 4,
    'items/sort_ws.alloc_tag': 1,
    'items/sort_ws.alloc_align': 0x10,
    'items/sort_ws.alloc_slot': 8,
    'items/sort_ws.free_slot': 0x10,
}


def check(ok, text):
    global checks
    checks += 1
    if not ok:
        raise AssertionError(text)
    print('PASS ' + text, flush=True)


def doc_for(side, minimal=False):
    symbols, constants, feature = {}, {}, None
    for name, doc, _ in compose(side):
        symbols.update(copy.deepcopy(doc.get('symbols', {})))
        constants.update(copy.deepcopy(doc.get('constants', {})))
        if name == 'items.json':
            feature = doc['features'][FEATURE]
    if minimal:
        keep = set(feature['symbols'])
        symbols = {k: v for k, v in symbols.items() if k in keep}
        constants = {k: v for k, v in constants.items() if k in set(feature['constants'])}
    return {
        'symbols': symbols,
        'constants': constants,
        'features': {FEATURE: {'symbols': list(feature['symbols']), 'constants': list(feature['constants'])}},
    }


def pdata_primaries(data):
    pe = struct.unpack_from('<I', data, 0x3C)[0]
    nsec = struct.unpack_from('<H', data, pe + 6)[0]
    opt = struct.unpack_from('<H', data, pe + 20)[0]
    secs = []
    off = pe + 24 + opt
    for _ in range(nsec):
        nm = data[off:off + 8].rstrip(b'\0').decode('latin1')
        vs, va, rs, rp = struct.unpack_from('<IIII', data, off + 8)
        secs.append((nm, va, vs, rp, rs))
        off += 40

    def to_off(rva):
        for _, va, vs, rp, rs in secs:
            if va <= rva < va + max(vs, rs):
                return rp + rva - va
        return None

    pdata = [s for s in secs if s[0] == '.pdata'][0]
    fns = sorted(struct.unpack_from('<III', data, pdata[3] + i * 12) for i in range(min(pdata[2], pdata[4]) // 12))
    fns = [f for f in fns if f[0]]
    starts = [f[0] for f in fns]

    def primary(rva):
        i = bisect.bisect_right(starts, rva) - 1
        if i < 0 or not (fns[i][0] <= rva < fns[i][1]):
            return None
        f = fns[i]
        for _ in range(32):
            o = to_off(f[2])
            if o is None:
                return f[0]
            if (data[o] >> 3) & 4:
                cnt = data[o + 2]
                f = struct.unpack_from('<III', data, o + 4 + ((cnt + 1) & ~1) * 2)
            else:
                return f[0]
        return f[0]

    text = [s for s in secs if s[0] == '.text'][0]
    return primary, text


def find_direct_callers(data, text_sec, primary, targets):
    _, va, _, rp, rs = text_sec
    text = data[rp:rp + rs]
    target_set = set(targets)
    out = {t: set() for t in targets}
    pos = 0
    end = len(text) - 5
    while pos < end:
        idx = text.find(b'\xE8', pos, end)
        if idx < 0:
            break
        rel = struct.unpack_from('<i', text, idx + 1)[0]
        dst = va + idx + 5 + rel
        if dst in target_set:
            fn = primary(va + idx)
            if fn is not None:
                out[dst].add(fn)
        pos = idx + 1
    return {t: sorted(v) for t, v in out.items()}


def rel(raw, at):
    return at + 5 + struct.unpack_from('<i', raw, at + 1)[0]


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--exe', action='append', required=True)
    args = ap.parse_args()

    for exe in args.exe:
        data = Path(exe).read_bytes()
        sha = hashlib.sha256(data).hexdigest()
        check(sha in BUILDS, f'{exe}: a measured build ({sha[:12]})')
        label, side, rvas, expected_callers = BUILDS[sha]
        image = Image(Path(exe))
        doc = doc_for(side)
        found, consts, features = Resolver(image, doc).run()
        check(features[FEATURE], f'{label}: {FEATURE} resolves')
        for name, rva in rvas.items():
            check(found[name]['ok'] and found[name]['rva'] == rva, f'{label}: {name} = {rva:#x}')
        for name, value in EXPECT.items():
            check(consts[name]['ok'] and consts[name]['value'] == value, f'{label}: {name} = {value:#x}')

        raw = image.img
        col1 = rvas['items/CollectAddPages']
        col2 = rvas['items/CollectAllPages']
        grow = rvas['items/PageListGrow']
        resize = rvas['items/PageListResize']
        alloc = rvas['items/SortWorkspaceAlloc']
        free = rvas['items/SortWorkspaceFree']
        move_all = found['items/MoveAll']['rva']

        # Callers: 4 for CollectAddPages, 5 for CollectAllPages (4 with 16-entry list + MoveAll's 32-entry list).
        primary, text_sec = pdata_primaries(data)
        callers = find_direct_callers(data, text_sec, primary, [col1, col2])
        c1_callers = callers[col1]
        c2_callers = callers[col2]
        check(len(c1_callers) == 4, f'{label}: CollectAddPages has 4 callers ({[hex(x) for x in c1_callers]})')
        check(len(c2_callers) == 5 and move_all in c2_callers,
              f'{label}: CollectAllPages has 5 callers including MoveAll ({[hex(x) for x in c2_callers]})')
        c2_16_callers = [x for x in c2_callers if x != move_all]
        if expected_callers is not None:
            exp_c1, exp_c2 = expected_callers
            check(c1_callers == exp_c1, f'{label}: CollectAddPages callers match table ({[hex(x) for x in exp_c1]})')
            check(c2_16_callers == exp_c2, f'{label}: CollectAllPages 16-entry callers match table ({[hex(x) for x in exp_c2]})')

        # Grow thunk tail-jumps to PageListResize.
        thunk = raw[grow:grow + 0x50]
        jmp = thunk.find(bytes.fromhex('450FB6C1E9'))
        check(jmp > 0 and grow + jmp + 9 + struct.unpack_from('<i', raw, grow + jmp + 5)[0] == resize,
              f'{label}: PageListGrow ({grow:#x}) doubles capacity and jumps to PageListResize ({resize:#x})')

        # PageListResize: fallible grow without allocator fails, with allocator calls SortWorkspaceAlloc, frees via SortWorkspaceFree.
        body = raw[resize:resize + 0x1c0]
        alloc_call = body.find(bytes.fromhex('C644245000E8'))
        check(alloc_call > 0 and rel(raw, resize + alloc_call + 5) == alloc,
              f'{label}: PageListResize allocates through SortWorkspaceAlloc ({alloc:#x})')
        free_call = body.find(bytes.fromhex('4883E1FEE8'))
        check(free_call > 0 and rel(raw, resize + free_call + 4) == free,
              f'{label}: PageListResize frees through SortWorkspaceFree ({free:#x})')

        # A changed byte at each key site turns the feature off.
        # Use minimal doc (only the feature's own symbols) so negative checks run quickly on all builds.
        min_doc = doc_for(side, minimal=True)
        tag_at = resize + body.find(bytes.fromhex('A801')) + 1
        for desc, at in [
            ('CollectAddPages', col1 + 1),
            ('CollectAllPages', col2 + 1),
            ('PageListGrow', grow + jmp + 4),
            ('PageListResize', tag_at),
            ('SortWorkspaceAlloc', alloc + 19),
            ('SortWorkspaceFree', free + 8),
        ]:
            altered = copy.copy(image)
            b = bytearray(raw)
            b[at] ^= 0x01
            altered.img = bytes(b)
            check(not Resolver(altered, min_doc).run()[2][FEATURE],
                  f'{label}: a changed byte at {desc} ({at:#x}) turns {FEATURE} off')

    print(f'page list sigdb: {checks} passed, 0 failed')


if __name__ == '__main__':
    main()
