# Planned creature legs on the game client

Since 0.2.0-dev.33.43 (mod API 0.2.83), experimental. The author entry is
[Legs that plan their steps](../kiln/modding/animations.md#legs-that-plan-their-steps).
The client feature is `creatures.leg_solver`. Its only write is the rotation array of the last pose on the
evaluator's stack, just before the slot builder. A mod can opt in for a template that has an ordinary cooked
generic foot solver. No animation asset, worker, render matrix, server pose or graph clock is patched.

## Order on 27410447

1. The graph jobs at RVAs `0x94de80` and `0x94e0d0` use `0x94e3a0(instance, pass)` and the evaluator at
   `0x935870`. The first pass mixes clips and layers. At `combat.graphEval.poseReady`, pass 0, copy only the
   parent indices for a matching client template. The hierarchy pointer at the start of the stack is temporary.
   The job copies the local pose through `0x92b2c0` and clears the stack's hierarchy pointer at `0x94e5f8`.
   Looking up parents from that stack during the next job would be too late.
2. Program 603 reaches the [generic foot worker](foot-lead.md) through `0x3095c0` and `0x38f220`.
   Observe `anim/FootResult` at `0x38f614` only on its last leg. The worker also reaches this point on a
   distance skip. R14 is the instance, R13 the definition, RDI the zero-based leg and RSI the count.
   The node state and temporary ray start at `[rbp-0x58]` (pointer) and `rbp-0x20` (inline). The game
   retains its own results. Copy the mixed locals and run the planner on private storage here, while this
   callback has the physics context.
3. For each request, copy the 128-byte ray. Preserve the world, mask, exclusion entity and transform.
   Put the requested world position in the foot, set down to (0, −1, 0), above to zero and below to the
   requested length. Call `creatures.footRay` at `0x38f6e0` through the gate with −1 as the third
   argument. An updated valid contact returns world Y in metres and a unit normal. An updated empty cast
   returns Miss. Unavailable, skipped or incoherent results return Unknown. A malformed hit, out-of-bounds
   request or ninth request rejects the plan. No physics access occurs in either pose callback.
4. Pass 1 uses the mixed span as PostProcessInput. The generic solver at `0x930140` runs as usual. It writes
   the node stamp from the instance counter at `0x930191`, sets its initialized byte at `0x9302ea`, calls
   `0x91be20` for enable and weight and reads those values at `0x930305` and `0x93030a`. Read the current
   state and optional strength again on this pass. The ray worker can only see the previous node enable.
5. The [bone layer](bone-layer.md) already observes the call at `0x935c61` before `0x92b3f0` builds the
   slot matrices. The new observer uses that same typed gate. RDI is the instance, RCX the pose stack, R14
   the graph, R15B the pass. The slot output at instance +0x640 is downstream. On pass 1 alone, resolve the
   node again with the [animation time](animation-graph-time.md) map walk, validate the live top pose and
   commit only the selected turns. The job copies that stack to the finished span afterwards. Thus the slots
   and skinning see the same edits. No graph is forced awake. A later independent observer can still edit it.

The Riders offline slot experiment on this client reported 4,044 pass-1 evaluations with bit-identical mixed
input, 2,692 deliberately edited poses and 1,352 controls. It compared 32,352 slot translations against forward
kinematics, with a maximum difference of 1.06 mm. It exercised the boundary with a known test turn. Kiln's
adapter and the walking algorithm still need separate checks in a running client.

## Matching and storage

`sigdb/symbols/client.d/leg-solver.json` composes the existing worker, pose, node-map and entity-map
captures with the following observations. Offsets below are hex on the measured builds.

| Object | Reads |
|---|---|
| Instance | +fc4 client kind 1, +fb0 entity, +508 two passes, +560 graph and +588 rig handles, +420 counter, +1b8 graph ns |
| Inputs | +318 four ID pairs (state key 5d2bfb0a), +1c0 up to sixteen name/float pairs for optional strength |
| Body at +3d8 | signed 32.32 XYZ, Hamilton xyzw, scale XYZ. World metres, Y up, Z forward, X right |
| Generic node | definition ID and reflected GenericFeetIKSolver type, +8 signed relative chain hash list, +c count. State +4 update stamp, +50 weight, +54 enable, +55 initialized |
| Chains at +440 | pointer/count, d0 bytes per entry, +cc hash and first pointer/count for the ordered u16 joint indices |
| Mixed span at +630 | pointer/count of 48-byte parent-local rows. Quaternion, translation and scale, each a float4 |
| Stack at +5e0 | hierarchy pointer, +18 buffer pointer and byte capacity, +28 frame bytes, +30 depth, +38 padded joint count |
| Hierarchy | +30 count, +18 signed displacement from that field to u16 parents (ffff for root) |

The stack stride must be the joint count rounded up to four. Frame bytes must equal 48 × stride + 16.
Require positive depth, room for all frames and a top disjoint from the input span. The three float4 arrays
start at byte offsets 0, 16 × stride and 32 × stride. Copy only 16-byte rotations back. Keep even the fourth
lanes of positions and scales. A fault during a write attempts to restore saved rotations and disables this
feature. The game keeps its root and pelvis work, plane history, attachments outside the chains, event timing
and sound triggers. Slots attached to an edited leg follow that leg. A separate clip reference on the root
stays where the clip put it.

A registration is immutable, keyed by template GUID with owner, generation and full solver ID. The private
host table uses an optional size-checked tail of `kiln.internal.foot_lead`. The two modes cannot claim one
template together. Load checks names and rest data. At both callbacks require a current client entity record,
a matching template, exact chain count, hashes and joint order. A parent must precede its child, each chain
must be contiguous, scale uniform along the chain and ancestors, and the base must have a parent outside
all chains. The root and shared ancestors cannot be registered. Check at most 32 parents and links per leg.

The v1 foot-lead prefix points to a private planned-feet v2 table. Its size, version and leg row size must
match the managed reader (48-byte table, 168-byte row on x64). The managed reader rejects nonfinite inputs.
It sends NaN for each omitted optional tuning value. Each registration starts with fresh `LiveTuning`
defaults, applies the supplied values per leg, then checks the effective ranges. The table also exposes the
two threshold defaults so the managed client can name a single override that crosses its defaulted partner.

Pictures and client steps do not go one to one. The client world has 60 steps a second. Above that rate the game
poses the creature in pictures without a step as well, and Kiln's client Post does not run in them. Below it several
ticks can pass in one Post. The creature's step advances when the graph's update counter changes, the clock moves
back or it advances by at least 1 ms, in whichever phase sees it first. Client ticks date the published landings
and bound the lifetime of cached ground and unused tracks. The instance and entity record each have an opaque
equality token. The join also checks entity, registration generation,
graph, rig, step, update counter and graph time. A second instance of the same entity (a portrait) gets no plan while
the first one is drawn. The same pose asked for twice gets the same turns, without a second step.
No borrowed address survives the callback. One reserved track has one writer. The registry lock covers
reservation, publication, retirement and the guarded writes. It is released before queries and solver work.
A retiring owner or world invalidates even a job currently in a cast. Its track stays reserved until that job
returns. Client Post checks the entity record and template again before publishing or retaining a snapshot.
One native read copies every landing and per-leg fade weight under the same lock. A snapshot lasts 15 ticks
(0.25 s) including its publication tick. Then its count is zero and the next picture starts with fresh ground
even if the hidden graph's clock stopped. Post uses the game's clock delta and dates new poses at the end of that interval.

A picture with an unchanged graph clock can repeat active turns while the solver remains enabled in the same
state and at the same strength. The next step measures from the last plan. A picture without a ground worker
can use pass 1 to plan over ground sampled within 50 ms of graph time and three client ticks. The worker
refreshes its cache after 12 ms or a gap of more than one tick. Between refreshes it can project a surface
within 0.25 m. A miss applies only to the tested segment. New places and unknown results can require extra rays.

## Planning and continuity

The ABI between host and walker is `native/services/creatures/leg_solver_api.h`. The walker receives
parent-local mixed joints, parent-local rest orientations derived from body-space rest, the last committed
turns, and dt in seconds (1/60 on first use, where no speed is measured, otherwise the positive graph-time difference
capped at 0.1). Every fade and speed runs on it, so the legs move at one pace at any number of pictures.
The host converts signed limits relative to rest into absolute bends about the supplied axis. That axis is
a rig axis of the rest pose and turns with the joint above: `axis_now = parent_now * conj(parent_rest) * axis`.
In the parent's own frame it never moves, so a bend depends on that joint's own turn alone and aiming the
ball base leaves every bend as it is. Legs turned outward are measured correctly. Project
incoming and outgoing links onto the perpendicular plane and take atan2 of the signed cross and dot.
Check the resulting bends, reach and ball aim on the private solution and again on the actual final
translations and scales. Validate history, ray count, finite unit normals, landing points, unit rotations
and every unowned byte before accepting a candidate.

The reference uses one ray per leg and solves a triangle from base to first hinge to ankle. The axis-parallel
component is fixed, so solve its projection with the cosine rule. Clamp the bend, rate-limit the ball aim
correction, then bring any hinge the clip itself bends too far back to its limit. The full walker is a one-include replacement
in `leg_solver.cpp`. Body guidance fields are informational only.

An unknown ray keeps a usable landing for up to 0.25 s of supplied dt. A known miss releases stance. Without
ground beyond that interval, or with a missing, stale or rejected candidate, release the whole animal from
the last actually committed rotations. Reversals start there too. Each joint follows the shortest arc to the
current target, with a step limited to 180° × dt / that leg's fade time and at least two updates per fade.
The target can move and extend the fade. The public per-leg weight follows the smallest interpolation
fraction used by its joints on that step. The game end can lie outside author ranges. Once released there
are no writes. A new instance, graph, rig, generation or world and a counter or clock that runs back reset history. So
does a clock gap above 250 ms or movement beyond min(3 m, 0.25 m + 50 m/s × elapsed), with at least one client step
of 1/60 s counted as elapsed. Invalid memory
layout, ownership or counts prevent writes immediately. No previous valid pose means there is nothing to fade.

## Static pins and cost

The direct call signature in `sigdb/symbols/server.d/bone-layer.json` is inherited on the client.
`native/services/creatures/tests/leg_solver_sigdb_test.py` verifies the image SHA-256, resolved fields,
foot worker and helper, the offsets of the stack and slots and the direct slot destination. It also damages
the call in a private byte copy to test an unavailable place. The oldest image came from the matching hash cache.

| Build | FootResult | FootRay | PoseReady | Slot builder |
|---|---|---|---|---|
| 27410447 | 38f614 | 38f6e0 | 935c61 | 92b3f0 |
| 27234833 | 38f614 | 38f6e0 | 935b91 | 92b320 |
| 27093864 | 38f524 | 38f5f0 | 9357a1 | 92af30 |
| 27063612 | 38f3f4 | 38f4c0 | 9356a1 | 92ae30 |
| 27054636 | 38f3f4 | 38f4c0 | 935731 | 92aec0 |
| 26430625 | 38abb4 | 38ac80 | 92f101 | 9248a0 |
| 26404966 | 38aad4 | 38aba0 | 92f021 | 9247c0 |

For N joints and padded stride S, two mixed reads, one final pose and two parent lists total
100 × N + 48 × S bytes from game memory. At 110 joints that is 16,376 bytes, at 186 it is 27,624.
Add three guarded template lookups, two chain checks, a node lookup, transforms and inputs, the private
working copies, two range checks per leg and up to 16 bytes written per registered joint. There are at most
eight extra ray calls per update. Each tracked creature also needs one guarded record and template lookup per
client Post. The first planned registration reserves roughly 8.8 MiB for 128 reusable
tracks with both pose buffers, two plans and saved rotations. Templates cost about 9 KiB each. No frame
allocation in the adapter. The estimates count work, with no measurement of frame time or visibility cutoffs.
