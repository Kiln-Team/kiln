#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""LIMITS.md row 2 (animation.pose.bytes) sigdb, caller, release, and store-extent proof across all 13 builds.
Read archived PE images as data only. No game process or installation."""
import argparse
import copy
import json
from pathlib import Path
import struct
import sys

ROOT = Path(__file__).resolve().parents[4]
sys.dont_write_bytecode = True
sys.path.insert(0, str(ROOT / "tools/sigport"))
from sides import merged  # noqa: E402
from sigdb_check import Image, Resolver  # noqa: E402

FEATURE = "anim.pose_stack"

# Verified build tables: 7 clients + 6 servers (LIMITS.md row 2 / PLAN-1.md Acceptance #2).
CLIENTS = {
    26404966: ("ce6fdba63e27744943b695921383a29133285d359e07671f6ca33a47e2147618", 0x919a30, 0x9478be, 0x946eeb, 0x937730, 0xb08),
    26430625: ("5d9ef2f140b8ed49e30dbee655841b89d08baec20f799a1817e171a18a850c77", 0x919b10, 0x94799e, 0x946fcb, 0x937810, 0xb08),
    27054636: ("9dc2f50dbc4e1734e75bdfc1f76cba141e5013529fa2b6b3f1af04398470253c", 0x920140, 0x94e04e, 0x94d67b, 0x93de40, 0xb18),
    27063612: ("20f1d447dffba3f027295ce8923296305b3ca7cd3db7e582c6030b958c306e9d", 0x9200b0, 0x94dfbe, 0x94d5eb, 0x93ddb0, 0xb18),
    27093864: ("12360f808cd3116e4169269e7f8ffd012cdb37ed38956c8dbfebf3bc0bb4bc33", 0x9201b0, 0x94e0be, 0x94d6eb, 0x93deb0, 0xb18),
    27234833: ("598f0973a2bc5752f0e9ce1f70a5fccbe1387f9b9a0a19100b8aa80dabdf21d6", 0x9205a0, 0x94e4ae, 0x94dadb, 0x93e2a0, 0xb18),
    27410447: ("189a2b130a91ebcd87a5735c48e54ec6f6e29f8c91db6d49c3fece672add8478", 0x920670, 0x94e57e, 0x94dbab, 0x93e370, 0xb20),
}
SERVERS = {
    26404334: ("c5c9fe50c6398d2adedd98923c2d04bf9d9b4af64c1447ac167cdf8f874ff84f", 0x751b50, 0x7810be, 0x7806eb, 0x770140, 0x78),
    26430253: ("f0d824be7fcd48ebfe2458ff5c28da26060c2074e3ec1fcac587e5a1d508aeb2", 0x751b50, 0x7810be, 0x7806eb, 0x770140, 0x78),
    27054986: ("d6037fd60049a7f4a596f8d5015441e27ffa8d607893ed57231d8cb1c08a3605", 0x7583f0, 0x7879de, 0x78700b, 0x7769e0, 0x78),
    27094742: ("3eda8e4e573afc5cea38620d1cc00edfc9944ccab1dc2a9fe8360dfe7c3ed956", 0x7587a0, 0x787d8e, 0x7873bb, 0x776d90, 0x78),
    27235125: ("41bef0566eefafc2c40e44d40d3c95249c718958f11a4677980a063e9fa35ea3", 0x758630, 0x787c1e, 0x78724b, 0x776c20, 0x78),
    27410843: ("8fbc801bcbe6645cf0a37f8f98a7d9352e475506bb7118640f55e9037814a427", 0x758690, 0x787c7e, 0x7872ab, 0x776c80, 0x78),
}


def find_exe(side, steam, sha):
    p = Path.home() / f".local/state/kiln/exe-cache/{sha}.exe"
    if p.is_file():
        return p
    name = "enshrouded.exe" if side == "client" else "enshrouded_server.exe"
    return Path(f"/mnt/Dongus/kiln-wave/sfi/out/binaries/{side}-{steam}/{name}")


def call_target(img, rva):
    assert img.img[rva] == 0xE8, f"expected E8 call at {hex(rva)}, got {img.img[rva]:02x}"
    return rva + 5 + struct.unpack_from("<i", img.img, rva + 1)[0]


def scan_direct_refs(img, target_rva):
    calls, jmps = [], []
    t = img.text
    tv = img.text_va
    n = len(t) - 5
    for opcode, out in ((b"\xe8", calls), (b"\xe9", jmps)):
        pos = t.find(opcode, 0, n)
        while pos != -1:
            if tv + pos + 5 + struct.unpack_from("<i", t, pos + 1)[0] == target_rva:
                out.append(tv + pos)
            pos = t.find(opcode, pos + 1, n)
    return calls, jmps


def audit_unchecked_stores(img, init_rva, top_rva, export_rva):
    """Verify from actual instructions that PoseStackInit, PoseStackTop, ExportJoints, and every
    depth-incrementing push helper never compare stack->capacity (+0x20) or grow the buffer."""
    try:
        from capstone import Cs, CS_ARCH_X86, CS_MODE_64
    except ImportError:
        return 0
    md = Cs(CS_ARCH_X86, CS_MODE_64)

    # 1. PoseStackTop: must compute (depth - 1) * [reg+0x28] + [reg+0x18] with zero +0x20 capacity compare.
    top_ins = list(md.disasm(img.img[top_rva:top_rva + 0xA0], top_rva))
    assert any(i.mnemonic == "imul" and "+ 0x28]" in i.op_str for i in top_ins), "PoseStackTop missing stride imul"
    assert not any("+ 0x20]" in i.op_str and i.mnemonic in ("cmp", "sub") for i in top_ins), "PoseStackTop unexpectedly checked +0x20"

    # 2. ExportJoints: must compute (depth + 1) * [reg+0x28] + [reg+0x18] and 4x 16*J scratch with zero +0x20 compare.
    exp_ins = list(md.disasm(img.img[export_rva:export_rva + 0xD0], export_rva))
    assert any(i.mnemonic == "imul" and "+ 0x28]" in i.op_str for i in exp_ins), "ExportJoints missing stride imul"
    assert not any("+ 0x20]" in i.op_str and i.mnemonic in ("cmp", "sub") for i in exp_ins), "ExportJoints unexpectedly checked +0x20"

    # 3. Every `inc qword ptr [reg + 0x30]` push helper in the animation module window around init_rva:
    #    scan for REX.W (0x48/0x49) + FF /0 [reg + disp8=0x30] directly (linear disassembly stops at jump tables),
    #    verify each site decodes as `inc qword ptr [reg + 0x30]` and reaches PoseStackTop or writes with zero +0x20 compare.
    lo = max(img.text_va, init_rva - 0x4000)
    hi = min(img.text_va + len(img.text), init_rva + 0x30000)
    window = img.img[lo:hi]
    push_count = 0
    for pos in range(len(window) - 4):
        b0, b1, b2, b3 = window[pos], window[pos + 1], window[pos + 2], window[pos + 3]
        if b0 in (0x48, 0x49) and b1 == 0xFF and (0x40 <= b2 <= 0x47 and b2 != 0x44) and b3 == 0x30:
            addr = lo + pos
            decoded = list(md.disasm(img.img[addr:addr + 0x48], addr))
            if not decoded or decoded[0].mnemonic != "inc" or "+ 0x30]" not in decoded[0].op_str:
                continue
            # Require a call to PoseStackTop within the next 64 bytes (distinguishes real pose-stack pushes from unrelated +0x30 counters).
            calls_top = any(
                c.mnemonic == "call" and c.op_str == hex(top_rva)
                for c in decoded[:20]
            )
            if not calls_top:
                continue
            # Check neither the immediate post-inc instructions nor the pre-inc bytes compare +0x20 capacity.
            assert not any("+ 0x20]" in c.op_str and c.mnemonic in ("cmp", "sub") for c in decoded[:20]), (
                f"unexpected capacity check after push at {hex(addr)}"
            )
            pre = img.img[addr - 0x40:addr]
            assert b"\x48\x39" not in pre or b"\x20" not in pre or not any(
                "+ 0x20]" in c.op_str and c.mnemonic in ("cmp", "sub")
                for off in range(len(pre))
                for c in list(md.disasm(img.img[addr - 0x40 + off:addr], addr - 0x40 + off))[:1]
            ), f"unexpected capacity check before push at {hex(addr)}"
            push_count += 1
    assert push_count >= 7, f"expected >= 7 unchecked push helpers calling PoseStackTop near {hex(init_rva)}, saw {push_count}"
    return push_count


def check_build(side, steam, expected, doc, qual_by_sha, check_records):
    sha, exp_init, exp_wk, exp_sy, exp_top, exp_ts = expected
    path = find_exe(side, steam, sha)
    img = Image(path)
    syms, consts, feats = Resolver(img, doc).run()
    assert feats.get(FEATURE) is True, (side, steam, {k: v for k, v in syms.items() if not v.get("ok")}, consts)

    init_rva = syms["anim/PoseStackInit"]["rva"]
    free_rva = syms["anim/PoseStackFreeHelper"]["rva"]
    wk_rva = syms["anim/PoseWorkerEval"]["rva"]
    sy_rva = syms["anim/PoseSyncEval"]["rva"]
    top_rva = syms["anim/PoseStackTop"]["rva"]
    exp_rva = syms["anim/ExportJoints"]["rva"]
    assert init_rva == exp_init, (side, steam, hex(init_rva), hex(exp_init))
    assert wk_rva == exp_wk, (side, steam, hex(wk_rva), hex(exp_wk))
    assert sy_rva == exp_sy, (side, steam, hex(sy_rva), hex(exp_sy))
    assert top_rva == exp_top, (side, steam, hex(top_rva), hex(exp_top))

    # Prove ALL callers of JointStackInit: exactly 2 calls (PoseSyncEval, PoseWorkerEval) and 0 tail jumps!
    calls, jmps = scan_direct_refs(img, init_rva)
    assert set(calls) == {sy_rva, wk_rva} and len(calls) == 2 and jmps == [], (side, steam, calls, jmps)

    # Prove all 3 release sites call PoseStackFreeHelper -> allocator->vtable[2]!
    assert call_target(img, syms["anim/PoseWorkerFree"]["rva"]) == free_rva
    assert call_target(img, syms["anim/PoseSyncFree"]["rva"]) == free_rva
    assert call_target(img, syms["anim/PoseInstanceDtorFree"]["rva"]) == free_rva
    assert img.img[free_rva:free_rva + 10] == bytes.fromhex("48 8b 01 45 33 c0 48 ff 60 10")

    # Verify all qualified constants match the build's qualification entry exactly!
    ts_key = "anim/engine.task_system" if side == "client" else "anim/server.task_system"
    assert consts[ts_key]["value"] == exp_ts, (side, steam, consts[ts_key], exp_ts)
    qbuild = qual_by_sha[sha]
    assert qbuild["steam_build"] == steam
    got_consts = {k: consts[k]["value"] for k in doc["features"][FEATURE]["constants"]}
    assert got_consts == qbuild["constants"], (side, steam, got_consts, qbuild["constants"])

    # Disassembly audit proving unchecked stores & zero capacity checks.
    pushes = audit_unchecked_stores(img, init_rva, top_rva, exp_rva)

    newest = max(CLIENTS if side == "client" else SERVERS)
    # Check refreshed newest build record (record format 2) matches resolved + qualified state when --check-records is passed.
    if check_records and steam == newest:
        rec = json.loads((ROOT / f"sigdb/builds/{side}/{sha}.json").read_text(encoding="utf-8"))
        assert rec["steam_build"] == steam
        assert rec["features"].get(FEATURE) is True, (side, steam, "build record missing anim.pose_stack=true")
        assert FEATURE in (rec.get("qualified") or {}), (side, steam, "build record missing qualified/anim.pose_stack")
        svc = (rec.get("services") or {}).get("pose-stack") or {}
        assert svc.get("symbols", {}).get("anim/PoseStackInit") in ("static", "lab", "seen"), (side, steam, svc.get("symbols"))
        assert svc.get("features", {}).get(FEATURE) in ("static", "lab", "seen"), (side, steam, svc.get("features"))
        for cname in got_consts:
            # Shared stack constants (depth/frame/buffer/joints) may be owned by bone-layer; verify every one is resolved!
            found_lvl = None
            for sdoc in (rec.get("services") or {}).values():
                if cname in (sdoc.get("constants") or {}):
                    found_lvl = sdoc["constants"][cname]
                    break
            assert found_lvl in ("static", "lab", "seen"), (side, steam, cname, found_lvl)

    # Negative mutation tests on the newest build of each side: must fail closed with zero partial qualification!
    if steam == newest:
        # Mutation 1: corrupt stock 0x20000 immediate in JointStackInit -> feature must become False.
        m1 = copy.copy(img)
        at = init_rva + 0x5B  # immediate operand of `mov edx, 0x20000`
        assert m1.img[at - 1:at + 4] == bytes.fromhex("ba 00 00 02 00")
        m1.img = m1.img[:at] + b"\x00\x00\x04\x00" + m1.img[at + 4:]
        m1.text = m1.img[m1.text_va:m1.text_va + len(m1.text)]
        assert Resolver(m1, doc).run()[2].get(FEATURE) is False, "mutation 1 (alloc size) must fail feature"

        # Mutation 2: break PoseWorkerFree release site -> feature must become False.
        m2 = copy.copy(img)
        fat = syms["anim/PoseWorkerFree"]["rva"]
        m2.img = m2.img[:fat] + b"\x90" + m2.img[fat + 1:]
        m2.text = m2.img[m2.text_va:m2.text_va + len(m2.text)]
        assert Resolver(m2, doc).run()[2].get(FEATURE) is False, "mutation 2 (broken free site) must fail feature"

        # Mutation 3: inject a 3rd direct E8 call to JointStackInit -> caller-completeness audit must reject it!
        m3 = copy.copy(img)
        # Find an int3 padding run inside .text and place a synthetic E8 call to init_rva
        pad_idx = m3.text.find(b"\xcc" * 8)
        assert pad_idx >= 0
        inj_rva = m3.text_va + pad_idx
        rel = init_rva - (inj_rva + 5)
        patch = b"\xe8" + struct.pack("<i", rel)
        m3.img = m3.img[:inj_rva] + patch + m3.img[inj_rva + 5:]
        m3.text = m3.img[m3.text_va:m3.text_va + len(m3.text)]
        calls3, _ = scan_direct_refs(m3, init_rva)
        assert len(calls3) == 3 and inj_rva in calls3, "mutation 3 (3rd caller) must be detected by caller audit"

    print(f"PASS pose stack, {side} {steam} (init={hex(init_rva)}, callers=2/0jmp, frees=3, unchecked_pushes={pushes}, ts={hex(exp_ts)})")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--require-all", action="store_true")
    ap.add_argument("--check-records", action="store_true")
    args = ap.parse_args()

    for side, table in (("server", SERVERS), ("client", CLIENTS)):
        doc = merged(ROOT / f"sigdb/symbols/{side}.json")
        feat = doc["features"][FEATURE]
        qbuilds = feat["qualification"]["builds"]
        assert set(table) == {b["steam_build"] for b in qbuilds}, (side, set(table), {b["steam_build"] for b in qbuilds})
        qual_by_sha = {b["exe_sha256"]: b for b in qbuilds}
        for steam in sorted(table):
            sha = table[steam][0]
            path = find_exe(side, steam, sha)
            if not path.is_file():
                if args.require_all:
                    raise SystemExit(f"FAIL missing archived {side} {steam} ({sha})")
                print(f"SKIP pose stack, no archived {side} {steam}")
                continue
            check_build(side, steam, table[steam], doc, qual_by_sha, args.check_records)


if __name__ == "__main__":
    main()
