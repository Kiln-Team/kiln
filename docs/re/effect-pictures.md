# How an effect's pictures get into the pool and out of it

What the client does when an effect starts whose picture is not loaded, and what a mod loader can do when the pool is full. It goes
on where [vfx.md](vfx.md) §10 (the pool) and §11 (the effects' data store) stop.

Addresses are RVAs of client **27410447** (exe `189a2b13…`). The 34 routines of the picture's way are **instruction for instruction the
same** on 26430625, 27054636, 27063612, 27093864, 27234833 and 27410447; `effect_pictures_code_test.py` compares them and translates the
addresses. **[dis]** read in the program's code; **[code-run]** the game's own code stepped through as data against a made-up driver and
disk, on all six builds (below); **[gpu]** run on graphics cards without the game; **[data] [log] [rt]** as in vfx.md; **[hyp]** not checked.

## Short answer
- **An effect whose picture is missing starts late, whole, and without a stall.** The start asks for everything the effect needs, the
  reading happens on other threads, and every frame the start is tried again. Until the last picture is there nothing is drawn. The
  effect's own time begins when it really starts. **[dis] [code-run]**
- **That is how the game treats its own effects.** Only its 11 global effects are loaded ahead; the other 1,600 load at their first play,
  and again whenever they were thrown out. **[dis]**
- **A full pool is the one case the game does not handle.** It throws out idle effects when texture *slots* or the *data store* run out, but
  not when the pool's *memory* does: that picture is given up, and its effect stays invisible for the session. **[dis] [code-run]**
- **Answering "not yet" there and throwing out idle effects of mods heals it.** The waiting effect starts 3 frames later plus the reading,
  the effect that made room loads again at its next play, and the game's own effects stay. **[code-run]**

## 1. From the first play to the first drawn frame **[dis]**

| Step | Where | What |
|---|---|---|
| 1 | `VfxResolve 0x1a2510` | GUID to index, one reference more. If the effect is not in use: pending bit set, `Activate` at once. Two callers: an effect's start (`0x19a0f0`), and the frame update for the 11 global effects |
| 2 | `Activate 0x1b1d90` | asks for all of it together: pipelines, meshes, data block, pictures. Not ready is no error: the effect stays pending |
| 3 | `TextureAcquire 0x18b020` | a record per picture (64 bytes), shared by all effects that name it. New: `TextureTryCreate` at once |
| 4 | `TextureTryCreate 0x18c6d0` | image, view, memory in the pool, then **one request to the streaming threads**. Answers false for "again next frame": the resource is not loaded, the queue has no place, **or the bytes are still on their way**; true once they are there |
| 5 | `GraphicsStreaming`, `GraphicsTransfer` threads | read the bytes, copy them to the card. Up to 128 requests at a time and 128 MiB of upload buffer. Effects and the world's textures have the same priority |
| 6 | `VfxFrameUpdate 0x1b3850`, once a frame | `LoaderUpdate 0x18c590`: takes back freed room, tries waiting pictures again, takes over finished ones. Then `Activate` for every pending effect |
| 7 | `Activate` again | when **everything** is there: writes the pictures' places into the effect's data, clears the pending bit |
| 8 | instance start `0x1ab760`, from `0x1af560` later in the same frame | answers 1 ("not started") as long as the effect is pending; else makes the emitters' memory and the scene record. The picture's layout change and descriptor are in the frame's graph before anything is drawn |

- Steps 1 to 4 and 6 to 8 are on the frame's thread, 5 is not. Nothing on the frame's thread waits for 5.
- **From asking to showing: the reading time, rounded up to the next frame.** **[code-run]**: with one of two pictures there it does not start;
  it starts in the first frame after the last one.
- **What is drawn until then: nothing.** No half effect, no wrong or white picture. **[dis] [code-run]**
- **The effect's time starts at its real start.** The instance keeps no start time before step 8. Kiln's and the FX layer's *end* time does
  run from the call (FX start `0x2a4450`, update `0x2a51c0`): a play that ends before its picture is there is never shown. The picture
  goes on loading, so the next play has it.
- A picture is made once, with the levels the card's setting names (loader `+0x678`). There is no way to a larger or smaller version of it
  later, and effects write no feedback about the size they need, as the world's textures do.

## 2. Out again **[dis]**
- The last play ends: `0x19ed00` takes the reference back. At 0 the effect goes to the end of the **idle list** and keeps everything.
  An effect that is still pending does **not** go there: it stays pending until somebody plays it again.
- Idle list: system `+0x2128` the longest idle, `+0x212c` the newest, `+0x2130` how many (index + 1, 0: none); in the 192-byte effect record
  `+0x00` the one before, `+0x04` the one after, `+0x0c` u16 references, `+0x0e` bit 0 in use or asked for, bit 1 loaded, `+0x98/+0xa0` its pictures.
- `Evict 0x1ae5a0 (system, index)` gives back pictures, meshes, data block and pipelines and clears all of its state, so the next play
  starts at step 1. It is safe for an idle effect and for a pending one without references **[code-run]**, never for one with references.
- `EvictOldest 0x1ae490 (system)` takes the longest idle one. The game throws effects out from `Activate` only (and when the system ends), so
  on the frame's thread in the middle of an effect's start: when it can't get one of the parts, among them a texture slot and the data block.
- A picture whose last user is gone frees its pages when the card is done with the frame: a ring (loader `+0x558` head, `+0x560` tail),
  taken back two frames later in step 6.
- Pipelines go with the last effect that uses them, and are made again off the frame's thread (vfx.md §6.3).
- **Kiln's `Vfx.Prepare`** (`native/services/vfx/core.cpp`, `update_prepared`) uses step 1 and the first line of this section as they are: it plays
  the effect 1,000 km up and stops it when the time is over. The reference is taken at the start (`0x19a0f0`), before any distance is looked at.
  The play gets no end time, since past `cullingDistanceMax` the game destroys an instance that has one (vfx.md §4.1). **[dis]**, not seen in a game.

## 3. No room in the pool **[dis] [code-run]**
`TextureTryCreate` asks the pool's allocator (loader `+0x38`; `+0x48` u32 free pages). A page is the **alignment** the driver asks for a
128x128 image, kept at loader `+0x20` (u64): for BC7 1 KiB on NVIDIA and 4 KiB on RADV **[gpu]**, so it has to be read, not assumed. When the
allocator says no, the game logs
`[graphics] Could not create texture '<name>'`, frees the image, puts the allocator's answer into the record (`+0x38`: **0x27** no room,
0x26 no node left) and returns **true**: done with it. From then on:

