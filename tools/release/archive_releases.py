#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Archive published release folders older than the newest of each release line, after a byte-checked copy.

By default this script only reports what would stay and what would move (dry run). Pass --go to copy, verify every
file, write pointer notes so debug symbols stay findable, and only then remove the local copy.

Paths default from KILN_RELEASE_PRIVATE (build.to, state, symbols.to) when set, or may be given with flags:
  tools/release/archive_releases.py --dest /archive/kiln-releases [--go]
  tools/release/archive_releases.py --rclone-dest remote:/path --rclone-config /path/rclone.conf [--go]
"""
from __future__ import annotations

import argparse
import contextlib
import datetime
import fcntl
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "pipe"))
import release  # noqa: E402

LINE_DEV = re.compile(r"^(\d+\.\d+\.\d+-dev\.\d+)(?:\.\d+)?$")
LINE_BETA = re.compile(r"^(\d+\.\d+\.\d+-beta)\.\d+$")
LINE_STABLE = re.compile(r"^(\d+\.\d+)\.\d+$")


class ArchiveError(Exception):
    pass


def release_line(version: str) -> str:
    """Group versions into release lines so the newest published release of each line stays locally.
    0.2.0-dev.33.43 -> 0.2.0-dev.33; 1.0.0-beta.2 -> 1.0.0-beta; 1.0.2 -> 1.0."""
    for pat in (LINE_DEV, LINE_BETA, LINE_STABLE):
        m = pat.fullmatch(version)
        if m:
            return m.group(1)
    return version


def is_published(state_dir: Path, version: str) -> bool:
    """True iff the release ledger marks this version as currently public and not being undone."""
    ledger = state_dir / version / "ledger.jsonl"
    if not ledger.is_file():
        return False
    try:
        now = release.State(str(state_dir), version).now()
        return now["public"] and now["finished"] and not now["open"] and not now["undoing"]
    except Exception:
        return False


def work_lock_held(state_dir: Path, version: str) -> bool:
    """True if a release command currently holds this version's work lock."""
    lock = state_dir / version / "work.lock"
    if not lock.exists():
        return False
    try:
        with open(lock, "rb") as f:
            try:
                fcntl.flock(f, fcntl.LOCK_SH | fcntl.LOCK_NB)
                return False
            except BlockingIOError:
                return True
    except OSError:
        return True


def dir_stats(folder: Path) -> tuple[int, int]:
    """(file_count, total_bytes) of regular files and symlinks inside folder."""
    files = 0
    total = 0
    for base, _, names in os.walk(folder):
        for n in names:
            p = os.path.join(base, n)
            try:
                st = os.lstat(p)
            except OSError:
                continue
            files += 1
            if not os.path.islink(p):
                total += st.st_size
    return files, total


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while chunk := f.read(1 << 20):
            h.update(chunk)
    return h.hexdigest()


def inventory(folder: Path) -> dict[str, tuple[str, str]]:
    """{rel_posix_path: ('file', sha256) | ('link', target)} for every file and symlink under folder."""
    out: dict[str, tuple[str, str]] = {}
    def failed(err):
        raise err
    for base, dirs, names in os.walk(folder, onerror=failed):
        for n in sorted(names + [d for d in dirs if (Path(base) / d).is_symlink()]):
            full = Path(base) / n
            rel = full.relative_to(folder).as_posix()
            if full.is_symlink():
                out[rel] = ("link", os.readlink(full))
            elif full.is_file():
                out[rel] = ("file", sha256_file(full))
            else:
                raise ArchiveError(f"cannot verify {full}")
    return out


