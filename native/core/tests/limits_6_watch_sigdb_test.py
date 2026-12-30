#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""LIMITS.md Part 2 watch-lane sigdb verification across all 13 archived game builds.

Covers:
  - Row 125 (knowledge.triggers): quests.watch_triggers (server + client)
  - Row  75 (animation.graph.bytes): build.watch_anim_graph (server + client)
  - Row  89 (water.display.messages): build.watch_water_display (client only)
  - Row 131 (ui.widgets.*): ui.watch_widgets (client only)
  - Side isolation and limits.def alignment (including Part 1 row 19 DescExcludesNullSlot
    and rows 128/129 in client.d/limits-map.json, verified deeply by limits_5_map_sigdb_test.py).

Reads archived client and server PE images strictly as data (no game execution). Run with:
    python3 -I native/core/tests/limits_6_watch_sigdb_test.py --require-all
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import sys
import time

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools/sigport"))

from peimg import Image  # noqa: E402
from sides import merged  # noqa: E402
from sigdb_check import HOLE, WIDTH, Resolver, parse  # noqa: E402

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

BOTH_FEATURES = ("quests.watch_triggers", "build.watch_anim_graph")
CLIENT_ONLY_FEATURES = ("build.watch_water_display", "ui.watch_widgets")
MAP_CLIENT_ONLY_FEATURES = ("markers.map_lists", "markers.map_submenus")

HOLE_RE = re.compile(r"\{([A-Za-z0-9_./@-]+):([a-z0-9]+)\}")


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
    for parent in ROOT.parents:
        cand_root = parent / "sfi/out/binaries"
        if cand_root.is_dir():
            bins.append(cand_root)
            break
    subdir = "client" if side == "client" else "server"
    for b in bins:
        if not b or not b.is_dir():
            continue
        for cand in (
            b / subdir / str(build) / exe_name,
            b / f"{subdir}-{build}" / exe_name,
            b / str(build) / exe_name,
            b / f"{sha}.exe",
        ):
            if cand.is_file():
                return cand
    return None


def build_subdoc(full_doc: dict, features: tuple[str, ...]) -> dict:
    """Extracts the minimal self-contained symbol/constant closure for `features`."""
    need_c: set[str] = set()
    need_s: set[str] = set()
    for fname in features:
        f = full_doc["features"][fname]
        need_c.update(f.get("constants", ()))
        need_s.update(f.get("symbols", ()))

    # Transitively pull in scope anchors and symbol/constant providers.
    all_syms = full_doc["symbols"]
    changed = True
    while changed:
        changed = False
        for sname, sdef in all_syms.items():
            finds = sdef.get("find", ())
            if sname in need_s:
                for st in finds:
                    sc = (st.get("scope") or {}).get("symbol")
                    if sc and sc in all_syms and sc not in need_s:
                        need_s.add(sc)
                        changed = True
            else:
                captured = set()
                for st in finds:
                    for name, _ty in HOLE_RE.findall(st.get("pattern", "")):
                        captured.add(name)
                if (captured & need_c) or (captured & need_s):
                    need_s.add(sname)
                    changed = True

    # Pull in any symbol referenced by scope even if defined only via rel32 capture.
    extra_s = set(need_s)
    for sname in list(need_s):
        for st in all_syms.get(sname, {}).get("find", ()):
            sc = (st.get("scope") or {}).get("symbol")
            if sc and sc not in all_syms:
                # Captured by another symbol's rel32/rip32 hole.
                for prov, pdef in all_syms.items():
                    for pst in pdef.get("find", ()):
                        if any(n == sc for n, _ in HOLE_RE.findall(pst.get("pattern", ""))):
                            extra_s.add(prov)
    need_s = extra_s

    # Re-close scope dependencies of newly added providers.
    changed = True
    while changed:
        changed = False
        for sname in list(need_s):
            for st in all_syms.get(sname, {}).get("find", ()):
                sc = (st.get("scope") or {}).get("symbol")
                if sc and sc in all_syms and sc not in need_s:
                    need_s.add(sc)
                    changed = True

    # Include every constant captured by the chosen symbols so Resolver tracks votes cleanly.
    all_consts = full_doc["constants"]
    sub_consts: dict[str, dict] = {c: all_consts[c] for c in need_c if c in all_consts}
    for sname in need_s:
        for st in all_syms[sname].get("find", ()):
            for name, _ty in HOLE_RE.findall(st.get("pattern", "")):
                if name in all_consts and name not in sub_consts:
                    sub_consts[name] = all_consts[name]

    return {
        "format": full_doc["format"],
        "side": full_doc["side"],
        "symbols": {k: all_syms[k] for k in sorted(need_s)},
        "constants": dict(sorted(sub_consts.items())),
        "features": {k: full_doc["features"][k] for k in features},
    }


