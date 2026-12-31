# SPDX-License-Identifier: MIT
"""Nothing is forgotten, nothing private is pushed, and exceptions are data. Each fault is planted in a release of its own."""
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
import tomllib
import types
import unittest
import unittest.mock

import publish
from tests import kills
from tests.prepared import Prepared
from tests.world import KEY, KILN, KINDS, OLD, PIPE, V, put, read, run

DATA = f"docs/kiln/release-notes/{V}.toml"


class Preflight(unittest.TestCase):
    def test_closed_release_never_starts_another_build(self):
        a = types.SimpleNamespace(target=f"release:{V}", input=[], only=[], fresh=False, keep_going=False,
                                  anew=[], ahead=False, cold=False, post=None)
        with tempfile.TemporaryDirectory() as d:
            state = publish.release.State(d, V)
            state.note("public", receipt="a"*64)
            with (unittest.mock.patch.object(publish, "state_of", return_value=state),
                  unittest.mock.patch.object(publish, "machine_of"),
                  unittest.mock.patch.object(publish, "build", return_value=(3, [])) as start):
                with self.assertRaisesRegex(publish.PipeError, "public already"):
                    publish.run(None, a)
                start.assert_not_called()

    def test_channel_errors_are_one_infra_line(self):
        for value in (subprocess.TimeoutExpired("ssh", 30), subprocess.CompletedProcess([], 0, "{", ""),
                      subprocess.CompletedProcess([], 0, '{"version":"unknown"}', "")):
            with self.subTest(value=value), unittest.mock.patch.object(subprocess, "run", side_effect=[value]):
                with self.assertRaises(publish.PipeError) as e:
                    publish.channel_faults(None, V, {"channels": ["dev"]}, {"host.name": "test", "host.root": "/www"})
                self.assertEqual("INFRA", e.exception.verdict)
                self.assertEqual(1, len(str(e.exception).splitlines()))

    def test_new_accepted_run_is_not_hidden_by_old_green(self):
        fresh, old = unittest.mock.Mock(), unittest.mock.Mock()
        commit = "a" * 40
        for r, code in ((fresh, 2), (old, 0)):
            r.plan.return_value = {"target": "release", "commit": commit, "door": {"trust": "release", "exit": code}}
        with (unittest.mock.patch("builtins.open", unittest.mock.mock_open(read_data=f"from commit {commit}")),
              unittest.mock.patch.object(subprocess, "run", return_value=types.SimpleNamespace(stdout=commit)),
              unittest.mock.patch("publish.run_folders"),
              unittest.mock.patch("known.runs_in", return_value=[(fresh, True), (old, True)]),
              unittest.mock.patch("report.state", side_effect=[{"answer": "ACCEPTED"}, {"answer": "PASS"}])):
            self.assertEqual((fresh, commit), publish._accepted_unsure_run(None, unittest.mock.Mock(), "here"))

    def test_new_door_acceptance_after_a_local_green(self):
        fresh, old = unittest.mock.Mock(), unittest.mock.Mock()
        commit = "a" * 40
        old.plan.return_value = {"target": "release", "commit": commit, "began": "2026-12-29T16:00:00Z"}
        fresh.plan.return_value = {**old.plan(), "began": "2026-12-30T05:00:00Z", "door": {"trust": "release", "exit": 2}}
        with (unittest.mock.patch("builtins.open", unittest.mock.mock_open(read_data=f"from commit {commit}")),
              unittest.mock.patch.object(subprocess, "run", return_value=types.SimpleNamespace(stdout=commit)),
              unittest.mock.patch("publish.run_folders"),
              unittest.mock.patch("known.runs_in", return_value=[(old, False), (fresh, True)]),
              unittest.mock.patch("report.state", side_effect=lambda run: {"answer": "ACCEPTED" if run == fresh else "PASS"})):
            self.assertEqual((fresh, commit), publish._accepted_unsure_run(None, unittest.mock.Mock(), "here"))
            fresh.plan.return_value["began"] = "2026-12-28T05:00:00Z"
            self.assertEqual((None, commit), publish._accepted_unsure_run(None, unittest.mock.Mock(), "here"))


