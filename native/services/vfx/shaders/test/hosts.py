#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Builds the native halves of the headless graphics tests, on Linux, macOS and Windows.

    import hosts
    hosts.build("vfxgpu")                                      # gpu.Gpu(...) loads it from $KILN_OUT
    lib = ctypes.CDLL(str(hosts.library("screengpu", OUT)))    # where it lies; Windows builds it at this point

On Linux and macOS that is the build.sh beside each source. Windows has no bash and no g++: there Visual Studio's cl builds the same sources,
as HOSTS lists them. What a DLL exports and which functions it takes from vulkan-1.dll is read from its object files, so a source needs no
word for Windows. The shader tools have to be on the PATH; gpu/windows.py brings them and starts the tests there.

    python hosts.py [NAME ...]       builds all of it, or these, and says for each whether it loads
"""
import ctypes
import functools
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path
from typing import NamedTuple

ROOT = Path(__file__).resolve().parents[5]
WINDOWS = os.name == "nt"
VULKAN = "native/third_party/imgui/vulkan-headers/include"
ABI = "native/core/abi"
SCREEN = "native/services/screen"
COOK = "native/services/vfx/cook"
SHOWN = 60   # lines of a compiler's complaint


class Host(NamedTuple):
    script: str        # what builds it on Linux and macOS
    exports: tuple     # how the names of its functions begin
    include: tuple     # the sources' own folders are searched too
    sources: tuple


HOSTS = {
    "vfxgpu": Host("native/services/vfx/shaders/gpu/build.sh", ("vg_",), (VULKAN,), ("native/services/vfx/shaders/gpu/vfxgpu.cpp",)),
    "screengpu": Host(f"{SCREEN}/tests/build.sh", ("sg_",), (ABI, VULKAN),
                      (f"{SCREEN}/tests/screengpu.cpp", *(f"{SCREEN}/{n}.cpp" for n in ("pass", "chain", "core", "backdrop", "exposure")))),
    "worldgpu": Host(f"{SCREEN}/tests/build.sh", ("wg_",), (ABI, VULKAN), tuple(f"{SCREEN}/{n}.cpp" for n in ("tests/worldgpu", "world_pass", "core"))),
    # On Linux tools/vfxcook/tests/subsurface_gpu.py builds this one itself.
    "subsurface_gpu": Host("", ("vg_", "skin_"), (VULKAN,), ("tools/vfxcook/tests/subsurface_gpu.cpp",)),
}


def default_out():
    return Path(os.environ.get("KILN_OUT", Path(tempfile.gettempdir()) / "kiln-vfx-gpu"))


def filename(name):
    return f"{name}.dll" if WINDOWS else f"lib{name}.dylib" if sys.platform == "darwin" else f"lib{name}.so"


def build(name, out=None):
    """Builds a host into `out` ($KILN_OUT) and returns the library's path."""
    host, out = HOSTS[name], Path(out or default_out())
    if WINDOWS:
        return _made(out / filename(name), lambda to: _link(to, [ROOT / s for s in host.sources], host.include, host.exports))
    subprocess.run([str(ROOT / host.script)], check=True, stdout=subprocess.DEVNULL, env={**os.environ, "KILN_OUT": str(out)})
    return out / filename(name)


def library(name, out=None):
    """Where a host lies that its build.sh has built. On Windows nothing else would build it, so this does."""
    return build(name, out) if WINDOWS else Path(out or default_out()) / filename(name)


def program(exe, sources, include, std=20):
    """A small program out of `sources`. Returns its path: with .exe on Windows."""
    exe = Path(exe)
    if WINDOWS:
        return _made(exe.with_suffix(".exe"), lambda to: _link(to, sources, include))
    subprocess.run(["g++", f"-std=c++{std}", "-O1", *(f"-I{i}" for i in include), *map(str, sources), "-o", str(exe)], check=True)
    return exe


