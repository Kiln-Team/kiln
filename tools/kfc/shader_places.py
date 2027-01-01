#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""How many places of two tables the game's shaders can name: materials (g_rfxMaterials) and texture feedback lists
(g_textureFeedbackBuffer). Kiln makes both larger when the mods need it (kiln.assets, docs/re/vfx.md 5.1 and 5.2), which
works only as long as no shader cuts a place down to fewer bits. For a new game build:

    python3 tools/kfc/shader_places.py [game folder]

Every shader module of the installed game that indexes one of them is read. From each index it goes back to where the
number comes from, through the vertex or mesh shader too, and keeps which of its bits get through. Exit 1: a place has
fewer bits than it needs, is compared with a smaller bound, or comes from somewhere this doesn't know.
The game's files are only read, and nothing of them is written anywhere."""
import collections
from pathlib import Path
import struct
import sys

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
from kfc.spirv import Module  # noqa: E402

ALL = 0xFFFFFFFF
# The array and the bits an index of it needs. A material's place: the records behind it have
# 16 bits in the game's own code. A list's index is its place * 16 + the level it asks for, and there are 16,384 places.
TABLES = {"g_rfxMaterials": 16, "g_textureFeedbackBuffer": 18}
LEVELS = {"g_textureFeedbackBuffer"}  # a level is added, worked out from the picture's size

LOAD, STORE, CHAIN, CHAIN_IN, SHUFFLE, CONSTRUCT, EXTRACT, INSERT = 61, 62, 65, 66, 79, 80, 81, 82
U2U, IADD, ISUB, IMUL, UDIV, UMOD, SELECT, SHR, SAR, SHL, OR, XOR, AND, BFI, SBFX, UBFX, PHI = (
    113, 128, 130, 132, 134, 137, 169, 194, 195, 196, 197, 198, 199, 201, 202, 203, 245)
SAME = {83, 124, 400, 338, 337}  # CopyObject, Bitcast, CopyLogical, the subgroup broadcasts
COMPARE = set(range(170, 180))
ATOMIC = set(range(227, 243))
IMAGE, IMAGE_WRITE = {95, 98}, 99  # fetch and read
EXT = {38: "min", 39: "min", 41: "max", 42: "max", 44: "clamp", 45: "clamp"}  # of GLSL.std.450
INPUT, OUTPUT, PRIVATE, FUNCTION = 1, 3, 6, 7
NO_RESULT = {0, 3, 4, 5, 6, 7, 8, 10, 14, 15, 16, 17, 54, 56, 62, 63, 71, 72, 73, 74, 75, 99, 224, 225, 228, 246, 247, 249,
             250, 251, 252, 253, 254, 255, 331, 332, 5294, 5295}
LOCATION, BUILTIN = 30, 11


