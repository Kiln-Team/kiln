# SPDX-License-Identifier: MIT
"""Steps through x86-64 functions of an executable as data: a small interpreter over capstone's decoding, for tests that ask what
a routine does with a made-up object. The executable's file is only read; nothing of it is loaded or run by the processor.

It knows the instructions the effect system's bookkeeping uses (integers, moves of 16 bytes, a few scalar floats) and stops with
an error at any other one, at a read or write outside its memory and after too many steps, so a wrong answer cannot pass quietly.
Calls to addresses in `stubs` go to Python: stub(cpu) returns rax, or None to leave it."""
import struct

import capstone
from capstone import x86_const as X

BASE = 0x140000000
HEAP = 0x500000000
STACK = 0x700000000
STACK_SIZE = 1 << 20
STOP = 0x7ff000000
M64 = (1 << 64) - 1

_GPR = {}
for full, parts in {
        'rax': ('eax', 'ax', 'al', 'ah'), 'rbx': ('ebx', 'bx', 'bl', 'bh'), 'rcx': ('ecx', 'cx', 'cl', 'ch'),
        'rdx': ('edx', 'dx', 'dl', 'dh'), 'rsi': ('esi', 'si', 'sil', None), 'rdi': ('edi', 'di', 'dil', None),
        'rbp': ('ebp', 'bp', 'bpl', None), 'rsp': ('esp', 'sp', 'spl', None)}.items():
    _GPR[full] = (full, 8, 0)
    for part, (size, shift) in zip(parts, ((4, 0), (2, 0), (1, 0), (1, 8))):
        if part:
            _GPR[part] = (full, size, shift)
for n in range(8, 16):
    _GPR[f'r{n}'] = (f'r{n}', 8, 0)
    _GPR[f'r{n}d'] = (f'r{n}', 4, 0)
    _GPR[f'r{n}w'] = (f'r{n}', 2, 0)
    _GPR[f'r{n}b'] = (f'r{n}', 1, 0)


class Fault(Exception):
    pass


def _signed(v, size):
    top = 1 << (size * 8 - 1)
    return (v & (top - 1)) - (v & top)


