#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Run with tools/pipe/lab run assets.file-blobs. No game bytes leave the temporary lab.

The existing terrain-tile-test asks Build.ReadAsync for terrain columns (docs/re/build.md, section 9).
That makes the server load real level-6 tiles. The reference run has only the measuring mod.
The next run keeps the first column as a control. For the reload, exchange two block-columns
of the temporary override. Its length stays the same but the shipped tile can no longer pass.
"""
import json
import os
from pathlib import Path
import subprocess
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "kfc"))
from kfc import terraincook, voxelworld, voxeltile  # noqa: E402
from kfc.archive import Kfc  # noqa: E402

MOD = "terrain-tile-test"


def require(ok, what):
    if not ok:
        raise RuntimeError(what)
    print("PASS", what, flush=True)


def swap_column(raw, x, z):
    tile = voxeltile.parse_tile(raw)
    cells = voxeltile.TileCells.from_bytes(raw)
    edge = voxeltile.BLOCK_EDGE
    i = (z // edge) * tile.blocks_x + x // edge
    original = cells.column_cells(x, z)[:2000]
    original.extend([0] * (2000 - len(original)))
    for j, column in enumerate(tile.columns):
        if column == tile.columns[i]:
            continue
        other = cells.column_cells((j % tile.blocks_x) * edge + x % edge, (j // tile.blocks_x) * edge + z % edge)[:2000]
        other.extend([0] * (2000 - len(other)))
        if other != original:
            tile.columns[i], tile.columns[j] = tile.columns[j], tile.columns[i]
            return tile.to_bytes()
    return None


def columns(lab):
    archive = Kfc.unpatched(lab) or Kfc(lab)
    try:
        world = voxelworld.load(archive)
        # Keep a distant control too, in case the game prefetched the adjacent tile at boot.
        for x in (6048, 6200, 7224):
            z = 3104
            index, lx, lz = world.tile_of_cell(x, z)
            key = world.levels[voxelworld.FINEST].tiles[index].hash
            raw = archive.read_content(key)
            entry = dict(kind="blob", hash=key.assets_text(), file=f"tile-{index}.bin")

            def row(data):
                tile = voxeltile.TileCells.from_bytes(data)
                cells = [tile.get(lx, y, lz) for y in range(2000)]
                check = dict(name=f"column-{index}", box=dict(x=x, y=0, z=z, sizeX=1, sizeY=len(cells), sizeZ=1),
                             cells=len(cells), matter=sum(1 for v in cells if v >> 8), sha256=terraincook.cells_sha256(cells))
                return check, entry, data

            baseline = row(raw)
            changed = swap_column(raw, lx, lz) if x != 6048 else raw
            yield baseline, row(changed) if changed else None
    finally:
        archive.close()


def wait_for(what, ready, seconds=90):
    until = time.monotonic() + seconds
    while time.monotonic() < until:
        if ready():
            return
        time.sleep(0.1)
    raise RuntimeError("timed out waiting for " + what)


def read_after_reload(lines, marker):
    start = lines.find(f"{MOD}: PASS world running")
    return start >= 0 and lines.find(marker) > start


def main():
    lab = Path(os.environ["KILN_LAB_DIR"])
    kiln = lab / "kiln"
    mod = kiln / "mods" / MOD
    log = kiln / "logs/kiln.log"
    reference, files = zip(*columns(lab))
    require(len({entry["hash"] for _, entry, _ in reference}) == 3, "three distinct shipped terrain tiles")
    for base, row in zip(reference[1:], files[1:]):
        if row:
            require(len(row[2]) == len(base[2]) and row[0]["sha256"] != base[0]["sha256"],
                    f"{row[0]['name']} has distinct cells and preserves the original tile length")

    def read_marker(entry):
        return f"answered a game read from a mod file: {MOD}: assets/{entry['file']} ("

    def ctl(op):
        return subprocess.run([os.environ["KILN_LAB_CTL"], op], check=True, capture_output=True, text=True, timeout=150).stdout.strip()

    def text():
        return log.read_text(encoding="utf-8", errors="replace")

    def receipt(rows):
        (mod / "receipt.json").write_text(json.dumps(dict(tiles=[], checks=[row[0] for row in rows])), encoding="utf-8")

    def measured(rows, after, overrides):
        ready = f"{MOD}: READY {len(rows) + 1} PASS, 0 FAIL"
        wait_for("terrain probe", lambda: f"{MOD}: READY" in text()[after:])
        lines = text()[after:]
        require(ready in lines and f"{MOD}: PASS world running" in lines, "running world and all requested columns")
        for check, entry, _ in rows:
            name, sha = check["name"], check["sha256"]
            require(any(f"{MOD}: PASS {name} " in line and f"sha256 {sha}" in line for line in lines.splitlines()),
                    f"{name} matches the expected cells {sha}")
            marker = read_marker(entry)
            if overrides:
                wait_for(marker, lambda: marker in text()[after:], 10)
                if after:
                    require(read_after_reload(text()[after:], marker), f"{name} first answered after the reloaded probe started")
            require((marker in text()[after:]) == overrides, f"{name} read through " + ("the file worker" if overrides else "the original archive"))

    for overrides in (False, True):
        data = [row for row in files if row] if overrides else reference
        label = "overrides" if overrides else "baseline"
        if overrides:
            assets = mod / "assets"
            assets.mkdir(exist_ok=True)
            for _, entry, raw in data:
                (assets / entry["file"]).write_bytes(raw)
            (assets / "assets.json").write_text(json.dumps(dict(format=1, entries=[e for _, e, _ in data])), encoding="utf-8")
        first = data[:1] if overrides else data
        receipt(first)
        ctl("start")
        try:
            measured(first, 0, overrides)
            if overrides:
                require("assets: blobs (disk):" in text() and "joined the IO completion port" in text(), "file mode and a live game queue")
                # The boot owner retains the files. The reloaded probe must request a fresh tile
                # after the original name has gone away. An earlier read cannot prove that.
                seen = text()
                fresh = [row for row in data[1:] if read_marker(row[1]) not in seen][:1]
                require(bool(fresh), "a second file is still unread before reload")
                receipt(fresh)
                second = mod / "assets" / fresh[0][1]["file"]
                second.rename(second.with_suffix(".moved"))
                control = kiln / "control"
                control.mkdir(exist_ok=True)
                answer = control / "tile-reload.result.json"
                after = len(text())
                request = control / "tile-reload.new"
                request.write_text(f"reload {MOD}\n", encoding="utf-8")
                request.replace(control / "tile-reload.cmd")
                wait_for("reload reply", answer.is_file, 60)
                require(json.loads(answer.read_text(encoding="utf-8"))["ok"] is True, "mod reloaded")
                measured(fresh, after, True)
            require(bool(ctl("pid")), f"{label} still running at stop")
        finally:
            began = time.monotonic()
            result = ctl("stop")
            elapsed = time.monotonic() - began
            code = (kiln / "state/exit-code.txt").read_text().strip()
            require(not result and elapsed < 60 and code == "0", f"{label} clean stop in {elapsed:.1f}s (exit {code})")
        game = (lab / "logs/enshrouded_server.log").read_text(encoding="utf-8", errors="replace")
        require("LoadEcsScene to Run" in game and "Could not find content" not in game, f"{label} loaded without missing content")
        require("still running at close" not in text() and "Where the game reads it, it gets zeros" not in text(),
                f"{label} no read error or drain timeout")


if __name__ == "__main__":
    try:
        main()
    except Exception as error:
        print("FAIL", error, flush=True)
        raise
