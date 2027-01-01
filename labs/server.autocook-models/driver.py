#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Real-server lab for automatic server cooking via kilnctl (Kiln 0.2.0-dev.33.43), and via the server itself (1.0).

Starts the real dedicated server with this commit's `kilnctl` the way a player does
(`kilnctl init`, `kilnctl start`, `kilnctl stop`):
  1. Uncooked real model mod (`autocook-good`): prepared before the world loads, console and
     state (`kiln/state/server-cook.json` during cook, `kiln/state/cooked.json` after) say so,
     the world comes up (`LoadEcsScene to Run`), and kiln.assets loads the cooked files cleanly.
  2. Second start with the same mod already prepared: prepares nothing (no cook lines, no
     active server-cook.json, cooked output files untouched) and the world comes up.
  3. Add a mod whose model is broken (`autocook-broken`): kilnctl logs which mod failed and
     why, persists the warning in `kiln/state/server-cook.json` and `kiln/state/cooked.json`,
     and still brings the real world up.
  4. The same mod fresh again, and the server's program alone, without kilnctl (since 1.0): the
     server prepares it itself, before it loads it.
  5. kilnctl once more: what the server prepared is not prepared a second time.
"""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import threading
import time

HERE = Path(__file__).resolve().parent
FIXTURES = HERE / "fixtures"
INST = "lab-autocook"


def file_meta(folder):
    out = {}
    if not folder.is_dir():
        return out
    for p in sorted(folder.rglob("*")):
        if p.is_file():
            st = p.stat()
            out[p.relative_to(folder).as_posix()] = (st.st_mtime_ns, hashlib.sha256(p.read_bytes()).hexdigest())
    return out


class CookWatcher:
    """Polls kiln/state/server-cook.json while kilnctl start runs so transient active snapshots are captured."""

    def __init__(self, path):
        self.path = Path(path)
        self.stop_ev = threading.Event()
        self.snapshots = []
        self._last_raw = None
        self.thread = threading.Thread(target=self._run, daemon=True)

    def _run(self):
        while not self.stop_ev.is_set():
            try:
                raw = self.path.read_text(encoding="utf-8")
                if raw != self._last_raw:
                    self._last_raw = raw
                    self.snapshots.append(json.loads(raw))
            except (OSError, ValueError):
                pass
            time.sleep(0.015)

    def __enter__(self):
        self.thread.start()
        return self

    def __exit__(self, *exc):
        self.stop_ev.set()
        self.thread.join(timeout=2.0)


class Harness:
    def __init__(self):
        self.lab = Path(os.environ["KILN_LAB_DIR"])
        self.name = os.environ["KILN_LAB_NAME"]
        self.query_port = int(os.environ["KILN_LAB_QUERY_PORT"])
        self.out = Path(os.environ["KILN_LAB_OUT"])
        self.ctl = os.environ["KILN_LAB_CTL"]
        self.pfx = self.lab.parent / f"{self.name}.pfx"
        self.home = self.lab.parent / "kilnctl-home"
        self.out.mkdir(parents=True, exist_ok=True)
        self.home.mkdir(parents=True, exist_ok=True)
        self.passed = 0
        self.failed = 0

        self.kilnctl = os.environ.get("AUTOCOOK_KILNCTL") or shutil.which("kilnctl")
        self.wine = shutil.which("wine")
        if not self.kilnctl or not Path(self.kilnctl).is_file():
            raise RuntimeError(f"kilnctl not found (AUTOCOOK_KILNCTL / PATH); got {self.kilnctl!r}")
        if not self.wine:
            raise RuntimeError("wine not found on PATH")

        self.env = {k: v for k, v in os.environ.items() if k != "WINEPREFIX"}
        self.env["HOME"] = str(self.home)
        self.env["XDG_CONFIG_HOME"] = str(self.home / ".config")
        self.env["XDG_DATA_HOME"] = str(self.home / ".local/share")
        self.env["XDG_STATE_HOME"] = str(self.home / ".local/state")
        self.env["XDG_CACHE_HOME"] = str(self.home / ".cache")

    def check(self, name, ok, detail=""):
        if ok:
            self.passed += 1
            print(f"PASS {name}", flush=True)
        else:
            self.failed += 1
            print(f"FAIL {name}: {detail[:400]}", flush=True)
        return ok

    def run_ctl(self, args, timeout=360, allow_fail=False):
        r = subprocess.run([self.kilnctl, *args], env=self.env, capture_output=True, text=True, timeout=timeout)
        if r.returncode != 0 and not allow_fail:
            raise RuntimeError(
                f"kilnctl {' '.join(args)} failed (rc={r.returncode})\nstdout:\n{r.stdout[-1000:]}\nstderr:\n{r.stderr[-1000:]}"
            )
        return r

    def run_log_path(self):
        return self.home / ".local/state/kiln" / f"{INST}.run.log"

    def run_log_text(self):
        p = self.run_log_path()
        return p.read_text(encoding="utf-8", errors="replace") if p.is_file() else ""

    def save_evidence(self, tag, start_res, snapshots):
        (self.out / f"{tag}-start-stdout.txt").write_text(start_res.stdout, encoding="utf-8")
        (self.out / f"{tag}-start-stderr.txt").write_text(start_res.stderr, encoding="utf-8")
        (self.out / f"{tag}-server-cook-snapshots.json").write_text(json.dumps(snapshots, indent=2) + "\n", encoding="utf-8")
        for src, dst in (
            (self.run_log_path(), f"{tag}-run.log"),
            (self.lab / "kiln/logs/kiln.log", f"{tag}-kiln.log"),
            (self.lab / "logs/enshrouded_server.log", f"{tag}-game.log"),
            (self.lab / "kiln/state/server-cook.json", f"{tag}-server-cook.json"),
            (self.lab / "kiln/state/cooked.json", f"{tag}-cooked.json"),
            (self.lab / "kiln/mods/autocook-good/assets/assets.json", f"{tag}-good-assets.json"),
            (self.lab / "kiln/mods/autocook-good/assets/cooked/cook-report.json", f"{tag}-good-report.json"),
            (self.lab / "kiln/mods/autocook-good/assets/cooked/cook-report.animcook.json", f"{tag}-good-anim-report.json"),
        ):
            if src.is_file():
                shutil.copy2(src, self.out / dst)

    def ensure_stopped(self):
        try:
            st = self.run_ctl(["status", INST], timeout=30, allow_fail=True)
            if st.returncode == 0:
                self.run_ctl(["stop", INST, "--timeout", "90"], timeout=120, allow_fail=True)
        except Exception:
            pass

    def run(self):
        ver = self.run_ctl(["--version"], timeout=15)
        print(f"note: kilnctl={self.kilnctl} ({ver.stdout.strip()}), wine={self.wine}", flush=True)
        try:
            # Initialize real player instance targeting this lab's server folder and prefix
            init_r = self.run_ctl([
                "init", INST,
                "--dir", str(self.lab),
                "--prefix", str(self.pfx),
                "--port", str(self.query_port),
                "--wine", self.wine,
                "--policy", "any",
                "--force",
            ], timeout=30)
            print(init_r.stdout.strip(), flush=True)

            # Ensure prefix has Graphics=null (kilnctl preflight checks it)
            user_reg = self.pfx / "user.reg"
            if not user_reg.is_file() or '"graphics"="null"' not in user_reg.read_text(encoding="utf-8", errors="replace").lower():
                pref_r = self.run_ctl(["prefix", INST], timeout=120)
                print(pref_r.stdout.strip(), flush=True)

            pf = self.run_ctl(["preflight", INST], timeout=30, allow_fail=True)
            print(pf.stdout.strip(), flush=True)
            self.check("preflight.ok", pf.returncode == 0, pf.stdout + pf.stderr)

            # =====================================================================
            # START 1: Uncooked real model mod -> cooked before world loads
            # =====================================================================
            print("=== Start 1: cold start with uncooked autocook-good ===", flush=True)
            good_dst = self.lab / "kiln/mods/autocook-good"
            if good_dst.exists():
                shutil.rmtree(good_dst)
            shutil.copytree(FIXTURES / "autocook-good", good_dst)
            self.check("start1.not-prepared-before-start", not (good_dst / "assets/cooked").exists(), "assets/cooked already existed")

            server_cook_path = self.lab / "kiln/state/server-cook.json"
            mark1 = len(self.run_log_text())
            with CookWatcher(server_cook_path) as w1:
                r1 = self.run_ctl(["start", INST, "--timeout", "300"], timeout=420, allow_fail=True)
            run1 = self.run_log_text()[mark1:]
            self.save_evidence("start1-cold", r1, w1.snapshots)
            print(f"start1 stdout: {r1.stdout.strip()}", flush=True)
            if r1.stderr.strip():
                print(f"start1 stderr: {r1.stderr.strip()}", flush=True)

            self.check("start1.world-came-up", r1.returncode == 0 and "LoadEcsScene to Run" in r1.stdout, r1.stdout + r1.stderr)

            cook_line = "kilnctl: preparing mod 1 of 1: Autocook Good Models"
            start_line = f"kilnctl: starting {INST}:"
            cook_pos = run1.find(cook_line)
            start_pos = run1.find(start_line)
            self.check(
                "start1.console-says-cooked-before-world",
                cook_pos >= 0 and start_pos > cook_pos and cook_line in r1.stderr,
                f"cook_pos={cook_pos} start_pos={start_pos} stderr={r1.stderr!r} run1={run1[:600]!r}",
            )

            cooked_dir = good_dst / "assets/cooked"
            made_files = sorted(p.name for p in cooked_dir.iterdir()) if cooked_dir.is_dir() else []
            print(f"note: start1 cooked files: {made_files}", flush=True)
            self.check(
                "start1.model-files-cooked",
                (cooked_dir / "pendant_body.model.json").is_file()
                and (cooked_dir / "pendant_skel.skeleton.bin").is_file()
                and (cooked_dir / "pendant_skel.skeleton.json").is_file()
                and (cooked_dir / "cook-report.json").is_file()
                and (cooked_dir / "cook-report.animcook.json").is_file(),
                f"made={made_files}",
            )

            cooked_state_path = self.lab / "kiln/state/cooked.json"
            cooked_state1 = json.loads(cooked_state_path.read_text(encoding="utf-8")) if cooked_state_path.is_file() else {}
            good_rec1 = (cooked_state1.get("mods") or {}).get("autocook-good") or {}
            saw_active_snapshot = any(
                (s.get("sinceMs") is not None or bool(s.get("active")))
                for s in w1.snapshots
            )
            print(f"note: start1 server-cook snapshots seen={len(w1.snapshots)} active={saw_active_snapshot}", flush=True)
            self.check(
                "start1.state-records-cook",
                good_rec1.get("ok") is True and not server_cook_path.exists() and saw_active_snapshot,
                f"cooked.json={good_rec1} server-cook-exists={server_cook_path.exists()} snapshots={w1.snapshots}",
            )

            kiln_log1 = (self.lab / "kiln/logs/kiln.log").read_text(encoding="utf-8", errors="replace") if (self.lab / "kiln/logs/kiln.log").is_file() else ""
            assets_line1 = [l for l in kiln_log1.splitlines() if "assets:" in l and "autocook-good:" in l]
            print(f"note: start1 assets line: {assets_line1}", flush=True)
            self.check(
                "start1.server-loads-cooked-mod-without-assets-errors",
                bool(assets_line1) and "errors 0" in assets_line1[-1] and "resources 1" in assets_line1[-1],
                f"assets_lines={assets_line1}",
            )

            stop1 = self.run_ctl(["stop", INST, "--timeout", "90"], timeout=120)
            print(f"start1 stop: {stop1.stdout.strip()}", flush=True)

            # =====================================================================
            # START 2: Warm second start -> prepares nothing
            # =====================================================================
            print("=== Start 2: warm start with autocook-good already prepared ===", flush=True)
            before_meta = file_meta(cooked_dir)
            mark2 = len(self.run_log_text())
            with CookWatcher(server_cook_path) as w2:
                r2 = self.run_ctl(["start", INST, "--timeout", "300"], timeout=420, allow_fail=True)
            run2 = self.run_log_text()[mark2:]
            self.save_evidence("start2-warm", r2, w2.snapshots)
            print(f"start2 stdout: {r2.stdout.strip()}", flush=True)
            if r2.stderr.strip():
                print(f"start2 stderr: {r2.stderr.strip()}", flush=True)

            after_meta = file_meta(cooked_dir)
            self.check("start2.world-came-up", r2.returncode == 0 and "LoadEcsScene to Run" in r2.stdout, r2.stdout + r2.stderr)
            self.check(
                "start2.prepares-nothing",
                "preparing mod" not in run2
                and "kilnctl: preparing " not in run2
                and "warning: could not prepare" not in run2
                and "preparing mod" not in r2.stderr
                and len(w2.snapshots) == 0
                and before_meta == after_meta,
                f"run2={run2[:500]!r} stderr={r2.stderr!r} snapshots={w2.snapshots} files_changed={before_meta != after_meta}",
            )

            stop2 = self.run_ctl(["stop", INST, "--timeout", "90"], timeout=120)
            print(f"start2 stop: {stop2.stdout.strip()}", flush=True)

            # =====================================================================
            # START 3: Broken model mod -> server still starts, says which mod and why
            # =====================================================================
            print("=== Start 3: add broken model mod autocook-broken ===", flush=True)
            broken_dst = self.lab / "kiln/mods/autocook-broken"
            if broken_dst.exists():
                shutil.rmtree(broken_dst)
            shutil.copytree(FIXTURES / "autocook-broken", broken_dst)

            mark3 = len(self.run_log_text())
            with CookWatcher(server_cook_path) as w3:
                r3 = self.run_ctl(["start", INST, "--timeout", "300"], timeout=420, allow_fail=True)
            run3 = self.run_log_text()[mark3:]
            self.save_evidence("start3-broken", r3, w3.snapshots)
            print(f"start3 stdout: {r3.stdout.strip()}", flush=True)
            if r3.stderr.strip():
                print(f"start3 stderr: {r3.stderr.strip()}", flush=True)

            self.check("start3.server-starts-despite-broken-model", r3.returncode == 0 and "LoadEcsScene to Run" in r3.stdout, r3.stdout + r3.stderr)
            warn_prefix = "kilnctl: warning: could not prepare Autocook Broken Model ("
            self.check(
                "start3.console-names-broken-mod-and-reason",
                warn_prefix in run3
                and warn_prefix in r3.stderr
                and "Autocook Good Models" not in run3
                and "materialMap missing" not in r3.stderr,
                f"stderr={r3.stderr!r} run3={run3[:800]!r}",
            )

            sc3 = json.loads(server_cook_path.read_text(encoding="utf-8")) if server_cook_path.is_file() else {}
            warns3 = sc3.get("warnings") or []
            cooked_state3 = json.loads(cooked_state_path.read_text(encoding="utf-8")) if cooked_state_path.is_file() else {}
            broken_rec3 = (cooked_state3.get("mods") or {}).get("autocook-broken") or {}
            print(f"note: start3 server-cook.json warnings={warns3}", flush=True)
            print(f"note: start3 cooked.json broken={broken_rec3}", flush=True)
            self.check(
                "start3.state-names-broken-mod-and-reason",
                len(warns3) == 1
                and warns3[0].get("name") == "Autocook Broken Model"
                and bool((warns3[0].get("reason") or "").strip())
                and broken_rec3.get("ok") is False
                and bool((broken_rec3.get("error") or "").strip()),
                f"server-cook.json={sc3} cooked.json={broken_rec3}",
            )

            stop3 = self.run_ctl(["stop", INST, "--timeout", "90"], timeout=120)
            print(f"start3 stop: {stop3.stdout.strip()}", flush=True)

            # =====================================================================
            # START 4 (since 1.0): the server's program alone, without kilnctl -> it prepares the mod itself
            # =====================================================================
            print("=== Start 4: a fresh autocook-good, started without kilnctl ===", flush=True)
            shutil.rmtree(broken_dst, ignore_errors=True)
            shutil.rmtree(good_dst)
            shutil.copytree(FIXTURES / "autocook-good", good_dst)
            # labctl waits for a fresh boot, so the logs of Start 3 go too.
            for stale in (cooked_state_path, server_cook_path, self.lab / "logs/enshrouded_server.log", self.lab / "kiln/logs/kiln.log"):
                stale.unlink(missing_ok=True)
            python_zip = self.lab / "kiln/cooktools/python.zip"
            print(f"note: start4 shipped Python: {python_zip.is_file()}", flush=True)
            starts_before = self.run_log_text().count("---- kilnctl start ")
            r_up = subprocess.run([self.ctl, "start"], capture_output=True, text=True, timeout=360)
            kiln_log4 = (self.lab / "kiln/logs/kiln.log").read_text(encoding="utf-8", errors="replace") if (self.lab / "kiln/logs/kiln.log").is_file() else ""
            self.save_evidence("start4-direct", r_up, [])
            r_dn = subprocess.run([self.ctl, "stop"], capture_output=True, text=True, timeout=180)
            self.check("start4.world-came-up-and-stopped", r_up.returncode == 0 and r_dn.returncode == 0,
                       f"start={r_up.returncode} {r_up.stdout} stop={r_dn.returncode} {r_dn.stdout}")
            lines4 = kiln_log4.splitlines()
            cook4 = [n for n, l in enumerate(lines4) if "cook: cooking autocook-good (" in l]
            assets4 = [n for n, l in enumerate(lines4) if "assets:" in l and "autocook-good:" in l]
            for l in lines4:
                if "cook: " in l:
                    print(f"note: start4 {l}", flush=True)
            # Only new starts count: the kilnctl of Start 3 may still write its last lines after "stop" is back.
            kilnctl_starts = self.run_log_text().count("---- kilnctl start ") - starts_before
            self.check("start4.server-cooked-before-loading", bool(cook4) and bool(assets4) and cook4[-1] < assets4[0] and kilnctl_starts == 0,
                       f"cook lines={cook4} assets lines={assets4} kilnctl starts={kilnctl_starts}")
            self.check("start4.server-loads-its-own-cook", bool(assets4) and "errors 0" in lines4[assets4[-1]] and "resources 1" in lines4[assets4[-1]],
                       str([lines4[n] for n in assets4]))
            state4 = json.loads(cooked_state_path.read_text(encoding="utf-8")) if cooked_state_path.is_file() else {}
            good_rec4 = (state4.get("mods") or {}).get("autocook-good") or {}
            self.check("start4.files-and-record", (cooked_dir / "pendant_body.model.json").is_file() and (cooked_dir / "pendant_skel.skeleton.bin").is_file()
                       and good_rec4.get("ok") is True, f"cooked.json={good_rec4}")

            # =====================================================================
            # START 5: kilnctl again -> what the server prepared is not prepared twice
            # =====================================================================
            print("=== Start 5: kilnctl after the server's own cook ===", flush=True)
            before5 = file_meta(cooked_dir)
            mark5 = len(self.run_log_text())
            with CookWatcher(server_cook_path) as w5:
                r5 = self.run_ctl(["start", INST, "--timeout", "300"], timeout=420, allow_fail=True)
            run5 = self.run_log_text()[mark5:]
            self.save_evidence("start5-after-direct", r5, w5.snapshots)
            self.check("start5.world-came-up", r5.returncode == 0 and "LoadEcsScene to Run" in r5.stdout, r5.stdout + r5.stderr)
            log5 = (self.lab / "kiln/logs/kiln.log").read_text(encoding="utf-8", errors="replace")
            self.check("start5.not-prepared-twice", "preparing mod" not in run5 and "cook: cooking " not in log5 and before5 == file_meta(cooked_dir),
                       f"run5={run5[:500]!r} files_changed={before5 != file_meta(cooked_dir)}")
            stop5 = self.run_ctl(["stop", INST, "--timeout", "90"], timeout=120)
            print(f"start5 stop: {stop5.stdout.strip()}", flush=True)

        finally:
            self.ensure_stopped()

        print(f"RESULT: {self.passed} passed, {self.failed} failed", flush=True)
        return 0 if self.failed == 0 and self.passed > 0 else 1


if __name__ == "__main__":
    sys.exit(Harness().run())
