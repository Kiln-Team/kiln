# Voxel ray and the ray grid (kiln.queries)

What kiln.queries relies on, from the dev.28 research (server Steam build 26430253, client 26430625; the functions are
the same on both sides). Signatures: `sigdb/symbols/server.d/queries-voxel.json`.

## The ray
`queries/VoxelRay` (server RVA 0x6ac7e0, client 0xa0f770), Windows x64:

```c
void* VoxelRay(void* hit, void* voxelGrid, const float from[4], const float to[4], const uint8_t options[4]);
```

- Argument 1 is the output, argument 2 the `ecs::VoxelGrid` singleton of the world.
- `from`/`to` are world metres as floats, read with aligned loads: 16 readable bytes at a 16-byte boundary each.
- `options[0]` realm index (not checked by the function), `[1]` unknown (0), `[2]` stop at a cell whose data is not
  loaded (1), `[3]` skip thin terrain in the occupied-cell test (1, as the game's own ground and sight tests).
- A segment whose float length is at or below the constant at `queries/RayMinLength` (1e-20f) returns at once with
  "available, no hit": nothing was looked at.
- It walks half-metre cells, reads voxels only (no collider), and writes the realm's cell cache while it runs: tick
  thread only.

Hit record (32 aligned bytes are enough; 21 are written):

| Offset | | |
|---|---|---|
| +0x00 | float[3] | intersection point, valid with the hit flag |
| +0x0c | u32 | material id of the voxel |
| +0x10 | u16 | raw voxel |
| +0x12 | u8 | data was available |
| +0x13 | u8 | hit |
| +0x14 | u8 | the last cell visited was outside the realm's ray grid |

## The game's physics ray (read on build 27410843, not used)
`Build.RaycastProps` (since 1.0) tests each prop's box in managed code. The game also has a ray against its own solid
colliders, which would give true shapes. It is in sigdb as `world/PhysicsRay` (`world.physicsRay`, server RVA 0x6adc50,
client 0xa13c70, both `static`). This is what reading the server's code shows. None of it has been called or seen live.

- `hit* PhysicsRay(hit* out, ColliderSystem* system, const float segment[8], uint32 ignoreA, uint32 ignoreB,
  uint32 mask, uint8 flags, void* options)`. The "physics" argument of the sigdb entry is the `ecs::ColliderSystem`:
  it reads `[system + 0x1a0]` (`queries/volume.physics`, the scene `queries.collider_volume` queries) and calls
  0x6add60, or, when that is null, `[system + 0x118]` and 0x6acec0.
- Record, 0x70 bytes: `+0x00` u8, 0 a hit and 0x1f none; `+0x0c` u32 the collider's entity; `+0x14` float[3] the
  point; `+0x20` float[3] the normal; on the 0x6add60 path `+0x64` the squared distance.
- `flags` 0x20 skips back faces, 0x40 skips entity ids 1 to 0x3ff (players). Callers pass `mask` 0x21 or 8.
- It returns the nearest hit only. On the 0x6add60 path the whole list comes from 0x6125e0 (records of 0x78 bytes),
  from which the wrapper keeps the smallest fraction. "Every prop along a line" needs that list, or repeated casts
  that can skip only two entities.

## Outside the grid reads as "loaded, empty"
The per-cell reader (`queries/VoxelCellRead`) answers 0 (data), 3 (chunk missing: queued, the ray stops and clears
"available") or 0x47 (outside the realm's ray grid). The ray treats 0x47 as an empty cell and goes on, so a segment
that leaves the grid can come back "available, no hit". +0x14 only remembers the last cell. kiln.queries therefore
tests both endpoints against the grid box before the call, with the reader's own arithmetic on the floats that are
passed: `d = p - origin` (float), `d >= 0`, `int(d) >> shift < count`.

## Layout (all captured by sigdb, none a literal in the service)
`ecs::VoxelGrid`: realm array pointer and u64 realm count (`queries/grid.realms`, `queries/grid.realm_count`); a realm
entry is `queries/realm.stride` bytes and starts with the pointer to its ray grid. Ray grid: float3 origin
(`queries/ray_grid.origin`), u32 chunk shift, horizontal and vertical chunk counts. These are the ray cache's grid
values, not the `VoxelWorld` tile geometry `Build.Grid` reports.

### The path query's fields
The path half (`sigdb/symbols/server.d/queries-path.json`) writes nine fields of the game's path query, all
captured: start, target, the iteration limit and the moves from the base defaults (`@queries/base_query.layout`), and
five from two readers of the query:
- `queries/QueryNormalizeBlocks`: the function that copies a query for one path grid and halves each search
  distance and free-space value unless that grid's cell size says otherwise, one block per field, horizontal and
  vertical in turn. Its second, fourth, fifth and sixth blocks give `queries/query.start_search_v`,
  `queries/query.target_search_v`, `queries/query.space_h` and `queries/query.space_v`. The pattern starts at the
  instruction before the first block, since the blocks differ only in their offsets. One strategy per build shape:
  server 27054986 (0x614a30) still reads the query's u32 fields at the same offsets but stores the per-grid copy as
  bytes (`movzx` + byte stores at +0xf0..+0xf7), and reads the later blocks through r10, so the 26430253 pattern no
  longer matches there. Until 0.2.0-dev.32.4 this was the probe `@queries/query_normalize.layout`; a probe needs every
  strategy to match, so the per-build strategies live on a site of their own.
- `@queries/query_target_type.layout`: the search driver's test of the target type against 1
  (PreferClosestTargetNode), which gives `queries/query.target_type`.

Both match once on the server and once on the client (0xf4, 0xfc, 0x100, 0x104 and 0x36 on Steam builds 26430253 and
26430625, and on server 27054986). kiln.queries requires the audited offsets before it writes. The normalizer's identical blocks can be
reordered without breaking the pattern; a changed capture therefore disables paths until the new layout is verified.

## Seen in the lab (dev28-01-world-queries, no player)
1000 of 1000 downward rays hit natural ground (material 0x2f2607aa); a 2-cell wall of terrain voxels 0xff01 and one of
building voxels 0xff81 both stop a ray 1 mm before their face, from either side; before `Build.Load` every ray is "not
loaded"; after a voxel write the ray sees the change a few steps later.

### The path result record (per build)
`queries/GetPathQueryResult` copies a finished query into the caller's record. kiln.queries reads the points pointer
(+0), the u64 point count and the PathfindingResult byte, all from sigdb captures of the function's own stores
(`queries/pathresult.count`, `queries/pathresult.counter`, `queries/pathresult.result`), one strategy per build shape:

| Build | Record stride | Counter | Result byte |
|---|---|---|---|
| server 26430253 (0x6533c0), client 26430625 (0x9b7530) | 0x1a0 | u32 +0x20 (`mov` / `89 47 20`) | +0x24 |
| server 27054986 (0x656fa0) | 0x178 | u16 +0x20 (`movzx` / `66 89 47 20`) | +0x22 |

The game's own callers on 27054986 clear `word [out+0x20]` and `byte [out+0x22]` before the call and test
`byte [out+0x22]` after it. Every strategy stores the result byte right after the counter, so the counter's width is
the distance between the two captures; kiln.queries does not read the counter, but checks that the whole record fits
its 0x28-byte buffer (`path_core.h` `path_result_layout`). A pair of captures that is no record a strategy stores
turns only `queries.path` (and `queries.reachability`) off, with the reason.


## Extended path schema qualification (emf-move, upcoming 0.2.47)

The new native Ex slots reuse `queries.path`'s build-gated PathQueryDefaults/Create/Get/Destroy functions and
`path_layout_supported`'s exact 0x110-byte schema. The additional query blocks are the matching EMF 0.6.22 MIT
`path_service.cpp`/`path_glue.cpp` schema: required/forbidden node masks at +0x5c/+0x60 (target masks +0x64/+0x68),
20 f32 costs +0x6c, three **f32** height differences +0xbc, flag +0xca, horizontal start search +0xf0 and profile room
+0x108/+0x10c. Move mask/jump bytes use the already captured moves offset. Existing GetPathQueryResult patterns
include the auxiliary array pointer/count stores +0x10/+0x18; this schema interprets them as per-point door IDs,
retaining only OpenDoor steps. The two captured counter/result layouts are unchanged (+0x20 u32/+0x24 and
+0x20 u16/+0x22). Unknown captured layouts refuse before engine calls.

Profile and NPC component leaves come from `kiln.types` by name with exact size/bounds checks and guarded copies;
no generated component record is compiled into these new services. The source-level schema is host-tested with
fake engine leaves and shifted reflection; these additions have **not** yet been qualified by merged-branch
realexe/fptool or a live game in this lane. No sigdb entries or build holds were changed here.

## Client physics surfaces

Since 0.2.0-dev.33.43 (mod API 0.2.83). Static inspection only. RVAs below refer to Steam client 27410447.
`native/services/queries/tests/client_ray_sigdb_test.py` checks that file and the other five pinned clients.
The table appends `client_rays` at byte 240. The server's voxel ray reads the realm's scratch between steps.
`GroundHeight` and `ShapeCast` sample half-metre cells. The server placement overlap returns contacts for a box.
None supplies this client surface read.

### Where a call is safe

- Client SimStep `0xa334b0` calls StepPrograms `0x9b4d20` at `0xa336ca`. A slice can run inline at
  `0x9b55be` or on a worker via `0x9f5ce0`, which calls ProgramRunner `0x9b5e30` at `0x9f5d34`.
  `0x9b54aa..0x9b54f7` selects world-thread work for flag `0x400` and, depending on the storage setting,
  flags `0x200` and `0x4`. The join at `0x9b56d6` calls `0x8f7420`, the same wait as WaitWorldJobs
  `0xa34620`. Client network application is outside this interval. See [world](world.md) for the slice
  prerequisites, queue application and stability of the client entity map.
- Program 603, `client_generic_feet_ik_raycast` (flags `0x201`, reads ColliderSystem), calls `0x38f220` at
  `0x309656`. The mask loop at `0x38f30a..0x38f348` sets bits 3 and 0. At `0x38f605` it calls
  `0x38f6e0`, then `0x38f8db` calls `0xa13c70` with the excluded entity. Program 600,
  `client_update_animation_graph_2` (flags 1), can run on a worker and has no ColliderSystem dependency.
  The scheduler alone therefore cannot exclude the writer from an animation wrap.
- Kiln dispatches a stage in `world/wraps.cpp` through `run` and `call`. The managed
  `ProgramWrap.cs` route through `Run`, `Iterate` and `OnEntity` stays on that stack. The private wrap
  table checks the thread-local frame, active client stage, storage identity, admission and step. A Replace
  can re-enter game code with its frame still installed, so only Before and After qualify. Prediction shares
  the program table and has a different storage. No permission follows a task posted from a wrap.
- The client Pre caches the voxel interface and ColliderSystem singleton with world pointer and session.
  The query checks the live session, step, local player, matching storage and all streaming tiles touched by
  the segment's X/Z bounds. It also holds a shared lease until the last read. STOPPING takes that lease
  exclusively and forgets the binding before the original world destructor runs. The constructor stores
  the physics pointer at `0x998a81` after `0x9848d0` initializes it. The destroy path from `0x9a8ce0`
  via `0x9aa5e0` frees that object at `0x9aaea4..0x9aaeb9`. No physics or hit pointers escape the batch.

### How the collector and lock work

`0xa13c70` takes the physics pointer from ColliderSystem + `0x1a0`. Kiln refuses a missing pointer.
The selected path at `0xa13d80` sets up an initially 64-entry growable list and calls `0x9797e0` at
`0xa13ef2`. The latter spins on the reader at `0x8bf2c0`, builds the filter, enters the cast and optionally
asks about water. Kiln uses only the two inner typed calls under the same lock, with one acquisition attempt.

1. The client writer `collider_system_client` (flags `0x405`) goes from `0xa243a0` via `0xa29a70` to
   `0xa24750`. It adds `0x10000` to the word at physics + `0x1c` at `0xa2477f`. The low half counts
   readers. A nonzero high half, saturated low half or failed compare/exchange yields `NotNow`.
   The reader releases with one atomic decrement as at `0x9799c2`. Tile checks precede this lock.
2. `0x9b7270` gets a 72-byte filter, flags zero and mask `1`, `8` or `9`. It writes the body mask at
   `+0x10` and broadphase layers at `+0x40`. `0x3c1d0` takes a list, the scene pointer at physics + `0x10`,
   two aligned float4 endpoints, the filter and two excluded IDs. The predicate at `0x39650` rejects
   either nonzero ID against body entity and owner (`+0x60` and `+0x64`). The second ID is the local player
   in static mode. This narrow-phase entry calls `0x580480` with a segment. It offers no radius.
3. AddHit `0x37b50` increments the number seen at `0x37d09` before checking capacity. With a null grow
   function it drops excess hits safely. The cast returns the number seen at `0x3c36a`. More than 64
   means unknown. A changed buffer or inconsistent count disables this row. The stride is 120 bytes,
   flags start at 8, point at 80, normal at 92, fraction at 104 and entity at 108. Kiln picks the smallest
   accepted fraction from unordered hits, as at `0xa14020`. It returns the collider point and unit normal.
4. The game's optional player check at `0xa1406a` skips IDs 1 through 1023. In static mode Kiln also requires
   `StaticClientCollider` on entity hits, which `static_collider_client` writes for static props. It skips
   `ClientActor`, `MovementCollider` and `DespawnLink`. Only component presence is tested, via the unhooked
   GetComponent entry. No component payload is read. A moving or linked prop can consequently be left out.

Use `python3 -B -I native/services/queries/tests/client_ray_sigdb_test.py --binaries DIR` on the saved clients.
The profiles measure the program descriptors, mask, writer and reader, collector, call targets and join.
Each of four damaged probes must remove the feature. A verified build and a record qualification are both
required at runtime. A tile being loaded does not prove every prop in it has finished registering.
No runtime timings have been taken. Budget roughly 5–20 microseconds per short ray as an engineering
estimate, with additional cost for dense scenes and entity checks. Measure in the actual wrap before scaling up.