class Shader(Module):
    """A module with its instructions. names: {(set, binding): name}."""

    def __init__(self, data, names):
        super().__init__(data)
        self.made, self.stores, self.drawn, self.compares = {}, [], [], []
        words = struct.unpack(f"<{len(data) // 4}I", bytes(data[:len(data) // 4 * 4]))
        i = 5
        while i < len(words):
            op, n = words[i] & 0xFFFF, words[i] >> 16
            a = words[i + 1:i + n]
            i += n
            if op == STORE:
                self.stores.append((a[0], a[1]))
            elif op == IMAGE_WRITE:
                self.drawn.append((a[0], a[2]))
            elif op not in NO_RESULT and len(a) >= 2 and not 19 <= op <= 52:
                self.made[a[1]] = (op, a[0], a[2:])
                if op in COMPARE:
                    self.compares.append(a[2:4])
            elif op in (41, 42, 46):  # true, false, null
                self.constants[a[1]] = int(op == 41)
        self.names = {v: names.get(at, "?") for at, v in self.bindings().items()}

    def pointer(self, i):
        """(variable, the indexes into it, as ids) of a pointer."""
        path = ()
        while i in self.made and self.made[i][0] in (CHAIN, CHAIN_IN):
            a = self.made[i][2]
            path = tuple(a[1:]) + path
            i = a[0]
        return i, path

    def bits(self, type_id):
        kind = self.types.get(type_id, ("?",))
        return kind[1] if kind[0] in ("int", "float") else self.bits(kind[1]) if kind[0] == "vec" else 32

    def back(self, value, need=ALL, pick=()):
        """{source: bits of it that get through} and every id on the way. pick: the part of a composite that is meant."""
        found, way, todo = {}, set(), [(value, need, tuple(pick))]
        done = collections.defaultdict(int)

        def leaf(source, mask):
            found.setdefault(source, set()).add(mask)

        while todo:
            i, need, pick = todo.pop()
            if i in self.constants or not need or done[i, pick] | need == done[i, pick]:
                continue
            done[i, pick] |= need
            way.add(i)
            if i not in self.made:
                leaf(("unknown", f"%{i}"), need)
                continue
            op, kind, a = self.made[i]
            const = [self.constants.get(x) for x in a]
            go = lambda x, mask=need, part=pick: todo.append((x, mask & ALL, part))  # noqa: E731
            if op in SAME:
                go(a[1] if op in (337, 338) else a[0])
            elif op == LOAD:
                self.loaded(a[0], need, pick, go, leaf)
            elif op == EXTRACT:
                go(a[0], need, tuple(a[1:]) + pick)
            elif op == CONSTRUCT:
                whole = pick and len(a) > pick[0] and (self.types[kind][0] != "vec" or self.scalar(a))
                [go(x, need, pick[1:]) for x in ([a[pick[0]]] if whole else a)]
            elif op == SHUFFLE:
                first = self.size(a[0])
                for k in [a[2 + pick[0]]] if pick else a[2:]:
                    go(a[0], need, (k,)) if k < first else go(a[1], need, (k - first,))
            elif op == INSERT:
                at = tuple(a[2:])
                if pick[:len(at)] == at:
                    go(a[0], need, pick[len(at):])
                else:
                    go(a[1])
                    if at[:len(pick)] == pick:
                        go(a[0], need, ())
            elif op == PHI:
                [go(x) for x in a[::2]]
            elif op == SELECT:
                go(a[1]), go(a[2])
            elif op == AND:
                mask = next((c for c in const if c is not None), ALL)
                [go(x, need & mask) for x in a]
            elif op in (OR, XOR, ISUB):
                [go(x) for x in a]
            elif op == IADD:
                [go(x) for x in a]
            elif op in (SHR, SAR) and const[1] is not None:
                go(a[0], need << const[1])
            elif op == SHL and const[1] is not None:
                go(a[0], need >> const[1])
            elif op in (UMOD, UDIV, IMUL) and any(c for c in const):
                n = next(c for c in const if c)
                x = a[0] if const[0] is None else a[1]
                two = n.bit_length() - 1 if not n & (n - 1) else None
                if op == UMOD:
                    go(x, need & ((1 << (n - 1).bit_length()) - 1))
                elif two is None:
                    go(x)
                else:
                    go(x, need >> two if op == IMUL else need << two)
            elif op == IMUL:
                [go(x) for x in a]
            elif op in (UBFX, SBFX) and None not in const[1:3]:
                go(a[0], (need & ((1 << const[2]) - 1)) << const[1])
            elif op == BFI and None not in const[2:4]:
                field = ((1 << const[3]) - 1) << const[2]
                go(a[0], need & ~field), go(a[1], (need & field) >> const[2])
            elif op == U2U:
                go(a[0], need & ((1 << min(self.bits(kind), self.bits(self.kind_of(a[0])))) - 1))
            elif op == 12 and a[1] in EXT:
                for x in a[2:]:
                    bound = next((c for c in const[2:] if c is not None), None) if EXT[a[1]] == "min" else const[4] if EXT[a[1]] == "clamp" else None
                    go(x, need if bound is None else need & ((1 << bound.bit_length()) - 1))
            elif op in IMAGE:
                leaf(("image", self.names.get(self.pointer(self.made.get(a[0], (0, 0, a))[2][0])[0], "?")), need)
            elif op in ATOMIC:
                leaf(("buffer", self.place(*self.pointer(a[0]), ())), need)
            elif op in (109, 110, 12) or 86 <= op <= 107:  # from a float, or asked of a picture
                leaf(("worked out", "a number with a fraction or a picture's size"), need)
            else:
                leaf(("unknown", f"instruction {op}"), need)
        return found, way

    def scalar(self, ids):
        return all(self.types.get(self.kind_of(x), ("?",))[0] != "vec" for x in ids)

    def kind_of(self, i):
        return self.made[i][1] if i in self.made else None

    def size(self, i):
        return self.types[self.made[i][1]][2]

    def loaded(self, pointer, need, pick, go, leaf):
        var, path = self.pointer(pointer)
        storage = self.variables.get(var, (0, -1))[1]
        if storage in (PRIVATE, FUNCTION, 4):  # the shader's own memory: whatever was put there
            want = [self.constants.get(x) for x in path] + list(pick)
            met = False
            for target, value in self.stores:
                to, where = self.pointer(target)
                where = [self.constants.get(x) for x in where]
                if to != var or any(None not in (p, q) and p != q for p, q in zip(want, where)):
                    continue
                met = True
                go(value, need, tuple(want[len(where):]) if None not in want[len(where):] else ())
            if not met:
                leaf(("unknown", "the shader's own memory, never written"), need)
        elif storage == INPUT:
            dec = self.dec.get(var, {})
            at = [self.constants.get(x) for x in path] + list(pick)
            leaf(("input", dec.get(LOCATION, f"builtin {dec.get(BUILTIN)}"), at[-1] if at else 0), need)
        elif storage in (2, 9, 12):
            leaf(("buffer", self.place(var, path, pick)), need)
        else:
            leaf(("unknown", f"storage class {storage}"), need)

    def place(self, var, path, pick):
        """Name and offset inside one record of a buffer."""
        name = self.names.get(var, "push constants" if self.variables.get(var, (0, 0))[1] == 9 else "?")
        kind, offset = self.resolve_pointee(var), 0
        for step in [self.constants.get(x) for x in path] + list(pick):
            t = self.types[kind]
            if t[0] == "struct" and step is not None:
                offset += self.member_dec.get((kind, step), {}).get(35, 0)
                kind = t[1][step]
            elif t[0] in ("array", "rtarray"):
                offset += self.dec.get(kind, {}).get(6, 0) * step if t[0] == "array" and step is not None else 0
                kind = t[1]
            elif t[0] == "vec":
                offset += self.bits(t[1]) // 8 * (step or 0)
                kind = t[1]
        return f"{name} +{offset:#x}"

    def indexes(self, table):
        """Every index into the array `table`."""
        for var in [v for v, name in self.names.items() if name == table]:
            block = self.types[self.resolve_pointee(var)][0] == "struct"
            for i, (op, _, a) in self.made.items():
                if op in (CHAIN, CHAIN_IN) and a[0] == var and len(a) > 1 + block:
                    yield a[1 + block]

    def passed(self, storage):
        """{location: type} of its inputs or outputs."""
        out = {}
        for v, (_, s) in self.variables.items():
            if s == storage and LOCATION in self.dec.get(v, {}):
                t = self.types[self.resolve_pointee(v)]
                each = storage == OUTPUT and t[0] == "array"  # a mesh shader writes one for every corner
                out[self.dec[v][LOCATION]] = self.type_name(t[1] if each else self.resolve_pointee(v))
        return out

    def given(self, location, part):
        """What is stored at an output."""
        for target, value in self.stores:
            var, path = self.pointer(target)
            if self.variables.get(var, (0, 0))[1] != OUTPUT or self.dec.get(var, {}).get(LOCATION) != location:
                continue
            at = self.constants.get(path[-1]) if path else None
            if self.types.get(self.kind_of(value), ("?",))[0] == "vec":
                yield value, (part,)
            elif at is None or at == part or not path or self.types[self.resolve_pointee(var)][0] == "array" and len(path) == 1:
                yield value, ()


def passed_on(shader, known):
    """(target, source, bits) of every known place that is written into another buffer or a picture."""
    for target, value in shader.stores + shader.drawn:
        var, path = shader.pointer(target)
        storage = shader.variables.get(var, (0, INPUT))[1]
        if target in shader.made and storage in (INPUT, 2, 12):
            to = shader.place(var, path, ()) if storage != INPUT else "a picture"
            for source, masks in shader.back(value)[0].items():
                if source in known:
                    yield to, source, min(m.bit_count() for m in masks)


def sources(shader, before, table):
    """[(source, bits that get through)] of every index into the table, and the bounds it is compared with. before: the
    shaders that fill this one's inputs."""
    out, bounds = [], []
    for index in shader.indexes(table):
        found, way = shader.back(index)
        todo = [(shader, s, m) for s, masks in found.items() for m in masks]
        bounds += compared(shader, way)
        while todo:
            at, source, mask = todo.pop()
            if source[0] != "input" or at is not shader or isinstance(source[1], str):
                out.append((source, mask.bit_count()))
                continue
            given = [(b, *g) for b in before for g in b.given(*source[1:])]
            if not given:
                out.append((("unknown", f"input {source[1]}, which nothing fills"), mask.bit_count()))
            for b, value, part in given:
                f, w = b.back(value, mask, part)
                bounds += compared(b, w)
                todo += [(b, s, m) for s, masks in f.items() for m in masks]
    return out, bounds


def compared(shader, way):
    for a, b in shader.compares:
        for x, y in ((a, b), (b, a)):
            bound = shader.constants.get(y)
            if x in way and bound not in (None, 0, ALL):
                yield bound


def modules(container, code):
    """(pipeline, stage, Shader, the shaders before it) of a decoded keen::GpcResource."""
    made = {}

    def shader(stage, names):
        r = stage["strippedCode"]["range"]
        key = (r["start"], r["count"], tuple(sorted(names.items())))
        if r["count"] and key not in made:
            made[key] = Shader(code[r["start"]:r["start"] + r["count"]], names)
        return made.get(key)

    for p in container["rasterPipelines"] + container["computePipelines"]:
        layout = container["pipelineLayouts"][p["pipelineLayoutIndex"]]
        names = {(s, b): x["debugName"] for s, d in enumerate(layout["descriptorSetLayoutIndices"])
                 for b, x in enumerate(container["descriptorSetLayouts"][d]["bindings"])}
        stages = {k: [m for m in (shader(v, names) for v in s["variants"]) if m] for k, s in p.items() if isinstance(s, dict) and "variants" in s}
        pixel = [k for k in stages if k.startswith(("fs", "fragment", "pixel"))]
        fill = [m for k, v in stages.items() if k.startswith(("vs", "vertex", "ms", "mesh")) for m in v]
        for k, variants in stages.items():
            for m in variants:
                takes = m.passed(INPUT)  # a pipeline has variants: the ones that fit together
                yield p["name"], k, m, [f for f in fill if takes.items() <= f.passed(OUTPUT).items()] if k in pixel else []


def scan(containers):
    """containers: (name, decoded resource, its code). The text to print, and what is wrong."""
    seen, rows, bad = {t: set() for t in TABLES}, {t: collections.defaultdict(list) for t in TABLES}, []
    everything = [(name, *m) for name, container, code in containers for m in modules(container, code)]
    for name, pipeline, stage, shader, before in everything:
        for table, needed in TABLES.items():
            if table not in shader.names.values():
                continue
            out, bounds = sources(shader, before, table)
            where = f"{name}: {pipeline} ({stage})"
            if out:
                seen[table].add((name, id(shader)))
            places = 0
            for source, bits in set(out):
                rows[table][source, bits].append(where)
                if source[0] == "worked out" and table in LEVELS:
                    continue
                places += 1
                if source[0] != "buffer":
                    bad.append(f"{where}: an index of {table} comes from {source[0]}: {source[1]}")
                elif bits < needed:
                    bad.append(f"{where}: only {bits} bits of {source[1]} reach the index of {table}, {needed} are needed")
            if out and not places:
                bad.append(f"{where}: no place in an index of {table}")
            bad += [f"{where}: an index of {table} is compared with {b}" for b in set(bounds) if b < 1 << needed]
    # Who hands a place on: what is cut off there is gone for the next one, under whatever name it reads it.
    copies, done = {t: collections.defaultdict(list) for t in TABLES}, set()
    for name, pipeline, stage, shader, _ in everything:
        if id(shader) in done:
            continue
        done.add(id(shader))
        for table, needed in TABLES.items():
            known = {source for source, _ in rows[table] if source[0] == "buffer"}
            if not {s[1].split(" +")[0] for s in known} & set(shader.names.values()):
                continue
            for to, source, bits in passed_on(shader, known):
                copies[table][source, to, bits].append(f"{name}: {pipeline} ({stage})")
                if bits < needed:
                    bad.append(f"{name}: {pipeline} ({stage}): only {bits} bits of {source[1]} are written to {to}, {needed} are needed")
    text = []
    for table, needed in TABLES.items():
        text.append(f"{table}: {len(seen[table])} shaders index it")
        for (source, bits), where in sorted(rows[table].items(), key=lambda r: (r[0][1], str(r[0][0]))):
            text.append(f"  {bits:2} bits of {source[0]} {source[1]}: {len(where)} pipelines, {where[0]}")
        for (source, to, bits), where in sorted(copies[table].items(), key=str):
            text.append(f"  {bits:2} bits of {source[1]} written to {to}: {len(where)} shaders, {where[0]}")
        if not seen[table]:
            bad.append(f"no shader indexes {table}")
    return text, bad


def installed(folder):
    from kfc.archive import ContentHash, Kfc
    from kfc.blob import Decoder
    from kfc.refl import TypeDb
    archive = Kfc.unpatched(folder / "enshrouded.kfc") or Kfc(folder / "enshrouded.kfc")
    print("archive", archive.version, flush=True)
    types = TypeDb.from_exe(folder / "enshrouded.exe")
    kind, decoder = types.get("keen::GpcResource")["hash"], Decoder(types)
    for key in archive.resources_of_type(kind):
        v = decoder.decode(kind, archive.read(key))
        h = v["strippedCode"]["hash"]
        yield v["debugName"], v, archive.read_content(ContentHash(h["size"], h["hash0"], h["hash1"], h["hash2"]))


def find():
    """The installed client: Steam's folder here, or that of a Windows PC from its Linux side."""
    for folder in [Path.home() / ".local/share/Steam/steamapps/common/Enshrouded"] + [
            drive / steam / "steamapps/common/Enshrouded" for drive in sorted(Path("/mnt").glob("?"))
            for steam in ("Program Files (x86)/Steam", "Steam", "SteamLibrary", "Games/Steam", "Games/SteamLibrary")]:
        if (folder / "enshrouded.kfc").is_file():
            return folder
    sys.exit("no installed client found")


def main():
    text, bad = scan(installed(Path(sys.argv[1]) if len(sys.argv) > 1 else find()))
    print("\n".join(text))
    for line in bad:
        print("FAIL", line)
    if not bad:
        print("PASS no narrower mask than " + " and ".join(f"{bits} bits ({table})" for table, bits in TABLES.items()))
    return bool(bad)


if __name__ == "__main__":
    sys.exit(main())
