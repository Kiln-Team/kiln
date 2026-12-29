# SPDX-License-Identifier: MIT
"""Kiln wire stand-ins for blocks.one-file-two-looks: verifies mixed-version joins (33.42 <-> 33.43),
advertised mod identity parity, and all four cosmetic items over kiln:content v1."""
import json
import struct
import zlib

CONTENT, PART, ACK = "kiln:content", 0, 1
HEAD = struct.Struct("<HIQIIHHB")  # format, state, generation, length, fields, part, parts, codec
MOD_ID = "two-looks-lab"


def _varu(data, pos):
    v = shift = 0
    while pos < len(data):
        b = data[pos]
        pos += 1
        v |= (b & 0x7F) << shift
        if not (b & 0x80):
            return v, pos
        shift += 7
    raise ValueError("truncated varuint")


def _required_hash(welcome, mod_id):
    props = (welcome or {}).get("props") or {}
    req = []
    i = 0
    while True:
        key = "kiln.required" if i == 0 else f"kiln.required.{i}"
        if key not in props:
            break
        req.extend(json.loads(props[key]))
        i += 1
    for entry in req:
        if entry.get("id") == mod_id:
            return entry.get("hash", "")
    return ""


def _mod_items(doc, mod_id):
    idx = (doc or {}).get("@kilnItems") or {}
    mods = idx.get("mods") or []
    mod_idx = next((i for i, m in enumerate(mods) if m.get("id") == mod_id), -1)
    if mod_idx < 0:
        return []
    return sorted(row[2] for row in (idx.get("items") or []) if len(row) >= 3 and row[1] == mod_idx)


def join_with_looks(lab, who, client="new"):
    """Connects a Kiln wire stand-in on kiln:content v1 for `who`, simulating either a 33.43 ("new")
    or 33.42 ("old") client, receives the content state, acks applied, and returns the observed join facts."""
    parts = {}
    state = {"acked": False, "items": [], "state_id": 0}

    def heard(game, msg, body):
        if msg != PART:
            return
        _fmt, sid, _gen, _raw_len, _fields, part, total, _codec = HEAD.unpack_from(body)
        n, pos = _varu(body, HEAD.size)
        chunk = body[pos:pos + n]
        if total == 0:
            return
        got = parts.setdefault(sid, {})
        got[part] = chunk
        if len(got) == total:
            raw = zlib.decompress(b"".join(got[i] for i in range(total)), -15)
            doc = json.loads(raw)
            state["items"] = _mod_items(doc, MOD_ID)
            state["state_id"] = sid
            game.send(CONTENT, ACK, struct.pack("<IB", sid, 0) + bytes(5))
            state["acked"] = True

    props = {"kiln.content.held-answer": "1", "kiln.content.resend": "1"}
    if client == "new":
        props["kiln.content.own-buffs"] = "1"
    game = lab.game_of(who, CONTENT, "1", heard, props=props)
    welcome = game.peer.welcome
    lab.until("the server sent its content state and accepted the client's ack", lambda: state["acked"], 25)
    lab.settle(15)

    looks_file = lab.bench.folder / "kiln/mods" / MOD_ID / "assets/cooked/looks.v1.json"
    looks_entries = len(json.loads(looks_file.read_text(encoding="utf-8")).get("entries", [])) if looks_file.is_file() else 0

    return {
        "joined": welcome is not None and game.peer.reject is None,
        "acked": state["acked"],
        "server_has_own_buffs": ((welcome or {}).get("props") or {}).get("kiln.content.own-buffs") == "1",
        "server_kiln": (welcome or {}).get("kiln", ""),
        "mod_hash": _required_hash(welcome, MOD_ID),
        "items": state["items"],
        "looks_entries": looks_entries,
    }
