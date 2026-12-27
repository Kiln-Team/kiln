"""A release can't ship a direct launcher without kiln.nexus's key by mistake (lib/sitekey.py)."""
import base64
import os
import re
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "lib"))
import sitekey  # noqa: E402

PACK = base64.b64encode(bytes(range(32))).decode()
SITE = base64.b64encode(bytes(range(100, 132))).decode()
PACK_RS = f'pub const CDN: &str = "x";\npub const KEYS: &[&str] = &["{PACK}"];\n'


def keys_rs(key):
    return f'/// The catalog\'s own public key.\npub const CATALOG_KEY: &str = "{key}";\n'


class SiteKey(unittest.TestCase):
    def test_a_key_of_its_own_builds(self):
        ok, said = sitekey.verdict(keys_rs(SITE), PACK_RS, False)
        self.assertTrue(ok, said)

    def test_an_empty_line_stops_and_is_named(self):
        ok, said = sitekey.verdict(keys_rs(""), PACK_RS, False)
        self.assertFalse(ok)
        self.assertIn("catalog/keys.rs:2: CATALOG_KEY is empty", said)
        self.assertIn("--without-site", said)

    def test_without_the_site_on_purpose(self):
        ok, said = sitekey.verdict(keys_rs(""), PACK_RS, True)
        self.assertTrue(ok, said)
        self.assertIn("on purpose", said)
        # but not with a key that would put the site in after all
        ok, said = sitekey.verdict(keys_rs(SITE), PACK_RS, True)
        self.assertFalse(ok, said)

    def test_the_pack_key_and_what_is_no_key_always_stop(self):
        bad = [PACK, "abc", SITE[:-1], SITE + "=", "not base64 " * 4, base64.b64encode(bytes(31)).decode(),
               base64.b64encode(bytes(64)).decode()]
        for key in bad:
            for without in (False, True):
                ok, said = sitekey.verdict(keys_rs(key), PACK_RS, without)
                self.assertFalse(ok, f"{key!r} {without}: {said}")

    def test_files_it_cannot_read_stop(self):
        self.assertFalse(sitekey.verdict("nothing here", PACK_RS, True)[0])
        self.assertFalse(sitekey.verdict(keys_rs(SITE), "nothing here", False)[0])

    def test_the_files_of_this_tree_are_readable(self):
        root = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
        with open(os.path.join(root, sitekey.KEYS_RS), encoding="utf-8") as keys, \
                open(os.path.join(root, sitekey.PACK_RS), encoding="utf-8") as pack:
            keys, pack = keys.read(), pack.read()
        self.assertIsNotNone(sitekey.catalog_line(keys))
        self.assertEqual(len(sitekey.pack_keys(pack)), 1)
        self.assertTrue(sitekey.is_public_key(sitekey.pack_keys(pack)[0]))


HERE = os.path.dirname(os.path.abspath(__file__))
CLIENT = "crates/kiln-mod-updates/src/crucible/catalog"