- the effect stays pending for good. Room that comes back later does not help, playing it again does not help, and because a pending
  effect is never on the idle list, nothing throws it out either;
- the idle effects that hold the room stay.

So today textures take turns only by accident: when the 512 slots or the data store run out, the game throws out idle effects, and their
pictures' room comes back too. A picture that was refused before stays refused.

### What heals it
Two small parts. The test runs Kiln's own code for them (`texture_turns.cpp`) around the game's:

1. **In front of `TextureTryCreate`, for the effects' loader:** if the original answers true with 0x26 or 0x27, put 0 there and answer false.
   That is the game's own "again next frame". Unless more pages are free than at that picture's last refusal, answer false without
   calling: the image is not made again and the game's log line comes once. With fewer free a call every 250 ms is enough: they may lie
   in one piece now, but in a full pool their number changes in every frame. Every other answer ends the refusal: a picture that got its
   room is answered false too while it is read, and the game has to be asked every frame until it says true, or its effect never shows.
   An error that was there before the call is a failed read's (`0x18cc40` puts it there, and nothing clears it): not "no room".
2. **Once a frame, from the effects' update:** while the ring is empty and less than a working room is free, `Evict` idle effects *of mods*,
   the longest idle first, until it is. If a picture was refused although that much is free, the room lies in pieces: as much again.

kiln.vfx does both since 1.1.1 (`native/services/vfx/texture_turns.h`; sigdb feature `vfx.texture_turns`, whose places and values
`tests/texture_turns_sigdb_test.py` compares on the six builds).

| Case (tiny pool, all six builds) | Result |
|---|---|
| full of idle effects, a new one plays | its picture is asked for after 2 frames, it starts in the first frame after the reading; one log line, one image made in vain |
| the one that was thrown out plays again | back after 3 frames |
| six small idle ones, one large new one | as many as it takes leave in one frame; asked for after 2 frames |
| the working room is free in one piece | asked for at once, no image in vain |
| free, but in two pieces | asked for after 2 frames |
| the game's own effect is the longest idle | it stays; the longest idle one of the mods goes |
| given up while its picture is read, or after it was refused | `Evict` clears it, everything comes back, it loads at the next play |
| the waiting picture takes just the room that came back | it starts, and nobody else goes for it |
| everything in the pool plays | nobody goes; the one that waits starts when one of them ends |

