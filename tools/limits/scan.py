#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Systematic fixed-table and limit scanner for Enshrouded client and server executables.

Works on any Enshrouded client (enshrouded.exe) or dedicated server (enshrouded_server.exe)
build without hardcoded RVAs by auto-discovering Keen Engine container/allocator idioms:
  - tlsf_heap:          Named fixed-size TlsfAllocator heaps (size, name, fallback flags)
  - fixed_hashmap:      Open-addressing HashMap/HashSet::create calls with growth disabled (r9=0)
  - small_dynamic_array: Fixed-capacity SmallDynamicArray<T, N> overflow checks (exact N)
  - static_queue:       Fixed-capacity StaticQueue<T, N> overflow checks (exact N)
  - fixed_dynamic_array: Inline BaseDynamicArray<T, N> initialized with allocator=0 (growth off)
  - error_string_limit: Code xrefs to .rdata limit/full/too-many/out-of/overflow/capacity strings
  - fixed_alloc:        Constant-size heap/pool/buffer allocations (count * stride or byte budgets)
  - compare_limit_branch: Constant comparisons branching to fatal traps (0x2a), logs, or early returns
  - static_bss_array:   Fixed arrays in .data/.bss with constant index bounds or fixed clears
  - bitmask_or_narrow_index: 64-bit mask indexing (bts/bt/shr cl) and u8/u16 index bounds (0xff/0xffff/0x10000)
  - fixed_pool:         Fixed-capacity PoolAllocator::init pools (total_bytes / element_stride)
  - protocol_field_limit: Wire protocol MessageTypeDescription repeated-field maxElementCount & bit quantization

Uses capstone when installed (primary backend); automatically falls back to GNU objdump
(-M intel) when capstone is unavailable.

Usage:
    python3 tools/limits/scan.py <path/to/enshrouded.exe> [--out hits.json] [--summary]