def vfxcook(out=None):
    """kiln-vfxcook from the sources its CMakeLists.txt names, on Windows. Elsewhere tools/vfxcook/native/build.sh builds it."""
    listed = (ROOT / COOK / "sources.cmake").read_text(encoding="utf-8")
    names = re.search(r"set\(KILN_VFX_COOK_SOURCES(.*?)\)", listed, re.S).group(1).split()
    places = {"${KILN_VFX_COOK_DIR}": COOK, "${KILN_VFX_THIRD_PARTY}": "native/third_party"}
    sources = [ROOT / "tools/vfxcook/native/src/main.cpp"]
    for n in names:
        place, _, file = n.partition("/")
        sources.append(ROOT / places[place] / file)
    return _made(Path(out or default_out()) / "kiln-vfxcook.exe", lambda to: _link(to, sources, (COOK, "native/third_party", ABI)))


# ---- Windows ---------------------------------------------------------------------------------------------------------------------------------

def _made(path, make):
    """gpu/windows.py starts with an empty folder and runs several tests: what one of them built serves the next."""
    if not (path.exists() and os.environ.get("KILN_GPU_JOB")):
        path.parent.mkdir(parents=True, exist_ok=True)
        make(path)
    return path


@functools.cache
def _visual_studio():
    """The environment of Visual Studio's x64 compiler, as its own command prompt has it."""
    if shutil.which("cl"):
        return {k.upper(): v for k, v in os.environ.items()}
    asked = Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")) / "Microsoft Visual Studio" / "Installer" / "vswhere.exe"
    if not asked.exists():
        raise SystemExit(f"hosts.py: no Visual Studio here ({asked} is missing)")
    part = "Microsoft.VisualStudio.Component.VC.Tools.x86.x64"
    found = subprocess.run([str(asked), "-latest", "-products", "*", "-requires", part, "-property", "installationPath"], capture_output=True, check=True)
    folder = found.stdout.decode("oem").strip()
    if not folder:
        raise SystemExit(f"hosts.py: Visual Studio is here without its C++ compiler ({part})")
    script = Path(folder) / "VC" / "Auxiliary" / "Build" / "vcvars64.bat"
    said = subprocess.run(f'cmd /d /s /c ""{script}" >nul && set"', capture_output=True, env={**os.environ, "VSCMD_SKIP_SENDTELEMETRY": "1"})
    env = {}
    for line in said.stdout.decode("oem").splitlines():
        key, _, value = line.partition("=")
        env[key.upper()] = value
    if not shutil.which("cl", path=env.get("PATH", "")):
        raise SystemExit(f"hosts.py: {script} brings no cl:\n" + (said.stdout + said.stderr).decode("oem", "replace")[-2000:])
    return env


def _run(tool, *args):
    """One of Visual Studio's tools; what it complains about ends the test."""
    env = _visual_studio()
    p = subprocess.run([shutil.which(tool, path=env["PATH"]) or tool, "/nologo", *map(str, args)], capture_output=True, env=env)
    if p.returncode:
        lines = [x for x in (p.stdout + p.stderr).decode("oem", "replace").splitlines() if x.strip()]
        raise SystemExit(f"hosts.py: {tool} failed ({p.returncode}):\n" + "\n".join(lines[:SHOWN]) + ("\n..." if len(lines) > SHOWN else ""))


def _without_embed(source, folder):
    """cl knows no #embed: a copy of the source with the bytes written out, as the screen's run.sh makes one for an older g++."""
    text = source.read_text(encoding="utf-8")
    if "#embed" not in text:
        return source

    def written(m):
        data = (source.parent / m[1]).read_bytes()
        rows = ",\n".join(",".join(map(str, data[i:i + 64])) for i in range(0, len(data), 64))
        return f"{rows}\n#line {text.count(chr(10), 0, m.end()) + 2}"
    copy = folder / source.name
    copy.write_text(f'#line 1 "{source.as_posix()}"\n' + re.sub(r'#embed "([^"\n]+)"[^\n]*', written, text), encoding="utf-8")
    return copy