def first_fixed_byte_offset(pattern: str) -> int:
    pos = 0
    for tok in re.findall(r"\{[^}]+\}|\?\?|\?|[0-9A-Fa-f]{2}", pattern):
        m = HOLE.fullmatch(tok)
        if m:
            pos += WIDTH[m.group(2)]
        elif tok.startswith("?"):
            pos += 1
        else:
            return pos
    raise AssertionError(f"no fixed byte in pattern: {pattern}")


def mutate_image_bytes(img: Image, rva: int, replacement: bytes) -> Image:
    mut = object.__new__(Image)
    mut.base = img.base
    mut.sections = img.sections
    mut.text_va = img.text_va
    buf = bytearray(img.img)
    buf[rva : rva + len(replacement)] = replacement
    mut.img = bytes(buf)
    mut.text = mut.img[img.text_va : img.text_va + len(img.text)]
    return mut


def check_static_schema(srv_doc: dict, cli_doc: dict) -> None:
    srv_frag = json.loads((ROOT / "sigdb/symbols/server.d/watch-limits.json").read_text(encoding="utf-8"))
    cli_frag = json.loads((ROOT / "sigdb/symbols/client.d/watch-limits.json").read_text(encoding="utf-8"))
    assert srv_frag["side"] == "server"
    assert cli_frag["side"] == "client"
    assert cli_frag.get("extends") == "server.d/watch-limits.json"

    for fn in BOTH_FEATURES:
        assert fn in srv_doc["features"], f"missing {fn} on server"
        assert fn in cli_doc["features"], f"missing {fn} on client"
        srv_builds = {b["steam_build"]: b for b in srv_doc["features"][fn]["qualification"]["builds"]}
        cli_builds = {b["steam_build"]: b for b in cli_doc["features"][fn]["qualification"]["builds"]}
        assert set(srv_builds) == set(SERVERS), (fn, set(srv_builds))
        assert set(cli_builds) == set(CLIENTS), (fn, set(cli_builds))
        for b, sha in SERVERS.items():
            assert srv_builds[b]["exe_sha256"] == sha
        for b, sha in CLIENTS.items():
            assert cli_builds[b]["exe_sha256"] == sha

    for fn in CLIENT_ONLY_FEATURES + MAP_CLIENT_ONLY_FEATURES:
        assert fn not in srv_doc["features"], f"{fn} leaked into server.json"
        assert fn in cli_doc["features"], f"missing {fn} on client"
        cli_builds = {b["steam_build"]: b for b in cli_doc["features"][fn]["qualification"]["builds"]}
        assert set(cli_builds) == set(CLIENTS), (fn, set(cli_builds))
        for b, sha in CLIENTS.items():
            assert cli_builds[b]["exe_sha256"] == sha

    # Unknown SHA must never appear in any watch qualification block.
    bogus_sha = "0" * 64
    for doc in (srv_doc, cli_doc):
        for fn in BOTH_FEATURES + CLIENT_ONLY_FEATURES + MAP_CLIENT_ONLY_FEATURES:
            f = doc["features"].get(fn)
            if f:
                shas = {b["exe_sha256"] for b in f["qualification"]["builds"]}
                assert bogus_sha not in shas

    # Alignment with limits.def (Part 1 row 19 DescExcludesNullSlot + all Part 2 watch rows).
    limits_def = (ROOT / "native/core/src/services/limits.def").read_text(encoding="utf-8")
    assert 'KILN_LIMIT(19, "vfx.mesh.records"' in limits_def
    row19_pos = limits_def.index('KILN_LIMIT(19, "vfx.mesh.records"')
    row19_chunk = limits_def[row19_pos : row19_pos + 500]
    assert "DescExcludesNullSlot" in row19_chunk and "1023ULL" in row19_chunk
    for row, key in (
        (75, "animation.graph.bytes"),
        (89, "water.display.messages"),
        (125, "knowledge.triggers"),
        (128, "map.display.*"),
        (129, "map.menu.*"),
        (131, "ui.widgets.*"),
        (243, "world.store.instances"),
    ):
        assert f'KILN_LIMIT({row}, "{key}"' in limits_def, (row, key)
    print("PASS static schema, side isolation, qualification SHAs, and limits.def alignment", flush=True)