"""
from __future__ import annotations

import argparse
import bisect
from collections import Counter, defaultdict
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
from typing import Any


# ---------------------------------------------------------------------------
# PE image parsing and fast binary pre-indexing (stdlib only)
# ---------------------------------------------------------------------------

class PEBinary:
    """Read-only PE64 image loader with .pdata function table and fast xref index."""

    def __init__(self, path: str | Path):
        self.path = str(path)
        raw = Path(path).read_bytes()
        self.file_size = len(raw)
        self.sha256 = hashlib.sha256(raw).hexdigest()

        pe = struct.unpack_from("<I", raw, 0x3C)[0]
        if raw[pe:pe + 4] != b"PE\0\0":
            raise ValueError(f"Not a PE image: {path}")
        nsec = struct.unpack_from("<H", raw, pe + 6)[0]
        optsz = struct.unpack_from("<H", raw, pe + 20)[0]
        magic = struct.unpack_from("<H", raw, pe + 24)[0]
        if magic != 0x20B:
            raise ValueError(f"Expected PE32+ (64-bit) image, got magic {magic:#x}")
        self.image_base = struct.unpack_from("<Q", raw, pe + 24 + 24)[0]

        self.sections: dict[str, tuple[int, int, int, int]] = {}
        off = pe + 24 + optsz
        max_va = 0
        for _ in range(nsec):
            name = raw[off:off + 8].rstrip(b"\0").decode("latin1")
            vsz, va, rsz, rptr = struct.unpack_from("<IIII", raw, off + 8)
            self.sections[name] = (va, vsz, rptr, rsz)
            max_va = max(max_va, va + max(vsz, rsz))
            off += 40

        self.raw = raw
        self.text_va, self.text_vsz, text_raw, text_rsz = self.sections[".text"]
        self.text = raw[text_raw:text_raw + min(self.text_vsz, text_rsz)]
        self.text_hi = self.text_va + len(self.text)

        self.rdata_va, self.rdata_vsz, rdata_raw, rdata_rsz = self.sections[".rdata"]
        self.rdata = raw[rdata_raw:rdata_raw + min(self.rdata_vsz, rdata_rsz)]
        self.rdata_hi = self.rdata_va + len(self.rdata)

        if ".data" in self.sections:
            self.data_va, self.data_vsz, data_raw, data_rsz = self.sections[".data"]
            self.data = raw[data_raw:data_raw + min(self.data_vsz, data_rsz)]
            self.data_hi = self.data_va + self.data_vsz
        else:
            self.data_va = self.data_vsz = self.data_hi = 0
            self.data = b""

        # Parse .pdata function table (folding chained unwind entries to root function)
        self.func_starts: list[int] = []
        self.funcs: list[tuple[int, int, int]] = []  # (chunk_start, chunk_end, root_start)
        self.func_chunks: dict[int, list[tuple[int, int]]] = defaultdict(list)
        self.func_end_map: dict[int, int] = {}
        self._parse_pdata()

        # Parse imports (IAT slot RVA -> dll!name)
        self.imports = self._parse_imports(pe)

        # Lazily populated caches
        self.lea_xrefs: dict[int, list[int]] = defaultdict(list)
        self.data_rip_xrefs: dict[int, list[int]] = defaultdict(list)
        self.callers_of: dict[int, list[int]] = defaultdict(list)
        self.callees_of: dict[int, set[int]] = defaultdict(set)
        self.fatal_traps: list[int] = []
        self.fatal_trap_funcs: set[int] = set()
        self.func_strings: dict[int, list[tuple[int, str]]] = defaultdict(list)
        self._indexed = False

    def _parse_pdata(self) -> None:
        if ".pdata" not in self.sections:
            return
        _va, vsz, rptr, rsz = self.sections[".pdata"]
        pdata = self.raw[rptr:rptr + min(vsz, rsz)]
        rows: list[tuple[int, int, int]] = []
        for i in range(0, len(pdata) - 11, 12):
            s, e, u = struct.unpack_from("<III", pdata, i)
            if s == 0 and e == 0:
                break
            if e > s:
                rows.append((s, e, u))

        by_begin = {r[0]: r for r in rows}

        def parent(u: int) -> tuple[int, int, int] | None:
            if u & 1:
                b = self.read_bytes(u & ~1, 12)
                return struct.unpack("<III", b) if len(b) == 12 else None
            hdr = self.read_bytes(u, 4)
            if len(hdr) < 4:
                return None
            flags = hdr[0] >> 3
            if flags & 4:
                cnt = hdr[2]
                o = u + 4 + ((cnt + 1) & ~1) * 2
                b = self.read_bytes(o, 12)
                return struct.unpack("<III", b) if len(b) == 12 else None
            return None

        resolved: list[tuple[int, int, int]] = []
        for s, e, u in rows:
            root = (s, e, u)
            for _ in range(16):
                p = parent(root[2])
                if p is None or p[0] == root[0]:
                    break
                root = by_begin.get(p[0], p)
            rstart = root[0]
            resolved.append((s, e, rstart))
            self.func_chunks[rstart].append((s, e))
            if rstart not in self.func_end_map or e > self.func_end_map[rstart]:
                self.func_end_map[rstart] = e

        resolved.sort()
        for s, e, rstart in resolved:
            self.func_starts.append(s)
            self.funcs.append((s, e, rstart))
        for rstart in self.func_chunks:
            self.func_chunks[rstart].sort()

    def rva_to_file_off(self, rva: int) -> int | None:
        for _name, (va, vsz, rptr, rsz) in self.sections.items():
            if va <= rva < va + min(vsz, rsz):
                return rptr + (rva - va)
        return None

    def _parse_imports(self, pe: int) -> dict[int, str]:
        opt = pe + 24
        imp_va, _imp_sz = struct.unpack_from("<II", self.raw, opt + 112 + 8)
        out: dict[int, str] = {}
        if not imp_va:
            return out
        off = self.rva_to_file_off(imp_va)
        if off is None:
            return out
        while off + 20 <= len(self.raw):
            oft, _ts, _fw, name_rva, ft_rva = struct.unpack_from("<IIIII", self.raw, off)
            if not (oft or name_rva or ft_rva):
                break
            dll = self.read_cstr_raw(name_rva) or "?"
            dll = dll.lower()
            src_rva = oft or ft_rva
            src_off = self.rva_to_file_off(src_rva)
            if src_off is not None:
                i = 0
                while src_off + i * 8 + 8 <= len(self.raw):
                    t = struct.unpack_from("<Q", self.raw, src_off + i * 8)[0]
                    if t == 0:
                        break
                    if t & (1 << 63):
                        sym = f"#{t & 0xFFFF}"
                    else:
                        sym = self.read_cstr_raw((t & 0xFFFFFFFF) + 2) or "?"
                    out[ft_rva + i * 8] = f"{dll}!{sym}"
                    i += 1
            off += 20
        return out

    def is_code(self, rva: int) -> bool:
        return self.text_va <= rva < self.text_hi

    def is_rdata(self, rva: int) -> bool:
        return self.rdata_va <= rva < self.rdata_hi

    def is_data(self, rva: int) -> bool:
        return self.data_va <= rva < self.data_hi

    def func_of(self, rva: int) -> tuple[int, int] | None:
        i = bisect.bisect_right(self.func_starts, rva) - 1
        if i >= 0:
            s, e, rstart = self.funcs[i]
            if s <= rva < e:
                return (rstart, self.func_end_map.get(rstart, e))
        return None

    def chunk_of(self, rva: int) -> tuple[int, int] | None:
        i = bisect.bisect_right(self.func_starts, rva) - 1
        if i >= 0:
            s, e, _ = self.funcs[i]
            if s <= rva < e:
                return (s, e)
        return None

    def func_start(self, rva: int) -> int | None:
        f = self.func_of(rva)
        return f[0] if f else None

    def read_bytes(self, rva: int, length: int) -> bytes:
        if self.text_va <= rva and rva + length <= self.text_hi:
            o = rva - self.text_va
            return self.text[o:o + length]
        if self.rdata_va <= rva and rva + length <= self.rdata_hi:
            o = rva - self.rdata_va
            return self.rdata[o:o + length]
        fo = self.rva_to_file_off(rva)
        if fo is None or fo + length > len(self.raw):
            return b""
        return self.raw[fo:fo + length]

    def read_u32(self, rva: int) -> int | None:
        b = self.read_bytes(rva, 4)
        return struct.unpack("<I", b)[0] if len(b) == 4 else None

    def read_u64(self, rva: int) -> int | None:
        b = self.read_bytes(rva, 8)
        return struct.unpack("<Q", b)[0] if len(b) == 8 else None

    def read_cstr_raw(self, rva: int, max_len: int = 240) -> str | None:
        fo = self.rva_to_file_off(rva)
        if fo is None:
            return None
        end = self.raw.find(b"\0", fo, min(len(self.raw), fo + max_len))
        if end <= fo:
            return None
        chunk = self.raw[fo:end]
        if all(32 <= c < 127 or c in (9, 10, 13) for c in chunk):
            return chunk.decode("ascii")
        return None

    def read_rdata_str(self, rva: int, max_len: int = 240) -> str | None:
        if not (self.rdata_va <= rva < self.rdata_hi):
            return None
        o = rva - self.rdata_va
        end = self.rdata.find(b"\0", o, min(len(self.rdata), o + max_len))
        if end <= o:
            return None
        chunk = self.rdata[o:end]
        if len(chunk) >= 2 and all(32 <= c < 127 or c in (9, 10, 13) for c in chunk):
            return chunk.decode("ascii")
        return None

    def find_rdata_str(self, needle: bytes) -> int | None:
        i = self.rdata.find(needle)
        return self.rdata_va + i if i >= 0 else None

    def build_index(self) -> None:
        """One-pass fast byte index of RIP-relative xrefs, direct calls, and 0x2a traps."""
        if self._indexed:
            return
        text = self.text
        tva = self.text_va
        tlen = len(text)
        r_lo, r_hi = self.rdata_va, self.rdata_hi
        d_lo, d_hi = self.data_va, self.data_hi
        func_starts_set = set(self.func_starts)

        # 1. All mov dword ptr [rax], 0x2a traps (c7 00 2a 00 00 00)
        pos = 0
        trap_pat = b"\xc7\x00\x2a\x00\x00\x00"
        while True:
            i = text.find(trap_pat, pos)
            if i < 0:
                break
            pos = i + 1
            rva = tva + i
            self.fatal_traps.append(rva)
            fs = self.func_start(rva)
            if fs is not None:
                self.fatal_trap_funcs.add(fs)

        # 2. All LEA reg, [rip + disp32] (opcode 0x8d, ModRM & 0xc7 == 0x05)
        pos = 0
        while True:
            i = text.find(b"\x8d", pos)
            if i < 0 or i + 6 > tlen:
                break
            pos = i + 1
            if i > 0 and (text[i - 1] & 0xF0) == 0x40 and (text[i + 1] & 0xC7) == 0x05:
                disp = struct.unpack_from("<i", text, i + 2)[0]
                tgt = tva + i + 6 + disp
                insn_rva = tva + i - 1
                if r_lo <= tgt < r_hi:
                    self.lea_xrefs[tgt].append(insn_rva)
                elif d_lo <= tgt < d_hi:
                    self.data_rip_xrefs[tgt].append(insn_rva)

        # 3. Direct E8 calls to known .pdata function starts
        pos = 0
        while True:
            i = text.find(b"\xe8", pos)
            if i < 0 or i + 5 > tlen:
                break
            pos = i + 1
            rel = struct.unpack_from("<i", text, i + 1)[0]
            tgt = tva + i + 5 + rel
            if tgt in func_starts_set:
                call_rva = tva + i
                self.callers_of[tgt].append(call_rva)
                fs = self.func_start(call_rva)
                if fs is not None:
                    self.callees_of[fs].add(tgt)

        # 4. Populate per-function string map for fast area classification
        for str_rva, sites in self.lea_xrefs.items():
            s = self.read_rdata_str(str_rva, 160)
            if s and len(s) >= 3:
                for site in sites:
                    fs = self.func_start(site)
                    if fs is not None:
                        self.func_strings[fs].append((str_rva, s))

        self._indexed = True


# ---------------------------------------------------------------------------
# Disassembly abstraction: capstone primary, batched objdump fallback
# ---------------------------------------------------------------------------

Insn = tuple[int, int, str, str]  # (rva, size, mnemonic, op_str)

_OBJDUMP_LINE_RE = re.compile(r"^\s*([0-9a-f]+):\s+([a-z0-9_.]+)(?:\s+(.*))?$")
_RIP_REL_RE = re.compile(r"\[rip([+-])0x([0-9a-f]+)\]", re.I)


class Disassembler:
    """Disassembles code windows using capstone (preferred) or batched objdump."""

    def __init__(self, pe: PEBinary, backend: str = "auto"):
        self.pe = pe
        self.backend_name = self._choose_backend(backend)
        self._cs = None
        if self.backend_name == "capstone":
            import capstone  # type: ignore
            self._cs = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
            self._cs.skipdata = True

    @staticmethod
    def _choose_backend(backend: str) -> str:
        if backend == "capstone":
            import capstone  # noqa: F401
            return "capstone"
        if backend == "objdump":
            if not shutil.which("objdump"):
                raise RuntimeError("objdump requested but not found on PATH")
            return "objdump"
        # auto
        try:
            import capstone  # noqa: F401
            return "capstone"
        except ImportError:
            if shutil.which("objdump"):
                return "objdump"
            raise RuntimeError("Neither python 'capstone' nor 'objdump' is available")

    def disasm_ranges(self, ranges: list[tuple[int, int]]) -> dict[tuple[int, int], list[Insn]]:
        """Disassemble a batch of (start_rva, end_rva) windows efficiently."""
        # Deduplicate and clamp to .text
        clean: list[tuple[int, int]] = []
        seen: set[tuple[int, int]] = set()
        for lo, hi in ranges:
            lo = max(lo, self.pe.text_va)
            hi = min(hi, self.pe.text_hi)
            if hi <= lo:
                continue
            key = (lo, hi)
            if key not in seen:
                seen.add(key)
                clean.append(key)

        if not clean:
            return {}

        if self.backend_name == "capstone":
            return self._disasm_capstone(clean)
        return self._disasm_objdump_batched(clean)

    def _disasm_capstone(self, ranges: list[tuple[int, int]]) -> dict[tuple[int, int], list[Insn]]:
        out: dict[tuple[int, int], list[Insn]] = {}
        cs = self._cs
        assert cs is not None
        tva = self.pe.text_va
        text = self.pe.text
        for lo, hi in ranges:
            code = text[lo - tva:hi - tva]
            insns: list[Insn] = []
            for ins in cs.disasm(code, lo):
                insns.append((ins.address, ins.size, ins.mnemonic.lower(), ins.op_str.lower()))
            out[(lo, hi)] = insns
        return out

    def _disasm_objdump_batched(self, ranges: list[tuple[int, int]]) -> dict[tuple[int, int], list[Insn]]:
        """Concatenate all code slices with 16-byte INT3 separators into one objdump run."""
        tva = self.pe.text_va
        text = self.pe.text
        pad = b"\xcc" * 16

        # Build blob and offset table
        chunks: list[bytes] = []
        meta: list[tuple[int, int, int, int]] = []  # (blob_lo, blob_hi, rva_lo, rva_hi)
        cur = 0
        for lo, hi in ranges:
            code = text[lo - tva:hi - tva]
            chunks.append(code)
            chunks.append(pad)
            meta.append((cur, cur + len(code), lo, hi))
            cur += len(code) + len(pad)

        blob = b"".join(chunks)
        with tempfile.NamedTemporaryFile(suffix=".bin", delete=True) as tf:
            tf.write(blob)
            tf.flush()
            proc = subprocess.run(
                [
                    "objdump", "-D", "-b", "binary", "-m", "i386:x86-64",
                    "-M", "intel", "--no-show-raw-insn", tf.name,
                ],
                stdout=subprocess.PIPE,
                stderr=subprocess.DEVNULL,
                text=True,
                check=True,
            )

        out: dict[tuple[int, int], list[Insn]] = {(lo, hi): [] for _, _, lo, hi in meta}
        # Walk lines in ascending blob-offset order alongside meta index
        mi = 0
        nmeta = len(meta)
        raw_per_range: dict[tuple[int, int], list[tuple[int, str, str]]] = {
            (lo, hi): [] for _, _, lo, hi in meta
        }

        for line in proc.stdout.splitlines():
            m = _OBJDUMP_LINE_RE.match(line)
            if not m:
                continue
            off = int(m.group(1), 16)
            while mi < nmeta and off >= meta[mi][1]:
                mi += 1
            if mi >= nmeta:
                break
            b_lo, b_hi, rva_lo, rva_hi = meta[mi]
            if off < b_lo:
                continue
            mnem = m.group(2).lower()
            ops = (m.group(3) or "").strip()
            # Strip trailing "# 0x..." comments from objdump
            hash_pos = ops.find("#")
            if hash_pos >= 0:
                ops = ops[:hash_pos].strip()
            ops = ops.lower()
            # Normalize hex branches in objdump: `call 0x...` / `jcc 0x...` are blob-relative!
            rva = rva_lo + (off - b_lo)
            if mnem in ("call", "jmp") or mnem.startswith("j"):
                if ops.startswith("0x"):
                    try:
                        tgt_blob = int(ops, 16)
                        tgt_rva = rva_lo + (tgt_blob - b_lo)
                        ops = hex(tgt_rva)
                    except ValueError:
                        pass
            raw_per_range[(rva_lo, rva_hi)].append((rva, mnem, ops))

        # Compute instruction sizes from consecutive RVAs
        for key, items in raw_per_range.items():
            lo, hi = key
            insns: list[Insn] = []
            for idx, (rva, mnem, ops) in enumerate(items):
                nxt = items[idx + 1][0] if idx + 1 < len(items) else hi
                sz = max(1, nxt - rva)
                insns.append((rva, sz, mnem, ops))
            out[key] = insns

        return out


# ---------------------------------------------------------------------------
# Operand & register helpers
# ---------------------------------------------------------------------------

_IMM_RE = re.compile(r"(?<![a-z0-9_])0x([0-9a-f]+)\b|(?<![a-z0-9_x])(\d+)\b")
_LEA_MEM_RE = re.compile(r"\[([a-z0-9]+)\+0x([0-9a-f]+)\]")
_REG_CANON = {
    "al": "rax", "ax": "rax", "eax": "rax", "rax": "rax",
    "bl": "rbx", "bx": "rbx", "ebx": "rbx", "rbx": "rbx",
    "cl": "rcx", "cx": "rcx", "ecx": "rcx", "rcx": "rcx",
    "dl": "rdx", "dx": "rdx", "edx": "rdx", "rdx": "rdx",
    "sil": "rsi", "si": "rsi", "esi": "rsi", "rsi": "rsi",
    "dil": "rdi", "di": "rdi", "edi": "rdi", "rdi": "rdi",
    "bpl": "rbp", "bp": "rbp", "ebp": "rbp", "rbp": "rbp",
    "r8b": "r8", "r8w": "r8", "r8d": "r8", "r8": "r8",
    "r9b": "r9", "r9w": "r9", "r9d": "r9", "r9": "r9",
    "r10b": "r10", "r10w": "r10", "r10d": "r10", "r10": "r10",
    "r11b": "r11", "r11w": "r11", "r11d": "r11", "r11": "r11",
    "r12b": "r12", "r12w": "r12", "r12d": "r12", "r12": "r12",
    "r13b": "r13", "r13w": "r13", "r13d": "r13", "r13": "r13",
    "r14b": "r14", "r14w": "r14", "r14d": "r14", "r14": "r14",
    "r15b": "r15", "r15w": "r15", "r15d": "r15", "r15": "r15",
}


def parse_imm(token: str) -> int | None:
    t = token.strip()
    if t.startswith("0x") or t.startswith("-0x"):
        try:
            return int(t, 16)
        except ValueError:
            return None
    if t.isdigit() or (t.startswith("-") and t[1:].isdigit()):
        return int(t, 10)
    return None


def rip_target(insn: Insn) -> int | None:
    rva, sz, _mnem, ops = insn
    m = _RIP_REL_RE.search(ops.replace(" ", ""))
    if not m:
        return None
    sign = 1 if m.group(1) == "+" else -1
    disp = int(m.group(2), 16)
    return rva + sz + sign * disp


def track_regs_before(insns: list[Insn], stop_rva: int, pe: PEBinary) -> dict[str, Any]:
    """Lightweight backwards-to-forwards register value tracker over a short window before stop_rva."""
    regs: dict[str, Any] = {}
    stack_imm: dict[str, int] = {}
    stack_str: dict[str, str] = {}
    last_lea_offset: dict[str, tuple[str, int]] = {}

    for ins in insns:
        rva, sz, mnem, ops = ins
        if rva >= stop_rva:
            break
        parts = [p.strip() for p in ops.split(",")]
        if mnem == "xor" and len(parts) == 2 and parts[0] == parts[1]:
            c = _REG_CANON.get(parts[0])
            if c:
                regs[c] = 0
            continue
        if mnem in ("mov", "movabs", "movzx", "movsx", "movsxd") and len(parts) == 2:
            dst, src = parts
            cd = _REG_CANON.get(dst)
            cs = _REG_CANON.get(src)
            imm = parse_imm(src)
            if cd is not None:
                if imm is not None:
                    regs[cd] = imm
                elif cs is not None and cs in regs:
                    regs[cd] = regs[cs]
                else:
                    regs.pop(cd, None)
            elif "rsp" in dst or "rbp" in dst:
                slot = dst.split("[", 1)[-1].rstrip("]")
                if imm is not None:
                    stack_imm[slot] = imm
                elif cs is not None and cs in regs:
                    if isinstance(regs[cs], int):
                        stack_imm[slot] = regs[cs]
                    elif isinstance(regs[cs], str):
                        stack_str[slot] = regs[cs]
            continue
        if mnem == "lea" and len(parts) == 2:
            dst, src = parts
            cd = _REG_CANON.get(dst)
            tgt = rip_target(ins)
            if cd is not None:
                if tgt is not None:
                    s = pe.read_rdata_str(tgt)
                    if s is not None:
                        regs[cd] = s
                    else:
                        regs[cd] = ("rip", tgt)
                else:
                    m = _LEA_MEM_RE.search(src.replace(" ", ""))
                    if m:
                        base_r = m.group(1)
                        off = int(m.group(2), 16)
                        last_lea_offset[cd] = (base_r, off)
                        slot = f"{base_r}+0x{off:x}"
                        if slot in stack_imm:
                            regs[cd] = ("stack_imm", stack_imm[slot])
                        elif slot in stack_str:
                            regs[cd] = stack_str[slot]
                        else:
                            regs.pop(cd, None)
            continue
        if mnem == "call":
            # Reset caller-saved volatile registers across prior calls
            for vr in ("rax", "rcx", "rdx", "r8", "r9", "r10", "r11"):
                regs.pop(vr, None)
    return {
        "regs": regs,
        "stack_imm": stack_imm,
        "stack_str": stack_str,
        "lea_offset": last_lea_offset,
    }


# ---------------------------------------------------------------------------
# Area classification from nearby strings
# ---------------------------------------------------------------------------

AREA_RULES: list[tuple[str, re.Pattern[str]]] = [
    ("textures", re.compile(r"(?i)(texture|streamed texture|mip|texel|shape|atlas|tiling|dxt|bc[1-7]|sampler)")),
    ("vfx", re.compile(r"(?i)(\bvfx\b|particle|fxpool|fxcontroller|emitter|trail|breadcrumb|decal)")),
    ("materials", re.compile(r"(?i)(material_loader|rfxmaterial|rendermaterial|pbr|shader|pipeline_stream|gpc|surface)")),
    ("models", re.compile(r"(?i)(model_loader|rendermodel|skin matrix|foliage|card cluster|meshlet|skeleton|lod|hierarchy|sdf)")),
    ("animation", re.compile(r"(?i)(animation|animgraph|retarget|ragdoll|pose|bone|joint|ik|locomotion|sequence)")),
    ("sounds", re.compile(r"(?i)(sound|audio|fmod|wwise|voice|bank|reverb|mixer|sample|music|acoustic)")),
    ("lights_fog", re.compile(r"(?i)(light|shadow|volumetric_fog|fog_query|sky|gi\b|global illum|probe|sun|ambient|exposure|cloud)")),
    ("terrain_building", re.compile(r"(?i)(voxel|terrain|building|blueprint|waterflow|waterdata|terraforming|heightmap|chunk|snapping|factory|altar|flame|overgrowth|decay)")),
    ("characters_equipment", re.compile(r"(?i)(character|customization|barber|preset|appearance|equipment|vanity|hair|beard|skin|npc|villager|roster|summon|creature|pet|mount|tame|spawner|spawn)")),
    ("map_markers", re.compile(r"(?i)(worldmap|mapmarker|map_marker|waypoint|compass|minimap|fogofwar|map scale|zoom)")),
    ("inventory", re.compile(r"(?i)(inventory|backpack|chest|storage|craft|recipe|workshop|station|item_?slot|hotbar|loot|split|stack|commerce|trader)")),
    ("ui_fonts", re.compile(r"(?i)(ui_renderer|gameui|\bui\b|font|glyph|ttf|widget|layout|scroll|tooltip|hud|menu|dialog|popup|cursor|\bloca\b|locapool|string buffer|chat|notice)")),
    ("input", re.compile(r"(?i)(input|gamepad|controller|keyboard|mouse|xinput|keybind|actionmap|rumble|hotkey)")),
    ("network", re.compile(r"(?i)(session|network|packet|replication|proxy|channel|socket|peer|online|keenonline|clientproxy|serverproxy|fileserver|steam|lobby)")),
    ("saves_settings", re.compile(r"(?i)(save2|serversave|savegame|settings|options|profile|user_settings|world_settings|config|screenshot|compression)")),
    ("registries_ecs", re.compile(r"(?i)(\bkfc\b|registry|resource|ecs|entitystorage|archetype|component|impact|reflection|typecollection|tasklist|tempallocator|tlsf|physics|jolt|collider|quadtree)")),
    ("gpu_render", re.compile(r"(?i)(render_system|render_memory|vulkan|gfxvulkan|gpu|counter pool|valuepool|descriptor|rendergraph|radix_sort|culling|swapchain|commandbuffer|staging|frameallocator)")),
]


def classify_area(pe: PEBinary, func_rva: int | None, extra_texts: list[str] | None = None) -> str:
    texts: list[str] = []
    if extra_texts:
        texts.extend(extra_texts)
    if func_rva is not None:
        for _, s in pe.func_strings.get(func_rva, []):
            texts.append(s)
        # Also peek one hop at callers' strings if function itself has none
        if not texts:
            for call_rva in pe.callers_of.get(func_rva, [])[:4]:
                cfs = pe.func_start(call_rva)
                if cfs is not None:
                    for _, s in pe.func_strings.get(cfs, [])[:8]:
                        texts.append(s)
    blob = " | ".join(texts)
    if not blob:
        return "unknown"
    for area, rx in AREA_RULES:
        if rx.search(blob):
            return area
    return "unknown"


# ---------------------------------------------------------------------------
# String filters for error_string_limit
# ---------------------------------------------------------------------------

LIMIT_STRING_RE = re.compile(
    r"(?i)("
    r"too many|to many|"
    r"out of (?:memory|elements|bounds|range|nodes|tiles|slots|space|room|vfx|foliage|skin|density|model|indices|vertices|handles|descriptors|buffers)|"
    r"is out of memory|"
    r"(?:is |are )?full\b|"
    r"capacity exceeded|exceeded.*(?:capacity|limit|size|max)|"
    r"exceeds maximum|exceeds max|"
    r"\boverflow\b|"
    r"limit .* reached|max .* limit|max .* count|"
    r"not enough capacity|not enough memory|"
    r"no allocator set|allocator not set|no change function registered|"
    r"cannot allocate|can not allocate|failed to allocate|failed create|could not allocate|could not create|"
    r"cannot insert|can not cache|"
    r"corrupted .* handle|"
    r"dropping |discarded |memory will be leaked|"
    r"budget exhausted|stack overflow|trigger overflow|"
    r"max allowed|maximum allowed"
    r")"
)

THIRD_PARTY_NOISE_RE = re.compile(
    r"(?i)("
    r"openssl|x509|asn1|pkcs|schannel|aws-sigv4|sec_e_|"
    r"curl|http/|https://|doh to override|redirects|content-length|hostname|"
    r"modules\\third_party\\|third_party/|thirdparty/|"
    r"sqlite|protobuf|freetype|harfbuzz|libpng|zlib|"
    r"too many open files|too many links|too many symbolic link|too many references|too many users|"
    r"too many length or distance symbols|image width exceeds user limit|image height exceeds user limit|"
    r"process limit reached|out of file descriptors|bind\(\) failed|connection pool is full|"
    r"argument out of domain|result out of range|arithmetic overflow|"
    r"disk full or allocation exceeded|maximum file size exceeded|uploaded unaligned|"
    r"no more connections allowed|the max connection limit|operation timed out|hard timeout|soft timeout"
    r")"
)


# ---------------------------------------------------------------------------
# Engine auto-discovery and detectors
# ---------------------------------------------------------------------------

class LimitScanner:
    def __init__(
        self,
        pe: PEBinary,
        disasm: Disassembler,
        include_third_party: bool = False,
        include_growable: bool = False,
        sigdb_symbols: dict[int, list[str]] | None = None,
    ):
        self.pe = pe
        self.disasm = disasm
        self.include_third_party = include_third_party
        self.include_growable = include_growable
        self.sigdb_symbols = sigdb_symbols or {}

        # Discovered engine anchor addresses
        self.anchors: dict[str, Any] = {}
        self.hits: list[dict[str, Any]] = []

    def discover_anchors(self) -> None:
        pe = self.pe
        pe.build_index()

        # Core container error strings
        def find_str(s: str) -> int | None:
            return pe.find_rdata_str(s.encode("ascii") + b"\0")

        self.anchors["str_small_dyn_arr"] = find_str("SmallDynamicArray is out of elements %,u")
        self.anchors["str_small_arr"] = find_str("SmallArray is too small")
        self.anchors["str_static_queue"] = find_str("StaticQueue is full %,u")
        self.anchors["str_base_dyn_no_alloc"] = find_str("No allocator set in BaseDynamicArray")
        self.anchors["str_base_dyn_oom"] = find_str("Out of memory in BaseDynamicArray")
        self.anchors["str_slice_no_change"] = find_str(
            "Cannot increase slice capacity %'u to %'u: no change function registered!"
        )
        self.anchors["str_array_no_alloc"] = find_str("No allocator set in Array")
        self.anchors["str_bitarr_no_alloc"] = find_str("Allocator not set in BitArray")
        self.anchors["str_set_oom"] = find_str("Set is out of memory")
        self.anchors["str_tlsf_create_err"] = find_str("[tlsf] Could not create new TLSF allocator!")
        self.anchors["str_freelist_oom"] = find_str("[FreeListRangeAllocator] Out of memory")
        self.anchors["str_temp_alloc_oom"] = find_str("TempAllocator: Out of memory trying to allocate %u bytes")
        self.anchors["str_map_marker_fail"] = find_str("[map_marker] Failed to create map marker registry")
        self.anchors["str_packet_alloc_oom"] = find_str(
            "[online] Could not create OnlinePacketAllocator, because of out of memory."
        )

        # Auto-discover PoolAllocator::init (called by both MapMarkerRegistry & OnlinePacketAllocator
        # constructors with > 40 callers across the binary).
        pool_init_fn: int | None = None
        seed_fns: list[int] = []
        for ak in ("str_map_marker_fail", "str_packet_alloc_oom"):
            sr = self.anchors.get(ak)
            if sr is not None:
                for site in pe.lea_xrefs.get(sr, []):
                    fs = pe.func_start(site)
                    if fs is not None and fs not in seed_fns:
                        seed_fns.append(fs)
        if len(seed_fns) >= 2:
            shared = set(pe.callees_of.get(seed_fns[0], ()))
            for sf in seed_fns[1:]:
                shared &= set(pe.callees_of.get(sf, ()))
            # PoolAllocator::init has dozens of callers and a modest body (~0x80..0x200 B),
            # distinct from logging/allocation helpers by not containing vtable [rax+8] or GameLog.
            cands = [
                c for c in shared
                if len(pe.callers_of.get(c, ())) >= 25
                and 0x50 <= (pe.func_end_map.get(c, c) - c) <= 0x260
            ]
            # Pick the callee called right after a mov r8d, 0xc0 in MapMarkerRegistry ctor
            if cands:
                mm_fn = seed_fns[0]
                mm_end = pe.func_end_map.get(mm_fn, mm_fn + 0x300)
                mm_dis = self.disasm.disasm_ranges([(mm_fn, mm_end)]).get((mm_fn, mm_end), [])
                for idx, (a, _sz, m, o) in enumerate(mm_dis):
                    if m == "call" and o.startswith("0x"):
                        try:
                            tgt = int(o.split()[0], 16) & 0xFFFFFFFFFFFFFFFF
                            if tgt >= (1 << 40):
                                tgt &= 0xFFFFFFFF
                            elif tgt >= pe.image_base:
                                tgt -= pe.image_base
                        except ValueError:
                            continue
                        if tgt in cands:
                            win = mm_dis[max(0, idx - 8):idx]
                            if any(w[2] == "mov" and w[3].replace(" ", "") in ("r8d,0xc0", "r8,0xc0") for w in win):
                                pool_init_fn = tgt
                                break
        self.anchors["pool_alloc_init"] = pool_init_fn

        # 1. Discover TlsfAllocator core creators and thin wrappers
        tlsf_core: set[int] = set()
        s_tlsf = self.anchors["str_tlsf_create_err"]
        if s_tlsf is not None:
            for site in pe.lea_xrefs.get(s_tlsf, []):
                fs = pe.func_start(site)
                if fs is not None:
                    tlsf_core.add(fs)
        tlsf_wrappers: set[int] = set()
        for core in tlsf_core:
            for call_rva in pe.callers_of.get(core, []):
                f = pe.func_of(call_rva)
                if f is not None and (f[1] - f[0]) <= 0x140:
                    tlsf_wrappers.add(f[0])
        self.anchors["tlsf_core"] = sorted(tlsf_core)
        self.anchors["tlsf_wrappers"] = sorted(tlsf_wrappers)

        # 2. Discover HashMap/HashSet::create functions via bitset-clear mask 0x1ffffffffffffff8
        #    AND ("No allocator set in Array" OR calling BitArray::create)
        mask_pat = b"\xf8\xff\xff\xff\xff\xff\xff\x1f"
        mask_funcs: set[int] = set()
        pos = 0
        while True:
            i = pe.text.find(mask_pat, pos)
            if i < 0:
                break
            pos = i + 1
            fs = pe.func_start(pe.text_va + i)
            if fs is not None:
                mask_funcs.add(fs)

        array_no_alloc_funcs: set[int] = set()
        if self.anchors["str_array_no_alloc"] is not None:
            for site in pe.lea_xrefs.get(self.anchors["str_array_no_alloc"], []):
                fs = pe.func_start(site)
                if fs is not None:
                    array_no_alloc_funcs.add(fs)

        # Find BitArray::create: the most-called callee of (mask_funcs & array_no_alloc_funcs)
        # that isn't memset/free/alloc
        cand_map_create = mask_funcs & array_no_alloc_funcs
        callee_freq: Counter[int] = Counter()
        for fn in cand_map_create:
            for cal in pe.callees_of.get(fn, ()):
                callee_freq[cal] += 1

        # Identify keen::allocate and keen::free from BaseDynamicArray::changeCapacity functions
        bda_funcs: set[int] = set()
        if self.anchors["str_base_dyn_no_alloc"] is not None:
            for site in pe.lea_xrefs.get(self.anchors["str_base_dyn_no_alloc"], []):
                fs = pe.func_start(site)
                if fs is not None:
                    bda_funcs.add(fs)
        bda_callees: Counter[int] = Counter()
        for fn in bda_funcs:
            for cal in pe.callees_of.get(fn, ()):
                bda_callees[cal] += 1

        # Functions called inside nearly every HashMap::create AND BaseDynamicArray::changeCapacity
        # are keen::allocate / keen::free / FatalLog / FatalExit.
        common_alloc_free = [fn for fn, c in bda_callees.most_common(12) if c >= max(10, len(bda_funcs) // 5)]
        # Classify among common_alloc_free: alloc helpers have vtable call [rax+8], free has [rax+0x10]
        alloc_helpers: list[int] = []
        free_helpers: list[int] = []
        helper_ranges = []
        for fn in common_alloc_free:
            end = pe.func_end_map.get(fn, fn + 0x80)
            if end - fn <= 0x120:
                helper_ranges.append((fn, end))
        # Also include top map callees that might be alloc helpers (e.g., mode-0 vs mode-4 allocate)
        for fn, c in callee_freq.most_common(12):
            end = pe.func_end_map.get(fn, fn + 0x80)
            if c >= max(10, len(cand_map_create) // 5) and (end - fn) <= 0x160:
                helper_ranges.append((fn, end))
        h_dis = self.disasm.disasm_ranges(helper_ranges)
        bitarray_create_funcs: set[int] = set()
        for (lo, hi), insns in h_dis.items():
            txt = " ; ".join(f"{m} {o}" for _, _, m, o in insns)
            if "+0x8]" in txt and ("call" in txt) and ("+0x10]" not in txt):
                if lo not in alloc_helpers:
                    alloc_helpers.append(lo)
            elif "+0x10]" in txt and ("+0x8]" not in txt):
                if lo not in free_helpers:
                    free_helpers.append(lo)
            # BitArray::create references str_bitarr_no_alloc or calls alloc/free with shr 3 / add 0x3f
            if self.anchors["str_bitarr_no_alloc"] is not None:
                for ins in insns:
                    if rip_target(ins) == self.anchors["str_bitarr_no_alloc"]:
                        bitarray_create_funcs.add(lo)

        # Also catch BitArray::create directly via str_bitarr_no_alloc xrefs
        if self.anchors["str_bitarr_no_alloc"] is not None:
            for site in pe.lea_xrefs.get(self.anchors["str_bitarr_no_alloc"], []):
                fs = pe.func_start(site)
                if fs is not None and len(pe.callers_of.get(fs, [])) >= 20:
                    bitarray_create_funcs.add(fs)

        # Expand HashMap/HashSet::create to any mask_func that either references str_array_no_alloc
        # OR calls BitArray::create and has size <= 0x350
        map_create_funcs: set[int] = set(cand_map_create)
        for fn in mask_funcs:
            end = pe.func_end_map.get(fn, fn)
            if end - fn <= 0x380 and (pe.callees_of.get(fn, set()) & bitarray_create_funcs):
                map_create_funcs.add(fn)

        # Also detect secondary keen::allocate helpers (small functions calling [reg+8] vtable slot)
        # called from map_create_funcs
        self.anchors["alloc_helpers"] = sorted(alloc_helpers)
        self.anchors["free_helpers"] = sorted(free_helpers)
        self.anchors["bitarray_create"] = sorted(bitarray_create_funcs)
        self.anchors["map_create_funcs"] = sorted(map_create_funcs)
        self.anchors["bda_change_cap_count"] = len(bda_funcs)

    def add_hit(
        self,
        address: int,
        constant: int | None,
        kind: str,
        evidence: dict[str, Any],
        severity_hint: str = "unknown",
        extra_area_texts: list[str] | None = None,
    ) -> None:
        f = self.pe.func_of(address)
        func_rva = f[0] if f else None
        func_end = f[1] if f else None
        area = classify_area(self.pe, func_rva, extra_area_texts)
        rec: dict[str, Any] = {
            "address": f"0x{address:x}",
            "function": f"0x{func_rva:x}" if func_rva is not None else None,
            "function_end": f"0x{func_end:x}" if func_end is not None else None,
            "constant": constant,
            "kind": kind,
            "severity_hint": severity_hint,
            "area_hint": area,
            "evidence": evidence,
        }
        if self.sigdb_symbols:
            names = list(self.sigdb_symbols.get(address, []))
            if func_rva is not None:
                for n in self.sigdb_symbols.get(func_rva, []):
                    if n not in names:
                        names.append(n)
            if names:
                rec["sigdb_symbols"] = names
        self.hits.append(rec)

    # ------------------------------------------------------------------
    # Detector 1: Named fixed-size TLSF memory heaps
    # ------------------------------------------------------------------
    def scan_tlsf_heaps(self) -> None:
        pe = self.pe
        targets = set(self.anchors["tlsf_wrappers"]) | set(self.anchors["tlsf_core"])
        # Exclude internal wrapper-to-core calls inside the wrappers themselves
        wrappers_set = set(self.anchors["tlsf_wrappers"])
        sites: list[tuple[int, int]] = []
        for tgt in sorted(targets):
            for call_rva in pe.callers_of.get(tgt, []):
                fs = pe.func_start(call_rva)
                if fs in wrappers_set:
                    continue
                sites.append((call_rva, tgt))

        ranges = [(max(pe.func_start(c) or c - 0x80, c - 0x90), c + 0x10) for c, _ in sites]
        dis = self.disasm.disasm_ranges(ranges)

        for (call_rva, tgt), rng in zip(sites, ranges):
            insns = dis.get(rng, [])
            st = track_regs_before(insns, call_rva, pe)
            regs = st["regs"]
            # Wrapper 0x8c5060(this=rcx, parent=rdx, size=r8, flags=r9b, name=[rsp+0x20])
            # Wrapper 0x8c50f0(this=rcx, span=rdx, flags=r8b, name=r9)
            size = regs.get("r8") if isinstance(regs.get("r8"), int) else None
            flags = regs.get("r9") if isinstance(regs.get("r9"), int) else None
            name: str | None = None
            # Find closest printable string referenced before call
            strs_near: list[tuple[int, str]] = []
            for ins in insns:
                if ins[0] >= call_rva:
                    break
                t = rip_target(ins)
                if t is not None:
                    s = pe.read_rdata_str(t, 96)
                    if s and len(s) >= 2:
                        strs_near.append((ins[0], s))
            if strs_near:
                name = strs_near[-1][1]
            # For span-based wrapper (r9 = name span or flags in r8), size may be stored in a stack span
            if size is None or size < 0x100:
                # Look for large immediates (heap sizes >= 4 KiB) in the 24 instructions before call
                big_imms = []
                for ins in insns:
                    if ins[0] >= call_rva:
                        break
                    if ins[2] in ("mov", "movabs", "lea"):
                        parts = ins[3].split(",")
                        if len(parts) == 2:
                            imm = parse_imm(parts[1])
                            if imm is not None and imm >= 0x1000:
                                big_imms.append((ins[0], imm, f"{ins[2]} {ins[3]}"))
                if big_imms:
                    size = big_imms[-1][1]
                # If r8 was actually small flags (<= 0xff) on the span overload:
                if isinstance(regs.get("r8"), int) and regs["r8"] <= 0xFF and flags is None:
                    flags = regs["r8"]

            sev = "fatal_oom_if_no_fallback" if (flags is not None and (flags & 1)) else "fallback_or_oom"
            self.add_hit(
                address=call_rva,
                constant=size,
                kind="tlsf_heap",
                severity_hint=sev,
                extra_area_texts=[name] if name else None,
                evidence={
                    "heap_name": name,
                    "size_bytes": size,
                    "flags": flags,
                    "callee": f"0x{tgt:x}",
                    "nearby_strings": [s for _, s in strs_near[-3:]],
                },
            )

    # ------------------------------------------------------------------
    # Detector 2: Fixed-capacity open-addressing HashMap / HashSet (r9 == 0)
    # ------------------------------------------------------------------
    def scan_fixed_hashmaps(self) -> None:
        pe = self.pe
        map_funcs = self.anchors["map_create_funcs"]
        sites: list[tuple[int, int]] = []
        for mf in map_funcs:
            for call_rva in pe.callers_of.get(mf, []):
                sites.append((call_rva, mf))

        ranges = []
        for c, _ in sites:
            ch = pe.chunk_of(c)
            lo = max(ch[0], c - 0x240) if ch else c - 0x240
            ranges.append((lo, c + 0x10))
        dis = self.disasm.disasm_ranges(ranges)

        for (call_rva, mf), rng in zip(sites, ranges):
            insns = dis.get(rng, [])
            st = track_regs_before(insns, call_rva, pe)
            regs = st["regs"]
            r9 = regs.get("r9")
            r8 = regs.get("r8")
            cap = r8 if isinstance(r8, int) else None
            # Growth off when r9 == 0 (allowGrow = false)
            growth_off = (r9 == 0)
            if not growth_off and not self.include_growable:
                continue
            rcx_off = st["lea_offset"].get("rcx")
            self.add_hit(
                address=call_rva,
                constant=cap,
                kind="fixed_hashmap" if growth_off else "growable_hashmap",
                severity_hint="crash_or_silent_drop" if growth_off else "info",
                evidence={
                    "callee": f"0x{mf:x}",
                    "allow_grow": False if growth_off else r9,
                    "struct_offset": f"{rcx_off[0]}+0x{rcx_off[1]:x}" if rcx_off else None,
                    "window": [f"0x{a:x}: {m} {o}" for a, _, m, o in insns[-8:] if a <= call_rva],
                },
            )

    # ------------------------------------------------------------------
    # Detector 3: SmallDynamicArray<T, N> overflow checks
    # ------------------------------------------------------------------
    def scan_small_dynamic_arrays(self) -> None:
        pe = self.pe
        s_rva = self.anchors["str_small_dyn_arr"]
        if s_rva is None:
            return
        sites = pe.lea_xrefs.get(s_rva, [])
        ranges = []
        for site in sites:
            f = pe.func_of(site)
            # Disassemble enough of the function to see both r8 setup and the compare
            lo = max(f[0], site - 0x50) if f else site - 0x50
            hi = min(f[1], site + 0x30) if f else site + 0x30
            ranges.append((lo, hi))
        dis = self.disasm.disasm_ranges(ranges)

        for site, rng in zip(sites, ranges):
            insns = dis.get(rng, [])
            cap: int | None = None
            src_ev: str | None = None
            # Look backwards up to 12 instructions from `site` for `lea r8, [rip+...]` or stack qword
            st = track_regs_before(insns, site + 8, pe)
            r8v = st["regs"].get("r8")
            if isinstance(r8v, tuple):
                if r8v[0] == "rip":
                    val = pe.read_u64(r8v[1])
                    if val is not None and 0 < val <= 0x10000000:
                        cap = val
                        src_ev = f"rdata[0x{r8v[1]:x}]={val}"
                elif r8v[0] == "stack_imm":
                    cap = r8v[1]
                    src_ev = f"stack_imm={cap}"
            # Also scan directly in the 12 insns around site for `lea r8` / `mov qword ptr [rsp+...], imm`
            if cap is None:
                near = [ins for ins in insns if site - 0x30 <= ins[0] <= site + 0x10]
                for ins in reversed(near):
                    if ins[2] == "lea" and ins[3].startswith("r8,"):
                        tgt = rip_target(ins)
                        if tgt is not None:
                            val = pe.read_u64(tgt)
                            if val is not None and 0 < val <= 0x10000000:
                                cap = val
                                src_ev = f"rdata[0x{tgt:x}]={val}"
                                break
                    if ins[2] == "mov" and "qword ptr" in ins[3]:
                        parts = ins[3].split(",")
                        if len(parts) == 2:
                            imm = parse_imm(parts[1])
                            if imm is not None and 0 < imm <= 0x10000000:
                                cap = imm
                                src_ev = f"{ins[2]} {ins[3]}"
                                break
            has_trap = any(
                ins[2] == "mov" and "0x2a" in ins[3]
                for ins in insns if site <= ins[0] <= site + 0x30
            )
            fs = pe.func_start(site)
            callers = [f"0x{c:x}" for c in pe.callers_of.get(fs, [])[:5]] if fs is not None else []
            self.add_hit(
                address=site,
                constant=cap,
                kind="small_dynamic_array",
                severity_hint="fatal_crash" if has_trap else "error_log",
                evidence={
                    "string": "SmallDynamicArray is out of elements %,u",
                    "capacity_source": src_ev,
                    "fatal_trap_0x2a": has_trap,
                    "callers": callers,
                },
            )

        # Also scan SmallArray is too small xrefs
        sa_rva = self.anchors.get("str_small_arr")
        if sa_rva is not None:
            sa_sites = pe.lea_xrefs.get(sa_rva, [])
            sa_ranges = []
            for s in sa_sites:
                ch = pe.chunk_of(s)
                fs = pe.func_start(s)
                lo = max(fs, s - 0x200) if fs is not None else s - 0x200
                hi = min(ch[1], s + 0x30) if ch else s + 0x30
                sa_ranges.append((lo, hi))
            sa_dis = self.disasm.disasm_ranges(sa_ranges)
            for s, rng in zip(sa_sites, sa_ranges):
                insns = sa_dis.get(rng, [])
                cap = None
                cmp_txt = None
                # Find nearest `cmp reg, imm` branching to this error block
                for idx, (a, _sz, m, o) in enumerate(insns):
                    if a >= s:
                        break
                    if m == "cmp":
                        parts = o.split(",")
                        if len(parts) == 2:
                            imm = parse_imm(parts[1])
                            if imm is not None and 2 <= imm <= 0x100000:
                                for nxt in insns[idx + 1:idx + 3]:
                                    if nxt[2].startswith("j") and nxt[3].startswith("0x"):
                                        try:
                                            t = int(nxt[3], 16)
                                            if abs(t - s) <= 0x20:
                                                cap = imm
                                                cmp_txt = f"{m} {o} ; {nxt[2]} {nxt[3]}"
                                        except ValueError:
                                            pass
                has_trap = any(
                    ins[2] == "mov" and "0x2a" in ins[3]
                    for ins in insns if s <= ins[0] <= s + 0x30
                )
                fs = pe.func_start(s)
                callers = [f"0x{c:x}" for c in pe.callers_of.get(fs, [])[:5]] if fs is not None else []
                self.add_hit(
                    address=s,
                    constant=cap,
                    kind="small_dynamic_array",
                    severity_hint="fatal_crash" if has_trap else "error_log",
                    evidence={
                        "string": "SmallArray is too small",
                        "cmp": cmp_txt,
                        "fatal_trap_0x2a": has_trap,
                        "callers": callers,
                    },
                )

    # ------------------------------------------------------------------
    # Detector 4: StaticQueue<T, N> full checks
    # ------------------------------------------------------------------
    def scan_static_queues(self) -> None:
        pe = self.pe
        s_rva = self.anchors["str_static_queue"]
        if s_rva is None:
            return
        sites = pe.lea_xrefs.get(s_rva, [])
        ranges = []
        for site in sites:
            fs = pe.func_start(site)
            lo = max(fs, site - 0xc0) if fs is not None else site - 0xc0
            ranges.append((lo, site + 0x30))
        dis = self.disasm.disasm_ranges(ranges)

        for site, rng in zip(sites, ranges):
            insns = dis.get(rng, [])
            cap: int | None = None
            src_ev: str | None = None
            for ins in reversed([i for i in insns if site - 0x30 <= i[0] <= site + 0x10]):
                if ins[2] == "lea" and ins[3].startswith("r8,"):
                    tgt = rip_target(ins)
                    if tgt is not None:
                        val = pe.read_u64(tgt)
                        if val is not None and 0 < val <= 0x10000000:
                            cap = val
                            src_ev = f"rdata[0x{tgt:x}]={val}"
                            break
                if ins[2] == "mov" and ("qword ptr" in ins[3] or ins[3].startswith("eax,")):
                    parts = ins[3].split(",")
                    if len(parts) == 2:
                        imm = parse_imm(parts[1])
                        if imm is not None and 0 < imm <= 0x10000000:
                            cap = imm
                            src_ev = f"{ins[2]} {ins[3]}"
                            break
            if cap is None:
                # Power-of-two StaticQueue<T, N> masks index by (N-1); check `and` mask before
                # `cmp` because the wrap check uses `cmp idx, 2*N - 1`.
                for ins in reversed([i for i in insns if i[0] < site]):
                    if ins[2] == "and":
                        parts = ins[3].split(",")
                        if len(parts) == 2:
                            imm = parse_imm(parts[1])
                            if imm is not None and imm >= 3 and ((imm + 1) & imm) == 0 and imm <= 0x1000000:
                                cap = imm + 1
                                src_ev = f"mask {ins[2]} {ins[3]} -> {cap}"
                                break
            if cap is None:
                for ins in reversed([i for i in insns if i[0] < site]):
                    if ins[2] == "cmp":
                        parts = ins[3].split(",")
                        if len(parts) == 2:
                            imm = parse_imm(parts[1])
                            if imm is not None and 4 <= imm <= 0x1000000:
                                cap = imm
                                src_ev = f"{ins[2]} {ins[3]}"
                                break
            has_trap = any(
                ins[2] == "mov" and "0x2a" in ins[3]
                for ins in insns if site <= ins[0] <= site + 0x30
            )
            fs = pe.func_start(site)
            callers = [f"0x{c:x}" for c in pe.callers_of.get(fs, [])[:5]] if fs is not None else []
            self.add_hit(
                address=site,
                constant=cap,
                kind="static_queue",
                severity_hint="fatal_crash" if has_trap else "error_log",
                evidence={
                    "string": "StaticQueue is full %,u",
                    "capacity_source": src_ev,
                    "fatal_trap_0x2a": has_trap,
                    "callers": callers,
                },
            )

    # ------------------------------------------------------------------
    # Detector 5: Inline BaseDynamicArray<T, N> with growth off (allocator=0)
    # ------------------------------------------------------------------
    def scan_fixed_dynamic_arrays(self) -> None:
        """Find BaseDynamicArray<T, InlineN>::changeCapacity (with inline N > 0) and
        stack/object initializers setting capacity=+0x10, grow_cb=+0x18, alloc=+0x20=0."""
        pe = self.pe
        s_rva = self.anchors["str_base_dyn_no_alloc"]
        if s_rva is None:
            return
        # Part A: BaseDynamicArray<T, InlineN>::changeCapacity functions
        # MSVC compiles the inline-buffer capacity check as:
        #   test byte ptr [reg+0x20], 0x1 ; mov rdx, r15 ; je ... ; mov edx, <InlineN>
        # or `lea reg, [base+0x28]` + `cmp reg, <InlineN>`
        bda_funcs: list[int] = sorted({
            fs for site in pe.lea_xrefs.get(s_rva, [])
            if (fs := pe.func_start(site)) is not None
        })
        ranges = [(fn, min(pe.func_end_map.get(fn, fn + 0x1c0), fn + 0x1c0)) for fn in bda_funcs]
        dis = self.disasm.disasm_ranges(ranges)

        for fn, rng in zip(bda_funcs, ranges):
            insns = dis.get(rng, [])
            inline_cap: int | None = None
            pattern_kind = "BaseDynamicArray<T,InlineN>::changeCapacity"
            # Check for `test byte ptr [reg+0x20], 0x1` followed within 5 insns by `mov reg, <InlineN>`
            for idx, (a, _sz, m, o) in enumerate(insns[:60]):
                no_sp = o.replace(" ", "")
                if m == "test" and "+0x20],0x1" in no_sp:
                    for nxt in insns[idx + 1:idx + 6]:
                        if nxt[2] == "mov":
                            parts = nxt[3].split(",")
                            if len(parts) == 2:
                                imm = parse_imm(parts[1])
                                if imm is not None and 2 <= imm <= 0x10000:
                                    inline_cap = imm
                                    break
                    if inline_cap is not None:
                        break
            # Fallback: `lea [reg+0x28]` + `cmp reg, <InlineN>`
            if inline_cap is None:
                has_inline_28 = any(
                    ins[2] == "lea" and "+0x28]" in ins[3].replace(" ", "")
                    for ins in insns
                )
                if has_inline_28:
                    for ins in insns[:60]:
                        if ins[2] == "cmp":
                            parts = ins[3].split(",")
                            if len(parts) == 2:
                                imm = parse_imm(parts[1])
                                if imm is not None and 2 <= imm <= 0x10000:
                                    inline_cap = imm
                                    break
            if inline_cap is not None:
                callers = pe.callers_of.get(fn, [])
                # Also resolve indirect/grow-policy callers if caller is a tiny policy function
                caller_funcs = []
                for c in callers[:8]:
                    cfs = pe.func_start(c)
                    caller_funcs.append(f"0x{c:x}" + (f" (fn 0x{cfs:x})" if cfs else ""))
                self.add_hit(
                    address=fn,
                    constant=inline_cap,
                    kind="fixed_dynamic_array",
                    severity_hint="fatal_crash_if_no_alloc",
                    evidence={
                        "pattern": pattern_kind,
                        "inline_capacity": inline_cap,
                        "direct_callers": caller_funcs,
                        "caller_count": len(callers),
                    },
                )

    # ------------------------------------------------------------------
    # Detector 6: .rdata limit/pool/capacity/overflow error & warning strings
    # ------------------------------------------------------------------
    def scan_error_strings(self) -> None:
        pe = self.pe
        skip_exact = {
            self.anchors.get("str_small_dyn_arr"),
            self.anchors.get("str_static_queue"),
            self.anchors.get("str_base_dyn_no_alloc"),
            self.anchors.get("str_base_dyn_oom"),
            self.anchors.get("str_slice_no_change"),
            self.anchors.get("str_array_no_alloc"),
            self.anchors.get("str_bitarr_no_alloc"),
        }
        rx_ascii = re.compile(rb"[\x20-\x7e]{6,220}\x00")
        matched_strs: list[tuple[int, str]] = []
        for m in rx_ascii.finditer(pe.rdata):
            rva = pe.rdata_va + m.start()
            if rva in skip_exact:
                continue
            if rva not in pe.lea_xrefs:
                continue
            s = m.group(0)[:-1].decode("ascii", errors="ignore")
            if not LIMIT_STRING_RE.search(s):
                continue
            if not self.include_third_party and THIRD_PARTY_NOISE_RE.search(s):
                continue
            matched_strs.append((rva, s))

        # Batch disassemble windows around every xref
        xref_items: list[tuple[int, int, str]] = []  # (site_rva, str_rva, string)
        for str_rva, s in matched_strs:
            sites = pe.lea_xrefs[str_rva]
            # Cap extremely common generic strings (like "out of memory") at 20 xrefs
            for site in sites[:25]:
                xref_items.append((site, str_rva, s))

        ranges = []
        for site, _, _ in xref_items:
            f = pe.func_of(site)
            lo = max(f[0], site - 0x60) if f else site - 0x60
            hi = min(f[1], site + 0x40) if f else site + 0x40
            ranges.append((lo, hi))
        dis = self.disasm.disasm_ranges(ranges)

        for (site, str_rva, s), rng in zip(xref_items, ranges):
            insns = dis.get(rng, [])
            has_trap = any(
                ins[2] == "mov" and "0x2a" in ins[3]
                for ins in insns if site <= ins[0] <= site + 0x40
            )
            # Extract nearby compare constants or mov constants
            consts: list[int] = []
            for ins in insns:
                if site - 0x60 <= ins[0] <= site + 0x10 and ins[2] in ("cmp", "mov"):
                    parts = ins[3].split(",")
                    if len(parts) == 2:
                        imm = parse_imm(parts[1])
                        if imm is not None and 2 <= imm <= 0x40000000 and imm != 0x2A:
                            consts.append(imm)
                if ins[2] == "lea" and site - 0x20 <= ins[0] <= site + 0x10 and ins[3].startswith(("r8,", "r9,")):
                    t = rip_target(ins)
                    if t is not None and t != str_rva:
                        val = pe.read_u64(t)
                        if val is not None and 2 <= val <= 0x10000000:
                            consts.append(val)
            best_const = consts[-1] if consts else None
            self.add_hit(
                address=site,
                constant=best_const,
                kind="error_string_limit",
                severity_hint="fatal_crash" if has_trap else "error_or_drop",
                extra_area_texts=[s],
                evidence={
                    "string": s,
                    "string_rva": f"0x{str_rva:x}",
                    "fatal_trap_0x2a": has_trap,
                    "nearby_constants": consts[-4:],
                },
            )

    # ------------------------------------------------------------------
    # Detector 7: Constant-size allocations (count * stride or byte budgets)
    # ------------------------------------------------------------------
    def scan_fixed_allocs(self) -> None:
        pe = self.pe
        allocs = set(self.anchors["alloc_helpers"])
        # Also detect calls to FreeListRangeAllocator / OffsetAllocator / BlockAllocator helpers
        # Keep calls where a large constant byte size (>= 0x1000) is passed in rdx/edx or r9d
        sites: list[tuple[int, int]] = []
        for ah in sorted(allocs):
            for call_rva in pe.callers_of.get(ah, []):
                sites.append((call_rva, ah))

        ranges = [(max(pe.func_start(c) or c - 0x40, c - 0x50), c + 0x30) for c, _ in sites]
        dis = self.disasm.disasm_ranges(ranges)

        for (call_rva, ah), rng in zip(sites, ranges):
            insns = dis.get(rng, [])
            st = track_regs_before(insns, call_rva, pe)
            regs = st["regs"]
            sz = regs.get("rdx") if isinstance(regs.get("rdx"), int) else None
            if sz is None or sz < 0x1000:
                continue
            # Also check immediately after the call for an element-count store or loop count
            post_consts = []
            for ins in insns:
                if call_rva < ins[0] <= call_rva + 0x28 and ins[2] == "mov":
                    parts = ins[3].split(",")
                    if len(parts) == 2:
                        imm = parse_imm(parts[1])
                        if imm is not None and 4 <= imm <= 0x100000 and sz % imm == 0:
                            post_consts.append((imm, sz // imm))
            self.add_hit(
                address=call_rva,
                constant=post_consts[0][0] if post_consts else sz,
                kind="fixed_alloc",
                severity_hint="fixed_capacity",
                evidence={
                    "callee": f"0x{ah:x}",
                    "alloc_bytes": sz,
                    "inferred_count_stride": [
                        {"count": c, "stride": s} for c, s in post_consts[:2]
                    ],
                    "align": regs.get("r8") if isinstance(regs.get("r8"), int) else None,
                },
            )

    # ------------------------------------------------------------------
    # Detector 8: Constant compare before fatal 0x2a trap (unstringed or assert bounds)
    # ------------------------------------------------------------------
    def scan_compare_limit_branches(self) -> None:
        """Scan functions containing 0x2a traps for constant upper-bound compares branching to the trap."""
        pe = self.pe
        # Filter to functions with traps that aren't purely generic container helpers
        generic_strs = {
            self.anchors.get("str_small_dyn_arr"),
            self.anchors.get("str_static_queue"),
            self.anchors.get("str_base_dyn_no_alloc"),
            self.anchors.get("str_base_dyn_oom"),
            self.anchors.get("str_slice_no_change"),
            self.anchors.get("str_array_no_alloc"),
            self.anchors.get("str_bitarr_no_alloc"),
        }
        generic_funcs: set[int] = set()
        for sr in generic_strs:
            if sr is not None:
                for site in pe.lea_xrefs.get(sr, []):
                    fs = pe.func_start(site)
                    if fs is not None:
                        generic_funcs.add(fs)

        # Pick traps in non-generic functions (or functions with subsystem strings)
        cand_traps: list[tuple[int, int]] = []
        seen_funcs: set[int] = set()
        for trap_rva in pe.fatal_traps:
            f = pe.func_of(trap_rva)
            if not f:
                continue
            fs, fe = f
            if fs in generic_funcs or fs in seen_funcs:
                continue
            # Only disassemble functions of reasonable size (<= 0x2000) to keep scan fast
            if fe - fs <= 0x2000:
                seen_funcs.add(fs)
                cand_traps.append((fs, fe))

        dis = self.disasm.disasm_ranges(cand_traps)
        # Interesting table-limit bounds (skip 0, 1, 2, 3, and huge magic constants)
        interesting_jcc = {"ja", "jae", "jg", "jge", "je", "jne", "jb", "jbe"}

        for (fs, fe), insns in dis.items():
            # Map trap blocks: any address within 0x38 bytes before a `mov dword ptr [rax], 0x2a`
            trap_addrs = [a for a, _, m, o in insns if m == "mov" and "0x2a" in o]
            if not trap_addrs:
                continue
            for idx, (rva, _sz, mnem, ops) in enumerate(insns):
                if mnem != "cmp":
                    continue
                parts = ops.split(",")
                if len(parts) != 2:
                    continue
                imm = parse_imm(parts[1])
                if imm is None or not (4 <= imm <= 0x100000):
                    continue
                # Check next 1..2 instructions for conditional branch targeting a trap block
                for nxt in insns[idx + 1:idx + 3]:
                    if nxt[2] in interesting_jcc and nxt[3].startswith("0x"):
                        try:
                            tgt = int(nxt[3], 16)
                        except ValueError:
                            continue
                        if any(0 <= ta - tgt <= 0x48 for ta in trap_addrs):
                            # Grab any string in the trap block
                            trap_strs = []
                            for ti in insns:
                                if tgt <= ti[0] <= tgt + 0x40 and ti[2] == "lea":
                                    st_rva = rip_target(ti)
                                    if st_rva is not None:
                                        s = pe.read_rdata_str(st_rva, 120)
                                        if s:
                                            trap_strs.append(s)
                            self.add_hit(
                                address=rva,
                                constant=imm,
                                kind="compare_limit_branch",
                                severity_hint="fatal_crash",
                                extra_area_texts=trap_strs,
                                evidence={
                                    "cmp": f"{mnem} {ops}",
                                    "branch": f"{nxt[2]} {nxt[3]}",
                                    "trap_strings": trap_strs[:2],
                                },
                            )
                            break

    # ------------------------------------------------------------------
    # Detector 9: Fixed arrays in .data/.bss with indexed access or fixed clears
    # ------------------------------------------------------------------
    def scan_static_bss_arrays(self) -> None:
        pe = self.pe
        if pe.data_vsz == 0:
            return
        # Sort referenced .data/.bss addresses and find large spans between consecutive globals
        # (gaps >= 0x200 bytes inside .data/.bss are frequently static arrays/tables!)
        refs = sorted(pe.data_rip_xrefs.keys())
        if len(refs) < 2:
            return

        cand_globals: list[tuple[int, int, list[int]]] = []
        for idx, addr in enumerate(refs):
            nxt = refs[idx + 1] if idx + 1 < len(refs) else pe.data_hi
            span = nxt - addr
            if 0x200 <= span <= 0x400000:
                sites = pe.data_rip_xrefs[addr]
                cand_globals.append((addr, span, sites))

        # Disassemble short windows around the first 2 xrefs of each large global
        ranges = []
        site_meta = []
        for addr, span, sites in cand_globals[:350]:
            for site in sites[:2]:
                f = pe.func_of(site)
                lo = max(f[0], site - 0x20) if f else site - 0x20
                hi = min(f[1], site + 0x50) if f else site + 0x50
                ranges.append((lo, hi))
                site_meta.append((addr, span, site, len(sites)))
        dis = self.disasm.disasm_ranges(ranges)

        reported_globals: set[int] = set()
        for (addr, span, site, xref_cnt), rng in zip(site_meta, ranges):
            if addr in reported_globals:
                continue
            insns = dis.get(rng, [])
            # Look for indexed scaling (*2/*4/*8/imul) or constant compare/loop count near the global ref
            consts = []
            has_index = False
            for ins in insns:
                if ins[2] in ("imul", "shl") or ("*" in ins[3]):
                    has_index = True
                if ins[2] in ("cmp", "mov") and ("r8" in ins[3] or "ecx" in ins[3] or "edx" in ins[3] or ins[2] == "cmp"):
                    parts = ins[3].split(",")
                    if len(parts) == 2:
                        imm = parse_imm(parts[1])
                        if imm is not None and 4 <= imm <= 0x100000:
                            consts.append(imm)
            if has_index or (consts and span >= 0x400):
                reported_globals.add(addr)
                self.add_hit(
                    address=site,
                    constant=consts[0] if consts else span,
                    kind="static_bss_array",
                    severity_hint="fixed_static_table",
                    evidence={
                        "global_rva": f"0x{addr:x}",
                        "approx_span_bytes": span,
                        "xref_count": xref_cnt,
                        "indexed_access": has_index,
                        "nearby_constants": consts[:4],
                    },
                )

    # ------------------------------------------------------------------
    # Detector 10: 64-bit dynamic bitmasks & narrow u8/u16 index bounds
    # ------------------------------------------------------------------
    def scan_bitmasks_and_narrow_indices(self) -> None:
        """Detect 64-bit dynamic bit-set/test masks (bts/bt r64, r64) and 0x10000/0xffff/0xff index checks."""
        pe = self.pe
        text = pe.text
        tva = pe.text_va
        tlen = len(text)

        # A) Dynamic 64-bit `bts r64, r64` (REX.W + 0F AB) -> e.g. NpcEvalUnlocks 64-entry mask!
        bts_sites: list[int] = []
        pos = 0
        while True:
            i = text.find(b"\x0f\xab", pos)
            if i < 0 or i + 3 > tlen:
                break
            pos = i + 1
            if i > 0 and (text[i - 1] & 0xF8) == 0x48 and (text[i + 2] & 0xC0) == 0xC0:
                bts_sites.append(tva + i - 1)

        # Disassemble windows around ALL bts r64, r64 to check for unguarded mod-64 masks
        bts_ranges = []
        for a in bts_sites:
            ch = pe.chunk_of(a)
            lo = max(ch[0], a - 0x50) if ch else a - 0x50
            hi = min(ch[1], a + 0x30) if ch else a + 0x30
            bts_ranges.append((lo, hi))
        dis = self.disasm.disasm_ranges(bts_ranges)
        seen_bts_funcs: set[int] = set()
        for site, rng in zip(bts_sites, bts_ranges):
            fs = pe.func_start(site)
            if fs is None or fs in seen_bts_funcs:
                continue
            insns = dis.get(rng, [])
            # Verify actual `bts r64, r64` instruction at site
            if not any(a == site and m == "bts" and "[" not in o for a, _, m, o in insns):
                continue
            # Filter out bitarray/bitset helpers that shift index >> 6 before bts
            has_shr6 = any(
                m == "shr" and (o.endswith(", 0x6") or o.endswith(",0x6"))
                for _, _, m, o in insns
            )
            if has_shr6:
                continue
            seen_bts_funcs.add(fs)
            self.add_hit(
                address=site,
                constant=64,
                kind="bitmask_or_narrow_index",
                severity_hint="silent_wrap_at_64",
                evidence={
                    "pattern": "64-bit register bts without >>6 word index (wraps mod 64)",
                    "window": [f"0x{a:x}: {m} {o}" for a, _, m, o in insns if site - 0x18 <= a <= site + 0x18],
                },
            )

        # B) Explicit 0x10000 / 0xffff / 0x180000 (u16 vertex/slot bounds) in UI/render/voxel subsystems
        # Scan for imm32 == 0x10000 or 0x180000 in `cmp` or `mov` inside non-third-party functions with strings
        u16_hits_funcs: set[int] = set()
        for pat, val, label in [
            (b"\x00\x00\x01\x00", 65536, "0x10000 (u16 count / 65536 limit)"),
            (b"\x00\x00\x18\x00", 0x180000, "0x180000 (65536 x 24B UI vertex buffer)"),
        ]:
            pos = 0
            cand = []
            while True:
                i = text.find(pat, pos)
                if i < 0:
                    break
                pos = i + 1
                if i < 2:
                    continue
                op = text[i - 2:i]
                # cmp r/m32, imm32 (81 f8..ff / 3d) or mov r32, imm32 (b8..bf)
                if op[-1] in (0x3D, 0xB8, 0xB9, 0xBA, 0xBB, 0xBC, 0xBD, 0xBE, 0xBF) or (
                    op[0] == 0x81 and (op[1] & 0x38) == 0x38
                ):
                    rva = tva + i - 2
                    fs = pe.func_start(rva)
                    if fs is not None and fs not in u16_hits_funcs and pe.func_strings.get(fs):
                        cand.append((rva, fs))
            rngs = [(max(fs, r - 0x20), r + 0x20) for r, fs in cand[:150]]
            d2 = self.disasm.disasm_ranges(rngs)
            for (rva, fs), rng in zip(cand[:150], rngs):
                insns = d2.get(rng, [])
                matched = [
                    ins for ins in insns
                    if abs(ins[0] - rva) <= 4
                    and ins[2] in ("cmp", "mov")
                    and (f"0x{val:x}" in ins[3])
                ]
                if matched:
                    u16_hits_funcs.add(fs)
                    ins = matched[0]
                    self.add_hit(
                        address=ins[0],
                        constant=65536 if val == 0x180000 else val,
                        kind="bitmask_or_narrow_index",
                        severity_hint="u16_index_or_buffer_limit",
                        evidence={
                            "pattern": label,
                            "insn": f"{ins[2]} {ins[3]}",
                            "raw_constant": val,
                        },
                    )

    # ------------------------------------------------------------------
    # Detector 11: Fixed-capacity PoolAllocator::init pools
    # ------------------------------------------------------------------
    def scan_fixed_pools(self) -> None:
        pe = self.pe
        pool_fn = self.anchors.get("pool_alloc_init")
        if pool_fn is None:
            return
        sites = sorted(pe.callers_of.get(pool_fn, []))
        ranges = []
        for s in sites:
            fs = pe.func_start(s)
            lo = max(fs, s - 0x70) if fs is not None else s - 0x70
            ranges.append((lo, s + 5))
        dis = self.disasm.disasm_ranges(ranges)

        for site, rng in zip(sites, ranges):
            insns = dis.get(rng, [])
            elem_size: int | None = None
            total_bytes: int | None = None
            # Track backward from call: r8 = elem_size, and either immediate edx before prior alloc
            # or immediate store into span.size ([rsp+...]/[rbp+...]) = total_bytes.
            for idx in range(len(insns) - 1, -1, -1):
                a, _sz, m, o = insns[idx]
                if a >= site:
                    continue
                parts = [p.strip() for p in o.split(",")]
                if len(parts) != 2:
                    continue
                dst, src = parts
                if elem_size is None and m == "mov" and _REG_CANON.get(dst) == "r8":
                    imm = parse_imm(src)
                    if imm is not None and 4 <= imm <= 0x200000:
                        elem_size = imm
                        continue
                if total_bytes is None and m == "mov":
                    imm = parse_imm(src)
                    if imm is not None and imm >= 0x100 and (
                        _REG_CANON.get(dst) == "rdx"
                        or ("qword ptr" in dst and ("rsp" in dst or "rbp" in dst))
                    ):
                        total_bytes = imm
            if elem_size is None or total_bytes is None or total_bytes < elem_size:
                continue
            if total_bytes % elem_size != 0:
                continue
            count = total_bytes // elem_size
            if count < 4:
                continue
            self.add_hit(
                address=site,
                constant=count,
                kind="fixed_pool",
                severity_hint="oom_or_refuse",
                evidence={
                    "pool_init": f"0x{pool_fn:x}",
                    "total_bytes": total_bytes,
                    "element_size": elem_size,
                    "element_count": count,
                },
            )

    # ------------------------------------------------------------------
    # Detector 12: Wire protocol MessageTypeDescription field limits
    # ------------------------------------------------------------------
    def scan_protocol_field_limits(self) -> None:
        pe = self.pe
        if not pe.data or pe.data_va == 0:
            return
        base = pe.image_base
        rdata_lo = base + pe.rdata_va
        rdata_hi = base + pe.rdata_hi
        data_lo = base + pe.data_va
        data_hi = base + pe.data_va + len(pe.data)

        def is_ident(s: str | None) -> bool:
            return bool(s) and 2 <= len(s) <= 80 and s[0].isalpha() and all(c.isalnum() or c == "_" for c in s)

        # MessageTypeDescription in .data: { const char* name (+0), u32 cppSize (+8), u32 pad (+12),
        #   const FieldDescription* fields (+16), u64 fieldCount (+24), ... }
        # FieldDescription (64 B): { const char* name (+0), u32 wireType (+8), u32 cppType (+12),
        #   u32 cardinality (+16), u32 pad (+20), u64 maxElementCount (+24), u64 offset (+32),
        #   u64 size/presentOff (+40), u64 quantBits (+48), const MessageTypeDescription* nested (+56) }
        seen_msgs: set[int] = set()
        data = pe.data
        limit = len(data) - 32
        for off in range(0, limit, 8):
            name_va, cpp_sz, _pad, fields_va, fcount = struct.unpack_from("<QIIQQ", data, off)
            if not (rdata_lo <= name_va < rdata_hi):
                continue
            if not (1 <= fcount <= 64 and 1 <= cpp_sz <= 0x200000):
                continue
            if not (data_lo <= fields_va < data_hi):
                continue
            foff = fields_va - data_lo
            if foff + fcount * 64 > len(data):
                continue
            mname = pe.read_rdata_str(name_va - base)
            if not is_ident(mname):
                continue
            # Validate all field descriptors before accepting this message schema
            fields_ok = True
            field_rows = []
            for fi in range(fcount):
                fn_va, wt, ct, card, _p2, _moff, _msz, max_el, qbits, _nested = struct.unpack_from(
                    "<QIIIIQQQQQ", data, foff + fi * 64
                )
                if not (rdata_lo <= fn_va < rdata_hi) or wt > 17 or ct > 14 or card > 3:
                    fields_ok = False
                    break
                fname = pe.read_rdata_str(fn_va - base)
                if not is_ident(fname):
                    fields_ok = False
                    break
                field_rows.append((fname, wt, ct, card, max_el, qbits))
            if not fields_ok:
                continue
            msg_rva = pe.data_va + off
            if msg_rva in seen_msgs:
                continue
            seen_msgs.add(msg_rva)
            for fname, wt, ct, card, max_el, qbits in field_rows:
                # Repeated arrays (card==2) or bounded string/bytes (wt in 11,12,14,15) with maxElementCount > 1
                if (card == 2 or wt in (11, 12, 14, 15)) and 1 < max_el <= 0x1000000:
                    self.add_hit(
                        address=msg_rva,
                        constant=max_el,
                        kind="protocol_field_limit",
                        severity_hint="wire_protocol_limit",
                        evidence={
                            "message": mname,
                            "field": fname,
                            "limit_kind": "maxElementCount",
                            "wire_type": wt,
                            "cpp_type": ct,
                            "cardinality": card,
                            "quantization_bits": qbits,
                        },
                    )
                elif 0 < qbits <= 32:
                    self.add_hit(
                        address=msg_rva,
                        constant=(1 << qbits) - 1,
                        kind="protocol_field_limit",
                        severity_hint="wire_protocol_limit",
                        evidence={
                            "message": mname,
                            "field": fname,
                            "limit_kind": "quantizationBitCount",
                            "bits": qbits,
                            "wire_type": wt,
                            "cpp_type": ct,
                        },
                    )

    # ------------------------------------------------------------------
    # Orchestrate all enabled detectors
    # ------------------------------------------------------------------
    def run(self, kinds: set[str] | None = None) -> dict[str, Any]:
        t0 = time.time()
        self.discover_anchors()

        all_detectors = [
            ("tlsf_heap", self.scan_tlsf_heaps),
            ("fixed_hashmap", self.scan_fixed_hashmaps),
            ("small_dynamic_array", self.scan_small_dynamic_arrays),
            ("static_queue", self.scan_static_queues),
            ("fixed_dynamic_array", self.scan_fixed_dynamic_arrays),
            ("error_string_limit", self.scan_error_strings),
            ("fixed_alloc", self.scan_fixed_allocs),
            ("compare_limit_branch", self.scan_compare_limit_branches),
            ("static_bss_array", self.scan_static_bss_arrays),
            ("bitmask_or_narrow_index", self.scan_bitmasks_and_narrow_indices),
            ("fixed_pool", self.scan_fixed_pools),
            ("protocol_field_limit", self.scan_protocol_field_limits),
        ]
        for k, fn in all_detectors:
            if kinds is None or k in kinds:
                fn()

        # Sort deterministically by (kind, address)
        self.hits.sort(key=lambda h: (h["kind"], int(h["address"], 16)))
        counts_by_kind = Counter(h["kind"] for h in self.hits)
        counts_by_area = Counter(h["area_hint"] for h in self.hits)

        return {
            "exe": os.path.basename(self.pe.path),
            "path": self.pe.path,
            "sha256": self.pe.sha256,
            "image_base": f"0x{self.pe.image_base:x}",
            "backend": self.disasm.backend_name,
            "elapsed_sec": round(time.time() - t0, 2),
            "function_count": len(self.pe.funcs),
            "anchors": {
                k: (
                    f"0x{v:x}" if isinstance(v, int)
                    else [f"0x{x:x}" for x in v[:20]] if isinstance(v, list)
                    else v
                )
                for k, v in self.anchors.items()
                if k != "map_create_funcs"
            } | {"map_create_func_count": len(self.anchors.get("map_create_funcs", []))},
            "total_hits": len(self.hits),
            "counts_by_kind": dict(sorted(counts_by_kind.items())),
            "counts_by_area": dict(sorted(counts_by_area.items())),
            "hits": self.hits,
        }


def main() -> int:
    ap = argparse.ArgumentParser(description="Scan an Enshrouded client or server exe for fixed limits.")
    ap.add_argument("exe", help="Path to enshrouded.exe or enshrouded_server.exe")
    ap.add_argument("--out", "-o", help="Write JSON output to this file instead of stdout")
    ap.add_argument(
        "--kinds",
        help="Comma-separated subset of kinds: tlsf_heap,fixed_hashmap,small_dynamic_array,"
             "static_queue,fixed_dynamic_array,error_string_limit,fixed_alloc,"
             "compare_limit_branch,static_bss_array,bitmask_or_narrow_index,"
             "fixed_pool,protocol_field_limit",
    )
    ap.add_argument("--backend", choices=["auto", "capstone", "objdump"], default="auto")
    ap.add_argument("--include-third-party", action="store_true", help="Keep third-party library error strings")
    ap.add_argument("--include-growable", action="store_true", help="Include growable HashMap::create calls")
    ap.add_argument("--sigdb", help="Optional sigdb build record JSON (sigdb/builds/<side>/<sha256>.json) to annotate hits")
    ap.add_argument("--summary", action="store_true", help="Print a concise summary to stderr")
    args = ap.parse_args()

    sigdb_symbols: dict[int, list[str]] = defaultdict(list)
    if args.sigdb:
        rec = json.loads(Path(args.sigdb).read_text(encoding="utf-8"))
        for sym_name, sym_val in rec.get("symbols", {}).items():
            try:
                rva = int(sym_val, 16) if isinstance(sym_val, str) else int(sym_val)
                sigdb_symbols[rva].append(sym_name)
            except (TypeError, ValueError):
                pass

    kinds = set(args.kinds.split(",")) if args.kinds else None
    pe = PEBinary(args.exe)
    disasm = Disassembler(pe, backend=args.backend)
    scanner = LimitScanner(
        pe,
        disasm,
        include_third_party=args.include_third_party,
        include_growable=args.include_growable,
        sigdb_symbols=sigdb_symbols,
    )
    result = scanner.run(kinds=kinds)

    if args.summary:
        sys.stderr.write(
            f"[scan.py] {result['exe']} ({result['sha256'][:12]}) backend={result['backend']} "
            f"in {result['elapsed_sec']}s -> {result['total_hits']} hits\n"
        )
        for k, v in result["counts_by_kind"].items():
            sys.stderr.write(f"  kind {k:26s}: {v}\n")
        for a, v in result["counts_by_area"].items():
            sys.stderr.write(f"  area {a:26s}: {v}\n")

    payload = json.dumps(result, indent=2)
    if args.out:
        Path(args.out).write_text(payload + "\n", encoding="utf-8")
    else:
        sys.stdout.write(payload + "\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