def _symbols(obj):
    """The external names of an object file (COFF): those it defines, those it wants from elsewhere."""
    b = obj.read_bytes()
    at, count = struct.unpack_from("<II", b, 8)
    strings, defined, wanted, i = at + 18 * count, set(), set(), 0
    while i < count:
        name, _, section, _, storage, more = struct.unpack_from("<8sIhHBB", b, at + 18 * i)
        i += 1 + more
        if storage != 2:   # IMAGE_SYM_CLASS_EXTERNAL
            continue
        if name[:4] == b"\0\0\0\0":
            start = strings + struct.unpack("<I", name[4:])[0]
            name = b[start:b.index(b"\0", start)]
        (wanted if section == 0 else defined).add(name.rstrip(b"\0").decode("ascii", "replace"))
    return defined, wanted


def _link(target, sources, include, exports=()):
    """Compiles and links `target`: a DLL when `exports` says how the names it offers begin, else a program."""
    work = target.parent / f"{target.stem}.build"
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir(parents=True)
    sources = [Path(s) for s in sources]
    folders = dict.fromkeys([*(ROOT / i for i in include), *(s.parent for s in sources)])
    _run("cl", "/c", "/std:c++latest", "/O2", "/EHsc", "/MT", "/MP", "/utf-8", "/permissive-", "/Zc:preprocessor", "/Zc:__cplusplus", "/w",
         "/DNOMINMAX", "/D_CRT_SECURE_NO_WARNINGS", *(f"/I{f}" for f in folders), f"/Fo{work}{os.sep}", *(_without_embed(s, work) for s in sources))
    objects = sorted(work.glob("*.obj"))
    defined, wanted = (set().union(*names) for names in zip(*map(_symbols, objects)))
    more = []
    vulkan = sorted(n for n in wanted - defined if re.match(r"vk[A-Z]", n))
    if vulkan:
        (work / "vulkan-1.def").write_text("LIBRARY vulkan-1.dll\nEXPORTS\n" + "\n".join(vulkan) + "\n")
        _run("lib", "/machine:x64", f"/def:{work / 'vulkan-1.def'}", f"/out:{work / 'vulkan-1.lib'}")
        more.append(work / "vulkan-1.lib")
    if exports:
        (work / "exports.def").write_text(f"LIBRARY {target.name}\nEXPORTS\n" + "\n".join(sorted(n for n in defined if n.startswith(exports))) + "\n")
        more += ["/dll", f"/def:{work / 'exports.def'}", f"/implib:{work / 'exports.lib'}"]
    _run("link", "/machine:x64", f"/out:{target}", *objects, *more)


def main(names):
    bad = 0
    for tool in ("glslc", "glslangValidator", "spirv-val", "spirv-dis"):
        at = shutil.which(tool)
        said = subprocess.run([at, "--version"], capture_output=True, text=True, errors="replace").stdout.strip().splitlines() if at else []
        print(f"{tool}: {' | '.join(said[:3]) if said else 'not here' if not at else 'here, but it says nothing'}", flush=True)
    for name in names or [*HOSTS, "kiln-vfxcook"]:
        try:
            if name in HOSTS:
                if not WINDOWS and not HOSTS[name].script:
                    continue
                path = build(name)
                ctypes.CDLL(str(path))
            else:
                path = vfxcook() if WINDOWS else subprocess.run([str(ROOT / "tools/vfxcook/native/build.sh")], check=True, capture_output=True, text=True).stdout.split()[-1]
                subprocess.run([str(path), "modules"], check=True, capture_output=True)
            print(f"OK {name}: {path}", flush=True)
        except (SystemExit, OSError, subprocess.CalledProcessError) as e:
            bad += 1
            print(f"FAILED {name}: {e}", flush=True)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
