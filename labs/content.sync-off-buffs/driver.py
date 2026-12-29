#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Real-server lab for content sync off added-buff admission (Kiln 0.2.0-dev.33.43).

A labbot test player has no Kiln client game or client-side mods of its own, so it cannot report
which added buffs its own mods define. This driver speaks the real kiln:content v1 wire protocol
on the server's lab transport (tools/nettest) through kiln.net's admission gate (KNOCK + HELLO +
LAB_READY), sending OwnBuffsMsg (message 6) and AckMsg (message 1) by hand at the wire.

Four starts on one world:
  1. sync-off-buffs-pack loaded (rage, hunted), sendContent = false:
     - matching list (same order) gets in, logs "plays without the server's content: its own mods have the server's added buffs", stays past 120 s
     - matching list (reversed order + extra client-only buff) gets in, same line, stays past 120 s
     - list lacking one buff is refused with the sentence naming sendContent, no crash
     - older 33.42 client (no kiln.content.own-buffs) is refused naming sendContent and asking for a Kiln update
  2. sync-off-buffs-pack reloaded with reversed definition order on the server (hunted, rage), sendContent = false:
     - same GUIDs, client with [rage, hunted] gets in with the same line
  3. sync-off-buffs-pack removed from kiln/mods/ (placeholders stay from start 1/2), sendContent = false:
     - player without the mod (empty buff list) gets in
     - older 33.42 client without the mod gets in
  4. sync-off-buffs-pack restored, sendContent = true:
     - both switches on: receives full state with 2 buffs + programs, acks applied, stays connected
     - acceptContent = false (matching buffs): gets in with the same line
     - acceptContent = false (lacking one buff): refused naming acceptContent in the client's kiln/config/sync.json
