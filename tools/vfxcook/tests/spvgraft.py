# SPDX-License-Identifier: MIT
"""A small SPIR-V graft in Python, for the proofs of docs/re/shader-cut-and-pictures.md (cut_gpu.py, picture_gpu.py). A test tool: Kiln's own
grafts are native/services/vfx/cook/solid_graft.cpp and spvlink.cpp, and this one trusts its input.

  cut_fragment    a cut function into the game's four Model_Visibility_{Discard,HashedAlpha} and its Model_Shadow_* fragment shader
  fix_shadow_position   the shadow pass's vertex and mesh shaders hand on the bind position, as the depth and G-buffer passes do
  fill_picture_reads    Kiln's picture stub in a linked module becomes a read of the material's own pictures
"""
import struct

OP = dict(Name=5, MemberName=6, ExtInstImport=11, ExtInst=12, MemoryModel=14, EntryPoint=15, ExecutionMode=16, Capability=17, TypeVoid=19, TypeBool=20,
          TypeInt=21, TypeFloat=22, TypeVector=23, TypeStruct=30, TypePointer=32, TypeFunction=33, ConstantFalse=42, Constant=43,
          ConstantComposite=44, ConstantNull=46, Function=54, FunctionParameter=55, FunctionEnd=56, FunctionCall=57, Variable=59, Load=61, Store=62,
          AccessChain=65, Decorate=71, MemberDecorate=72, CompositeExtract=81, CopyLogical=400, SampledImage=86, ImageSampleExplicitLod=88,
          ConvertFToU=109, IAdd=128, FAdd=129, FMul=133, Dot=148, LogicalOr=166, Select=169, INotEqual=171, ShiftRightLogical=194, BitwiseAnd=199,
          DPdx=207, DPdy=208, Phi=245, SelectionMerge=247, Label=248, Branch=249, BranchConditional=250, Kill=252, Return=253, ReturnValue=254)
NAME = {v: k for k, v in OP.items()}
UNIFORM_CONSTANT, INPUT, UNIFORM, PRIVATE, FUNCTION, STORAGE_BUFFER = 0, 1, 2, 6, 7, 12
LOCATION, BINDING, SET, BLOCK, OFFSET = 30, 33, 34, 2, 35
DONT_FLATTEN = 2
GLSL_FCLAMP, GLSL_UMIN, GLSL_LOG2, GLSL_NMAX = 43, 38, 30, 80
NO_RESULT_TYPE = set(range(19, 40)) | {11, 7}                                         # types, imports, strings: the result comes first
NO_RESULT = {3, 4, 5, 6, 8, 10, 14, 15, 16, 17, 56, 62, 71, 72, 246, 247, 249, 250, 251, 252, 253, 254, 255, 317, 330, 331, 332, 4416}
HEAD = {17, 10, 11, 14, 15, 16, 331, 7, 3, 2, 4, 5, 6, 330, 71, 72, 73, 74, 75, 332, 5632, 5633}


def id_places(i):
    """Which operands of an instruction (i[1:]) are ids: the ones a module's copy has to renumber."""
    op, n = i[0], len(i)
    literal = {21: (2, 3), 22: (2,), 23: (3,), 32: (2,), 43: range(3, n), 54: (3,), 59: (3,), 61: range(4, n), 62: range(3, n), 79: range(5, n), 81: range(4, n),
               82: range(5, n), 12: (4,), 246: range(3, n), 247: (2,), 250: range(4, n)}.get(op, ())
    if op == 251:
        return [1, 2, *range(4, n, 2)]
    known = op in (19, 20, 24, 28, 30, 33, 41, 42, 44, 46, 55, 56, 57, 65, 66, 77, 78, 80, 83, 84, 245, 248, 249, 252, 253, 254, 255) or 109 <= op <= 215 or op == 400
    if not known and op not in (21, 22, 23, 32, 43, 54, 59, 61, 62, 79, 81, 82, 12, 246, 247, 250):
        raise ValueError(f"opcode {op} isn't known to spvgraft.py")
    return [k for k in range(1, n) if k not in literal]


def result_of(i):
    if i[0] in NO_RESULT:
        return None
    return i[1] if i[0] in NO_RESULT_TYPE or i[0] == 248 else i[2]