def plan_archive(source: Path, state_dir: Path, *, published: set[str] | None = None) -> dict:
    """Inspect source and classify folders into keep_newest, archive, skip_unpublished, and skip_busy."""
    by_line: dict[str, list[str]] = {}
    skip_unpublished: list[str] = []
    skip_busy: list[str] = []
    if source.is_dir():
        for entry in sorted(source.iterdir()):
            if not entry.is_dir() or entry.is_symlink():
                continue
            ver = entry.name
            if not release.is_version(ver):
                continue
            pub = (ver in published) if published is not None else is_published(state_dir, ver)
            if not pub:
                skip_unpublished.append(ver)
                continue
            by_line.setdefault(release_line(ver), []).append(ver)

    keep_newest: dict[str, str] = {}
    to_archive: list[dict] = []
    for line in sorted(by_line):
        vers = sorted(by_line[line], key=release.order)
        keep_newest[line] = vers[-1]
        for old in vers[:-1]:
            if work_lock_held(state_dir, old):
                skip_busy.append(old)
                continue
            files, size = dir_stats(source / old)
            to_archive.append({"version": old, "line": line, "newer_kept": vers[-1], "files": files, "bytes": size})
    return {
        "source": str(source),
        "keep_newest": keep_newest,
        "archive": to_archive,
        "skip_unpublished": skip_unpublished,
        "skip_busy": skip_busy,
    }


def copy_and_verify_local(src: Path, dst: Path) -> dict[str, tuple[str, str]]:
    """Copy src -> dst and verify every file's SHA-256 and every symlink target before returning."""
    src_inv = inventory(src)
    if not src_inv:
        raise ArchiveError(f"{src} has no files to archive")
    dst.parent.mkdir(parents=True, exist_ok=True)
    name = "ARCHIVED-MANIFEST.sha256"
    if name in src_inv or dst.is_symlink():
        raise ArchiveError(f"archive name conflict at {dst}")
    if dst.exists():
        # A retry after the copy must never rewrite the only remaining good copy.
        existing = inventory(dst)
        existing.pop(name, None)
        if existing != src_inv:
            raise ArchiveError(f"existing archive differs at {dst}")
        return src_inv
    stage = Path(tempfile.mkdtemp(dir=dst.parent, prefix=f".{dst.name}.part."))
    try:
        for rel, (kind, val) in sorted(src_inv.items()):
            to = stage / rel
            to.parent.mkdir(parents=True, exist_ok=True)
            if kind == "link":
                os.symlink(val, to)
            else:
                shutil.copy2(src / rel, to)
        if inventory(stage) != src_inv:
            raise ArchiveError(f"verification failed for {src}")
        (stage / name).write_text("".join(f"{val}  {rel}\n" for rel, (kind, val) in sorted(src_inv.items())
                                          if kind == "file"), encoding="utf-8")
        os.replace(stage, dst)
    except BaseException:
        shutil.rmtree(stage, ignore_errors=True)
        raise
    return src_inv


def copy_and_verify_rclone(src: Path, remote_dir: str, rclone_config: str = "", rclone_bin: str = "rclone") -> dict:
    """Copy src -> remote_dir via rclone and byte-verify with `rclone check --download` (zero local VFS cache)."""
    src_inv = inventory(src)
    if not src_inv:
        raise ArchiveError(f"{src} has no files to archive")
    cfg = [f"--config={rclone_config}"] if rclone_config else []
    if any(rel.endswith(".rclonelink") or len(rel.splitlines()) != 1 for rel in src_inv):
        raise ArchiveError("name cannot be verified with rclone --links")
    expected = {rel + (".rclonelink" if kind == "link" else "") for rel, (kind, _) in src_inv.items()}
    copy_cmd = [rclone_bin, "copy", *cfg, "--links", "--ignore-existing", "--transfers", "16", str(src), remote_dir]
    r = subprocess.run(copy_cmd, capture_output=True, text=True)
    if r.returncode != 0:
        raise ArchiveError(f"rclone copy failed (rc={r.returncode}): {(r.stderr or r.stdout).strip()[-400:]}")
    check_cmd = [rclone_bin, "check", "--download", *cfg, "--links", "--match", "-", "--checkers", "16", str(src), remote_dir]
    r = subprocess.run(check_cmd, capture_output=True, text=True)
    if r.returncode != 0:
        raise ArchiveError(f"rclone byte check failed (rc={r.returncode}): {(r.stderr or r.stdout).strip()[-400:]}")
    if set(r.stdout.splitlines()) != expected:
        raise ArchiveError(f"rclone did not match every file in {src}")
    return src_inv


