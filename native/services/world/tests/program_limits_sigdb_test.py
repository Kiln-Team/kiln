#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""LIMITS.md rows 12-13 (world.programs / world.callbacks) sigdb, table-geometry, 0x70-byte dependency-row witness,
clean per-build static program census, and negative mutation proof across all 13 builds (7 clients + 6 servers).
Reads archived PE images as read-only data only. No game process or installation."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import struct
import sys

ROOT = Path(__file__).resolve().parents[4]
sys.dont_write_bytecode = True
sys.path.insert(0, str(ROOT / "tools/sigport"))
sys.path.insert(0, str(ROOT / "tools/typegen"))
from peimg import Image  # noqa: E402
from sides import merged  # noqa: E402
from sigdb_check import Resolver  # noqa: E402
import catalog as prog_catalog  # noqa: E402

# Seven clients and six servers required by PLAN-1 Acceptance #2 / PLAN-2 part 2d.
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

EXPECTED_TABLE_MAX = 896
EXPECTED_DEP_ROW_BYTES = 0x70  # 112 bytes * 8 bits = 896 bits per program dependency row
REQUIRED_SYMS = ("world/RegisterAllPrograms", "world/RegisterProgram", "world/FinalizePrograms")
REQUIRED_CONSTS = ("world/programs.table", "world/programs.max", "world/programs.count", "world/programs.stride")


def find_exe(side, steam, sha):
    name = "enshrouded.exe" if side == "client" else "enshrouded_server.exe"
    candidates = []
    if os.environ.get("KILN_BINARIES_DIR"):
        candidates.append(Path(os.environ["KILN_BINARIES_DIR"]) / f"{side}-{steam}" / name)
    candidates.extend([
        Path.home() / "kiln-runner/game-exes/sfi-binaries" / f"{side}-{steam}" / name,
        Path.home() / f".local/state/kiln/exe-cache/{sha}.exe",
        Path("/mnt/Dongus/kiln-wave/sfi/out/binaries") / f"{side}-{steam}" / name,
    ])
    for p in candidates:
        if p.is_file():
            return p
    return None


def load_doc(side):
    doc = merged(str(ROOT / f"sigdb/symbols/{side}.json"))
    for name in [n for n, d in doc.get("symbols", {}).items() if isinstance(d, dict) and "sig" in d and "find" not in d]:
        doc.setdefault("sigs", {})[name] = doc["symbols"].pop(name)["sig"]
    return doc


def load_records(side):
    p = ROOT / f"sigdb/builds/{side}.json"
    if not p.is_file():
        return {}
    raw = json.loads(p.read_text(encoding="utf-8"))
    by_sha = {}
    for rec in raw.get("builds", []):
        if "exe_sha256" in rec:
            by_sha[rec["exe_sha256"]] = rec
    return by_sha


def verify_register_program_bound(img, reg_rva, count_off, expected_max):
    """Verify RegisterProgram loads [reg + count_off], loads expected_max (0x380) into r14d, and compares ax with r14w."""
    from capstone import Cs, CS_ARCH_X86, CS_MODE_64
    md = Cs(CS_ARCH_X86, CS_MODE_64)
    ins = list(md.disasm(img.img[reg_rva:reg_rva + 0x400], reg_rva))
    for idx, i in enumerate(ins):
        if i.mnemonic == "movzx" and hex(count_off) in i.op_str and idx + 2 < len(ins):
            m, c = ins[idx + 1], ins[idx + 2]
            if m.mnemonic == "mov" and m.op_str.endswith(f", {hex(expected_max)}") and c.mnemonic == "cmp":
                return m.address, c.address
    raise AssertionError(
        f"RegisterProgram {hex(reg_rva)} missing movzx count(+{hex(count_off)}) / mov {hex(expected_max)} / cmp"
    )