class Cpu:
    def __init__(self, image, heap=8 << 20):
        """image: the executable's bytes laid out by RVA."""
        self.image = bytearray(image)
        self.heap = bytearray(heap)
        self.stack = bytearray(STACK_SIZE)
        self.top = HEAP + 0x1000
        self.r = {name: 0 for name, (full, size, _) in _GPR.items() if name == full}
        self.x = [0] * 16
        self.cf = self.zf = self.sf = self.of = 0
        self.stubs = {}
        self.calls = []
        self.md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
        self.md.detail = True
        self.cache = {}
        self.steps = 0

    # ---- memory ----
    def _at(self, at, size):
        if HEAP + 0x1000 <= at and at + size <= self.top:
            return self.heap, at - HEAP
        if STACK <= at and at + size <= STACK + STACK_SIZE:
            return self.stack, at - STACK
        if BASE + 0x1000 <= at and at + size <= BASE + len(self.image):
            return self.image, at - BASE
        raise Fault(f'memory {at:#x} ({size} B) is outside what the test made, at {self.r["rip"] - BASE:#x}')

    def read(self, at, size):
        m, o = self._at(at, size)
        return int.from_bytes(m[o:o + size], 'little')

    def write(self, at, value, size):
        m, o = self._at(at, size)
        if m is self.image:
            raise Fault(f'a write into the image at {at - BASE:#x}')
        m[o:o + size] = (value & ((1 << size * 8) - 1)).to_bytes(size, 'little')

    def bytes(self, at, size):
        m, o = self._at(at, size)
        return bytes(m[o:o + size])

    def put(self, at, data):
        m, o = self._at(at, len(data))
        m[o:o + len(data)] = data

    def alloc(self, size, align=16):
        at = (self.top + align - 1) // align * align
        self.top = at + max(size, 1)
        if self.top - HEAP > len(self.heap):
            raise Fault('the test\'s heap is full')
        return at

    # ---- registers and operands ----
    def reg(self, name):
        full, size, shift = _GPR[name]
        return self.r[full] >> shift & ((1 << size * 8) - 1)

    def set(self, name, value):
        full, size, shift = _GPR[name]
        mask = (1 << size * 8) - 1
        if size >= 4:
            self.r[full] = value & mask
        else:
            self.r[full] = self.r[full] & ~(mask << shift) & M64 | (value & mask) << shift

    def _address(self, i, op):
        m = op.mem
        at = m.disp
        if m.base:
            name = i.reg_name(m.base)
            at += i.address + i.size if name == 'rip' else self.reg(name)
        if m.index:
            at += self.reg(i.reg_name(m.index)) * m.scale
        return at & M64

    def get(self, i, n, size=None):
        op = i.operands[n]
        if op.type == X.X86_OP_IMM:
            return op.imm & ((1 << op.size * 8) - 1)
        if op.type == X.X86_OP_MEM:
            return self.read(self._address(i, op), size or op.size)
        name = i.reg_name(op.reg)
        if name.startswith('xmm'):
            return self.x[int(name[3:])] & ((1 << (size or 16) * 8) - 1)
        return self.reg(name)

    def store(self, i, value, n=0, size=None):
        op = i.operands[n]
        if op.type == X.X86_OP_MEM:
            self.write(self._address(i, op), value, size or op.size)
        else:
            self.set(i.reg_name(op.reg), value)

    def _flags(self, value, size):
        value &= (1 << size * 8) - 1
        self.zf = int(value == 0)
        self.sf = value >> (size * 8 - 1)
        return value

    def _sub(self, a, b, size):
        v = self._flags(a - b, size)
        self.cf = int(a < b)
        self.of = int(_signed(a, size) - _signed(b, size) != _signed(v, size))
        return v

    def _is(self, cc):
        c, z, s, o = self.cf, self.zf, self.sf, self.of
        return {'e': z, 'ne': not z, 'b': c, 'ae': not c, 'be': c or z, 'a': not (c or z), 's': s, 'ns': not s,
                'l': s != o, 'ge': s == o, 'le': z or s != o, 'g': not z and s == o}[cc]

    # ---- running ----
    def call(self, rva, *args, limit=4_000_000):
        """Calls the function at `rva` with integer arguments (Windows x64 convention); returns rax."""
        self.r['rsp'] = STACK + STACK_SIZE - 0x1000
        for name, v in zip(('rcx', 'rdx', 'r8', 'r9'), args):
            self.r[name] = v & M64
        for n, v in enumerate(args[4:]):
            self.write(self.r['rsp'] + 0x20 + 8 * n, v, 8)
        self._push(STOP)
        self.r['rip'] = BASE + rva
        end = self.steps + limit
        while self.r['rip'] != STOP:
            self.step()
            if self.steps > end:
                raise Fault(f'more than {limit} steps in {rva:#x}')
        return self.r['rax']

    def _push(self, v):
        self.r['rsp'] -= 8
        self.write(self.r['rsp'], v, 8)

    def _pop(self):
        v = self.read(self.r['rsp'], 8)
        self.r['rsp'] += 8
        return v

    def _stubbed(self, to):
        """True when Python answered for the function at `to`: the caller goes on as after its ret."""
        rva = to - BASE
        if rva not in self.stubs:
            return False
        self.calls.append(rva)
        out = self.stubs[rva](self)
        if out is not None:
            self.r['rax'] = out & M64
        return True

    def step(self):
        at = self.r['rip']
        i = self.cache.get(at)
        if i is None:
            o = at - BASE
            i = next(self.md.disasm(bytes(self.image[o:o + 16]), at), None)
            if i is None:
                raise Fault(f'no instruction at {o:#x}')
            self.cache[at] = i
        self.steps += 1
        self.r['rip'] = at + i.size
        m = i.mnemonic
        size = i.operands[0].size if i.operands else 0
        if m in ('mov', 'movabs'):
            self.store(i, self.get(i, 1))
        elif m == 'lea':
            self.store(i, self._address(i, i.operands[1]))
        elif m in ('movzx',):
            self.store(i, self.get(i, 1))
        elif m in ('movsxd', 'movsx'):
            self.store(i, _signed(self.get(i, 1), i.operands[1].size))
        elif m in ('cmp', 'sub'):
            v = self._sub(self.get(i, 0), self._imm(i, 1, size), size)
            if m == 'sub':
                self.store(i, v)
        elif m == 'neg':
            v = self._sub(0, self.get(i, 0), size)
            self.store(i, v)
        elif m == 'add':
            a, b = self.get(i, 0), self._imm(i, 1, size)
            v = self._flags(a + b, size)
            self.cf = int(a + b >> size * 8 != 0)
            self.of = int(_signed(a, size) + _signed(b, size) != _signed(v, size))
            self.store(i, v)
        elif m in ('inc', 'dec'):
            a = self.get(i, 0)
            v = self._flags(a + (1 if m == 'inc' else -1), size)
            self.of = int(v == (1 << size * 8 - 1) - (m == 'dec'))
            self.store(i, v)
        elif m in ('and', 'or', 'xor', 'test'):
            a, b = self.get(i, 0), self._imm(i, 1, size)
            v = self._flags(a | b if m == 'or' else a ^ b if m == 'xor' else a & b, size)
            self.cf = self.of = 0
            if m != 'test':
                self.store(i, v)
        elif m == 'not':
            self.store(i, ~self.get(i, 0))
        elif m in ('shl', 'shr', 'sar'):
            n = (self.get(i, 1) if len(i.operands) > 1 else 1) & (63 if size == 8 else 31)
            a = self.get(i, 0)
            if n:
                v = a << n if m == 'shl' else a >> n if m == 'shr' else _signed(a, size) >> n
                self.cf = a >> (size * 8 - n if m == 'shl' else n - 1) & 1 if n <= size * 8 else 0
                self.store(i, self._flags(v, size))
        elif m == 'imul':
            if len(i.operands) == 1:
                v = _signed(self.r['rax'], 8) * _signed(self.get(i, 0), 8)
                if size != 8:
                    raise Fault('imul of another size')
                self.r['rax'], self.r['rdx'] = v & M64, v >> 64 & M64
            else:
                a, b = self.get(i, len(i.operands) - 2), self._imm(i, len(i.operands) - 1, size)
                self.store(i, _signed(a, size) * _signed(b, size))
        elif m in ('mul', 'div'):
            b = self.get(i, 0)
            lo, hi = ('rax', 'rdx') if size == 8 else ('eax', 'edx')
            bits = size * 8
            if size < 4:
                raise Fault(m + ' of another size')
            if m == 'mul':
                v = self.reg(lo) * b
                self.set(lo, v)
                self.set(hi, v >> bits)
            else:
                a = self.reg(hi) << bits | self.reg(lo)
                if not b or a // b >> bits:
                    raise Fault('a division fault')
                self.set(lo, a // b)
                self.set(hi, a % b)
        elif m in ('bt', 'bts', 'btr'):
            if i.operands[0].type == X.X86_OP_MEM:
                raise Fault(m + ' on memory')
            a, n = self.get(i, 0), self.get(i, 1) % (size * 8)
            self.cf = a >> n & 1
            if m != 'bt':
                self.store(i, a | 1 << n if m == 'bts' else a & ~(1 << n))
        elif m in ('bsf', 'bsr'):
            a = self.get(i, 1)
            self.zf = int(a == 0)
            if a:
                self.store(i, (a & -a).bit_length() - 1 if m == 'bsf' else a.bit_length() - 1)
        elif m == 'call':
            to = self.get(i, 0)
            if not self._stubbed(to):
                self._push(at + i.size)
                self.r['rip'] = to
        elif m == 'jmp':
            to = self.get(i, 0)
            if self._stubbed(to):
                to = self._pop()
            self.r['rip'] = to
        elif m == 'ret':
            self.r['rip'] = self._pop()
        elif m == 'push':
            self._push(self.get(i, 0))
        elif m == 'pop':
            self.store(i, self._pop())
        elif m == 'nop':
            pass
        elif m.startswith('j'):
            if self._is(m[1:]):
                self.r['rip'] = self.get(i, 0)
        elif m.startswith('cmov'):
            v = self.get(i, 1) if self._is(m[4:]) else self.get(i, 0)
            self.store(i, v)
        elif m.startswith('set'):
            self.store(i, int(self._is(m[3:])))
        elif m in ('movups', 'movaps', 'movdqa', 'movdqu'):
            self._to_x(i, self.get(i, 1, 16), 16)
        elif m in ('movsd', 'movss', 'movq', 'movd'):
            self._to_x(i, self.get(i, 1, 8 if m in ('movsd', 'movq') else 4), 8 if m in ('movsd', 'movq') else 4)
        elif m in ('xorps', 'pxor'):
            self._to_x(i, self.get(i, 0, 16) ^ self.get(i, 1, 16), 16)
        elif m == 'psrldq':
            self._to_x(i, self.get(i, 0, 16) >> 8 * self.get(i, 1), 16)
        else:
            raise Fault(f'{at - BASE:#x}: the interpreter does not know "{m} {i.op_str}"')

    def _imm(self, i, n, size):
        op = i.operands[n]
        return op.imm & ((1 << size * 8) - 1) if op.type == X.X86_OP_IMM else self.get(i, n)

    def _to_x(self, i, v, size):
        op = i.operands[0]
        name = i.reg_name(op.reg) if op.type == X.X86_OP_REG else ''
        if not name.startswith('xmm'):
            self.store(i, v, size=size if op.type == X.X86_OP_MEM else None)
            return
        n = int(name[3:])
        from_x = i.operands[1].type == X.X86_OP_REG and i.reg_name(i.operands[1].reg).startswith('xmm')
        # A scalar move between two registers keeps the upper part; one from memory or a general register clears it.
        keep = self.x[n] >> size * 8 << size * 8 if size < 16 and from_x and i.mnemonic in ('movss', 'movsd') else 0
        self.x[n] = keep | v


def u32(v):
    return struct.pack('<I', v)


def u64(v):
    return struct.pack('<Q', v)
