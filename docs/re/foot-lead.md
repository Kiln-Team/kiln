# A forward sample for a swinging foot

Since 0.2.0-dev.33.43 (mod API 0.2.83). See [Foot solvers](../kiln/modding/animations.md#foot-solvers)
for the block and the read. This is a client presentation feature. The RVAs below are from client 27410447.

## One temporary contact

`client_generic_feet_ik_raycast` at `0x38f220` is shared by the screen and the hosted server. It has the
entity in ECX, the instance in RDX, the physics world in R8 and the solver name in R9D. `0x939a60` returns
the generic solver's definition at [RBP−0x68] and its runtime state at [RBP−0x58]. The definition inherits
`AnimationNodeDefinition.id` at +0. Its chain array is at +8 and its count at +0xc. The loop keeps the
definition in R13, instance in R14, leg index in RDI and count in RSI.

`anim/FootResult` at `0x38f614` is the increment after either a cast or a skip. Kiln observes the registers
and can write just that leg's temporary hit. The entry point is a search scope. There is no entry detour,
no replacement for the whole worker and no hook on the later feed. RBP is RSP+0x100. The array pointer
is at RSP+0x50, so [RBP−0xb0] + 40 × index locates the contact. The temporary entry holds three float
triples at 0, 12 and 24 (animated world point, hit point, normal), followed by hit and updated bytes
at 36 and 37. Preserve the two padding bytes. At `0x94e2c0` the feed reads updated before hit and leaves
the cached contact alone on a skip. The point at 0 participates in the next distance check. Preserve the
current joint there even when the surface came from ahead. If the next ray is skipped, feed the saved
underfoot contact once to clear our preview from the cache.

The ordinary helper is `anim/FootRay` at `0x38f6e0`. It gets an output pointer, the address of the ray
at RBP−0x20, and −1.0f in XMM2. Its input is copied for the extra call, on the same job and without
the registration lock. Only the animated foot X and Z change.

| Ray offset | Value |
|---|---|
| +0, +8, +0x10 | excluded entity, physics world, collision mask. The worker builds 0x09 (World and Solid) at `0x38f30a..0x38f348` |
| +0x14, +0x20 | animated joint in world metres, down direction |
| +0x2c, +0x30 | standing height difference and start offset. The ray spans their sum at `0x38f81a..0x38f824` |
| +0x40 | body transform. Columns 1 and 3, counted from zero, give up and origin. See `0x38f37a..0x38f3a1` |

## Which foot

With no positive lead, no tap or step subscription is installed. While another creature is using the tap,
unrelated generic workers encounter its dispatch and a solver filter. A positive filter bit alone never
authorizes a change. Match the client kind, template GUID from the client entity record, complete solver
id, leg count and enabled leg. The client asks for instance kind 1 and the server for 0 or 3, as in
`sigdb/symbols/client.d/body-feet.json`. The entity map is read with the guarded reader of
[animation time](animation-graph-time.md). The full setup and instance identity are checked again after
the cast. Release of a mod removes its records synchronously. Client world changes clear all samples.
Client Post publishes just the current step's targets, expires unused tracks and can remove the last tap.

The generic solver writes the inverse of disableIK at node+0x54 (`0x91be20..0x91bef6`). The worker runs
before that update. Also test the current state on entry to a state in `feet.off`. The graph compares
input 0x5d2bfb0a in the four id pairs at instance+0x318 against the cooked state ids. The angle cosine is
stored at node+0x58 by `0x91a730` and the comparison at `0x91cc31` is strict. The graph clock at
instance+0x1b8 is in nanoseconds. Use the change in this value between actual samples, including when the
graph runs less often than the screen.

## The common calculation and a walking test

Include [foot_lead.h](../../native/services/creatures/foot_lead.h) in a C++20 harness. Keep one
`kcr::foot_lead::Track` per leg. Supply `Frame` with the animated world joint and entity transform
before IK, its rest Y in model metres, graph time in ns, the two ray limits in metres, angle cosine,
seconds, motion source and enabled flag. `here` is the actual downward result. The callback takes the
predicted **joint** position, so apply startOffset only inside the ray. For example, with a function
`down(Point)` returning an optional hit and `feed` accepting a hit,

```cpp
auto answer = kcr::foot_lead::sample(track, frame, here, down);
feed(answer.replace.value_or(here));
```

A completed miss has updated = 1 and valid = 0. No answer is an empty optional. A skipped current
cast has updated = 0. The function uses no game pointers. It projects by horizontal displacement ×
seconds / elapsed time. Body mode projects from the foot using measured body travel. Both modes
require a moving foot above its model-space standing height. A gap over 250 ms, motion over 50 m/s
or a discontinuous clock starts a new measurement. A higher reachable preview is eased in and out
with a cubic smoothstep over up to 40 ms (half the lead for short leads, at least two samples on entry).
Its plane is placed at the current foot's X and Z to avoid extrapolating a slope backwards. The target
is the Y of this plane before the ordinary blend. A miss can fade only the excess over the current
surface, for less than the configured lead. A missing answer makes no replacement.

## What the solver does with it

On 27410447, `0x91651e` takes `blendPlaneVelocity` from the settings. The subtract, multiply and add
at `0x916589..0x9165d5` apply a share of the remaining difference per evaluation with no multiplication
by frame time. At `0x93044d..0x930513` the generic path computes a per-leg weight from
`disableIKFootMinDistance` and `disableIKFootMaxDistance` and stores it at leg+0xb8. At `0x93061c`
it writes 0x3f800000 (1.0f) to the weight argument of the call to `0x9485b0` at `0x93069f`. Those two
distances therefore cannot release the foot.

[The step test](../../native/services/creatures/tests/foot_lead_test.cpp) puts the vertical face of a 0.35 m
step halfway between two 60 Hz samples. The foot is in swing throughout, the body moves at constant speed,
the initial plane is level at Y=0, and each evaluation applies `y += (aim - y) * 0.4`. These are predicted
flat-plane elevations in metres. A real hoof also depends on the animated lift, the chain and its reach.

| Speed (m/s) | Body lead (s) | Projection (m) | Last sample before edge | First sample across |
|---:|---:|---:|---:|---:|
| 2.4 | 0 | 0 | 0 | 0.140000 |
| 2.4 | 0.05 | 0.12 | 0.249200 | 0.289520 |
| 2.4 | 0.10 | 0.24 | 0.325535 | 0.335321 |
| 8 | 0 | 0 | 0 | 0.140000 |
| 8 | 0.05 | 0.40 | 0.249200 | 0.289520 |
| 8 | 0.10 | 0.80 | 0.325535 | 0.335321 |

The [signature test](../../native/services/creatures/tests/foot_lead_sigdb_test.py) resolves the feature,
checks the original helper call, contact layout and feed on every pinned client, and damages the tap and
helper separately in memory to check refusal. No client is executed by that test.