class Spv:
    def __init__(self, data):
        w = struct.unpack(f"<{len(data) // 4}I", data)
        assert w[0] == 0x07230203
        self.version, self.generator, self.bound = w[1], w[2], w[3]
        at, self.head, self.globals, self.functions = 5, [], [], []
        where = self.head
        while at < len(w):
            n = w[at] >> 16
            i = [w[at] & 0xFFFF, *w[at + 1:at + n]]
            at += n
            if i[0] == 54:
                self.functions.append([])
                where = self.functions[-1]
            elif where is self.head and i[0] not in HEAD:
                where = self.globals
            where.append(i)
        self.refresh()

    def refresh(self):
        self.defs = {}
        for part in (self.head, self.globals, *self.functions):
            for i in part:
                r = result_of(i)
                if r is not None:
                    self.defs[r] = i

    def bytes(self):
        out = [0x07230203, self.version, self.generator, self.bound, 0]
        order = [[17], [10], [11], [14], [15], [16, 331], [7, 3, 2, 4], [5, 6], [330]]
        for ops in order:
            for i in self.head:
                if i[0] in ops:
                    out += [len(i) << 16 | i[0], *i[1:]]
        for i in self.head:
            if not any(i[0] in ops for ops in order):
                out += [len(i) << 16 | i[0], *i[1:]]
        for part in (self.globals, *self.functions):
            for i in part:
                out += [len(i) << 16 | i[0], *i[1:]]
        return struct.pack(f"<{len(out)}I", *out)

    def new(self):
        self.bound += 1
        return self.bound - 1

    def decorated(self):
        return {i[1] for i in self.head if i[0] in (71, 72)}

    def glsl(self):
        return next(i[1] for i in self.head if i[0] == 11 and bytes(struct.pack(f"<{len(i) - 2}I", *i[2:])).startswith(b"GLSL.std.450"))

    def glob(self, op, *operands, typed=False):
        """A type or constant (typed: its type first), found or added. A decorated one is never shared."""
        op = OP[op]
        skip = self.decorated()
        for i in self.globals:
            if i[0] == op and op != 30 and ([i[1], *i[3:]] if typed else i[2:]) == list(operands) and result_of(i) not in skip:
                return result_of(i)
        r = self.new()
        i = [op, operands[0], r, *operands[1:]] if typed else [op, r, *operands]
        self.globals.append(i)
        self.defs[r] = i
        return r

    def uint(self):
        return self.glob("TypeInt", 32, 0)

    def f32(self):
        return self.glob("TypeFloat", 32)

    def vec(self, n, of=None):
        return self.glob("TypeVector", of or self.f32(), n)

    def ptr(self, storage, to):
        return self.glob("TypePointer", storage, to)

    def const(self, v):
        if isinstance(v, bool):
            assert not v
            return self.glob("ConstantFalse", self.glob("TypeBool"), typed=True)
        if isinstance(v, int):
            return self.glob("Constant", self.uint(), v, typed=True)
        return self.glob("Constant", self.f32(), struct.unpack("<I", struct.pack("<f", v))[0], typed=True)

    def variable(self, storage, to, interface=True):
        p = self.ptr(storage, to)
        r = self.new()
        self.globals.append([59, p, r, storage])
        self.defs[r] = self.globals[-1]
        if interface:   # SPIR-V 1.4: every global a stage uses
            next(i for i in self.head if i[0] == 15).append(r)
        return r

    def located(self, location, storage=INPUT):
        for i in self.head:
            if i[0] == 71 and i[2] == LOCATION and i[3] == location and self.defs[i[1]][3] == storage:
                return i[1]
        raise KeyError(location)

    def bound_at(self, dset, binding):
        sets = {i[1] for i in self.head if i[0] == 71 and i[2] == SET and i[3] == dset}
        return next((i[1] for i in self.head if i[0] == 71 and i[2] == BINDING and i[3] == binding and i[1] in sets), None)

    def block_member(self, dset, binding, offset, to):
        """A new view of a uniform block that holds one member at `offset`."""
        s = self.new()
        self.globals.append([30, s, to])
        self.defs[s] = self.globals[-1]
        v = self.variable(UNIFORM, s)
        self.head += [[71, s, BLOCK], [72, s, 0, OFFSET, offset], [71, v, SET, dset], [71, v, BINDING, binding]]
        return v

    def merge(self, other):
        """Brings every function of `other` but its entry point into this module, with the types and constants they use. Returns {name: function id}."""
        ids = {other.glsl(): self.glsl()} if any(i[0] == 11 for i in other.head) else {}
        entry = next(i[2] for i in other.head if i[0] == 15)
        names = {i[1]: struct.pack(f"<{len(i) - 2}I", *i[2:]).split(b"\0")[0].decode().split("(")[0] for i in other.head if i[0] == 5}
        kept = [f for f in other.functions if f[0][2] != entry]

        def moved(i):
            i = list(i)
            for k in id_places(i):
                if i[k] not in ids:
                    ids[i[k]] = self.new()
                i[k] = ids[i[k]]
            return i
        for i in other.globals:
            if i[0] == 59:
                assert i[3] in (INPUT, 3), "a grafted module has no memory of its own"   # the entry's inputs and outputs stay behind
                continue
            old, places = result_of(i), id_places(i)
            if i[0] == 32 and i[2] in (INPUT, 3):
                continue
            operands = [ids[i[k]] if k in places else i[k] for k in range(1, len(i)) if i[k] != old or k not in places]
            typed = i[0] in (41, 42, 43, 44, 46)
            if i[0] == 30:
                ids[old] = self.new()
                self.globals.append([30, ids[old], *operands])
                self.defs[ids[old]] = self.globals[-1]
            else:
                ids[old] = self.glob(NAME.get(i[0]) or _named(i[0]), *operands, typed=typed)
        for f in kept:
            self.functions.append([moved(i) for i in f])
        self.refresh()
        return {names.get(f[0][2]): ids[f[0][2]] for f in kept}


