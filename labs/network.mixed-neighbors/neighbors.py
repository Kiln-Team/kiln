# SPDX-License-Identifier: MIT
"""Supply the older host DLLs under mixed-client/client as for network.mixed-versions."""
from contextlib import ExitStack
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time

LABS = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(LABS / "network.mixed-versions"), str(LABS.parent / "tools/labbot")]
import driver as d
import labbot


def run(tmp):
    clients = [("older", d.build(tmp / "older", d.SERVER / "client")),
               ("current", d.build(tmp / "current", d.SERVER / "kiln/host"))]
    for (role, sender), (_, receiver) in (clients, clients[::-1]):
        path = tmp / (role + ".bin")
        for cmd, operation in [(sender, role), (receiver, "respond"), (sender, "confirm")]:
            subprocess.run([*cmd[:2], "hold", operation, path], check=True, timeout=10)
        d.check(role + " hold snapshot and padded reply cross releases offline", path.stat().st_size == 57)
    with labbot.Lab(int(d.PORT), timeout=18) as lab, ExitStack() as stack:
        bots = [lab.spawn(name, timeout=75) for name, _ in clients]
        peers = []
        for bot, (name, cmd) in zip(bots, clients):
            bot.ready()
            path = d.OUT / (name + ".txt")
            out = stack.enter_context(path.open("w"))
            proc = stack.enter_context(subprocess.Popen([*cmd, "24"], cwd=Path(cmd[1]).parent,
                                       env=os.environ | {"LAB_BOT_ID": str(bot.id)},
                                       stdout=out, stderr=subprocess.STDOUT))
            peers.append((name, proc, path))
        end = time.monotonic() + 15
        while time.monotonic() < end:
            if all("BOT 1 " in p.read_text() and " kiln:server-ui 9" in p.read_text() for _, _, p in peers):
                break
            time.sleep(.2)
        reply = bots[1].command("mixedshow")
        print(reply, flush=True)
        d.check("current player triggered effects", d.log().count("stands in for bot") >= 2 and
                d.wait_for(r"mixed-effects actor=.*hint=True hold=True", 4) and d.log().count("hint=True hold=True") >= 2)
        for name, proc, path in peers:
            rc = proc.wait(timeout=45)
            text = path.read_text()
            d.check(name + " joined and stayed", rc == 0 and d.ready(text) and "BOT 1 " in text)
            d.check(name + " decoded both effects", re.search(r"RECEIVED vfx=[1-9]\d* audio=[1-9]\d* errors=0", text))
            d.check(name + " decoded the actor's look", f"HIDE HEAD {bots[1].entity}" in text.splitlines())
            d.check(name + " received a UI hint", "TOAST Mixed releases" in text)
            d.check(name + " has no unsupported holds", re.search(r"WELCOME .*kiln:player-holds", text)
                    and not re.search(r"RX Data \d+ kiln:player-holds ", text))
        old, new = [p.read_text().splitlines()[0] for _, _, p in peers]
        d.check("clients on different releases", old.startswith("CLIENT ") and new.startswith("CLIENT ")
                and old.startswith("CLIENT 0.") and d.mixed(old.split()[1], new.split()[1]))


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as folder:
        run(Path(folder))
    sys.exit(int(bool(d.failed)))