def find_kept_symbols(symbols_dir: Path | None, version: str) -> list[str]:
    if not symbols_dir or not symbols_dir.is_dir():
        return []
    return sorted(str(p) for p in symbols_dir.iterdir() if p.name == version or p.name.startswith(f"{version}-"))


def write_pointer_notes(source: Path, symbols_dir: Path | None, version: str, line: str, archive_loc: str,
                        files: int, size_bytes: int, has_symbols_subdir: bool) -> None:
    """Write a stub file beside source and append to ARCHIVED.md (and symbols/ARCHIVED.md) so debug symbols stay findable."""
    when = datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    kept_syms = find_kept_symbols(symbols_dir, version)
    sym_places = [*kept_syms]
    if has_symbols_subdir:
        sym_places.append(f"{archive_loc}/symbols")
    sym_text = ", ".join(sym_places) if sym_places else f"{archive_loc} (no separate symbols folder)"

    stub = source / f"{version}.archived.txt"
    stub_tmp = source / f".{version}.archived.txt.tmp"
    stub_tmp.write_text(
        f"version: {version}\n"
        f"line: {line}\n"
        f"archived_at: {when}\n"
        f"archive: {archive_loc}\n"
        f"files: {files}\n"
        f"bytes: {size_bytes}\n"
        f"debug_symbols: {sym_text}\n",
        encoding="utf-8",
    )
    os.replace(stub_tmp, stub)

    entry = f"- `{version}` (line `{line}`, {when}, {files} files, {size_bytes / 1e9:.2f} GB): archive `{archive_loc}` | debug symbols: {sym_text}\n"
    for note_dir in (source, *([symbols_dir] if symbols_dir and symbols_dir.is_dir() else [])):
        index = note_dir / "ARCHIVED.md"
        existing = index.read_text(encoding="utf-8") if index.exists() else "# Archived Releases and Debug Symbols\n\n"
        if f"- `{version}` (" not in existing:
            tmp = note_dir / ".ARCHIVED.md.tmp"
            tmp.write_text(existing + entry, encoding="utf-8")
            os.replace(tmp, index)


def run_archive(source: Path, state_dir: Path, *, symbols_dir: Path | None = None, dest: Path | None = None,
                rclone_dest: str = "", rclone_config: str = "", rclone_bin: str = "rclone",
                go: bool = False, published: set[str] | None = None) -> dict:
    plan = plan_archive(source, state_dir, published=published)
    plan["go"] = go
    plan["archived"] = []
    if not go:
        return plan
    if bool(dest) == bool(rclone_dest):
        raise ArchiveError("specify exactly one of --dest or --rclone-dest with --go")
    if published is not None:
        raise ArchiveError("only a release ledger can authorize removal")
    if rclone_dest and ":" not in rclone_dest.split("/", 1)[0]:
        raise ArchiveError("use --dest for a local path")
    if dest is not None:
        for root in (source, state_dir, symbols_dir):
            if root and (dest.resolve().is_relative_to(root.resolve()) or root.resolve().is_relative_to(dest.resolve())):
                raise ArchiveError(f"archive destination overlaps {root}")
    for item in plan["archive"]:
        ver, newer = item["version"], item["newer_kept"]
        src = source / ver
        if state_dir.resolve().is_relative_to(src.resolve()) or src.resolve().is_relative_to(state_dir.resolve()) or (
                symbols_dir and symbols_dir.resolve().is_relative_to(src.resolve())):
            raise ArchiveError(f"private state or kept symbols overlap {src}")
        with contextlib.ExitStack() as locks:
            for v in (ver, newer):
                state = release.State(str(state_dir), v)
                if not locks.enter_context(release.working(state, "archive", wait=0.01)):
                    raise ArchiveError(f"{v} is busy, try again later")
            def eligible():
                return all((source / v).is_dir() and not (source / v).is_symlink() and is_published(state_dir, v)
                           for v in (ver, newer))
            if not eligible():
                raise ArchiveError(f"publication changed for {ver} or {newer}")
            if dest is not None:
                target = dest / ver
                checked = copy_and_verify_local(src, target)
                loc = str(target)
            else:
                loc = f"{rclone_dest.rstrip('/')}/{ver}"
                checked = copy_and_verify_rclone(src, loc, rclone_config=rclone_config, rclone_bin=rclone_bin)
            item.update(files=len(checked), bytes=dir_stats(src)[1])
            if not eligible() or inventory(src) != checked:
                raise ArchiveError(f"{ver} changed during archive, keeping the local copy")
            write_pointer_notes(source, symbols_dir, ver, item["line"], loc, item["files"], item["bytes"], (src / "symbols").is_dir())
            # From this point an interruption can leave a hidden remnant, never a partial release.
            retired = source / f".{ver}.archived"
            src.rename(retired)
            shutil.rmtree(retired)
            plan["archived"].append({**item, "archive": loc})
    return plan


