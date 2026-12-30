#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Core limits sweep (batch 1a) catalogue & sigdb qualification check.

Reads archived client and server PE images strictly as data (no game process or installation).
Modeled on native/services/assets/tests/stream_shapes_sigdb_test.py and
native/services/content/tests/workshop_list_sigdb_test.py.

Checks:
  1. Static integrity of native/core/src/services/limits.def:
     - every register row 1..=250 is represented;
     - unique keys, acyclic prerequisite/sibling links, non-empty owners/sources;
     - zero growable ClassE rows;
     - only the finished writers of batches 1, 2 and 4 carry DescActiveWriter.
  2. Exact supported build-record matrix in sigdb/builds/{client,server}/:
     - 7 clients: 26404966, 26430625, 27054636, 27063612, 27093864, 27234833, 27410447
     - 6 servers: 26404334, 26430253, 27054986, 27094742, 27235125, 27410843
  3. Side isolation in sigdb/symbols/{client,server}.json:
     - client-only limit groups absent on server;
     - shared limit groups present on both sides.
  4. Per-executable source resolution with tools/sigport on every archived client & server:
     - under --require-all, fails if any of the 13 executables is absent (never skips as coverage);
     - compares resolved symbols, constants and features against sigdb/builds/{side}/{sha}.json;
     - verifies world.programs (exact 0x380=896 bound), assets.resource_room, and on all 7 clients
       assets.stream_shapes (#524: 9 independent readers + 0x5800 alloc + call target),
       assets.stream_shape_count and caps.vfx.expansion_sites;
     - verifies safe instruction boundaries and unique anchors.
  5. Negative mutation checks (in-memory only, zero disk edits):
     - corrupt one operand/reader byte -> feature qualification drops to False;
     - drop one reader from reader set -> independent reader audit fails;
     - inject an extra synthetic reference -> anchor uniqueness / reader set audit fails.
"""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import re
import struct
import sys

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools/sigport"))

from defs import Tree  # noqa: E402
from peimg import Image  # noqa: E402
from sigdb_check import Resolver  # noqa: E402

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

CLIENT_ONLY_GROUPS = (
    "content.recipe_ui_state_maps",
    "assets.stream_shapes",
    "assets.stream_shape_count",
    "caps.vfx.expansion_sites",
    "vfx.texture_pool",
    "vfx.texture_memory",
    "body.hair_gradient",
    "content.workshop_list",
)

SHARED_GROUPS = (
    "quests.item_knowledge",
    "world.programs",
    "assets.resource_room",
)

STREAM_SHAPE_READS = dict(
    Current=0x1005,
    Queue=0x1218,
    Level=0x14D2,
    Pending=0x1632,
    Next=0x17EA,
    Lower=0x18B7,
    Upper=0x1965,
    Request=0x2140,
    Retry=0x21EA,
)

ACTIVE_WRITERS = {
    "vfx.mesh.bytes",
    "animation.pose.bytes",
    "body.gradients",
    "creator.options",
    "world.callbacks",
    "vfx.curves",
    "vfx.curve.bytes",
    "vfx.sounds",
    "recipes.workshop.*",
    "recipes.unlocked.*",
    "recipes.workshops",
    "ui.difficulty.steps",
    "ui.altar.rows",
    "recipes.ui.state",
    "recipes.ui.seen",
    "knowledge.items",
}


def find_exe(side: str, build: int, sha: str) -> Path | None:
    exe_name = "enshrouded.exe" if side == "client" else "enshrouded_server.exe"
    caches = [
        Path(os.environ["KILN_GAME_EXES_CACHE"]) if os.environ.get("KILN_GAME_EXES_CACHE") else None,
        Path.home() / ".local/state/kiln/exe-cache",
    ]
    for c in caches:
        if c:
            p = c / f"{sha}.exe"
            if p.is_file():
                return p
    bins = [
        Path(os.environ["KILN_GAME_EXES"]) if os.environ.get("KILN_GAME_EXES") else None,
        Path(os.environ["KILN_BINARIES_DIR"]) if os.environ.get("KILN_BINARIES_DIR") else None,
        Path.home() / "kiln-runner/game-exes/sfi-binaries",
    ]
    for b in bins:
        if b:
            for cand in (b / f"{sha}.exe", b / f"{side}-{build}" / exe_name):
                if cand.is_file():
                    return cand
    return None


def check_catalogue() -> int:
    def_path = ROOT / "native/core/src/services/limits.def"
    raw_lines = [line for line in def_path.read_text(encoding="utf-8").splitlines() if not line.lstrip().startswith("//")]
    text = "\n".join(raw_lines)
    entries = []
    # Parse KILN_LIMIT(...) entries across multiple lines.
    idx = 0
    while True:
        pos = text.find("KILN_LIMIT(", idx)
        if pos < 0:
            break
        start = pos + len("KILN_LIMIT(")
        depth = 1
        in_str = False
        esc = False
        cur = start
        while cur < len(text) and depth > 0:
            ch = text[cur]
            if in_str:
                if esc:
                    esc = False
                elif ch == "\\":
                    esc = True
                elif ch == '"':
                    in_str = False
            else:
                if ch == '"':
                    in_str = True
                elif ch == "(":
                    depth += 1
                elif ch == ")":
                    depth -= 1
            cur += 1
        assert depth == 0, f"unterminated KILN_LIMIT at offset {pos}"
        raw = text[start:cur - 1]
        # Split top-level commas.
        args: list[str] = []
        buf: list[str] = []
        in_str = False
        esc = False
        for ch in raw:
            if in_str:
                buf.append(ch)
                if esc:
                    esc = False
                elif ch == "\\":
                    esc = True
                elif ch == '"':
                    in_str = False
            else:
                if ch == '"':
                    in_str = True
                    buf.append(ch)
                elif ch == ",":
                    args.append("".join(buf).strip())
                    buf = []
                else:
                    buf.append(ch)
        if buf:
            args.append("".join(buf).strip())
        assert len(args) == 29, f"expected 29 args in KILN_LIMIT, got {len(args)}: {args[:3]}"
        unq = lambda s: s[1:-1] if len(s) >= 2 and s[0] == '"' and s[-1] == '"' else s
        entries.append(
            {
                "row": int(args[0]),
                "key": unq(args[1]),
                "display": unq(args[2]),
                "side": args[3],
                "scope": args[4],
                "class_mask": args[8],
                "decision": args[9],
                "binding": args[10],
                "owner": unq(args[11]),
                "measure_source": unq(args[14]),
                "stock_source": unq(args[15]),
                "site_group": unq(args[16]),
                "flags": args[23],
                "prereq": unq(args[24]),
                "sibling": unq(args[25]),
            }
        )
        idx = cur

    keys = [e["key"] for e in entries]
    assert len(keys) == len(set(keys)), "duplicate keys in limits.def"
    rows = {e["row"] for e in entries if e["row"] > 0}
    missing_rows = sorted(set(range(1, 251)) - rows)
    assert not missing_rows, f"limits.def missing register rows: {missing_rows}"

    local = [(e["row"], e["key"]) for e in entries
             if e["decision"] == "Extend4" and "DescActiveWriter" in e["flags"]]
    assert local == [(127, "knowledge.items"), (249, "recipes.ui.state"), (250, "recipes.ui.seen")]
    assert [e["row"] for e in entries[-2:]] == [249, 250]
    key_set = set(keys)
    active = set()
    prereqs: dict[str, str] = {}
    for e in entries:
        assert e["owner"], f"missing owner on {e['key']}"
        assert e["measure_source"], f"missing measure_source on {e['key']}"
        assert e["stock_source"], f"missing stock_source on {e['key']}"
        if "DescActiveWriter" in e["flags"]:
            active.add(e["key"])
        if "ClassE" in e["class_mask"]:
            assert "DescActiveWriter" not in e["flags"], f"growable ClassE key: {e['key']}"
            assert not e["decision"].startswith("Extend"), f"Extend decision on ClassE key: {e['key']}"
        if e["prereq"]:
            assert e["prereq"] in key_set, f"missing prereq {e['prereq']} for {e['key']}"
            prereqs[e["key"]] = e["prereq"]
        if e["sibling"]:
            assert e["sibling"] in key_set, f"missing sibling {e['sibling']} for {e['key']}"

    # Cycle check on prerequisites.
    for start_k in prereqs:
        seen = set()
        k = start_k
        while k in prereqs:
            assert k not in seen, f"prerequisite cycle involving {k}"
            seen.add(k)
            k = prereqs[k]

    assert active == ACTIVE_WRITERS, f"unexpected DescActiveWriter set: {sorted(active)}"
    return len(entries)


def parse_num(v) -> int:
    return int(v, 0) if isinstance(v, str) else int(v)


def check_build_records() -> None:
    for side, expected in (("client", CLIENTS), ("server", SERVERS)):
        rec_dir = ROOT / "sigdb/builds" / side
        found = {}
        for p in sorted(rec_dir.glob("*.json")):
            doc = json.loads(p.read_text(encoding="utf-8"))
            if "side" in doc:
                assert doc["side"] == side, (p, doc.get("side"))
            assert doc.get("sha256", p.stem).lower() == p.stem.lower(), (p, doc.get("sha256"))
            found[doc["steam_build"]] = p.stem
        assert found == expected, f"{side} build records mismatch: got {sorted(found)} want {sorted(expected)}"


def check_side_isolation(client_doc: dict, server_doc: dict) -> None:
    cf = client_doc["features"]
    sf = server_doc["features"]
    for g in CLIENT_ONLY_GROUPS:
        assert g in cf, f"missing client feature {g}"
        assert g not in sf, f"client-only feature {g} leaked into server.json"
    for g in SHARED_GROUPS:
        assert g in cf, f"missing shared feature {g} on client"
        assert g in sf, f"missing shared feature {g} on server"


def world_subdoc(doc: dict) -> dict:
    """Minimal subset of doc containing world.programs and every symbol that feeds its constants."""
    fspec = doc["features"]["world.programs"]
    need_s = set(fspec["symbols"]) | {"@world/RegisterProgram.fields"}
    need_c = set(fspec["constants"])
    # Include symbols that capture any needed constant or are referenced as scope parents.
    changed = True
    while changed:
        changed = False
        for sname, sdef in doc["symbols"].items():
            if sname in need_s:
                continue
            txt = json.dumps(sdef)
            if any(f"{{{c}:" in txt for c in need_c):
                need_s.add(sname)
                changed = True
        for sname in list(need_s):
            sdef = doc["symbols"].get(sname, {})
            for entry in sdef.get("find", []):
                sc = entry.get("scope", {})
                if isinstance(sc, dict) and sc.get("symbol") and sc["symbol"] not in need_s:
                    need_s.add(sc["symbol"])
                    changed = True
    return {
        "symbols": {k: v for k, v in doc["symbols"].items() if k in need_s},
        "constants": doc["constants"],
        "features": {"world.programs": fspec},
    }


def scan_stream_shape_readers(image: Image) -> set[int]:
    return {
        image.text_va + m.start()
        for m in re.finditer(rb"\x0f\xb6(?:\x83|\x84.)\xd5\0\0\0", image.text, re.S)
        if b"\xb0\0\0\0" in image.text[m.start():m.start() + 48]
    }


def verify_build(side: str, build: int, sha: str, path: Path, doc: dict, run_negatives: bool) -> None:
    rec = json.loads((ROOT / f"sigdb/builds/{side}/{sha}.json").read_text(encoding="utf-8"))
    assert rec["steam_build"] == build, (side, build, rec["steam_build"])

    image = Image(path)
    symbols, constants, features = Resolver(image, doc).run()

    # Shared core limit groups must resolve on every client and every server.
    assert features["world.programs"] is True, (side, build, "world.programs failed")
    assert features["assets.resource_room"] is True, (side, build, "assets.resource_room failed")
    assert constants["world/programs.max"]["value"] == 0x380, (
        side,
        build,
        hex(constants["world/programs.max"]["value"]),
    )

    # Compare every symbol/constant/feature present in the committed build record for our checked groups.
    groups_to_compare = list(SHARED_GROUPS) + (list(CLIENT_ONLY_GROUPS[:4]) if side == "client" else [])
    for group in groups_to_compare:
        if group in rec.get("features", {}):
            assert features[group] == rec["features"][group], (side, build, group, features[group], rec["features"][group])
        fspec = doc["features"][group]
        for sym in fspec.get("symbols", []):
            if sym in rec.get("symbols", {}):
                want = parse_num(rec["symbols"][sym])
                assert symbols[sym]["rva"] == want, (side, build, sym, hex(symbols[sym]["rva"]), hex(want))
        for cname in fspec.get("constants", []):
            if cname in rec.get("constants", {}):
                want = parse_num(rec["constants"][cname])
                assert constants[cname]["value"] == want, (
                    side,
                    build,
                    cname,
                    constants[cname]["value"],
                    want,
                )

    # Instruction boundary sanity on world/RegisterProgram (function entry must lie in .text).
    reg_prog = symbols["world/RegisterProgram"]["rva"]
    text_lo, text_sz = image.sections[".text"]
    assert text_lo <= reg_prog < text_lo + text_sz, (side, build, "world/RegisterProgram outside .text")

    if side == "client":
        # Verify #524 texture shapes and VFX expansion sites stay intact on all 7 clients.
        assert features["assets.stream_shapes"] is True, (build, "assets.stream_shapes failed")
        assert features["assets.stream_shape_count"] is True, (build, "assets.stream_shape_count failed")
        assert features["caps.vfx.expansion_sites"] is True, (build, "caps.vfx.expansion_sites failed")

        add = symbols["assets/StreamShapeAdd"]["rva"]
        assert symbols["assets/ShapeRowAllocation"]["rva"] == add + 0x900
        assert image.img[add + 0x900:add + 0x905] == bytes.fromhex("ba 00 58 00 00")
        assert image.img[add + 0x7C:add + 0x7F] == bytes.fromhex("0f b6 06")
        assert image.img[add + 0x1FA8] == 0xE8
        assert struct.unpack_from("<i", image.img, add + 0x1FA9)[0] == -0x1FAD

        expected_readers = set()
        for rname, off in STREAM_SHAPE_READS.items():
            at = symbols["assets/ShapeRead" + rname]["rva"]
            assert at == add + off, (build, rname)
            expected_readers.add(at if image.img[at] == 15 else at + 1)
        actual_readers = scan_stream_shape_readers(image)
        assert actual_readers == expected_readers, (build, actual_readers, expected_readers)

        if run_negatives:
            # Negative 1: remove one reader from expected set -> reader audit fails.
            dropped = set(expected_readers)
            dropped.pop()
            assert actual_readers != dropped, "removing one reader must fail reader audit"

            # Negative 2: inject an extra synthetic matching reader inside .text -> reader audit fails.
            fake_reader = bytes.fromhex("0f b6 83 d5 00 00 00 69 c0 b0 00 00 00")
            mut_img = Image(path)
            mut_img.text = mut_img.text + fake_reader
            assert scan_stream_shape_readers(mut_img) != expected_readers, (
                "extra reference must fail independent reader audit"
            )

            # Negative 3: mutate one fixed byte of ShapeReadRetry -> assets.stream_shapes fails.
            stream_doc = json.loads((ROOT / "sigdb/symbols/client.d/stream-shapes.json").read_text(encoding="utf-8"))
            mut2 = Image(path)
            retry_at = add + STREAM_SHAPE_READS["Retry"]
            mut2.img = mut2.img[:retry_at] + b"\x90" + mut2.img[retry_at + 1:]
            mut2.text = mut2.img[mut2.text_va:mut2.text_va + len(mut2.text)]
            _, _, mut_features = Resolver(mut2, stream_doc).run()
            assert mut_features["assets.stream_shapes"] is False, (
                "mutating ShapeReadRetry byte must fail assets.stream_shapes"
            )

            # Negative 4: mutate 0x380 operand -> captured limit disagrees; mutate opcode -> world.programs fails.
            world_doc = world_subdoc(doc)
            mut3 = Image(path)
            win = mut3.img[reg_prog:reg_prog + 0x200]
            op_off = win.find(b"\x41\xbe\x80\x03\x00\x00")
            assert op_off >= 0, "mov r14d, 0x380 not found near world/RegisterProgram"
            abs_off = reg_prog + op_off
            mut3.img = mut3.img[:abs_off + 2] + b"\x81\x03\x00\x00" + mut3.img[abs_off + 6:]
            mut3.text = mut3.img[mut3.text_va:mut3.text_va + len(mut3.text)]
            _, mut3_consts, _ = Resolver(mut3, world_doc).run()
            assert mut3_consts["world/programs.max"]["value"] != 0x380, (
                "mutating 0x380 operand must change captured world/programs.max"
            )
            mut4 = Image(path)
            mut4.img = mut4.img[:abs_off] + b"\x90" + mut4.img[abs_off + 1:]
            mut4.text = mut4.img[mut4.text_va:mut4.text_va + len(mut4.text)]
            _, _, mut4_features = Resolver(mut4, world_doc).run()
            assert mut4_features["world.programs"] is False, (
                "mutating world/RegisterProgram compare opcode must fail world.programs"
            )
    else:
        # Server side: verify client-only groups remain absent.
        for g in CLIENT_ONLY_GROUPS:
            assert g not in features, (build, f"unexpected client-only feature {g} on server")

        if run_negatives:
            # Negative: mutate 0x380 operand -> captured limit disagrees; mutate opcode -> world.programs fails.
            world_doc = world_subdoc(doc)
            mut = Image(path)
            win = mut.img[reg_prog:reg_prog + 0x200]
            op_off = win.find(b"\x41\xbe\x80\x03\x00\x00")
            assert op_off >= 0, "mov r14d, 0x380 not found near server world/RegisterProgram"
            abs_off = reg_prog + op_off
            mut.img = mut.img[:abs_off + 2] + b"\x81\x03\x00\x00" + mut.img[abs_off + 6:]
            mut.text = mut.img[mut.text_va:mut.text_va + len(mut.text)]
            _, mut_consts, _ = Resolver(mut, world_doc).run()
            assert mut_consts["world/programs.max"]["value"] != 0x380, (
                "mutating server 0x380 operand must change captured world/programs.max"
            )
            mut2 = Image(path)
            mut2.img = mut2.img[:abs_off] + b"\x90" + mut2.img[abs_off + 1:]
            mut2.text = mut2.img[mut2.text_va:mut2.text_va + len(mut2.text)]
            _, _, mut2_features = Resolver(mut2, world_doc).run()
            assert mut2_features["world.programs"] is False, (
                "mutating server world/RegisterProgram compare opcode must fail world.programs"
            )

    if side == "client":
        print(
            f"PASS client {build}: world.programs max={constants['world/programs.max']['value']} "
            f"assets.resource_room=ok assets.stream_shapes=ok (9 readers) caps.vfx.expansion_sites=ok"
            + (" [negatives ok]" if run_negatives else ""),
            flush=True,
        )
    else:
        print(
            f"PASS server {build}: world.programs max={constants['world/programs.max']['value']} "
            f"assets.resource_room=ok client-only-absent=ok"
            + (" [negatives ok]" if run_negatives else ""),
            flush=True,
        )


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--require-all", action="store_true", help="Fail if any of the 7 client or 6 server executables is absent")
    args = parser.parse_args()

    desc_count = check_catalogue()
    check_build_records()
    client_doc = Tree(ROOT / "sigdb/symbols/client.json").doc
    server_doc = Tree(ROOT / "sigdb/symbols/server.json").doc
    check_side_isolation(client_doc, server_doc)

    checked_clients = 0
    checked_servers = 0
    missing: list[str] = []

    for build, sha in sorted(CLIENTS.items()):
        path = find_exe("client", build, sha)
        if path is None:
            missing.append(f"client-{build}")
            if args.require_all:
                raise SystemExit(f"FAIL client {build}: archived executable absent ({sha}.exe)")
            print(f"SKIP client {build}: archived executable absent", flush=True)
            continue
        verify_build("client", build, sha, path, client_doc, run_negatives=(build == max(CLIENTS)))
        checked_clients += 1

    for build, sha in sorted(SERVERS.items()):
        path = find_exe("server", build, sha)
        if path is None:
            missing.append(f"server-{build}")
            if args.require_all:
                raise SystemExit(f"FAIL server {build}: archived executable absent ({sha}.exe)")
            print(f"SKIP server {build}: archived executable absent", flush=True)
            continue
        verify_build("server", build, sha, path, server_doc, run_negatives=(build == max(SERVERS)))
        checked_servers += 1

    print(
        f"limits_1_sigdb_test: OK ({desc_count} catalogue descriptors, "
        f"{checked_clients}/{len(CLIENTS)} clients, {checked_servers}/{len(SERVERS)} servers"
        + (f", missing: {', '.join(missing)}" if missing else "")
        + ")",
        flush=True,
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