## 4. What it costs the frame's thread **[gpu]**
`run_late_picture.sh` does steps 4 to 8 the game's way without the game: one memory block, a table of 512 textures that frames in flight use,
an upload on another thread and queue, the table's place written when it is there. RTX 3080 Ti (NVIDIA's driver) and the Radeon graphics
of a Ryzen 7 7800X3D (Mesa RADV), three runs beside other jobs on the PC:

| | NVIDIA | AMD |
|---|---|---|
| image, view and place in the pool, 128² to 4096² BC7 with all levels | 1.5 µs | 1.3 µs |
| giving them back | 0.2 µs | 0.1 µs |
| 2048² (5.3 MiB), from asking to the first frame with it, bytes in memory | 1.3 to 3.2 ms | 2.1 to 5.8 ms |
| the frame's own work: usually / the worst frame meanwhile, with starting the thread | 7 to 13 / 61 to 437 µs | 8 to 17 / 59 to 64 µs |
| what the driver asks beyond the levels | 0.01 MiB | 0.05 MiB |

Every frame before read nothing; from the first frame with it, all 262,144 blocks were right. A shader with a wrong expectation fails the test.
Not measured: an Intel card, a separate AMD card, Windows drivers.

## 5. How long the reading takes
The bytes of mods' pictures lie in Kiln's content file on Windows 11, and in memory on Windows 10, Wine and Proton
(`docs/kiln/services/assets.md`). There a late picture never touches the disk. From a disk, one file read cold on this PC **[rt]**, median and slowest:

| Picture (BC7, all levels) | NVMe, ext4 | NVMe, btrfs | hard disk, reckoned **[hyp]** |
|---|---|---|---|
| 256², 0.1 MiB | 0.2 / 0.3 ms | 0.2 / 0.6 ms | about 15 ms |
| 1024², 1.4 MiB | 0.9 / 1.4 ms | 1.8 / 3.1 ms | about 30 ms |
| 2048², 5.4 MiB | 2.7 / 76 ms | 5.1 / 6.4 ms | about 65 ms |
| 4096², 21.4 MiB | 9.2 / 24 ms | 13 / 28 ms | about 0.2 s |

The hard disk is 12 ms to find it plus 110 MB/s, with nothing else reading; none is in this PC. For whole effects of the mods in §6 that makes
38 ms in the middle, 139 ms for nine of ten and 441 ms for the largest (11 pictures, 32.4 MiB). While the game streams the world, a
request waits its turn among up to 128. The second time Windows has the file in memory.

## 6. What real mods bring **[data] [log]**
Counted from the packages on this PC (levels in pages of 64 KiB):

| Mod | Effects | Pictures | Full size | One level less | One effect: middle / 90 % / largest |
|---|---|---|---|---|---|
| GlimmerFX 0.1.4 | 135 | 79 | 123.2 MiB | 33.2 | 2.9 / 17.6 / 32.4 MiB |
| War Horse 1.0.0-beta.8 | 260 | 51 | 83.7 | 22.7 | 0.5 / 6.8 / 23.1 |
| More Spells 0.3.10 | 232 | 93 | 53.6 | 16.4 | 0.3 / 3.5 / 11.7 |
| Effects of the six armor sets 0.1.0 | 46 | 8 | 4.1 | 1.3 | largest 1.4 |
| Heights 1.0.0 | 13 | 22 | 3.5 | 1.7 | largest 1.1 |
| **All five** | **686** | **253** | **268** | **75** | |

In a real session with four mods Kiln's log says 141 MiB of mods in a pool of 434 MiB, 507 effects held, all ready after 1.7 s, and 695 KiB
of settings for them. The five together need 253 of the **365 slots** the game's own 147 pictures leave: on every card, however large, the slots run
out after one or two more mods like these.

## 7. Only a running game can show
- That an effect played 1,000 km up stays loaded for as long as Kiln keeps it (`Vfx.Prepare`), as the code says.
- That a late first play looks right to a player, and how late it is while the world streams from a slow disk.
- That the game's threads really are where the code says while Kiln evicts (the code allows no other reading, nobody has seen it).
- What Windows drivers for AMD and Intel cards take for step 4, and how often the pool's free room lies in pieces after hours.

## Tests
- `native/services/vfx/tests/effect_pictures_code_test.py` (with `code_stepper.py`): steps through the game's routines as data. It never
  starts the program. Without a copy of the client it says so and passes.
  `tools/run exec <worktree> --need game-exes -- python3 -B native/services/vfx/tests/effect_pictures_code_test.py --build 27410447`
- `native/services/vfx/tests/run_late_picture.sh`: `tools/run exec <worktree> --need gpu -- bash native/services/vfx/tests/run_late_picture.sh`