def verify_build(
    side: str,
    build: int,
    sha: str,
    path: Path,
    subdoc: dict,
    full_doc: dict,
    features: tuple[str, ...],
    own_watch_syms: dict[str, list[str]],
    client_only_frag_syms: dict[str, dict] | None,
    run_negatives: bool,
) -> int:
    actual_sha = hashlib.sha256(path.read_bytes()).hexdigest()
    assert actual_sha == sha, (side, build, actual_sha, sha)

    img = Image(path)
    syms, consts, feats = Resolver(img, subdoc).run()

    for fn in features:
        assert feats[fn] is True, (side, build, fn, syms, consts)
        qbuilds = {b["exe_sha256"]: b for b in full_doc["features"][fn]["qualification"]["builds"]}
        assert sha in qbuilds, (side, build, fn)
        for cname, expected in qbuilds[sha]["constants"].items():
            assert consts[cname]["ok"], (side, build, fn, cname, consts[cname])
            assert consts[cname]["value"] == expected, (
                side,
                build,
                fn,
                cname,
                consts[cname]["value"],
                expected,
            )

    cv = lambda k: consts[k]["value"]
    # Cross-constant invariants.
    assert cv("quests/queue.count") == 8 and cv("quests/queue.capacity") == 2048, (side, build)
    assert cv("build/anim_sys.alloc") == 0 and cv("build/anim_graph.server_size") == 44 * 1024 * 1024, (side, build)
    assert cv("build/heap.name_len") == cv("build/heap.name_ptr") + 8, (side, build)

    if side == "client":
        assert cv("build/anim_graph.client_size") == 25 * 1024 * 1024, (side, build)
        assert cv("build/anim_graph.pred_size") == 16 * 1024 * 1024, (side, build)
        assert cv("build/anim_graph.pred_off") - cv("build/anim_graph.client_off") == 0x110, (side, build)
        assert cv("build/water.msg_queue_stock") == 1024, (side, build)
        assert cv("build/water.msg_queue_write") == cv("build/water.msg_queue_cap") + 8, (side, build)
        assert cv("build/water.msg_queue_read") == cv("build/water.msg_queue_write") + 8, (side, build)
        assert cv("ui/hmap.count") == cv("ui/hmap.max") + 4, (side, build)
        assert (
            cv("ui/widgets.cap_press"),
            cv("ui/widgets.cap_records"),
            cv("ui/widgets.cap_hit"),
            cv("ui/widgets.cap_layout"),
            cv("ui/widgets.cap_styles"),
        ) == (128, 256, 256, 1024, 1025), (side, build)
    elif client_only_frag_syms:
        # Confirm unscoped client-only watch patterns have zero hits on dedicated servers.
        res = Resolver(img, subdoc)
        for sname, sdef in client_only_frag_syms.items():
            for st in sdef.get("find", ()):
                if st.get("scope"):
                    continue
                rx, _, _ = parse(st["pattern"])
                hits = res.scan(rx, img.text_va, img.text_va + len(img.text), limit=2)
                assert hits == [], (side, build, f"client-only symbol {sname} matched server at {[hex(h) for h in hits]}")

    neg_count = 0
    if run_negatives:
        res = Resolver(img, subdoc)
        for sname, owners in own_watch_syms.items():
            sdef = subdoc["symbols"][sname]
            assert syms[sname]["ok"], (side, build, sname)
            st = sdef["find"][0]
            pat = st["pattern"]
            rx, _, _ = parse(pat)
            sc = st.get("scope")
            if sc:
                lo = syms[sc["symbol"]]["rva"]
                hits = res.scan(rx, lo, lo + sc["size"], limit=4)
            else:
                hits = res.scan(rx, img.text_va, img.text_va + len(img.text), limit=4)
            assert len(hits) == 1, (side, build, sname, [hex(h) for h in hits])
            hit_rva = hits[0]
            byte_off = first_fixed_byte_offset(pat)
            abs_off = hit_rva + byte_off
            orig = img.img[abs_off]
            flipped = bytes([0x90 if orig != 0x90 else 0xCC])
            mut = mutate_image_bytes(img, abs_off, flipped)
            _, _, mfeats = Resolver(mut, subdoc).run()
            assert all(mfeats[fn] is False for fn in owners), (
                side,
                build,
                f"mutation of {sname}@{abs_off:#x} did not fail {owners}: {mfeats}",
            )
            neg_count += 1

    extra = f" [{neg_count} negative mutations ok]" if run_negatives else ""
    if side == "client":
        print(
            f"PASS client {build} ({sha[:8]}): triggers=on anim=on(off={cv('build/anim_graph.client_off'):#x}) "
            f"water_q=on(cap={cv('build/water.msg_queue_cap'):#x}) widgets=on(ctx={cv('ui/sys.context'):#x}){extra}",
            flush=True,
        )
    else:
        print(
            f"PASS server {build} ({sha[:8]}): triggers=on anim=on client_only_hits=0{extra}",
            flush=True,
        )
    return neg_count


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--require-all", action="store_true", help="fail if any of the 13 archived builds is missing")
    args = ap.parse_args()

    t0 = time.monotonic()
    srv_doc = merged(str(ROOT / "sigdb/symbols/server.json"))
    cli_doc = merged(str(ROOT / "sigdb/symbols/client.json"))
    check_static_schema(srv_doc, cli_doc)

    srv_features = BOTH_FEATURES
    cli_features = BOTH_FEATURES + CLIENT_ONLY_FEATURES
    srv_sub = build_subdoc(srv_doc, srv_features)
    cli_sub = build_subdoc(cli_doc, cli_features)

    srv_frag = json.loads((ROOT / "sigdb/symbols/server.d/watch-limits.json").read_text(encoding="utf-8"))
    cli_frag = json.loads((ROOT / "sigdb/symbols/client.d/watch-limits.json").read_text(encoding="utf-8"))

    # Watch symbols whose single-byte mutation must flip their owning feature(s).
    srv_own_syms = {
        "quests/KnowledgeApplyQueue": ["quests.watch_triggers"],
        "@build/AnimSystem.alloc": ["build.watch_anim_graph"],
        "@build/AnimGraphServer.size": ["build.watch_anim_graph"],
    }
    cli_own_syms = {
        "quests/KnowledgeApplyQueue": ["quests.watch_triggers"],
        "@build/AnimSystem.alloc": ["build.watch_anim_graph"],
        "@build/AnimGraphServer.size": ["build.watch_anim_graph"],
        "@build/AnimGraphClient.pair": ["build.watch_anim_graph"],
        "@build/WaterDisplayQueue.fields": ["build.watch_water_display"],
        "@ui/SysContext.endFrame": ["ui.watch_widgets"],
        "@ui/WidgetMaps.init": ["ui.watch_widgets"],
        "@ui/WidgetMaps.stylesObj": ["ui.watch_widgets"],
        "@ui/WidgetMaps.stylesMap": ["ui.watch_widgets"],
        "@ui/WidgetMapCreate.max": ["ui.watch_widgets"],
        "@ui/WidgetMaps.clear": ["ui.watch_widgets"],
        "@ui/WidgetMapClear.count": ["ui.watch_widgets"],
    }
    client_only_syms = {k: v for k, v in cli_frag["symbols"].items() if k not in srv_frag["symbols"]}

    checked_clients = 0
    checked_servers = 0
    total_neg = 0

    for build, sha in sorted(CLIENTS.items()):
        p = find_exe("client", build, sha)
        if not p:
            if args.require_all:
                raise SystemExit(f"missing archived client {build} ({sha[:8]})")
            print(f"SKIP client {build} ({sha[:8]}): binary not found", flush=True)
            continue
        run_neg = build in (26404966, 27410447)
        total_neg += verify_build(
            "client", build, sha, p, cli_sub, cli_doc, cli_features, cli_own_syms, None, run_neg
        )
        checked_clients += 1

    for build, sha in sorted(SERVERS.items()):
        p = find_exe("server", build, sha)
        if not p:
            if args.require_all:
                raise SystemExit(f"missing archived server {build} ({sha[:8]})")
            print(f"SKIP server {build} ({sha[:8]}): binary not found", flush=True)
            continue
        run_neg = build in (26404334, 27410843)
        total_neg += verify_build(
            "server", build, sha, p, srv_sub, srv_doc, srv_features, srv_own_syms, client_only_syms, run_neg
        )
        checked_servers += 1

    elapsed = time.monotonic() - t0
    print(
        f"limits_6_watch_sigdb_test: OK ({checked_clients}/{len(CLIENTS)} clients, "
        f"{checked_servers}/{len(SERVERS)} servers, {total_neg} negative mutations, {elapsed:.2f}s)",
        flush=True,
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
