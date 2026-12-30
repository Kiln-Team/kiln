<!-- SPDX-License-Identifier: MIT -->
# `tools/limits/scan.py`

Read-only static scanner for fixed-capacity tables, allocators, pools, queues,
and wire bounds in Enshrouded client (`enshrouded.exe`) and dedicated server
(`enshrouded_server.exe`) executables.

## Usage

Run on a worker or offline analysis machine with archived game executables (never
on a production server; executables are read-only data):

```sh
python3 -I tools/limits/scan.py /path/to/enshrouded.exe --out client-hits.json --summary
python3 -I tools/limits/scan.py /path/to/enshrouded_server.exe --out server-hits.json --summary
```

## What it finds

Auto-discovers Keen Engine container and allocator idioms without hardcoded RVAs:

- `tlsf_heap` — named fixed-size `TlsfAllocator` heaps (size, name, fallback flags)
- `fixed_hashmap` — open-addressing `HashMap`/`HashSet::create` calls with growth disabled (`r9=0`)
- `small_dynamic_array` — fixed-capacity `SmallDynamicArray<T, N>` overflow checks
- `static_queue` — fixed-capacity `StaticQueue<T, N>` and power-of-two queue checks
- `fixed_dynamic_array` — inline `BaseDynamicArray<T, N>` initialized without an allocator
- `fixed_pool` — fixed-capacity `PoolAllocator::init` pools (`total_bytes / stride`)
- `error_string_limit` — code cross-references to `.rdata` capacity/full/overflow strings
- `fixed_alloc` — constant-size heap, pool and buffer allocations
- `compare_limit_branch` — constant comparisons branching to fatal traps (`0x2a`), logs or early returns
- `static_bss_array` — fixed `.data`/`.bss` arrays with constant index bounds
- `bitmask_or_narrow_index` — 64-bit mask indexing and `u8`/`u16` index ceilings
- `protocol_field_limit` — wire `MessageTypeDescription` repeated-field bounds and bit quantization

Uses `capstone` when installed and falls back automatically to GNU `objdump -M intel`.
Its findings feed `native/core/src/services/limits.def` and per-owner `sigdb` audits;
pattern hits alone never qualify a runtime patch.
