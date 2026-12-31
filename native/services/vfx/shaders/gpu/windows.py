#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Starts headless graphics tests in a Windows job, with what they need and the machine lacks. Nothing is installed.

    python native/services/vfx/shaders/gpu/windows.py -- TEST.py [ARGS] [-- TEST.py [ARGS] ...]
    python native/services/vfx/shaders/gpu/windows.py -- tools/vfxcook/tests/solid_gpu.py --device "RX 6900" --variant 0

It works in $KILN_OUT/gpu, which it empties first: the shader tools and Python's zstandard come from PACKAGES into it, checked against their
sums, and the tests find them on their PATH and PYTHONPATH. Visual Studio's compiler builds their native halves (test/hosts.py). A test that
runs longer than --limit seconds (600) is ended. At the end only pictures, tables and texts stay in the folder (.png, .json, .txt), nothing
that came out of the game. The game's archives are read from KILN_GAME, or from Steam's usual folder. Exit code 0: every test ended with 0.
"""
import argparse
import hashlib
import io
import os
import shutil
import subprocess
import sys
import tarfile
import time
import urllib.request
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[5]
STEAM = r"C:\Program Files (x86)\Steam\steamapps\common\Enshrouded"
CONDA = "https://conda.anaconda.org/conda-forge/win-64/"
KEPT = (".png", ".json", ".txt")
GONE = ("bin", "python", "temp", "types")   # types: what test/gpu.py reads out of the game's executable

# Origin, licence and SHA-256 of what is fetched. conda-forge builds the first three from the projects' own releases; the wheel is the
# project's own upload to PyPI. They go together: shaderc's DLL calls the DLLs of spirv-tools.
PACKAGES = (
    # github.com/indygreg/python-zstandard, BSD-3-Clause: the game's archives, and the packages below, are zstd
    ("https://files.pythonhosted.org/packages/54/b8/28fe13779bc242a9b34a3014eb46c4d5ff475ca2c68dcf9e1959f4b60693/zstandard-0.26.0-cp313-cp313-win_amd64.whl",
     "48e60b83d172f2f47223d906937d8a82e59c03cee79edea749e2cd90cb679f9d"),
    # github.com/google/shaderc, Apache-2.0: glslc
    (CONDA + "shaderc-2026.5-hbf7fae3_0.conda", "c85e13f2cfc6c0bc6672d7a43b7baaf175a3fe295e4d45ef2aaadf2876b04849"),
    # github.com/KhronosGroup/glslang, BSD-3-Clause and others (its LICENSE.txt): glslangValidator
    (CONDA + "glslang-16.7.0-h5b93b02_1.conda", "22e86a37a762fb875c8d75cd8279612bc8925044e9ad003203f98aafd8370366"),
    # github.com/KhronosGroup/SPIRV-Tools, Apache-2.0: spirv-val, spirv-dis, spirv-opt
    (CONDA + "spirv-tools-2026.5-ha52be66_0.conda", "720b222d90cb8948ad4a3820b31245995881b50e3949ae38c05e47486b32f14a"),
)


def fetched(url, sha256):
    for attempt in range(3):
        try:
            with urllib.request.urlopen(url, timeout=60) as r:
                data = r.read()
            break
        except OSError as e:
            if attempt == 2:
                raise SystemExit(f"windows.py: {url}: {e}")
            time.sleep(3)
    found = hashlib.sha256(data).hexdigest()
    if found != sha256:
        raise SystemExit(f"windows.py: {url} is not the file this script names: SHA-256 {found}, not {sha256}")
    return zipfile.ZipFile(io.BytesIO(data))


def bring(out):
    """The programs with their DLLs into out/bin, the Python module into out/python. In a process of its own: Windows deletes no loaded module."""
    bin_, python = out / "bin", out / "python"
    bin_.mkdir(parents=True)
    fetched(*PACKAGES[0]).extractall(python)
    sys.path.insert(0, str(python))
    import zstandard
    for package in PACKAGES[1:]:
        archive = fetched(*package)
        name = next(n for n in archive.namelist() if n.startswith("pkg-") and n.endswith(".tar.zst"))
        with archive.open(name) as packed, tarfile.open(fileobj=zstandard.ZstdDecompressor().stream_reader(packed), mode="r|") as tar:
            for member in tar:
                if member.isfile() and member.name.startswith("Library/bin/") and member.name.endswith((".exe", ".dll")):
                    (bin_ / member.name.rsplit("/", 1)[1]).write_bytes(tar.extractfile(member).read())


def main():
    if sys.argv[1:2] == ["--bring"]:
        return bring(Path(sys.argv[2]))
    groups = [[]]
    for a in sys.argv[1:]:
        groups.append([]) if a == "--" else groups[-1].append(a)
    own, tests = groups[0], [g for g in groups[1:] if g]
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--limit", type=int, default=600, help="seconds for each test")
    args = ap.parse_args(own)
    if not tests:
        ap.error("no test named: -- TEST.py [ARGS]")
    if not os.environ.get("KILN_OUT"):
        ap.error("set KILN_OUT to a folder of this job's own")
    out = Path(os.environ["KILN_OUT"]).resolve() / "gpu"
    shutil.rmtree(out, ignore_errors=True)
    # AMD's driver keeps what it compiles in the profile of the machine's owner (AppData/Local/AMD/VkCache). Not for these tests.
    env = {**os.environ, "KILN_OUT": str(out), "TEMP": str(out / "temp"), "TMP": str(out / "temp"), "KILN_GPU_JOB": "1", "PYTHONUTF8": "1",
           "AMD_VK_USE_PIPELINE_CACHE": "0",
           "PATH": f"{out / 'bin'}{os.pathsep}{os.environ['PATH']}", "PYTHONPATH": str(out / "python")}
    if not env.get("KILN_GAME") and Path(STEAM, "enshrouded.kfc").exists():
        env["KILN_GAME"] = STEAM
    codes = []
    try:
        (out / "temp").mkdir(parents=True)
        subprocess.run([sys.executable, __file__, "--bring", str(out)], check=True)
        print(f"windows.py: the tools are in {out / 'bin'}; the game: {env.get('KILN_GAME', 'not here')}", flush=True)
        for test in tests:
            print(f"=== {' '.join(test)}", flush=True)
            start = time.monotonic()
            try:
                codes.append(subprocess.run([sys.executable, *test], cwd=ROOT, env=env, timeout=args.limit).returncode)
            except subprocess.TimeoutExpired:
                codes.append(124)
                print(f"windows.py: ended after {args.limit} seconds", flush=True)
            print(f"=== {test[0]}: exit code {codes[-1]}, {time.monotonic() - start:.0f} s", flush=True)
    finally:
        for folder in GONE:
            shutil.rmtree(out / folder, ignore_errors=True)
        for f in [*out.rglob("*")]:
            if f.is_file() and (f.suffix not in KEPT or f.relative_to(out).parts[0] in GONE):
                try:
                    f.unlink()
                except OSError as e:
                    print(f"windows.py: STILL THERE, delete it: {e}", flush=True)
    return max(codes, key=abs)


if __name__ == "__main__":
    sys.exit(main())