class ReleaseChecks(unittest.TestCase):
    """The parts of release.sh that look for kiln.nexus in what it built, run alone (the script itself builds for an hour)."""

    def setUp(self):
        with open(os.path.join(HERE, "release.sh"), encoding="utf-8") as f:
            self.script = f.read()
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.src = os.path.join(self.tmp.name, "src")
        os.makedirs(os.path.join(self.src, "launcher", "scripts"))

    def function(self, name):
        line = re.search(rf"^{name}\(\) \{{.+\}}$", self.script, re.M)
        return (line or re.search(rf"^{name}\(\) \{{\n.*?^\}}$", self.script, re.M | re.S)).group()

    def run_checks(self, body):
        """`body` with release.sh's own functions; `bun <script> <word>...` fails for the word "bad" and says each word."""
        head = f"""set -euo pipefail
work={self.tmp.name}/work; src={self.src}; log=$work/release.log; cur_stage=""; site_pids=(); mkdir -p "$work"; : >"$log"
site_client={CLIENT}
low() {{ "$@"; }}
bun() {{ local a; for a in "${{@:2}}"; do sleep 0.1; echo "checked $a"; [[ $a != bad ]] || return 1; done; }}
"""
        names = ["die", "quiet", "site_check", "site_check_beside", "site_checks_done", "site_pages"]
        run = subprocess.run(["bash", "-c", head + "\n".join(map(self.function, names)) + "\n" + body + "\necho went on"],
                             capture_output=True, text=True, check=False)
        with open(os.path.join(self.tmp.name, "work", "release.log"), encoding="utf-8") as f:
            return run.returncode, run.stdout, run.stderr, f.read()

    def with_client(self, *scripts):
        os.makedirs(os.path.join(self.src, CLIENT))
        for name in scripts:
            with open(os.path.join(self.src, "launcher", "scripts", name), "w", encoding="utf-8"):
                pass

    def test_a_commit_without_the_client_has_nothing_to_look_for(self):
        code, out, err, _ = self.run_checks("site_check programs.ts bad; site_check_beside programs.ts bad; site_checks_done")
        self.assertEqual((code, out), (0, "went on\n"), err)

    def test_a_missing_check_stops(self):
        self.with_client()
        for body in ("site_check programs.ts good", "site_check_beside programs.ts good; site_checks_done"):
            code, out, err, _ = self.run_checks(body)
            self.assertEqual((code, out), (1, ""), body)
            self.assertIn("launcher/scripts/programs.ts is missing", err)

    def test_a_program_that_fails_stops_whichever_it_is(self):
        self.with_client("programs.ts")
        self.assertEqual(self.run_checks("site_check programs.ts bad")[:2], (1, ""))
        for order in (("bad", "one", "two"), ("one", "bad", "two"), ("one", "two", "bad")):
            body = "\n".join(f"site_check_beside programs.ts {x}" for x in order) + "\nsite_checks_done"
            code, out, err, _ = self.run_checks(body)
            self.assertEqual((code, out), (1, ""), order)
            self.assertIn("a program is not as it should be", err)
        code, out, err, log = self.run_checks("for x in one two three; do site_check_beside programs.ts $x; done; site_checks_done; site_checks_done")
        self.assertEqual((code, out), (0, "went on\n"), err)
        self.assertEqual(sorted(log.split("\n")), ["", "checked one", "checked three", "checked two"])

    def test_a_check_beside_a_build_leaves_the_stage_to_the_script(self):
        # "failed" tells --resume that the build folders are consistent: not while the next build writes to them
        self.with_client("programs.ts")
        body = """resume_py() { echo "$1 ($where)" >&2; }
cur_stage=launcher where="beside the build"
site_check_beside programs.ts bad
sleep 0.5
where="after it"
site_checks_done"""
        code, _, err, _ = self.run_checks(body)
        self.assertEqual(code, 1)
        self.assertIn("fail (after it)", err)
        self.assertNotIn("fail (beside the build)", err)

    def test_the_windows_launchers_wait_for_their_own_only(self):
        # in the background, while the script's own shell has checks running, as release.sh does
        self.with_client("programs.ts")
        windows = "windows() { local site_pids=(); site_check_beside programs.ts %s; site_checks_done; }\n"
        rest = "site_check_beside programs.ts one\nwindows & w=$!\nsite_checks_done\nwait $w"
        self.assertEqual(self.run_checks(windows % "good" + rest)[0], 0)
        self.assertEqual(self.run_checks(windows % "bad" + rest)[:2], (1, ""))

    def test_the_pages_are_kept_for_the_check(self):
        self.with_client("programs.ts")
        dist = os.path.join(self.src, "launcher", "dist")
        os.makedirs(dist)
        with open(os.path.join(dist, "index.js"), "w", encoding="utf-8") as f:
            f.write("direct")
        body = 'for i in 1 2; do pages=$(site_pages "$src/launcher/dist" linux); done; echo nexus >"$src/launcher/dist/index.js"; cat "$pages/index.js"; echo; ls "$pages"'
        code, out, err, _ = self.run_checks(body)
        self.assertEqual((code, out), (0, "direct\nindex.js\nwent on\n"), err)

    def test_no_stage_is_done_before_its_checks(self):
        waiting = False
        for line in self.script.splitlines():
            line = line.strip()
            if line.startswith("site_check_beside "):
                waiting = True
            elif line == "site_checks_done":
                waiting = False
            elif line.startswith("stage_done "):
                self.assertFalse(waiting, line)
        self.assertEqual(self.script.count("\nsite_checks_done\n") + len(re.findall(r"\n +site_checks_done\n", self.script)), 3)

    def test_the_preflight_finds_the_client_in_the_commit(self):
        def git(*args):
            return subprocess.run(["git", "-C", self.src, "-c", "user.name=fixture", "-c", "user.email=fixture@example.invalid", *args],
                                  check=True, capture_output=True, text=True, env=dict(os.environ, GIT_CONFIG_GLOBAL="/dev/null", GIT_CONFIG_SYSTEM="/dev/null")).stdout.strip()
        git("init", "-q")
        git("commit", "-qm", "without", "--allow-empty")
        without = git("rev-parse", "HEAD")
        self.with_client()
        with open(os.path.join(self.src, CLIENT, "mod.rs"), "w", encoding="utf-8"):
            pass
        git("add", "-A")
        git("commit", "-qm", "with")
        has_site = re.search(r"^has_site\(\) \{.*\}$", self.script, re.M).group()
        ask = lambda worktree, full: subprocess.run(["bash", "-euc", f"repo={self.src} site_client={CLIENT} worktree={worktree} full={full}\n{has_site}\nif has_site; then echo yes; else echo no; fi"],
                                                    capture_output=True, text=True, check=True).stdout.strip()
        self.assertEqual([ask(0, without), ask(0, git("rev-parse", "HEAD")), ask(1, "")], ["no", "yes", "yes"])
        # and a key file that can't be read then stops it, instead of passing for a commit without the site
        self.assertRegex(self.script, r'if has_site; then\n  committed "\$site_client/keys\.rs" >"\$work/site-keys\.rs" \|\| die ')


if __name__ == "__main__":
    unittest.main()
