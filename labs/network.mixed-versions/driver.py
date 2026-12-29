# SPDX-License-Identifier: MIT
"""Use --also mixed-client=DIR with the other runtime's kiln/host DLLs in DIR/client/.
Run again with the two installations swapped. Worlds and UDP connections are lab-only.
"""
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time
import uuid

HERE = Path(__file__).resolve().parent
SERVER = Path(os.environ["KILN_LAB_DIR"])
OUT = Path(os.environ["KILN_LAB_OUT"])
LOG = SERVER / "kiln/logs/kiln.log"
MOD = "mixed-pack"
BUFF = str(uuid.uuid5(uuid.UUID("6f6d2a44-53c1-5c52-9d51-0a3c6e1f2b77"), MOD + ":buff:ember"))
PORT = os.environ["KILN_LAB_PORT"]
failed = []


def check(name, ok):
    print("PASS" if ok else "FAIL", name, flush=True)
    if not ok:
        failed.append(name)


def write(path, obj):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(obj), encoding="utf8")


def control(op):
    subprocess.run([os.environ["KILN_LAB_CTL"], op], timeout=180, check=True)


def log():
    return LOG.read_text(encoding="utf8", errors="replace")


def wait_for(pattern, deadline):
    end = time.monotonic() + deadline
    while time.monotonic() < end:
        if re.search(pattern, log()):
            return True
        time.sleep(.2)
    return False


def install():
    folder = SERVER / "kiln/mods" / MOD
    write(folder / "kiln.mod.json", dict(id=MOD, name="Mixed pack", version="0.1.0",
          side="server", clients="kiln", apiVersion="0.2", license="MIT"))
    write(folder / "blocks/statuses.json", {"format": 1, "statuses": {
        "ember": {"name": "Ember", "kind": "buff", "seconds": 60, "modifies": {"melee-damage": 0.5}}}})
    write(folder / "content/gem.json", {"format": 1, "items": {"add": [
        {"guid": "0639a2c3-178a-47d4-80f7-fc116023e115", "name": "Mixed_Gem", "base": "Material_T1_Resin",
         "displayName": "Mixed gem", "fields": {"maxStackSize": 40}}]}, "recipes": {"add": [
        {"guid": "f7c40d4f-c79c-4dc6-8ad3-218244091c70", "name": "Mixed_Gem_Recipe", "station": "hand",
         "inputs": [{"item": "Material_T1_Resin", "count": 2}], "outputs": [{"item": "Mixed_Gem", "count": 1}]}]}})


def build(tmp, host):
    src = tmp / "src"
    shutil.copytree(HERE / "client", src)
    subprocess.run(["dotnet", "build", src / "Peer.csproj", "--nologo", "-p:HostDir=" + str(host),
                    "-o", tmp / "bin"], check=True, timeout=100)
    return ["dotnet", tmp / "bin/Kiln.Contract.Tests.dll", PORT]


def connect(cmd, name, seconds, *guids):
    with (OUT / (name + ".txt")).open("w") as output:
        proc = subprocess.run([*cmd, str(seconds), *guids], stdout=output, stderr=subprocess.STDOUT,
                              timeout=seconds + 36, cwd=Path(cmd[1]).parent)
    text = (OUT / (name + ".txt")).read_text()
    print(name, *[line[:180] for line in text.splitlines() if line.startswith(("WELCOME", "END", "REJECT"))], flush=True)
    check(name + " client finished", proc.returncode == 0 and "END " in text)
    return text


def mixed(left, right):
    # Metadata after "+" can differ even for a client and server from the same build.
    return {left.split(".")[0], right.split(".")[0]} == {"0", "1"} and any(
        v.startswith("0.2.0-dev.33.") for v in (left, right))


def ready(text):
    return "END Ready" in text and "RX Welcome" in text and "REJECT " not in text


def stop(name):
    control("stop")
    shutil.copyfile(LOG, OUT / (name + ".log"))


def long_list(count):
    for i in range(count):
        name = f"mixed-joining-test-{i:03d}-extra-mod-for-a-long-list"
        folder = SERVER / "kiln/mods" / name
        write(folder / "kiln.mod.json", dict(id=name, name=name, version="0.1.0", side="both",
              clients="kiln", apiVersion="0.2", license="MIT"))
        write(folder / "content/empty.json", {"format": 1})


def run(tmp):
    cmd = build(tmp, SERVER / "client")
    a = connect(cmd, "bare", 122)
    pair = re.search(r"CLIENT (\S+).*?WELCOME (\S+)", a, re.S)
    check("two different versions", pair and mixed(pair[1], pair[2]))
    check("joined and answered pings for two minutes", ready(a) and a.count("TX Pong ") >= 10
          and "passed the gate" in log() and re.search(r"END Ready ms=12[2-9]\d{3}", a))
    # UDP lab peers have no disconnect packet. Observe DOWN before using a new socket.
    check("server saw the first disconnect", wait_for(r"lab-1 .*left \(Ready\)", 68))
    check("joined again after leaving", ready(connect(cmd, "rejoin", 5)) and log().count("joined with Kiln") >= 2)
    stop("bare")

    install()
    control("start")
    b = connect(cmd, "content", 10)
    check("installed the buff, program, item and recipe", ready(b) and "installed=True" in b
          and BUFF in b and "Mixed_Gem_Recipe" in b and "DEFINE Items " in b and "DEFINE Recipes " in b
          and "0639a2c3-178a-47d4-80f7-fc116023e115" in b and "f7c40d4f-c79c-4dc6-8ad3-218244091c70" in b)
    check("client ACK reached this server for the applied state", any(
        f"content state {int(sid):08x} applied:" in log() for sid in re.findall(r"StateId = (\d+), Result = 0", b)))
    stop("content")

    write(SERVER / "kiln/config/sync.json", {"sendContent": False})
    control("start")
    c = connect(cmd, "matching", 7, BUFF)
    check("matching local buff admitted without sync", ready(c) and "guids=" + BUFF in c
          and "plays without the server's content: its own mods have the server's added buffs" in log())
    m = connect(cmd, "missing", 12)
    check("missing local buff refused with the setting and reason", "END Rejected" in m
          and "sendContent is off" in m and "lacks 1 of the server's added buffs" in m
          and wait_for("kicked", 5))
    stop("off")

    shutil.rmtree(SERVER / "kiln/mods" / MOD)
    write(SERVER / "kiln/config/sync.json", {"sendContent": True})
    for count in (80, 210):
        long_list(count)
        control("start")
        d = connect(cmd, f"list-{count}", 6)
        if count == 80:
            check("single welcome with 80 mods", ready(d) and "mods=80 " in d and "RX Offer" not in d)
        else:
            check("oversize list refused before admission", "END Rejected" in d and "update Kiln" in d
                  and "RX Offer" not in d and wait_for("kicked", 5) and "joined with Kiln" not in log()
                  and "passed the gate" not in log())
            if pair and pair[2].startswith("1."):
                # Same process and pack. A parts-capable client must still get all 210 entries.
                current = build(tmp / "control", SERVER / "kiln/host")
                whole = connect(current, "list-210-control", 6)
                check("current client receives the same list in parts", "END Ready" in whole and "mods=210 " in whole
                      and "RX Offer " in whole and "TX Pull " in whole and whole.count("RX Part ") >= 2
                      and "joined with Kiln" in log() and "passed the gate" in log())
        stop(f"list-{count}")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as folder:
        run(Path(folder))
    sys.exit(int(bool(failed)))