def _named(op):
    OP.setdefault(f"op{op}", op)
    return f"op{op}"


def blocks_of(f):
    """[(label id, start, end)] of a function's blocks; end is one past the terminator."""
    out, start = [], None
    for k, i in enumerate(f):
        if i[0] == 248:
            start = k
        elif i[0] in (249, 250, 251, 252, 253, 254, 255, 4416):
            out.append((f[start][1], start, k + 1))
    return out


def picture_body(m, f, handles, samplers, bindless, feedback=None):
    """The body of kiln_picture_read(uint slot, float2 uv[, float2 footprint]): the material's own picture `slot`, with the size step for how fast uv
    changes from pixel to pixel, or for the footprint handed over. No picture (handle 0) reads 0. `feedback`: (constants block variable, list variable, the material's list handle): asks for the
    size step as the game's own fs_main does, one store of ~0 at handle + clamp(0.5 * log2(|duv/dx|^2) + bias, 0, 15)."""
    u, f32, v2, v4, g = m.uint(), m.f32(), m.vec(2), m.vec(4), m.glsl()
    slot_p, uv_p, *size_p = [i[2] for i in f if i[0] == 55]
    zero4 = m.glob("ConstantNull", v4, typed=True)
    image_t = m.defs[m.defs[m.defs[bindless][1]][3]][2]
    sampler_t = m.defs[m.defs[m.defs[samplers][1]][3]][2]
    si_t = m.glob(_named(27), image_t)
    ids = [m.new() for _ in range(18)]
    slot, uv, s, hp, h, ok, dx, dy, ip, im, sp, sm, si, c, r, l0, k, end = ids
    boolean = m.glob("TypeBool")
    out = [i for i in f if i[0] in (54, 55)]
    out += [[248, l0], [61, u, slot, slot_p], [61, v2, uv, uv_p]]
    if size_p:
        size, sx, sy = m.new(), m.new(), m.new()
        out += [[61, v2, size, size_p[0]], [81, f32, sx, size, 0], [81, f32, sy, size, 1], [80, v2, dx, sx, m.const(0.0)], [80, v2, dy, m.const(0.0), sy]]
    else:
        out += [[207, v2, dx, uv], [208, v2, dy, uv]]
    out += [[12, u, s, g, GLSL_UMIN, slot, m.const(3)], [65, m.ptr(PRIVATE, u), hp, handles, s], [61, u, h, hp],
            [171, boolean, ok, h, m.const(0)], [247, end, DONT_FLATTEN], [250, ok, k, end],
            [248, k], [65, m.ptr(UNIFORM_CONSTANT, image_t), ip, bindless, h], [61, image_t, im, ip],
            [65, m.ptr(UNIFORM_CONSTANT, sampler_t), sp, samplers, m.const(0)], [61, sampler_t, sm, sp],
            [86, si_t, si, im, sm], [88, v4, c, si, uv, 0x4, dx, dy]]
    if feedback:
        block, lst, handle = feedback
        bias, bp, hd, d2, lg, half, sm2, cl, n, at, lp = [m.new() for _ in range(11)]
        out += [[65, m.ptr(UNIFORM, f32), bp, block, m.const(0)], [61, f32, bias, bp], [61, u, hd, handle], [148, f32, d2, dx, dx],
                [12, f32, lg, g, GLSL_LOG2, d2], [133, f32, half, m.const(0.5), lg], [129, f32, sm2, half, bias],
                [12, f32, cl, g, GLSL_FCLAMP, sm2, m.const(0.0), m.const(15.0)], [109, u, n, cl], [128, u, at, hd, n],
                [65, m.ptr(STORAGE_BUFFER, u), lp, lst, m.const(0), at], [62, lp, m.const(0xFFFFFFFF)]]
    out += [[249, end], [248, end], [245, v4, r, zero4, l0, c, k], [254, r], [56]]
    return out


