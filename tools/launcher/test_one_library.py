#!/usr/bin/env python3
"""The launcher library has two feature sets. Only a direct launcher can install site mods and fetch its runtime.

The program's separate self-update crate must still leave every dependency of the library alone.
Compare the direct build with one that asks for the same library features without linking the updater.
Then check that neither the updater nor any direct-only feature reaches the Nexus Mods program.

  python3 -I tools/launcher/test_one_library.py        (needs cargo and the crates of Cargo.lock)
"""
import json
import os
import re
import subprocess
import sys
import unittest

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
TARGETS = ("x86_64-unknown-linux-gnu", "x86_64-pc-windows-msvc")
UPDATE_ONLY = {"kiln-launcher-update", "tauri-plugin-updater"}


def graph(package, target, *features):
    """What `package` compiles for `target`, build scripts and macros included: {crate with its version and features: the
    same of each crate it uses}. A crate that is there twice with different features (once for a build script) is two."""
    r = subprocess.run(["cargo", "tree", "--locked", "-p", package, "--target", target, "-e", "normal,build", "--prefix", "depth",
                        "-f", "{p}|{f}", *features], cwd=REPO, capture_output=True, text=True)
    if r.returncode:
        raise AssertionError(f"cargo tree -p {package} failed: {r.stderr.strip()[-600:]}")
    uses, path = {}, []
    for line in r.stdout.splitlines():
        # "2serde v1.0.0 (/a/path)|default,std (*)"; "(*)": its own crates are listed at its first place
        m = re.fullmatch(r"(\d+)(\S+) v(\S+)(?: \(.*?\))*\|(\S*)(?: \(\*\))?", line)
        if not m:
            raise AssertionError(f"cargo tree said something else than a crate: {line!r}")
        depth, crate = int(m[1]), f"{m[2]} {m[3]} [{m[4]}]"
        del path[depth:]
        uses.setdefault(crate, set())
        if path:
            uses[path[-1]].add(crate)
        path.append(crate)
    return uses


def under(uses, name):
    """Every crate `name` uses, and those they use."""
    start = [c for c in uses if c.split()[0] == name]
    if len(start) != 1:
        raise AssertionError(f"{name} is {len(start)} times in the program: {start}")
    seen, todo = set(), start
    while todo:
        crate = todo.pop()
        if crate not in seen:
            seen.add(crate)
            todo += uses[crate]
    return seen


def names(crates):
    return {c.split()[0] for c in crates}


def nexus_features():
    """What the Nexus Mods build turns on: tools/launcher/shipped-runtime.sh."""
    script = os.path.join(REPO, "tools", "launcher", "shipped-runtime.sh")
    r = subprocess.run(["bash", "-c", 'set -euo pipefail; repo=$1; source "$2"; nexus_features', "-", REPO, script],
                       capture_output=True, text=True, check=True)
    return r.stdout.strip()


def programs(target):
    """The crates of the direct and of the Nexus Mods program."""
    return graph("kiln-launcher", target), graph("kiln-launcher", target, "--no-default-features", "--features", nexus_features())


class OneLibrary(unittest.TestCase):
    def test_the_program_package_has_no_library_of_its_own(self):
        r = subprocess.run(["cargo", "metadata", "--locked", "--no-deps", "--format-version", "1"], cwd=REPO, capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr.strip()[-600:])
        kinds = {p["name"]: sorted({k for t in p["targets"] for k in t["kind"]}) for p in json.loads(r.stdout)["packages"]}
        self.assertEqual(kinds["kiln-launcher"], ["bin", "custom-build", "test"],
                         "the package kiln-launcher is only main.rs: Cargo takes src/lib.rs for its library too unless "
                         "launcher/src-tauri/Cargo.toml says autolib = false")
        self.assertIn("rlib", kinds["kiln-launcher-lib"])

    def test_the_self_update_does_not_change_the_library(self):
        for target in TARGETS:
            with self.subTest(target=target):
                direct = graph("kiln-launcher", target)
                features = ",".join(filter(None, [nexus_features(), "kiln-launcher-lib/runtime-fetch"]))
                without = graph("kiln-launcher", target, "--no-default-features", "--features", features)
                self.assertFalse(UPDATE_ONLY & names(without))
                self.assertGreater(len(under(without, "kiln-launcher-lib")), 100)
                self.assertSetEqual(under(direct, "kiln-launcher-lib"), under(without, "kiln-launcher-lib"))

    def test_only_the_direct_program_gets_mod_updates_the_catalog_and_runtime_fetch(self):
        def features(program, name):
            [crate] = [c for c in program if c.split()[0] == name]
            return set(crate.split("[")[1].rstrip("]").split(","))

        for target in TARGETS:
            with self.subTest(target=target):
                direct, nexus = programs(target)
                for name, extra in (("kiln-launcher-lib", {"mod-updates", "runtime-fetch"}),
                                    ("kiln-manage", {"mod-updates", "catalog", "runtime-fetch", "runtime-pack"})):
                    self.assertFalse(features(nexus, name) & extra)
                    self.assertEqual(features(direct, name), features(nexus, name) | extra)

    def test_only_the_direct_program_has_the_self_update(self):
        for target in TARGETS:
            with self.subTest(target=target):
                direct, nexus = programs(target)
                library = graph("kiln-launcher-lib", target, "--all-features")
                self.assertLessEqual(UPDATE_ONLY, names(direct))
                self.assertFalse(UPDATE_ONLY & names(nexus), "the Nexus Mods program links the self-update")
                self.assertFalse(UPDATE_ONLY & names(library), "the launcher's library links the self-update: every program would have it")


if __name__ == "__main__":
    unittest.main()