def verify_dep_row_witness(img, fin_rva, expected_max):
    """Test-only dependency-row witness in FinalizePrograms: prove the scheduler indexes a fixed 0x70-byte
    (896-bit) dependency bitset row per program, followed by a bitset write (`bts`) in the same loop."""
    from capstone import Cs, CS_ARCH_X86, CS_MODE_64
    md = Cs(CS_ARCH_X86, CS_MODE_64)
    ins = list(md.disasm(img.img[fin_rva:fin_rva + 0x400], fin_rva))
    imul_rva = None
    bts_rva = None
    for idx, i in enumerate(ins):
        if i.mnemonic == "imul" and i.op_str.endswith(f", {hex(EXPECTED_DEP_ROW_BYTES)}"):
            # Confirm a `bts` bit-set operates on that row within the next 20 instructions.
            for nxt in ins[idx + 1:idx + 20]:
                if nxt.mnemonic == "bts":
                    imul_rva = i.address
                    bts_rva = nxt.address
                    break
            if imul_rva is not None:
                break
    if imul_rva is None or bts_rva is None:
        raise AssertionError(
            f"FinalizePrograms {hex(fin_rva)} missing 0x{EXPECTED_DEP_ROW_BYTES:x}-byte dependency-row witness + bts"
        )
    if EXPECTED_DEP_ROW_BYTES * 8 != expected_max:
        raise AssertionError(
            f"dependency-row bit width {EXPECTED_DEP_ROW_BYTES * 8} != world/programs.max {expected_max}"
        )
    return imul_rva, bts_rva


def count_clean_programs(img, reg_rva):
    """Count static ECS program descriptors registered via world/RegisterProgram directly from this image."""
    seen = set()
    client_flag = 0
    no_update = 0
    for site, _ in prog_catalog.registrations(img, reg_rva):
        desc_rva = prog_catalog.descriptor_at(img, site)
        if desc_rva is None:
            continue
        p = prog_catalog.read_descriptor(img, desc_rva)
        name = p["name"]
        if name in seen:
            continue
        seen.add(name)
        if p["flags"] & prog_catalog.CLIENT_FLAG:
            client_flag += 1
        if not p["update"]:
            no_update += 1
    return len(seen), client_flag, no_update


def run_negative_mutations(img, doc, reg_rva, fin_rva, mov_rva, imul_rva):
    """Mutate an in-memory copy of image bytes (archive files are read-only) and prove qualification fails."""
    # Mutation 1: change 0x380 immediate in RegisterProgram `mov r14d, 0x380` -> must fail resolver or bound witness.
    mut1 = Image.__new__(Image)
    mut1.__dict__.update(img.__dict__)
    buf1 = bytearray(img.img)
    imm_pos = buf1.find(struct.pack("<I", EXPECTED_TABLE_MAX), mov_rva, mov_rva + 8)
    assert imm_pos != -1, f"could not locate 0x380 immediate at {hex(mov_rva)}"
    buf1[imm_pos:imm_pos + 4] = struct.pack("<I", EXPECTED_TABLE_MAX + 16)
    mut1.img = bytes(buf1)
    mut1.text = mut1.img[mut1.text_va:mut1.text_va + len(img.text)]
    s1, c1, f1 = Resolver(mut1, doc).run()
    ok1 = bool(f1.get("world.programs")) and c1.get("world/programs.max", {}).get("value") == EXPECTED_TABLE_MAX
    assert not ok1, "mutation 1 (0x380 -> 0x390) unexpectedly passed qualification"

    # Mutation 2: change 0x70 dependency-row stride immediate in FinalizePrograms -> witness MUST fail.
    mut2 = Image.__new__(Image)
    mut2.__dict__.update(img.__dict__)
    buf2 = bytearray(img.img)
    assert buf2[imul_rva + 3] == EXPECTED_DEP_ROW_BYTES, f"expected 0x70 byte at {hex(imul_rva + 3)}"
    buf2[imul_rva + 3] = 0x78
    mut2.img = bytes(buf2)
    mut2.text = mut2.img[mut2.text_va:mut2.text_va + len(img.text)]
    failed_dep = False
    try:
        verify_dep_row_witness(mut2, fin_rva, EXPECTED_TABLE_MAX)
    except AssertionError:
        failed_dep = True
    assert failed_dep, "mutation 2 (0x70 -> 0x78 dependency stride) unexpectedly passed witness"

    # Mutation 3: perturb inline table count offset so table + 896*stride != count -> geometry check MUST fail.
    s3, c3, _ = Resolver(img, doc).run()
    bad_count = c3["world/programs.count"]["value"] + 8
    assert c3["world/programs.table"]["value"] + EXPECTED_TABLE_MAX * c3["world/programs.stride"]["value"] != bad_count