"""
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time
import uuid

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "tools/nettest"))
import nettest as nt  # noqa: E402

MOD_ID = "sync-off-buffs-pack"
BLOCK_NS = uuid.UUID("6f6d2a44-53c1-5c52-9d51-0a3c6e1f2b77")
RAGE_GUID = str(uuid.uuid5(BLOCK_NS, f"{MOD_ID}:buff:essai-rage"))
HUNTED_GUID = str(uuid.uuid5(BLOCK_NS, f"{MOD_ID}:buff:essai-traque"))
EXTRA_GUID = str(uuid.uuid5(BLOCK_NS, "client-only-mod:buff:extra-lantern"))

HELD_PROP = "kiln.content.held-answer"
OWN_PROP = "kiln.content.own-buffs"
RESEND_PROP = "kiln.content.resend"

ACCEPT_OFF_DETAIL = (
    "client: this game does not take a server's content "
    "(acceptContent is off in its kiln/config/sync.json; turn it on and join again)"
)
DEFERRED_OWN_DETAIL = "client: this game says which added buffs its own mods have once its world runs"
HOLD_STAY_S = 125.0


class WireClient(nt.ContentClient):
    """ContentClient extended with kiln:content v1 OwnBuffsMsg (msg 6) and AckMsg with report number."""

    def send_ack(self, sid, result, applied=0, reset=0, errors=0, millis=0, detail="", report=0):
        w = nt.W().u32(sid).u8(result).varu(applied).varu(reset).varu(errors).varu(millis).string(detail)
        if report:
            w.u32(report)
        self.data(self.content_id(), 1, w.b)

    def send_own_buffs(self, sid, why, guids, report=1):
        w = nt.W().u32(sid).u8(why).varu(len(guids))
        for g in guids:
            w.raw(uuid.UUID(g).bytes_le)
        w.u32(report)
        self.data(self.content_id(), 6, w.b)


class Harness:
    def __init__(self):
        self.lab = Path(os.environ["KILN_LAB_DIR"])
        self.port = int(os.environ["KILN_LAB_PORT"])
        self.out = Path(os.environ["KILN_LAB_OUT"])
        self.ctl = os.environ["KILN_LAB_CTL"]
        self.out.mkdir(parents=True, exist_ok=True)
        self.passed = 0
        self.failed = 0
        self.clients = []

    def log_path(self):
        return self.lab / "kiln/logs/kiln.log"

    def log_text(self):
        try:
            return self.log_path().read_text(encoding="utf-8", errors="replace")
        except OSError:
            return ""

    def log_mark(self):
        return len(self.log_text())

    def log_since(self, mark):
        return self.log_text()[mark:]

    def wait_log(self, mark, needle, seconds=10.0):
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            if needle in self.log_since(mark):
                return True
            self.pump_all(0.1)
        return needle in self.log_since(mark)

    def check(self, name, ok, detail=""):
        if ok:
            self.passed += 1
            print(f"PASS {name}", flush=True)
        else:
            self.failed += 1
            print(f"FAIL {name}: {detail[:350]}", flush=True)
        return ok

    def pump_all(self, seconds):
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            step = min(0.05, max(0.01, end - time.monotonic()))
            if not self.clients:
                time.sleep(step)
            else:
                per = step / len(self.clients)
                for c in list(self.clients):
                    c.pump(per)

    def close_all(self):
        for c in self.clients:
            try:
                c.s.close()
            except OSError:
                pass
        self.clients.clear()

    def snapshot_log(self, label):
        for rel, dst in (("kiln/logs/kiln.log", f"{label}-kiln.log"), ("logs/enshrouded_server.log", f"{label}-game.log")):
            src = self.lab / rel
            if src.is_file():
                shutil.copy2(src, self.out / dst)

    def labctl(self, op):
        r = subprocess.run([self.ctl, op], capture_output=True, text=True, timeout=360)
        if r.stdout.strip():
            print(f"labctl {op}: {r.stdout.strip()}", flush=True)
        if r.stderr.strip():
            print(f"labctl {op} stderr: {r.stderr.strip()}", flush=True)
        if r.returncode != 0:
            raise RuntimeError(f"labctl {op} failed with rc={r.returncode}")

    def peer_name(self, pid):
        return f"lab-{int(pid, 16) & 0xFFFF}"

    def connect_peer(self, name, own_buffs=True, held=True):
        mark = self.log_mark()
        c = WireClient(self.port, name)
        c.send(nt.KNOCK)
        props = {"nettest.client": name, RESEND_PROP: "1"}
        if held:
            props[HELD_PROP] = "1"
        if own_buffs:
            props[OWN_PROP] = "1"
        c.hello([], [("kiln:content", "1", False)], props)
        c.wait(lambda: c.welcome is not None or c.reject is not None, 10.0)
        pid = None
        end = time.monotonic() + 6.0
        while time.monotonic() < end:
            ids = re.findall(r"net: lab peer (0x[0-9a-f]+) up", self.log_since(mark))
            if ids:
                pid = ids[-1]
                break
            c.pump(0.1)
        c.send(nt.LAB_READY)
        self.clients.append(c)
        return c, mark, pid

    def wait_state(self, c, seconds=10.0):
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            if c.states:
                return c.states[-1]
            self.pump_all(0.1)
        return c.states[-1] if c.states else None

    def wait_reject(self, c, seconds=10.0):
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            if c.reject is not None:
                return c.reject
            self.pump_all(0.1)
        return c.reject

    def write_sync_config(self, send_content):
        p = self.lab / "kiln/config/sync.json"
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(json.dumps({"sendContent": send_content}, indent=1) + "\n", encoding="utf-8")

    def write_statuses(self, reverse=False):
        rage = ("essai-rage", {"name": "Rage", "kind": "buff", "seconds": 60, "modifies": {"melee-damage": 0.5}})
        hunted = ("essai-traque", {"name": "Hunted", "kind": "debuff", "seconds": 60, "modifies": {"move-speed": -0.4}})
        items = [hunted, rage] if reverse else [rage, hunted]
        doc = {"format": 1, "statuses": {k: v for k, v in items}}
        p = self.lab / "kiln/mods" / MOD_ID / "blocks/statuses.json"
        p.write_text(json.dumps(doc, indent=2) + "\n", encoding="utf-8")

    def wait_buffs_ready(self, expect_count=2, seconds=25.0):
        """Wait until kiln.log shows the server world's BuffRegistry reading the mod's added buff clones."""
        end = time.monotonic() + seconds
        pat = re.compile(rf"gamedata: the server world's BuffRegistry .*?\(({expect_count}) clones?\)")
        while time.monotonic() < end:
            text = self.log_text()
            if pat.search(text):
                return True
            time.sleep(0.25)
        return False

    def run(self):
        print(f"note: derived GUIDs: rage={RAGE_GUID}, hunted={HUNTED_GUID}, extra={EXTRA_GUID}", flush=True)
        # =========================================================================
        # START 1: sync-off-buffs-pack (rage, hunted), sendContent = false
        # =========================================================================
        print("=== Start 1: sendContent=false, normal definition order ===", flush=True)
        buffs1 = self.wait_buffs_ready(2, 25.0)
        log1_head = self.log_text()
        self.check("start1.mod-loaded-and-two-buffs-registered",
                   buffs1 and MOD_ID in log1_head and not re.findall(r"\[E .*sync-off-buffs-pack.*", log1_head),
                   f"buffs_ready={buffs1} log_tail={log1_head[-400:]}")

        # 1a. Matching buffs in same order: held -> deferred -> passed gate -> own buffs -> admitted
        c_same, m_same, pid_same = self.connect_peer("syncoff-same", own_buffs=True)
        self.check(
            "start1.welcome-advertises-own-buffs",
            c_same.welcome is not None and c_same.welcome["props"].get(OWN_PROP) == "1" and c_same.welcome["props"].get(HELD_PROP) == "1",
            f"welcome={c_same.welcome and c_same.welcome['props']} reject={c_same.reject}",
        )
        name_same = self.peer_name(pid_same) if pid_same else "?"
        held_ok = bool(pid_same) and self.wait_log(m_same, f"admission: kiln.content holds {name_same} ({pid_same})", 8.0)
        self.check("start1.same-order.held-by-kiln-content", held_ok, self.log_since(m_same)[-300:])
        st_same = self.wait_state(c_same, 10.0)
        self.check(
            "start1.same-order.receives-not-synced",
            st_same is not None and st_same.get("doc") is None and "sendContent is off" in (st_same.get("reason") or ""),
            f"state={st_same}",
        )
        if st_same is not None:
            c_same.send_ack(st_same["id"], 4, detail=DEFERRED_OWN_DETAIL, report=1)
            passed = bool(pid_same) and self.wait_log(m_same, f"lab peer {pid_same} passed the gate", 8.0)
            self.check("start1.same-order.deferred-passes-gate", passed and c_same.reject is None, self.log_since(m_same)[-300:])
            c_same.send_own_buffs(st_same["id"], 0, [RAGE_GUID, HUNTED_GUID], report=1)
            self.pump_all(0.05)
            c_same.send_ack(st_same["id"], 3, detail="server: the server does not send its content (sendContent is off)", report=1)
            admitted_line = f"{name_same}: plays without the server's content: its own mods have the server's added buffs"
            got_line = self.wait_log(m_same, admitted_line, 8.0)
            self.check("start1.same-order.plays-without-content-line", got_line and c_same.reject is None,
                       f"reject={c_same.reject} tail={self.log_since(m_same)[-400:]}")
        admitted_at = time.monotonic()

        # 1b. Matching buffs in reversed order + extra client-only buff
        c_rev, m_rev, pid_rev = self.connect_peer("syncoff-reordered", own_buffs=True)
        name_rev = self.peer_name(pid_rev) if pid_rev else "?"
        st_rev = self.wait_state(c_rev, 10.0)
        if st_rev is not None:
            c_rev.send_ack(st_rev["id"], 4, detail=DEFERRED_OWN_DETAIL, report=1)
            self.wait_log(m_rev, f"lab peer {pid_rev} passed the gate", 8.0)
            c_rev.send_own_buffs(st_rev["id"], 0, [HUNTED_GUID, EXTRA_GUID, RAGE_GUID], report=1)
            self.pump_all(0.05)
            c_rev.send_ack(st_rev["id"], 3, detail="server: the server does not send its content (sendContent is off)", report=1)
            admitted_rev = f"{name_rev}: plays without the server's content: its own mods have the server's added buffs"
            got_rev = self.wait_log(m_rev, admitted_rev, 8.0)
            self.check("start1.reordered-and-extra-buff.admitted", got_rev and c_rev.reject is None,
                       f"reject={c_rev.reject} tail={self.log_since(m_rev)[-400:]}")
        else:
            self.check("start1.reordered-and-extra-buff.admitted", False, "no content state")

        # 1c. Missing one buff: refused naming sendContent in kiln/config/sync.json, no crash
        c_miss, m_miss, pid_miss = self.connect_peer("syncoff-missing-one", own_buffs=True)
        name_miss = self.peer_name(pid_miss) if pid_miss else "?"
        st_miss = self.wait_state(c_miss, 10.0)
        if st_miss is not None:
            c_miss.send_ack(st_miss["id"], 4, detail=DEFERRED_OWN_DETAIL, report=1)
            self.wait_log(m_miss, f"lab peer {pid_miss} passed the gate", 8.0)
            c_miss.send_own_buffs(st_miss["id"], 0, [RAGE_GUID], report=1)
            self.pump_all(0.05)
            c_miss.send_ack(st_miss["id"], 3, detail="server: the server does not send its content (sendContent is off)", report=1)
            rej = self.wait_reject(c_miss, 8.0)
            reason = rej[0] if rej else ""
            refusal_logged = self.wait_log(m_miss, f"admission: refusing {name_miss} ({pid_miss}) for kiln.content:", 6.0)
            ok_miss = (
                rej is not None
                and "sendContent is off in the server's kiln/config/sync.json" in reason
                and "lacks 1 of the server's added buffs" in reason
                and "turn sendContent on" in reason
                and refusal_logged
            )
            self.check("start1.missing-one-buff.refused-naming-sendContent", ok_miss, f"reject={rej} log={self.log_since(m_miss)[-400:]}")
            print(f"note: missing-one refusal text: {reason}", flush=True)
        else:
            self.check("start1.missing-one-buff.refused-naming-sendContent", False, "no content state")
        self.clients.remove(c_miss)
        c_miss.s.close()

        # 1d. Older 33.42 client (no kiln.content.own-buffs): refused naming sendContent and Kiln update
        c_old, m_old, pid_old = self.connect_peer("syncoff-old3342", own_buffs=False)
        st_old = self.wait_state(c_old, 10.0)
        if st_old is not None:
            c_old.send_ack(st_old["id"], 3, detail="server: the server does not send its content (sendContent is off)", report=0)
            rej_old = self.wait_reject(c_old, 8.0)
            reason_old = rej_old[0] if rej_old else ""
            ok_old = (
                rej_old is not None
                and "sendContent is off in the server's kiln/config/sync.json" in reason_old
                and "update Kiln on your game" in reason_old
            )
            self.check("start1.old-3342-client.refused-asking-update", ok_old, f"reject={rej_old}")
            print(f"note: old-3342 refusal text: {reason_old}", flush=True)
        else:
            self.check("start1.old-3342-client.refused-asking-update", False, "no content state")
        self.clients.remove(c_old)
        c_old.s.close()

        # 1e. Keep both admitted peers connected past 120 s (proves the 120 s deferred check timeout does not kick them)
        left = max(0.0, HOLD_STAY_S - (time.monotonic() - admitted_at))
        print(f"note: holding same-order and reordered peers for {left:.1f} s (total >120 s since admission)", flush=True)
        self.pump_all(left)
        elapsed_stay = time.monotonic() - admitted_at
        after_stay = self.log_since(m_same)
        same_refused = f"refusing {name_same}" in after_stay
        rev_refused = f"refusing {name_rev}" in after_stay
        fault_seen = "faulted (0x" in self.log_text()
        self.check(
            "start1.still-connected-after-120s",
            elapsed_stay >= 120.0 and c_same.reject is None and c_rev.reject is None and c_same.pings >= 8 and c_rev.pings >= 8 and not same_refused and not rev_refused and not fault_seen,
            f"elapsed={elapsed_stay:.1f}s same=(rej={c_same.reject},pings={c_same.pings},logref={same_refused}) rev=(rej={c_rev.reject},pings={c_rev.pings},logref={rev_refused}) fault={fault_seen}",
        )
        print(f"note: after {elapsed_stay:.1f} s: same pings={c_same.pings}, rev pings={c_rev.pings}", flush=True)

        self.close_all()
        self.snapshot_log("start1-sendContent-off")
        self.labctl("stop")

        # =========================================================================
        # START 2: server defines the two statuses in reversed order, sendContent = false
        # =========================================================================
        print("=== Start 2: sendContent=false, reversed server definition order ===", flush=True)
        self.write_statuses(reverse=True)
        self.labctl("start")
        buffs2 = self.wait_buffs_ready(2, 25.0)
        c_srev, m_srev, pid_srev = self.connect_peer("syncoff-srvrev", own_buffs=True)
        name_srev = self.peer_name(pid_srev) if pid_srev else "?"
        st_srev = self.wait_state(c_srev, 10.0)
        if st_srev is not None:
            c_srev.send_ack(st_srev["id"], 4, detail=DEFERRED_OWN_DETAIL, report=1)
            self.wait_log(m_srev, f"lab peer {pid_srev} passed the gate", 8.0)
            c_srev.send_own_buffs(st_srev["id"], 0, [RAGE_GUID, HUNTED_GUID], report=1)
            self.pump_all(0.05)
            c_srev.send_ack(st_srev["id"], 3, detail="server: the server does not send its content (sendContent is off)", report=1)
            admitted_srev = f"{name_srev}: plays without the server's content: its own mods have the server's added buffs"
            got_srev = self.wait_log(m_srev, admitted_srev, 8.0)
            self.pump_all(3.0)
            self.check("start2.server-reversed-order.admitted", buffs2 and got_srev and c_srev.reject is None,
                       f"buffs_ready={buffs2} reject={c_srev.reject} tail={self.log_since(m_srev)[-400:]}")
        else:
            self.check("start2.server-reversed-order.admitted", False, "no content state")

        self.close_all()
        self.snapshot_log("start2-server-reversed")
        self.labctl("stop")

        # =========================================================================
        # START 3: mod removed from server (placeholders stay), sendContent = false
        # =========================================================================
        print("=== Start 3: mod removed (placeholders stay), sendContent=false ===", flush=True)
        mod_live = self.lab / "kiln/mods" / MOD_ID
        mod_aside = self.lab / ".aside-mod" / MOD_ID
        mod_aside.parent.mkdir(parents=True, exist_ok=True)
        shutil.move(str(mod_live), str(mod_aside))
        self.labctl("start")
        time.sleep(3.0)
        log3 = self.log_text()
        print(f"note: start3 placeholder lines: {[l for l in log3.splitlines() if 'placeholder' in l.lower()][:6]}", flush=True)

        # 3a. Player without the mod (empty buff list) gets in
        c_ph, m_ph, pid_ph = self.connect_peer("syncoff-nomod", own_buffs=True)
        name_ph = self.peer_name(pid_ph) if pid_ph else "?"
        st_ph = self.wait_state(c_ph, 10.0)
        if st_ph is not None:
            c_ph.send_ack(st_ph["id"], 4, detail=DEFERRED_OWN_DETAIL, report=1)
            self.wait_log(m_ph, f"lab peer {pid_ph} passed the gate", 8.0)
            c_ph.send_own_buffs(st_ph["id"], 0, [], report=1)
            self.pump_all(0.05)
            c_ph.send_ack(st_ph["id"], 3, detail="server: the server does not send its content (sendContent is off)", report=1)
            ph_line = f"{name_ph}: plays without the server's content: the server needs no match for 2 inactive buff placeholder(s)"
            got_ph_line = self.wait_log(m_ph, ph_line, 6.0)
            self.pump_all(3.0)
            # Even if placeholders were not active in RequiresBuffAdmission, player must be admitted with no reject.
            self.check("start3.mod-removed.player-without-mod-gets-in", c_ph.reject is None and f"refusing {name_ph}" not in self.log_since(m_ph),
                       f"reject={c_ph.reject} ph_line={got_ph_line} tail={self.log_since(m_ph)[-400:]}")
            print(f"note: start3 placeholder-note-logged={got_ph_line}", flush=True)
        else:
            # No content state at all if nothing changed (should still have placeholders if saved)
            self.pump_all(3.0)
            self.check("start3.mod-removed.player-without-mod-gets-in", c_ph.reject is None, f"no state; reject={c_ph.reject}")

        # 3b. Older 33.42 client without the mod also gets in when only placeholders remain
        c_ph_old, m_ph_old, pid_ph_old = self.connect_peer("syncoff-nomod-old", own_buffs=False)
        st_ph_old = self.wait_state(c_ph_old, 10.0)
        if st_ph_old is not None:
            c_ph_old.send_ack(st_ph_old["id"], 3, detail="server: the server does not send its content (sendContent is off)", report=0)
        self.pump_all(3.0)
        self.check("start3.mod-removed.old-client-gets-in", c_ph_old.reject is None, f"reject={c_ph_old.reject}")

        self.close_all()
        self.snapshot_log("start3-mod-removed")
        self.labctl("stop")

        # =========================================================================
        # START 4: mod restored, sendContent = true (both switches on + acceptContent off)
        # =========================================================================
        print("=== Start 4: mod restored, sendContent=true ===", flush=True)
        shutil.move(str(mod_aside), str(mod_live))
        self.write_statuses(reverse=False)
        self.write_sync_config(True)
        self.labctl("start")
        self.wait_buffs_ready(2, 20.0)

        # 4a. Both switches on: full state arrives with 2 buffs, ack applied, joins as before
        c_on, m_on, pid_on = self.connect_peer("syncon-both-on", own_buffs=True)
        name_on = self.peer_name(pid_on) if pid_on else "?"
        st_on = self.wait_state(c_on, 10.0)
        doc_on = (st_on or {}).get("doc") or {}
        adds_on = ((doc_on.get("buffs") or {}).get("add")) or []
        got_full = st_on is not None and doc_on is not None and len(adds_on) == 2 and bool(doc_on.get("@programs"))
        self.check("start4.both-on.receives-full-content-state", got_full, f"adds={len(adds_on)} progs={len(doc_on.get('@programs') or [])}")
        if st_on is not None:
            c_on.send_ack(st_on["id"], 4, detail="client: applies once world runs", report=0)
            passed_on = bool(pid_on) and self.wait_log(m_on, f"lab peer {pid_on} passed the gate", 8.0)
            c_on.send_ack(st_on["id"], 0, applied=2, detail="", report=0)
            applied_ok = self.wait_log(m_on, f"{name_on}: content state {st_on['id']:08x} applied", 8.0)
            self.pump_all(3.0)
            self.check("start4.both-on.joins-as-before", passed_on and applied_ok and c_on.reject is None,
                       f"passed={passed_on} applied={applied_ok} reject={c_on.reject}")

        # 4b. sendContent=true, client acceptContent=false, matching buffs -> gets in
        c_ac_ok, m_ac_ok, pid_ac_ok = self.connect_peer("syncon-acceptoff-ok", own_buffs=True)
        name_ac_ok = self.peer_name(pid_ac_ok) if pid_ac_ok else "?"
        st_ac_ok = self.wait_state(c_ac_ok, 10.0)
        if st_ac_ok is not None:
            c_ac_ok.send_ack(st_ac_ok["id"], 4, detail=DEFERRED_OWN_DETAIL, report=1)
            self.wait_log(m_ac_ok, f"lab peer {pid_ac_ok} passed the gate", 8.0)
            c_ac_ok.send_own_buffs(st_ac_ok["id"], 1, [RAGE_GUID, HUNTED_GUID], report=1)
            self.pump_all(0.05)
            c_ac_ok.send_ack(st_ac_ok["id"], 3, detail=ACCEPT_OFF_DETAIL, report=1)
            ok_ac = self.wait_log(m_ac_ok, f"{name_ac_ok}: plays without the server's content: its own mods have the server's added buffs", 8.0)
            self.pump_all(3.0)
            self.check("start4.acceptContent-off.matching-buffs-gets-in", ok_ac and c_ac_ok.reject is None,
                       f"reject={c_ac_ok.reject} tail={self.log_since(m_ac_ok)[-400:]}")
        else:
            self.check("start4.acceptContent-off.matching-buffs-gets-in", False, "no content state")

        # 4c. sendContent=true, client acceptContent=false, lacking one buff -> refused naming acceptContent
        c_ac_miss, m_ac_miss, pid_ac_miss = self.connect_peer("syncon-acceptoff-miss", own_buffs=True)
        st_ac_miss = self.wait_state(c_ac_miss, 10.0)
        if st_ac_miss is not None:
            c_ac_miss.send_ack(st_ac_miss["id"], 4, detail=DEFERRED_OWN_DETAIL, report=1)
            self.wait_log(m_ac_miss, f"lab peer {pid_ac_miss} passed the gate", 8.0)
            c_ac_miss.send_own_buffs(st_ac_miss["id"], 1, [RAGE_GUID], report=1)
            self.pump_all(0.05)
            c_ac_miss.send_ack(st_ac_miss["id"], 3, detail=ACCEPT_OFF_DETAIL, report=1)
            rej_ac = self.wait_reject(c_ac_miss, 8.0)
            reason_ac = rej_ac[0] if rej_ac else ""
            ok_ac_miss = (
                rej_ac is not None
                and "acceptContent is off in your kiln/config/sync.json" in reason_ac
                and "lacks 1 of the server's added buffs" in reason_ac
                and "turn acceptContent on" in reason_ac
            )
            self.check("start4.acceptContent-off.missing-one-refused-naming-acceptContent", ok_ac_miss, f"reject={rej_ac}")
            print(f"note: acceptContent-off refusal text: {reason_ac}", flush=True)
        else:
            self.check("start4.acceptContent-off.missing-one-refused-naming-acceptContent", False, "no content state")

        self.close_all()
        self.snapshot_log("start4-sendContent-on")
        self.labctl("stop")

        print(f"RESULT: {self.passed} passed, {self.failed} failed", flush=True)
        return 0 if self.failed == 0 and self.passed > 0 else 1


if __name__ == "__main__":
    sys.exit(Harness().run())