def function_with(m, name_or_constant, names=None):
    if names is not None:
        return next(f for f in m.functions if f[0][2] == names[name_or_constant])
    bits = struct.unpack("<I", struct.pack("<f", name_or_constant))[0]
    marks = {i[2] for i in m.globals if i[0] == 43 and i[3:] == [bits]}
    marks |= {i[2] for i in m.globals if i[0] == 44 and marks & set(i[3:])}
    found = [f for f in m.functions if any(marks & {i[k] for k in range(1, len(i))} for i in f if i[0] not in (54, 55, 56, 248, 249, 253))]
    assert len(found) == 1, f"{len(found)} functions with the mark"
    return found[0]


# PbrRfxRenderMaterial by member: the second layer's four map slots, its feedback list, the flags.
PICTURE_SLOTS = ((4, 1), (5, 1), (6, 1), (7, 1))
FEEDBACK_SLOT = (13, 1)


def _material(m, f):
    """(the material record's value id, its flags' id) in a shader that loads the whole record."""
    for i in f:
        if i[0] == 81 and i[4:] == [33]:
            t = next(x for x in f if len(x) > 2 and result_of(x) == i[3])[1]
            if len(m.defs[t]) == 2 + 34:
                return i[3], i[2]
    raise ValueError("no material record")


def _record(m, f, out, record, path):
    """The words of a record's member that is one uint (perhaps in a wrapper struct)."""
    t = next(x for x in f if len(x) > 2 and result_of(x) == record)[1]
    for k in path:
        d = m.defs[t]
        t = d[2 + k] if d[0] == 30 else d[2]
    path = list(path)
    while m.defs[t][0] == 30:
        t = m.defs[t][2]
        path.append(0)
    r = m.new()
    out.append([81, t, r, record, *path])
    return r


def cut_fragment(game, module, time_offset=0x4C, scaled_uv=None):
    """The game's depth or shadow fragment shader with `module`'s kiln_cut_dispatch(tag, uv, position, time) -> bool "nothing here"."""
    m = Spv(game)
    f = m.functions[0]
    names = m.merge(Spv(module))
    shadow = m.bound_at(2, 5) is None and m.bound_at(2, 6) is None
    record, flags = _material(m, f)
    u, f32, v2, v3, boolean, v4u = m.uint(), m.f32(), m.vec(2), m.vec(3), m.glob("TypeBool"), m.glob("TypeVector", m.uint(), 4)
    loads = {i[3]: i[2] for i in f if i[0] == 61}
    if shadow:
        uv, position = loads[m.located(1)], loads[m.located(3)]
    else:
        raw, position = loads[m.located(2)], loads[m.located(3)]
        uv = next(i[2] for i in f if i[0] == 133 and i[3] == raw)
    call = next(x for x in m.functions if x[0][2] == names["kiln_cut_dispatch"])
    time_block = m.block_member(1, 4, time_offset, f32)
    first = blocks_of(f)[0]
    # 1. The hole, worked out at the end of the entry block: every value is there, no pixel of the quad has been killed yet.
    end = first[2] - 1
    cut = end - 1 if f[end - 1][0] in (246, 247) else end
    body, args = [], []
    tag, bits, on, k, join, hole, held, tp, t = [m.new() for _ in range(9)]
    head = [[194, u, bits, flags, m.const(18)], [199, u, tag, bits, m.const(0x1FFF)], [171, boolean, on, tag, m.const(0)], [247, join, DONT_FLATTEN], [250, on, k, join]]
    body += [[248, k], [65, m.ptr(UNIFORM, f32), tp, time_block, m.const(0)], [61, f32, t, tp]]
    locals_ = []
    for value, param in zip((tag, uv, position, t), (i for i in call if i[0] == 55)):
        pt = m.defs[param[1]]
        if pt[0] == 32:   # glslang hands a parameter over by pointer
            v = m.new()
            locals_.append([59, param[1], v, FUNCTION])
            body.append([62, v, value])
            args.append(v)
        else:
            args.append(value)
    if "kiln_picture_read" in names:
        handles = m.variable(PRIVATE, v4u)
        picks = []
        words = [_record(m, f, picks, record, p) for p in PICTURE_SLOTS]
        packed = m.new()
        body += picks + [[80, v4u, packed, *words], [62, handles, packed]]
        stub = function_with(m, "kiln_picture_read", names)
        stub[:] = picture_body(m, stub, handles, m.bound_at(1, 0), m.bound_at(4, 0))
    body += [[57, boolean, hole, call[0][2], *args], [249, join], [248, join], [245, boolean, held, m.const(False), first[0], hole, k]]
    rest = f[cut:]
    for i in rest:
        if i[0] == 245:
            for n in range(4, len(i), 2):
                i[n] = join if i[n] == first[0] else i[n]
    f[:] = f[:first[1] + 1] + locals_ + f[first[1] + 1:cut] + head + body + rest
    # 2. The kill, at the shader's one return.
    at = [n for n, i in enumerate(f) if i[0] == 253]
    assert len(at) == 1, f"{len(at)} returns"
    dead, live = m.new(), m.new()
    f[at[0]:at[0] + 1] = [[247, live, 0], [250, held, dead, live], [248, dead], [252], [248, live], [253]]
    for x in m.functions:   # drivers inline it into the untaken branch, as solid_graft.cpp does
        x[0][3] &= ~2
    return m.bytes()