def main(argv: list[str] | None = None) -> int:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--source", help="Directory containing built release folders (default: build.to from KILN_RELEASE_PRIVATE)")
    p.add_argument("--state", help="Directory containing release ledgers (default: state from KILN_RELEASE_PRIVATE)")
    p.add_argument("--symbols", help="Directory containing kept debug symbols (default: symbols.to from KILN_RELEASE_PRIVATE)")
    p.add_argument("--dest", help="Local or mounted archive root directory")
    p.add_argument("--rclone-dest", default="", help="rclone destination root (e.g. remote:/data/builds/kiln-releases)")
    p.add_argument("--rclone-config", default="", help="Path to rclone config file")
    p.add_argument("--go", action="store_true", help="Actually copy, verify, write notes, and remove local folders (default: dry run)")
    p.add_argument("--json", action="store_true", help="Print plan/result as JSON")
    a = p.parse_args(argv)

    priv = release.private() if os.environ.get(release.PRIVATE_ENV) else {}
    source_s = a.source or priv.get("build.to")
    state_s = a.state or priv.get("state")
    symbols_s = a.symbols or priv.get("symbols.to")
    if not source_s or not state_s:
        print("archive_releases.py: set KILN_RELEASE_PRIVATE or pass --source and --state", file=sys.stderr)
        return 2
    source = Path(os.path.expanduser(source_s)).resolve()
    state_dir = Path(os.path.expanduser(state_s)).resolve()
    symbols_dir = Path(os.path.expanduser(symbols_s)).resolve() if symbols_s else None
    dest = Path(os.path.expanduser(a.dest)).resolve() if a.dest else None

    try:
        res = run_archive(source, state_dir, symbols_dir=symbols_dir, dest=dest,
                          rclone_dest=a.rclone_dest, rclone_config=a.rclone_config, go=a.go)
    except (ArchiveError, OSError) as e:
        print(f"archive_releases.py: {e}", file=sys.stderr)
        return 1

    if a.json:
        print(json.dumps(res, indent=2))
        return 0

    for line, ver in sorted(res["keep_newest"].items()):
        print(f"KEEP     line {line}: {ver} (newest published)")
    for ver in res["skip_unpublished"]:
        print(f"SKIP     {ver} (not published)")
    for ver in res["skip_busy"]:
        print(f"SKIP     {ver} (work lock held)")
    if not res["archive"]:
        print("Nothing to archive.")
        return 0
    total = sum(x["bytes"] for x in res["archive"])
    verb = "ARCHIVED" if a.go else "WOULD ARCHIVE"
    for item in res["archive"]:
        extra = f" -> {item['archive']}" if a.go else f" (older than {item['newer_kept']})"
        print(f"{verb:13s} {item['version']}  {item['bytes'] / 1e9:.2f} GB ({item['files']} files){extra}")
    print(f"Total: {len(res['archive'])} release(s), {total / 1e9:.2f} GB" + ("" if a.go else " (dry run; pass --go to act)"))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