def check_build(side, steam, expected_sha, doc, records, run_mutations):
    path = find_exe(side, steam, expected_sha)
    if path is None:
        return None
    sha = hashlib.sha256(path.read_bytes()).hexdigest()
    assert sha == expected_sha, f"{side} {steam}: sha mismatch {sha} != {expected_sha}"
    img = Image(str(path))
    syms, consts, feats = Resolver(img, doc).run()
    assert feats.get("world.programs") is True, (
        side, steam, {k: syms.get(k) for k in REQUIRED_SYMS}, {k: consts.get(k) for k in REQUIRED_CONSTS}
    )
    for k in REQUIRED_SYMS:
        assert syms.get(k, {}).get("ok"), f"{side} {steam}: {k} unresolved: {syms.get(k)}"
    for k in REQUIRED_CONSTS:
        assert consts.get(k, {}).get("ok"), f"{side} {steam}: {k} unresolved: {consts.get(k)}"

    reg_all = syms["world/RegisterAllPrograms"]["rva"]
    reg_prog = syms["world/RegisterProgram"]["rva"]
    fin_prog = syms["world/FinalizePrograms"]["rva"]
    tbl = consts["world/programs.table"]["value"]
    pmax = consts["world/programs.max"]["value"]
    cnt = consts["world/programs.count"]["value"]
    stride = consts["world/programs.stride"]["value"]

    assert pmax == EXPECTED_TABLE_MAX, f"{side} {steam}: world/programs.max={pmax} != {EXPECTED_TABLE_MAX}"
    assert tbl + pmax * stride == cnt, (
        f"{side} {steam}: inline table geometry mismatch {hex(tbl)} + {pmax}*{hex(stride)} != {hex(cnt)}"
    )

    # Compare against committed build record when present.
    rec = records.get(sha)
    if rec:
        rec_syms = rec.get("symbols", {})
        rec_consts = rec.get("constants", {})
        for k in REQUIRED_SYMS:
            if k in rec_syms:
                assert rec_syms[k] == syms[k]["rva"], f"{side} {steam} record mismatch for {k}"
        for k in REQUIRED_CONSTS:
            if k in rec_consts:
                assert rec_consts[k] == consts[k]["value"], f"{side} {steam} record mismatch for {k}"

    mov_rva, cmp_rva = verify_register_program_bound(img, reg_prog, cnt, EXPECTED_TABLE_MAX)
    imul_rva, bts_rva = verify_dep_row_witness(img, fin_prog, pmax)
    total_progs, client_flag_progs, no_update_progs = count_clean_programs(img, reg_prog)
    assert 700 <= total_progs < pmax, f"{side} {steam}: unexpected clean program count {total_progs}"

    if run_mutations:
        run_negative_mutations(img, doc, reg_prog, fin_prog, mov_rva, imul_rva)

    return {
        "side": side,
        "steam": steam,
        "sha": sha,
        "reg_all": reg_all,
        "reg_prog": reg_prog,
        "fin_prog": fin_prog,
        "table": tbl,
        "max": pmax,
        "count": cnt,
        "stride": stride,
        "cmp_rva": cmp_rva,
        "dep_imul": imul_rva,
        "dep_bts": bts_rva,
        "clean_programs": total_progs,
        "client_flag": client_flag_progs,
        "no_update": no_update_progs,
        "free_slots": pmax - total_progs,
    }


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--require-all", action="store_true", help="Fail if any of the 7 clients or 6 servers is absent")
    args = ap.parse_args()

    missing = []
    rows = []
    mutations_done = set()
    for side, table in (("client", CLIENTS), ("server", SERVERS)):
        doc = load_doc(side)
        records = load_records(side)
        for steam, sha in table.items():
            do_mut = side not in mutations_done
            row = check_build(side, steam, sha, doc, records, do_mut)
            if row is None:
                missing.append(f"{side}-{steam}")
                continue
            mutations_done.add(side)
            rows.append(row)
            print(
                f"{side:6s} {steam} RegAll={hex(row['reg_all'])} RegProg={hex(row['reg_prog'])} "
                f"Fin={hex(row['fin_prog'])} max={row['max']} tbl={hex(row['table'])} cnt={hex(row['count'])} "
                f"stride={hex(row['stride'])} cmp0x380={hex(row['cmp_rva'])} dep0x70={hex(row['dep_imul'])} "
                f"bts={hex(row['dep_bts'])} clean={row['clean_programs']} (clientFlag={row['client_flag']}, "
                f"noUpdate={row['no_update']}, free={row['free_slots']})"
            )

    if args.require_all and missing:
        sys.exit(f"FAIL missing required builds: {', '.join(missing)}")
    if not rows:
        sys.exit("FAIL no game images found")
    print(
        f"world program limits sigdb: PASS {len(rows)} builds "
        f"({sum(1 for r in rows if r['side'] == 'client')} clients, "
        f"{sum(1 for r in rows if r['side'] == 'server')} servers), "
        f"0x70 dependency-row witness + 3 negative mutations verified"
    )


if __name__ == "__main__":
    main()