def fix_shadow_position(game):
    """A Model_Shadow_*_{Discard,HashedAlpha} vertex or mesh shader whose location 3 is the bind position on a tagged material. On the others it
    stays the posed one."""
    m = Spv(game)
    f = m.functions[0]
    record, flags = _material(m, f) if any(i[0] == 81 and i[4:] == [33] for i in f) else (None, None)
    where = {result_of(i): i for i in f if result_of(i) is not None}
    if record is None:
        record = next(i[2] for i in f if i[0] == 400 and len(m.defs[i[1]]) == 2 + 34)
    out_var = m.located(3, storage=3)
    store = next(i for i in f if i[0] == 62 and (i[1] == out_var or where.get(i[1], [0, 0, 0, 0])[3] == out_var))
    user, value = store, store[2]
    if where[value][0] == 245 and any(m.defs.get(x, [0])[0] in (44, 46) and x not in where for x in where[value][3::2]):
        user = where[value]   # the emulation shader's "this vertex is culled" way out
        value = next(x for x in user[3::2] if x in where)
    seen, queue, bind = set(), [value], None
    while queue and bind is None:
        x = queue.pop(0)
        if x in seen or x not in where:
            continue
        seen.add(x)
        i = where[x]
        if i[0] == 245:
            queue += i[3::2]
        elif i[0] == 129:
            a, b = where.get(i[3], [0]), where.get(i[4], [0])
            if a[0] == 133 and b[0] == 81 and b[4:] == [2]:
                bind = x
    assert bind is not None, "no bind position"
    fl, bits, tag, on, picked = [m.new() for _ in range(5)]
    u = m.uint()
    new = [[81, u, fl, record, 33], [194, u, bits, fl, m.const(18)], [199, u, tag, bits, m.const(0x1FFF)],
           [171, m.glob("TypeBool"), on, tag, m.const(0)], [169, m.vec(3), picked, on, bind, value]]
    at = next(n for n, i in enumerate(f) if i is where[value]) + 1
    while f[at][0] == 245:
        at += 1
    f[at:at] = new
    if user is store:
        store[2] = picked
    else:
        for n in range(3, len(user), 2):
            user[n] = picked if user[n] == value else user[n]
    return m.bytes()


def fill_picture_reads(gbuffer, *marks):
    """A Model_GBuffer_* fragment shader that Kiln's own solid graft made (kiln-vfxcook surface graft): its picture stubs, each found by a constant of
    `marks` in it, read the material's own pictures from now on and ask for their size steps."""
    m = Spv(gbuffer)
    f = m.functions[0]
    record, flags = _material(m, f)
    stubs = [function_with(m, mark) for mark in marks]
    v4u = m.glob("TypeVector", m.uint(), 4)
    handles, wanted = m.variable(PRIVATE, v4u), m.variable(PRIVATE, m.uint())
    picks = []
    words = [_record(m, f, picks, record, p) for p in PICTURE_SLOTS]
    fb = _record(m, f, picks, record, FEEDBACK_SLOT)
    packed = m.new()
    picks += [[80, v4u, packed, *words], [62, handles, packed], [62, wanted, fb]]
    where = next(n for n, i in enumerate(f) if i[0] == 57)   # the dispatch call, inside the branch of tagged materials
    f[where:where] = picks
    for stub in stubs:
        stub[:] = picture_body(m, stub, handles, m.bound_at(1, 15), m.bound_at(4, 0), (m.bound_at(0, 0), m.bound_at(0, 1), wanted))
    return m.bytes()
