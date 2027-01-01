# Streamed texture shapes and room for more textures (kiln#524, kiln#536)

Static disassembly of the archived clients. RVAs in hex, relative to enshrouded.exe.
The names below describe the instructions. They are not symbols from a PDB.
The independent limits on texture **content**, ranges and feedback are in [vfx §5.2](vfx.md#52-textures-dis-data).

| Steam client | ShapeAdd A | Failed load | Sorted list | Register | Call wrapper | Call ctor | Call dtor | Slots | Copy width |
|---|---|---|---|---|---|---|---|---|---|
| 26404966 | 18b4a0 | 18b51c | bf957 | b2ee0 | b31f0 | b4efb | b7294 | 102706 | bae28 |
| 26430625 | 18b570 | 18b5ec | bfa27 | b2fb0 | b32c0 | b4fcb | b7364 | 1027d6 | baef8 |
| 27054636 | 18d920 | 18d99c | c11f7 | b4780 | b4a90 | b679b | b8b34 | 103ff6 | bc6c8 |
| 27063612 | 18d920 | 18d99c | c11f7 | b4780 | b4a90 | b679b | b8b34 | 103ff6 | bc6c8 |
| 27093864 | 18d830 | 18d8ac | c10e7 | b4670 | b4980 | b668b | b8a24 | 103ee6 | bc5b8 |
| 27234833 | 18d880 | 18d8fc | c10e7 | b4670 | b4980 | b668b | b8a24 | 103f36 | bc5b8 |
| 27410447 | 18d880 | 18d8fc | c10e7 | b4670 | b4980 | b668b | b8a24 | 103f36 | bc5b8 |

The offsets from A below apply to all seven clients. Examples in the text use 27410447.
The dedicated servers 26404334, 26430253, 27054986, 27094742, 27235125 and 27410843
lack the shape builder and its failure sequence. The dedicated archive omits this renderer's
resources ([resources](resources.md)). A client hosting a world still has one client renderer.

## From the reported instruction back to the table

* At 18d8fc, `movzx eax,byte ptr [rsi]` reads the row index. On a hit, 18d93f branches
  here with RSI pointing at the bucket value. On a failed lookup/insert, 18d8f4 compares
  the returned bucket with the bucket count, then 18d8fa clears ESI. The next instruction
  reads address zero. The caller never gets a failure result.
* ShapeAdd receives the table M in RCX, the device in RDX and the texture record in R8.
  It assembles a six-byte key from record+8 (u16 width), +a (u16 height), +c (u8 levels)
  and +d (u8 format). At 18d8ec it calls A+23a0 (18fc20) with M+20 and the key.
  This hashes and probes for a matching key or an empty bucket. On a miss at the
  insertion threshold, 18fd52 calls A+33d0 (190c50) to grow. There is no grow
  allocator. At 190c67..190c6f a null allocator returns false, so 18fd57..18fd62
  return the bucket count as the out-of-range bucket number. Reusing one of
  128 keys still works. A 129th distinct key takes the failure path.
* The renderer owns M at +1398. The constructor at A+860 allocates a 78-byte
  header. A+900 asks for 5800 bytes, 128 rows of b0 bytes, storing their base at
  M+10 and 128 at M+18. A+b2b requests 128 entries for the map with R9 zero
  (18e3a1), calling A+650 at 18e53c. Map initialization doubles that for probing
  (18df41) and sets the growth allocator and threshold at 18e021..18e032.
  M+28 points to 256 occupancy bits, +30 holds 256 buckets, +48 points to keys,
  +60 to byte values, +70 holds the 128 threshold, +74 the number of entries.
  Two hundred and fifty-six buckets do not give 256 usable rows.
* On insertion 18d953 increments the count, 18d974 stores the old count as a byte
  and 18d97e selects that row. The game initializes its count at row+a8, and for
  each streamed range writes a 24-byte layout returned by its own device query
  (18daf6..18db16). The wrapper A+1f90 calls A at A+1fa8, stores AL directly at
  record+d5 and uses +d6 separately to initialize streaming state. Widening in
  place at +d5 would corrupt the range count.

## Lifetime and consumers

The renderer sets up the texture array at b662c..b665a and constructs M at b668b.
The slots setting is 4000 hex, with slot zero reserved. The boot list comes from
the eight resource types in [vfx §5.2](vfx.md#52-textures-dis-data). After the sort
at c10d8, RBX points at the descriptor pointers and RAX holds the count. The
serial loop skips empty content at c10f3 and calls Register at c1100. Register
first deduplicates the 16-byte content hash at descriptor+8 (b46a3 onward).
Only when levelCount at +4 exceeds the range count at +4c (b48f0) does it append
a 108-byte record, set its +d6, load M at b4942 and call the wrapper. Even
a small texture with zero ranges and a nonempty mip tail can add a shape.
The record copy at bc5b4..bc5da skips the two bytes +e and +f between format and
the content reference. The array has already been reserved for the texture limit.

The registration call is the sole caller of that wrapper, the wrapper the sole
caller of A. Streaming uses the row, not the six-byte map. These are the nine
byte loads from record+d5 followed by scaling by b0 into the array at M+10.

| Function | Reader | RVA relative to A | RVA on 27410447 |
|---|---|---|---|
| update A+ed0 | Current | 1005 | 18e885 |
| update | Queue | 1218 | 18ea98 |
| update | Level | 14d2 | 18ed52 |
| update | Pending | 1632 | 18eeb2 |
| update | Next | 17ea | 18f06a |
| update | Lower | 18b7 | 18f137 |
| update | Upper | 1965 | 18f1e5 |
| request A+20b0 | Request | 2140 | 18f9c0 |
| request | Retry | 21ea | 18fa6a |

A+e70 releases the map, frees the array through the allocator in M+8 by pointer
alone, and frees M. This is renderer lifetime, normally one boot through exit.
Entering another world does not rebuild the table.

## What can add a shape

| Source | Route to the list |
|---|---|
| Model cook, materials, replacements, C# and baked blocks | `tools/modelcook/cook/steps.py` emits material blocks and PNGs. `native/services/vfx/cook/material.cpp` builds the streamed images. `vfx/boot.cpp` serves material resources, reskins and blobs. A definition made after registration can affect a subsequent boot. |
| Buildings and terrain | The renderer collects the blending, GI and world material tables. `surfaces/cook/surface.cpp` builds maps for blocks and surface edits. `surfaces.cpp` serves the merged tables, including shared game maps. |
| Cooked assets, native and managed registrations | `assets/assets.cpp` accepts resources and blobs. Any of the eight types supplied before the renderer pass can contribute. A blob alone changes no descriptor. A folder and a packaged `.kiln` use the same resources. |
| EML, ShroudForge and external tools | A changed archive is already input to the renderer. A texture needs no Kiln registration to be protected. Kiln's EML and hosted ShroudForge journals can identify new content by GUID (the 16 hash bytes). |
| Icons, EMF, effects and run-time pixels | Item icons are UiTextureResource. EMF image_load uses kiln.ui. Particle RenderTextureResource and VfxResource are outside the eight types. A pack's material still counts. Texture overrides encode to the existing header. Decoding, drawing, replacing blob bytes and late uploads do not rerun the boot loop. |

The cook already uses the game's 16×16 constant-map size (five levels).
`vfx/cook/texture.cpp` shares the chain calculation across cold and cached
encodes. Halve each dimension, floor at one and stop after the first 1×1.
That is 11 levels for 1024² and 12 for 2048². An authored 64² PNG retains
its seven levels. Format 8f is BC6H unsigned float, outside the Kiln material
and surface writers. Format 91 is BC7 UNORM, used e.g. for reflectance in
alpha. There is no Kiln flat_size setting. The reporter's clean count of 109,
the exact combinations in those packs and the ten dump states cannot be
deduced from an executable. The optional clean-archive test in
`tools/vfxcook/tests/test_material.py` prints the combinations by format and
marks ambiguous same-hash references. No fixed stock list is assumed.

## Kiln's change

`assets.stream_shapes` requires a measured executable, the layout probes, the
builder, the allocation and every reader in `sigdb/symbols/client.d/stream-shapes.json`.
The edits also compare the live and original instructions. The game allocates
a row for every texture slot (16,384, or 20,480 when Kiln makes the cache
larger, below) and four bytes for a per-renderer page base. The original builder
gets a temporary copy of M pointing at the active 128-row page. Once full,
only the occupancy bits and count are reset for the next page. Already issued
rows stay where they were. A shape requested again on another page may be
built again. Even with no reuse there is at most one new row per registered
content hash. The independent texture slot limit therefore bounds the storage.
The original byte remains the local index. Kiln stores the full index at +e
and changes the nine MOVZX instructions to word reads there, of the same
length. There is no per-frame callback. The game still initializes each used
row, including tail-only rows, and frees the allocation. No pixels change.

`assets.stream_shape_count` is independent. Before registration it counts the
sorted list by content then shape. Stock or unknown takes precedence over
named sources for a shared shape, otherwise the first named source gets it.
The log counts distinct shapes, not duplicate physical rows on later pages.
Journal I/O occurs in on_ready, outside renderer hooks. Missing provenance
cannot prevent the repair. Missing qualification or a missing edit keeps
stock behavior. If the list itself is unavailable only the limit can be logged.

## Room for more textures

The game makes its texture cache for 16,384 places, place zero kept free, and
ends the start at one texture more ("too many streamed textures"). When a start
needs more, Kiln has it made for **20,480**, so 20,479 can be used. Read in the
code of all seven clients. The signatures are in
`sigdb/symbols/client.d/stream-room.json`. RVAs below are of 27410447.

### One number

The renderer's constructor (103600) puts 4000 hex into the settings at +50
(103f36) and calls the cache's constructor (b5ee0), which has no other caller.
That constructor reads the number eight times and nothing else in the program
reads it, so every table follows from it:

| Read at b5ee0 + | Table | With 20,480 |
|---|---|---|
| 439 | content map (+f88): twice the next power of two in buckets, the number itself as the limit | 65,536 buckets |
| 4ca, 53c | records of 48 hex bytes, and their bits | 20,480 |
| 589 | a range of images in the shaders' one table | 20,480 |
| 74c | the texture array, 108 hex bytes each | 20,480 |
| 7a7 | the pool of graphics memory stretches (18e0e0) | **32,768**, below |
| 7b7, 804 | two arrays of four bytes each | 20,480 |

* **The pool** doubles its number (1870ed) and uses it as a mask (187174), so
  it needs a power of two. Its handles hold an element in 16 bits and a
  generation above (187e2c). 32,768 makes 65,536 elements, which fits exactly:
  nothing is kept for "none", a handle is never zero because the generation is
  odd. The pool is not indexed by texture, so it may be larger than the rest.
* **A texture's handle** is its place with bit 16 set (b47a4). Places are read
  as 16 bits. The streamer's lists link them by 16 bits counted from one.
* **The images**: everybody takes places out of one range of 32,760 (8 to
  32,767), in this order: a pair of 1,024, the streamed textures, three loaders
  of 512 (one of them Kiln's second try), 8,192 for the UI and Kiln's own
  overlay pictures, 128 at a time. 20,480 leaves about 2,000 free. That is why
  the number is not larger.
* **A range that isn't there**: fea160 logs it and answers {0, 0}. b6471 stores
  that without a look, and every texture would then be written over somebody
  else's image.
* **Memory**: about 5.1 MiB more in the heap "Game_Render" (450 MiB). What it
  can't give comes out of "Fallback" (512 MiB; 8c305e, neither the heap nor the
  constructor asks to be refused), and the game ends only when that is full too.
  So a full heap is no reason to stay small: Kiln only writes how full it was.
* **Graphics memory**: the small levels of every texture stay loaded, in one
  allocation. 4,096 more need 9 MiB for the usual BC7, BC5 and BC6H textures
  and 19 MiB at most, measured with the game's image settings on an AMD card
  under Windows (`tests/gpu/tail_memory.py` in `native/services/assets`). Not
  measured on NVIDIA. The sharp levels share one pool with a target size, so
  more textures get blurry sooner and don't take more.

### When, and how many

`native/services/assets/stream_room.h` and `stream_room.cpp`.

1. At the entry of the renderer's constructor Kiln counts as the game will in
   its boot list (bfae7): the eight resource types, every content hash once. It
   asks the resource service with every mod and loader in the chain, so it
   doesn't matter who brings a texture or in which form. This count runs in
   every start. It only reads: 4,114 resources, 1 to 2 ms on a desktop processor
   (`tests/archive/count_archive.py` in `native/services/assets`, over the
   installed game's archive), and for the calls through Kiln's hooks about 1 ms
   more, reckoned from what one costs.
2. Up to 16,127 textures nothing more happens: no hook, no write, no line in
   the log. 256 places stay free for what comes after the count.
3. From 16,128 on, or when anything could not be read, the larger size. There
   are only these two. Too large costs 5 MiB, too small ends the start.
4. Then the rows of shapes get their new number and three hooks go in: the
   pool's constructor, the take of a range, and last the cache's constructor.
   When one fails, all go out again and the game's number stays.
5. Before the constructor runs, Kiln looks at the device's list of free images
   (+8d0, or +8c8 on the first two clients). One free stretch must hold the
   textures and everybody above with 1,024 to spare. Otherwise the game's number
   stays: the UI and the loaders store a refused range without a look too.
6. The settings say 20,480 for the length of that one call. In it, and only in
   it, the pool gets 32,768, and a range that is refused is asked for again with
   16,384. Then the map's limit goes back to 16,384 as well, so the game takes
   no texture past the end of its images.

`stream_places()` is the number the cache of this start really has. The census,
the rows and `kiln limits` (`render.stream.hashes`) use it. The cooks run before
the count. They ask `kiln.internal.assets` `stream_textures()`, which says
20,479 as soon as all of the above is possible on this client.

Textures that a mod puts into a resource after the count are not in it; 256
places are kept for them. Nobody has seen a start with more than 16,383
textures in a real game yet.

## The texture table, and what Kiln does when a list is too long (kiln#536)

Static disassembly, client 27410447 (image base 0x140000000). The table has 16,384 places, or 20,480 when Kiln had it made larger; slot zero is the constructor's entry for the zero hash, so 16,383 are usable. The renderer pointer is at [rbp+0x130] in the boot loop's frame.

**What a material does with a hash that was never registered.** The lookup at b6c40 returns handle 0 for an empty hash (hash[0] == 0). For any other hash that is not in the map it calls the fatal at b6d5a: "corrupted streamed texture parameters" (string 0x141404488, error 0x2a). An inlined copy at about bda80 to bdba3 does the same (fatal at bdfe1). So the list must never simply be shortened. The lookup's callers are 60a6e (in 60a30) and d2bce (material load).

**Registration.** Register at b4670 returns without taking a place when the hash is already there (b4717 to b4a06). A new hash that does not fit ("too many streamed textures", b4a24, string 0x1414043d8) stops the game. Its only caller is c1100 in the boot pass (bfad0, itself called only from bf73a). The pass runs once (flag renderer+0x1020, set at c1402 and cleared only by the constructor at b6484), so nothing registers later and no reserve is needed.

**The map** is at renderer+0xf88: occupancy bits at +8, capacity at +0x10 (32,768 buckets), 16-byte keys at +0x28, 16-bit values (places) at +0x40, the threshold at +0x50 (16,384) and the count at +0x54. The records follow at renderer+0xfe8, 0x48 bytes each. The count is written by the constructor (b6384), Register and the destructor (b87c9) only, and the loop after registration walks the records 1 to count-1. All seven archived clients (26404966 to 27410447) read and write these fields with the same instructions.

**The repair.** Before the first registration, a surplus mod texture's hash is written into the map as a further key whose value is the place of a plain 16x16 (or smaller) texture of the game's; the count is not changed. Register then finds the hash and takes no place, and every lookup of it returns the plain texture. The destructor (b8704 to b877b) walks every occupied bucket, so a plain texture's record is released once per name it has. That is safe: 1045170 writes a null image to the same bindless slot again, and 1012ad0 releases the pointer at record+0x30, zeroes it and does nothing when it is already null. The map is checked to hold only the constructor's entry before the first write, and an eighth of the buckets stays empty. No list, resource or code of the game's is changed and nothing runs per frame. The three arrays written are the map's own (allocated at b56f0 for this renderer), and Register writes them right afterwards on the same thread.

**What reads a texture after that.** Only the handle from the lookup (place | 0x10000) and the record of that place, never again the descriptor that was asked with: the ready bit (+0xff8), the bindless index (place + [+0x1018]), the feedback pass (c1c5c: record+0x40, null-checked, and +0x38) and the upload (c20df, ba5b3: record+0x30). So the size, format and mip ranges in a surplus descriptor are never used. Both lookups add one to the 16-bit count at record+0x28, b8d50 and bf30f take it off again, and nothing else reads it.

**All seven clients.** Register, find, both lookups, the boot pass, the card loader (60a30), the material loader (d2920), the release (bf190) and the destructor (b8670) are the same instructions in each, addresses aside. The feedback pass was rewritten in 27234833; the older one treats the record the same way.

**A foliage card** (`keen::CardClusterResource`, 440 bytes) holds four descriptors 0x58 apart: opacity at +0x10 (BC4), albedo at +0x68 (BC1 sRGB), surface at +0xc0 (BC7) and normal at +0x118 (**BC1**, not BC5). The boot pass puts all four into its list (bfff7 to c0068), empty ones too. Every other resource keeps its descriptors in an array 0x60 apart. So a descriptor with a neighbour 0x58 away is a card's. Its mask is the card's shape and its format does not say that it holds a normal map, so the limit never leaves a card's maps out.

**A start within the limit.** The hook makes one count over the sorted pointers, as since kiln#524. New is only that the number of places is read from the map (guarded; an unreadable one counts with 16,384). With fewer than 500 places free it also names who fills the table, from what Kiln holds in memory. Files (the .kfc's keys, the textures' last levels) are read only past the limit.

**What counts as a mod's.** Content the installed game does not have is added. Content it has counts as added only when Kiln knows a mod for these bytes (a loader's change journal, a cook, a blob it serves) and the game's own archive lacks them: a mod can bring bytes the game ships too, and the name goes by the bytes. That archive is the loader's `enshrouded.kfc.bak`, or the installed file when there is none or its build tag differs (a copy from before a game update). A file that cannot be read makes every such content the game's (`stream_limit_original.h`).

**Which plain textures exist.** Client 27410447 as shipped has 14,169 distinct streamed textures. Among them are a flat BC5 normal map (128, 128), BC1 and BC4 constant maps in several values, and BC7 and BC1 sRGB greys, black, white and a few colours, all 16x16 or smaller and named by many of the game's materials. None is a BC7 surface map, so a BC1 one stands in, whose alpha is 1 (reflectance, for the few materials that read it from there). One of the BC7 sRGB greys has alpha 0 and is never used: the game cuts a surface out where its colour map is see-through. The six small BC6H ones cannot be read without an HDR decoder, so nothing says which is dark, and HDR textures are never left out.

**The limit follows the table.** The usable places come from the map's threshold (`usable_textures`, `stream_shapes.h`), so a bigger table moves the limit with it. When the map can't be read it is `stream_places()`, the number the cache was made with (above).