class Rules(Prepared):
    def test_a_forgotten_step_is_open(self):
        w = self.world(self.ready)
        r = w.go("--only", "publish-manifests", want=2)
        self.assertIn("NOT FINISHED", r.out)
        self.assertEqual({V}, set(w.manifests().values()))
        d = w.status()
        self.assertEqual("NOT FINISHED", d["answer"])
        self.assertIn("publish-symbols", d["open"])
        self.assertIn("publish-nexus-sdk", d["open"])
        r = w.go(want=0)
        self.assertEqual([], w.status()["open"])

    def test_a_repository_without_any_data_file(self):
        """The table must load for everybody, also before a release has the first data file."""
        w = self.world(self.fresh)
        os.unlink(f"{w.kiln}/{DATA}")
        r = w.pipe("plan", f"release:{V}")
        self.assertEqual(1, r.code, r.out)
        self.assertIn("a release has one data file", r.out)
        w.commit("no release yet")
        self.assertIn(f"{DATA} does not exist", w.prepare(want=4).out)

    def test_a_build_with_keys_made_for_a_test_never_goes_out(self):
        w = self.world(self.fresh)
        with open(f"{w.kiln}/{DATA}", "a", encoding="utf-8") as f:
            f.write('[test_keys]\nauthenticode = "-----BEGIN CERTIFICATE-----"\nupdater = "x"\n')
        r = w.pipe("plan", f"release:{V}")
        self.assertEqual(1, r.code, r.out)
        self.assertIn("it is signed with keys made for a test, so it can be built and checked, and never goes out", r.out)
        w.commit("tried")
        self.assertIn("never goes out", w.prepare(want=4).out)

    def test_every_step_of_the_table_belongs_to_a_target(self):
        with open(f"{KILN}/pipeline/checks/publish.toml", "rb") as f:
            doc = tomllib.load(f)
        table, targets = doc["step"], doc["target"]
        named = {s for t in ("publish-checks", "publish-ready", "publish", "publish-undo") for s in targets[t]["steps"]}
        self.assertEqual({"server-image", "publish-ask"}, set(table) - named, "a step that no target names is never run, and nobody would see it")
        # and whatever acts is killed at 20 moments by the kills_*.py (kills_release.py: the run that makes the folder); the six Nexus files share one script
        acts = {s for t in ("publish-ready", "publish", "publish-undo") for s in targets[t]["steps"] if s in table and table[s]["kind"] != "check"}
        self.assertEqual({f"publish-nexus-{k}" for k in KINDS} - set(kills.ORDER), acts - set(kills.ORDER))
        self.assertEqual(list(kills.ORDER), [n for a, b in kills.PARTS.values() for n in kills.ORDER[kills.ORDER.index(a):kills.ORDER.index(b) + 1]])
        self.assertEqual({"kills_release.py", *(f"kills_{p}.py" for p in kills.PARTS)}, {n for n in os.listdir(os.path.dirname(__file__)) if n.startswith("kills_")})

    def test_a_red_step_stays_open_and_the_rest_goes_on(self):
        w = self.world(self.ready)
        w.private(symbols__to="/proc/nowhere")
        r = w.go(want=1)
        self.assertIn("NOT FINISHED", r.out)
        self.assertEqual(["publish-symbols"], w.status()["open"])
        w.private()
        w.go()
        self.assertEqual("FINISHED", w.status()["answer"])

    def test_a_file_that_nexus_does_not_get(self):
        w = self.world(self.fresh)
        w.data(accept="")
        text = read(f"{w.kiln}/{DATA}").replace(json.dumps(list(KINDS)), '["runtime"]')
        put(f"{w.kiln}/{DATA}", text)
        w.commit("only the runtime")
        w.prepare()
        w.go()
        self.assertEqual(["Kiln runtime"], [f["name"].split(" (")[0] for f in w.nexus.files if f["versions"] == 1])
        self.assertEqual([], w.nexus.versions)

    def test_words(self):
        w = self.world(self.fresh)
        put(f"{w.kiln}/docs/more.md", "x\n")
        w.commit("Something small\n\nmade-with: a tool")
        r = w.prepare(want=1)
        self.assertIn("matches entry 1 of words.attribution", r.out)
        self.assertNotIn("made-with", r.out)
        w.git("reset", "-q", "--hard", w.top)
        w.data(headline="Now with Secret Mod")
        w.commit("another headline")
        r = w.prepare(want=1)
        self.assertIn("matches entry 1 of words.unpublished", r.out)
        self.assertNotIn("Secret Mod", r.out)
        self.nothing_public(w)
        self.assertFalse(os.path.exists(f"{w.base}/log/push"), "something was pushed")

    def test_words_are_looked_for_before_anything_is_built(self):
        """After the build no message can change any more without another one."""
        w = self.world(self.fresh)
        w.private(build__start=f"touch {w.base}/started; exit 1")
        put(f"{w.kiln}/docs/more.md", "x\n")
        w.commit("Something small\n\nmade-with: a tool")
        at = f"commit {w.git('rev-parse', 'HEAD').strip()[:12]} of kiln"
        for command in ("run", "plan"):
            r = w.pipe(command, f"release:{V}")
            self.assertEqual(1, r.code, r.out)
            self.assertIn(f"{at}: line 3 matches entry 1 of words.attribution", r.out)
            self.assertNotIn("made-with", r.out)
        self.assertFalse(os.path.exists(f"{w.base}/started"), "it was built all the same")
        w.data(accept=f'\n[[accept]]\ncheck = "check-commit-words"\nfile = "{at}"\nfinding = "line 3 matches entry 1 of words.attribution"\nreason = "a tool of the game"\n')
        w.commit("an exception")
        r = w.pipe("plan", f"release:{V}")
        self.assertEqual(0, r.code, r.out)
        self.assertNotIn("FAULT", r.out)
        r = w.pipe("run", f"release:{V}")
        self.assertIn("the build ended with 1", r.out)
        self.assertTrue(os.path.exists(f"{w.base}/started"), r.out)

    def test_words_in_the_receipt(self):
        """The whole data file is in it, and it goes into the download folder and to GitHub."""
        w = self.world(self.fresh)
        w.data(accept='\n[[accept]]\ncheck = "check-sums"\nfile = "a"\nfinding = "b"\nreason = "that darn file"\n')
        w.commit("an exception")
        r = w.prepare(want=1)
        self.assertIn("matches entry 1 of words.banned", r.out)
        self.assertNotIn("darn", r.out)
        self.assertFalse(os.path.exists(f"{w.base}/log/push"), "something was pushed")

    def test_the_receipt_names_no_person(self):
        w = self.world(self.fresh)
        put(f"{w.kiln}/pipeline/run/check-sums.sh", "#!/bin/sh\necho '{\"verdict\": \"UNSURE\", \"message\": \"look\"}' >\"$PIPE_REPORT\"\nexit 1\n", 0o755)
        w.commit("a check that cannot tell")
        w.check_whole(want=2)
        r = w.pipe("accept", "check-sums", "--reason", "looked at it", "--by", "Some Body")
        self.assertEqual(0, r.code, r.out)
        w.prepare()   # nobody asks a second time about the same step with the same key
        text = read(f"{w.state}/{V}/{w.receipt}/in/receipt.json")
        self.assertNotIn("Some Body", text)
        accepted = [s["accepted"] for s in json.loads(text)["steps"] if s["accepted"]]
        self.assertEqual([{"reason": "looked at it", "by": "a person, with pipe accept"}], accepted)
        self.assertIn("a patch: the standing permission", json.loads(text)["go"])

    def test_a_file_that_was_changed_after_the_receipt(self):
        """What was checked is what goes out, or nothing does."""
        w = self.world(self.ready)
        name = f"kiln-launcher_{V}_x64-setup.exe"
        with open(f"{w.release}/windows/{name}", "ab") as f:
            f.write(b"!")
        r = w.go(want=1)
        self.assertIn(f"these are not the files that were checked: release:windows/{name}: it is another file", r.out)
        self.nothing_public(w)

    def test_an_archive_for_nexus_that_was_changed(self):
        w = self.world(self.ready)
        folder = f"{w.state}/{V}/{w.receipt}/nexus/files/runtime"
        with open(f"{folder}/{os.listdir(folder)[0]}", "ab") as f:
            f.write(b"!")
        self.assertIn("this is not prepared any more", w.go(want=1).out)
        self.nothing_public(w)
        w.prepare()
        w.go()

    def test_what_lies_for_github_was_changed(self):
        w = self.world(self.ready)
        path = f"{w.state}/{V}/{w.receipt}/github/latest.json"
        os.unlink(path)
        put(path, "{}")
        self.assertIn("latest.json is not the file that was laid out for GitHub", w.go(want=1).out)
        self.nothing_public(w)

    def missing_runtime(self, ext):
        w = self.world(self.ready)
        name = f"kiln-runtime-{V}.{ext}"
        os.unlink(f"{w.web}/downloads/.new-{w.receipt}/runtime/{name}")
        r = w.go(want=1)
        self.assertIn(f"{name} does not answer with the whole runtime file", r.out)
        self.assertEqual({OLD}, set(w.manifests().values()))
        self.assertFalse(w.status()["public"])

    def test_runtime_zip_must_answer_before_the_first_channel_moves(self):
        self.missing_runtime("zip")

    def test_runtime_pack_must_answer_before_the_first_channel_moves(self):
        self.missing_runtime("tar.zst")

    def test_github_must_still_have_the_pack_after_publishing(self):
        w = self.world(self.ready)
        gh = read(f"{w.base}/bin/gh")
        lost = '    r["assets"] = [x for x in r["assets"] if not x["name"].endswith(".tar.zst")]\n'
        put(f"{w.base}/bin/gh", gh.replace('elif what == "edit":\n', 'elif what == "edit":\n' + lost), 0o755)
        self.assertIn("GitHub does not have this runtime file whole", w.go(want=1).out)
        self.assertEqual({OLD}, set(w.manifests().values()))
        self.assertFalse(w.status()["public"])

    def test_no_channel_offers_a_file_that_nobody_can_get(self):
        w = self.world(self.ready)
        os.unlink(f"{w.web}/downloads/.new-{w.receipt}/windows/kiln-launcher_{V}_x64-setup.exe")
        r = w.go(want=1)
        self.assertIn("offers what the web server does not have", r.out)
        self.assertEqual({OLD}, set(w.manifests().values()))
        self.assertFalse(w.status()["public"])

    def test_no_channel_offers_a_file_that_github_does_not_have(self):
        w = self.world(self.ready)
        gh = read(f"{w.base}/bin/gh")
        lost = '    r["assets"] = [x for x in r["assets"] if not x["name"].endswith(".exe")]\n'
        put(f"{w.base}/bin/gh", gh.replace('elif what == "edit":\n', 'elif what == "edit":\n' + lost), 0o755)
        r = w.go(want=1)
        self.assertIn("the release on GitHub does not have that file", r.out)
        self.assertEqual({OLD}, set(w.manifests().values()))
        self.assertFalse(w.status()["public"])

    def test_asking_every_service_changes_nothing(self):
        w = self.world(self.fresh)
        def world():
            seen = kills.picture(types.SimpleNamespace(**{**vars(w), "receipt": "", "image": w.image}))
            return {k: v for k, v in seen.items() if k != "prepared"}
        before = world()
        def ask(want):
            r = w.pipe("run", "publish-ask", "--input", f"release={w.release}")
            self.assertEqual(want, r.code, r.out + w.red_logs())
            return w.pipe("log", "publish-ask").out
        said = ask(0)
        self.assertIn("questions, every answer as expected; nothing was changed", said)
        self.assertIn(f"+[center][size=5][b]Kiln {V} is out", said)
        self.assertEqual(before, world())
        # one wrong answer: it is named, and the rest is asked all the same
        shutil.rmtree(f"{w.web}/downloads/{OLD}/linux")
        said = ask(1)
        for line in ("NO   the channel manifests", f"downloads/{OLD}/linux/launcher: no bytes, not", "ok   GitHub's releases", "ok   the page on Nexus"):
            self.assertIn(line, said)
        put(f"{w.base}/gh-reads-only")
        said = ask(1)
        for line in ("NO   GitHub's releases", "this login of gh may not publish", "NO   the channel manifests", "ok   the page on Nexus"):
            self.assertIn(line, said)
        self.assertNotIn(KEY, said)

    def test_the_public_site_gets_nothing_else(self):
        w = self.world(self.fresh)
        put(f"{w.kiln}/docs/kiln/release-notes/{V}.md", f"# Kiln {V}\n\nLook at hidden-page-12.\n")
        w.commit("notes")
        r = w.prepare(want=1)
        self.assertIn("names an unlisted page (entry 1 of public.unlisted)", r.out)
        w.git("reset", "-q", "--hard", w.top)
        w.private(site__update=["echo x >plans/secret-plan.md"])
        self.assertIn("not in site.files", w.prepare(want=1).out)
        self.nothing_public(w)

    def test_only_a_releases_own_commands_publish(self):
        """`pipe run` of a publish target, or of one step of it, would ask nobody for a go or a sign-off."""
        w = self.world(self.ready)
        given = [*w.inputs(), "--input", f"receipt={w.state}/{V}/{w.receipt[:12]}/in"]
        before = w.manifests()
        for args in (("publish",), ("publish-ready",), ("publish-undo",), ("publish-manifests",), ("publish-branch",), ("publish", "--keep-going"), ("publish", "--only", "publish-folder")):
            with self.subTest(args):
                r = w.pipe("run", *args, *given)
                self.assertEqual(4, r.code, r.out)
                self.assertIn("only a release's own commands start this", r.out)
        self.assertEqual(before, w.manifests())
        self.nothing_public(w)
        r = w.pipe("run", "check-release-data", *given)
        self.assertEqual(0, r.code, f"a check changes nothing, so anybody may run it: {r.out}")

    def test_a_release_takes_no_shortcut(self):
        w = self.world(self.fresh)
        for command, words, needle in (("plan", ("--json",), "always shows all of it"), ("plan", ("--post", f"{w.base}/box"), "always shows all of it"), ("plan", ("--ahead",), "always shows all of it"),
                                       ("run", ("--post", f"{w.base}/box"), "on the machine with the private file"), ("run", ("--cold", "--post", f"{w.base}/box"), "always does all of it"),
                                       ("run", ("--ahead",), "always does all of it"), ("run", ("--anew", "check-sums"), "always does all of it")):
            with self.subTest(words):
                r = w.pipe(command, f"release:{V}", *words)
                self.assertEqual(4, r.code, r.out)
                self.assertIn(needle, r.out)

    def test_the_keys_of_the_release_itself_are_looked_for(self):
        """secrets.files names other ones: whoever forgets a key there would have it searched for by nobody."""
        w = self.world(self.fresh)
        put(f"{w.release}/samples/hello.txt", f"hello {KEY}\n")
        run("python3", "-I", f"{KILN}/tools/release/lib/release.py", "sums", w.release)
        r = w.prepare(want=1)
        self.assertIn("FAIL  no secret in any file", r.out)
        self.assertNotIn(KEY, r.out)
        at, p = f"{w.base}/keys", {"home": f"{w.base}/home", "secrets.files": [f"{w.base}/secret.key"], "nexus.env": f"{w.base}/nexus.env"}
        login = f"{p['home']}/.config/kiln-release/authenticode.env"
        with unittest.mock.patch.dict(os.environ, {"KILN_AUTHENTICODE_ENV": ""}):
            self.assertEqual([f"{w.base}/secret.key", f"{w.base}/nexus.env"], publish.searched(p))
            p["sign.updater"] = f"{at}/updater.key"
            self.assertEqual([f"{at}/updater.key", f"{at}/updater.key.password", login], publish.searched(p)[2:], "and the login of the certificate, there or not: whoever signs has one")
            self.assertEqual([f"{at}/updater.key", f"{at}/updater.key.password"], publish.searched({**p, "sign.command": ["true"]})[2:])
        w.private(sign__updater=f"{at}/updater.key")
        self.assertIn(f"{at}/updater.key holds a secret of a release", w.prepare(want=4, checked=False).out)

    def test_an_exception_names_one_finding(self):
        w = self.world(self.fresh)
        finding = {"verdict": "FAIL", "message": "1 file", "findings": [{"file": "linux/some.so", "message": "it needs\nglibc 2.39"}]}

        def red(why):
            put(f"{w.kiln}/pipeline/run/check-sums.sh", f"#!/bin/sh\n# {why}\ncat >\"$PIPE_REPORT\" <<'EOF'\n{json.dumps(finding)}\nEOF\nexit 1\n", 0o755)
            w.commit(why)
        red("a check that is red")
        self.assertIn("FAIL  SHA256SUMS matches the folder", w.check_whole(want=1).out)
        self.assertIn("linux/some.so: it needs", w.pipe("log", "check-sums").out)
        r = w.pipe("accept", "check-sums", "--release", V, "--reason", "that file only runs on newer systems")
        self.assertEqual(0, r.code, r.out)
        self.assertIn('file = "linux/some.so"\nfinding = "it needs glibc 2.39"\n', read(f"{w.kiln}/{DATA}"))
        self.assertIn("in no commit", w.prepare(want=4, checked=False).out)
        w.commit("an exception")
        w.prepare()
        self.assertIn("accepted  check-sums: linux/some.so: it needs glibc 2.39: that file only runs on newer systems", w.pipe("status", V).out)
        # something else in that file, the same words in another file, and the same words a second time are other findings
        same = finding["findings"][0]
        for why, found in (("something else", [{**same, "message": "it needs glibc 2.41"}]), ("another file", [{**same, "file": "linux/other.so"}]), ("the same again", [same, same])):
            with self.subTest(why):
                finding["findings"] = found
                red(why)
                self.assertIn("FAIL  SHA256SUMS matches the folder", w.check_whole(want=1).out)
                self.assertIn(found[-1]["file"], w.pipe("log", "check-sums").out)
        # and a line for each of them is enough
        r = w.pipe("accept", "check-sums", "--release", V, "--reason", "this one too")
        self.assertEqual(0, r.code, r.out)
        self.assertIn("1 [[accept]] written", r.out)
        w.commit("two exceptions")
        w.prepare()

    def test_disk_room_and_channel_checked_before_build_starts(self):
        """Before build.start runs, low disk room and a channel naming a newer build fail immediately in one line."""
        w = self.world(self.fresh)
        w.private(build__start=f"touch {w.base}/started; exit 1")
        # 1) Disk room check (folder 3.5 + checks 5.0 + upload 1.0 + reserve 10.3 = 19.8 GB)
        fake_pipe = types.SimpleNamespace(places=lambda: (f"{w.base}/store", f"{w.base}/runs"))
        priv = {"build.to": f"{w.base}/built", "state": w.state}
        with unittest.mock.patch("store.free_bytes", return_value=14e9), unittest.mock.patch("store.least_free", return_value=10.3e9):
            line = publish.disk_fault(fake_pipe, priv, has_release=False)
            self.assertIn("not enough disk room", line)
            self.assertIn("14.0 GB free", line)
            self.assertIn("19.8 GB", line)
            self.assertEqual(1, len(line.splitlines()))
            line2 = publish.disk_fault(fake_pipe, priv, has_release=True)
            self.assertIn("16.3 GB", line2)
        with unittest.mock.patch("store.free_bytes", return_value=25e9), unittest.mock.patch("store.least_free", return_value=10.3e9):
            self.assertEqual("", publish.disk_fault(fake_pipe, priv, has_release=False))

        # 2) Live channel check: beta already has a newer build (2.0.0+beta.1 > 1.2.0-dev.4.2)
        put(f"{w.web}/updates/beta/latest.json", json.dumps({"version": "2.0.0+beta.1"}) + "\n")
        for command in ("plan", "run"):
            r = w.pipe(command, f"release:{V}")
            self.assertEqual(1, r.code, r.out)
            self.assertIn("channel beta already names a newer build", r.out)
            self.assertIn("2.0.0+beta.1", r.out)
        self.assertFalse(os.path.exists(f"{w.base}/started"), "build.start ran despite newer beta channel")

    def test_accepted_unsure_door_run_resumes_via_release_command(self):
        """When {at}/release already exists and its door run ended UNSURE (exit 2) but was accepted,
        pipe run release:VERSION invokes build.start automatically to finish it and continues."""
        w = self.world(self.fresh)
        put(f"{w.kiln}/pipeline/run/check-sums.sh", "#!/bin/sh\necho '{\"verdict\": \"UNSURE\", \"message\": \"look\"}' >\"$PIPE_REPORT\"\nexit 1\n", 0o755)
        w.commit("unsure check")
        # Recreate release folder referencing HEAD so build.commit == HEAD
        put(f"{w.release}/README.txt", f"Kiln {V} built from commit {w.git('rev-parse', 'HEAD').strip()}\n")
        run("python3", "-I", f"{KILN}/tools/release/lib/release.py", "sums", w.release)
        # Run release-checks locally -> ends UNSURE (exit 2), then move it into runs-of-the-door as a door release run
        w.check_whole(want=2)
        runs_dir = f"{w.base}/runs"
        door_runs = f"{w.base}/runs-of-the-door"
        os.makedirs(door_runs, exist_ok=True)
        local_runs = sorted(os.listdir(runs_dir))
        checks_run = next(n for n in local_runs if n.startswith("release-checks-"))
        door_run = f"{door_runs}/release-door-1"
        shutil.move(f"{runs_dir}/{checks_run}", door_run)
        # Also move any gate run away so only door_run is present, or keep gate green in door_runs
        plan_path = f"{door_run}/plan.json"
        plan = json.loads(read(plan_path))
        plan["target"] = "release"
        plan["door"] = {"trust": "release", "exit": 2}
        put(plan_path, json.dumps(plan) + "\n")
        # Place delivered folders under build.to/V
        at = f"{w.base}/built/{V}"
        for k in ("release", "image", "symbols", "relay"):
            shutil.copytree(f"{w.base}/{k}", f"{at}/{k}")

        # Finish script simulates the door finishing the accepted run (door.exit 2 -> 0)
        finish_py = f"{w.base}/finish_door.py"
        put(finish_py, f"""import json, pathlib
p = pathlib.Path({plan_path!r})
d = json.loads(p.read_text())
d["door"]["exit"] = 0
p.write_text(json.dumps(d) + "\\n")
pathlib.Path({f"{w.base}/resumed"!r}).write_text("ok\\n")
""")
        w.private(build__start=f"python3 {finish_py}")

        # Before accepting: build.start must NOT run (UNSURE not yet accepted)
        r0 = w.pipe("run", f"release:{V}")
        self.assertNotEqual(0, r0.code, r0.out)
        self.assertFalse(os.path.exists(f"{w.base}/resumed"), "must not resume before accept")

        # Accept the UNSURE step in the door run's accept.jsonl
        sums_res = json.loads(read(f"{door_run}/steps/check-sums/result.json"))
        put(f"{door_run}/accept.jsonl", json.dumps({
            "schema": 1, "t": "2026-12-30T08:42:48Z", "step": "check-sums",
            "key": sums_res["key"], "reason": "verified", "by": "tester",
        }) + "\n")

        # Now pipe run release:V automatically invokes build.start to finish the accepted UNSURE run!
        r1 = w.pipe("run", f"release:{V}")
        self.assertTrue(os.path.exists(f"{w.base}/resumed"), r1.out)
        self.assertIn("was accepted after UNSURE: finishing it with", r1.out)
        self.assertEqual(0, json.loads(read(plan_path))["door"]["exit"])

    def _wire_deliver_build(self, w, *, gate=None):
        """Wire build.start to a tiny fake build whose last step runs the real pipeline/run/deliver.py."""
        w.check_whole()
        dep = f"{w.base}/deliver-dep"
        shutil.copytree(w.release, f"{dep}/release-part/release")
        shutil.copytree(f"{w.base}/symbols", f"{dep}/symbols-part/symbols")
        shutil.copytree(f"{w.base}/image", f"{dep}/server-image")
        shutil.copytree(f"{w.base}/relay", f"{dep}/sign-updater")
        script = f"{w.base}/fake_build.py"
        put(script, f"""import os, pathlib, subprocess, sys, time
gate = {gate!r}
if gate:
    g = pathlib.Path(gate)
    g.mkdir(parents=True, exist_ok=True)
    (g / "started").write_text(f"{{os.getpid()}}\\n", encoding="utf-8")
    deadline = time.monotonic() + 15.0
    while not (g / "go").exists():
        if time.monotonic() >= deadline:
            sys.exit("fake build timed out waiting for go")
        time.sleep(0.05)
env = {{
    **os.environ,
    "PIPE_DEP": {dep!r},
    "PIPE_OUT": {f"{w.base}/deliver-out"!r},
    "PIPE_REPORT": {f"{w.base}/deliver-report.json"!r},
    "KILN_RELEASE_NAME": {V!r},
    "KILN_RELEASE_PRIVATE": {f"{w.base}/private.toml"!r},
    "KILN_DELIVER_WAIT_S": os.environ.get("KILN_DELIVER_WAIT_S", "0.5"),
}}
for args in ((), ("--verify",)):
    r = subprocess.run([sys.executable, "-I", {f"{KILN}/pipeline/run/deliver.py"!r}, *args], cwd={KILN!r}, env=env)
    if r.returncode:
        sys.exit(r.returncode)
""")
        w.private(build__start=f"{sys.executable} {script}")

    def test_build_with_deliver_step_finishes_under_pipe_run(self):
        """`pipe run release:VERSION` starts a build whose final deliver step acquires work.lock and finishes cleanly."""
        w = self.world(self.fresh)
        self._wire_deliver_build(w)
        r = w.pipe("run", f"release:{V}", KILN_DELIVER_WAIT_S="0.5")
        self.assertEqual(0, r.code, r.out)
        self.assertIn(f"ready: Kiln {V}", r.out)
        self.assertTrue(os.path.isfile(f"{w.base}/built/{V}/release/SHA256SUMS"))
        self.assertEqual("WAITS FOR A SIGN-OFF", w.status()["answer"])

    def test_second_pipe_run_refused_while_first_is_building(self):
        """While one `pipe run release:VERSION` is running build.start, a second run (and pipe go) is refused while the first's deliver still finishes."""
        w = self.world(self.fresh)
        gate = f"{w.base}/gate"
        self._wire_deliver_build(w, gate=gate)
        p1 = subprocess.Popen([sys.executable, f"{PIPE}/pipe", "run", f"release:{V}"], cwd=w.kiln,
                              env=w.env(KILN_DELIVER_WAIT_S="0.5"), text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        out1 = ""
        try:
            deadline = time.monotonic() + 30.0
            while not os.path.exists(f"{gate}/started"):
                if p1.poll() is not None:
                    out1, _ = p1.communicate(timeout=5)
                    self.fail(f"first pipe run exited early ({p1.returncode}):\n{out1}")
                if time.monotonic() >= deadline:
                    self.fail("timed out waiting for first build.start to begin")
                time.sleep(0.05)
            r2 = w.pipe("run", f"release:{V}", KILN_DELIVER_WAIT_S="0.5")
            self.assertEqual(3, r2.code, r2.out)
            self.assertIn(f"pipe run works on {V} right now", r2.out)
            r_go = w.pipe("go", V)
            self.assertEqual(3, r_go.code, r_go.out)
            self.assertIn(f"pipe run works on {V} right now", r_go.out)
        finally:
            os.makedirs(gate, exist_ok=True)
            put(f"{gate}/go", "go\n")
            if p1.poll() is None:
                out1, _ = p1.communicate(timeout=180)
            elif not out1:
                out1, _ = p1.communicate(timeout=5)
        self.assertEqual(0, p1.returncode, out1)
        self.assertIn(f"ready: Kiln {V}", out1)


if __name__ == "__main__":
    unittest.main()
