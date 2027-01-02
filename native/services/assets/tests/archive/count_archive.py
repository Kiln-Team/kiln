#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The count of stream_room.h over an installed game's archive: how many textures, materials and texture feedback lists, whether all of it
can be read, and how long it takes. For a new game build: it fails when feedback_room.h's kGameLists is another number.

    python3 native/services/assets/tests/archive/count_archive.py [game folder]

The game's files are only read. The unpacked resources (about 500 MB) lie in a temporary folder while it runs. Needs g++."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[4] / "tools/kfc"))
from kfc.archive import Kfc  # noqa: E402


def game():
    if len(sys.argv) > 1:
        return Path(sys.argv[1])
    found = [Path.home() / ".local/share/Steam/steamapps/common/Enshrouded"]
    for drive in sorted(Path("/mnt").glob("?")):  # a Windows PC from its Linux side
        for steam in ("Program Files (x86)/Steam", "Steam", "SteamLibrary", "Games/Steam", "Games/SteamLibrary"):
            found.append(drive / steam / "steamapps/common/Enshrouded")
    for folder in found:
        if (folder / "enshrouded.kfc").is_file():
            return folder
    sys.exit("no installed client found")


def main():
    folder = game()
    archive = Kfc.unpatched(folder / "enshrouded.kfc") or Kfc(folder / "enshrouded.kfc")
    print("archive", archive.version, "-", len(archive.keys), "resources", flush=True)
    with tempfile.TemporaryDirectory() as tmp:
        stream, tool = Path(tmp, "stream"), Path(tmp, "count")
        with open(stream, "wb") as out:
            for i, chunk in enumerate(archive.chunks):
                assert out.tell() == chunk[3]
                out.write(archive._chunk(i))
        subprocess.run([os.environ.get("CXX", "g++"), "-std=c++20", "-O2", "-Wall", "-Wextra", "-I", str(HERE.parents[3] / "core/abi"), str(HERE / "count_archive.cpp"), "-o", str(tool)], check=True)
        return subprocess.run([str(tool), str(archive.path), str(stream)]).returncode


if __name__ == "__main__":
    sys.exit(main())
