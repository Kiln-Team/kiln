# SPDX-License-Identifier: MIT
"""Kiln's own hair and strand physics settings, validation, spec bytes, and KST1 binary encoder.

Single source of truth for preliminary presets, bounds, and flat Settings float ordering:
tools/modelcook/cook/strand_presets.json (also embedded by managed/services/Kiln.Blocks).
Matches kiln::strands::v1 (solver draft 2, 7e6638f4) and native/services/visuals/strand_file_core.h.
"""
import hashlib
import json
import math
import struct
from dataclasses import dataclass, field
from pathlib import Path

from anicook.graphgen import derive
from kfc.util import guid_bytes, guid_text

from . import fabric as FB

_TABLE_PATH = Path(__file__).resolve().parent / "strand_presets.json"
_TABLE = json.loads(_TABLE_PATH.read_text(encoding="utf-8"))

FORMAT = int(_TABLE["format"])
SOLVER_VERSION = int(_TABLE["solverVersion"])
LIMITS = _TABLE["limits"]
MIN_BONES = int(LIMITS["minBones"])
MAX_BONES = int(LIMITS["maxBones"])
MAX_STRANDS = int(LIMITS["maxStrands"])
MAX_COLLIDERS = int(LIMITS["maxColliders"])
BODY_COLLIDER_SLOTS = int(LIMITS["bodyColliderSlots"])
MAX_OWN_COLLIDERS_WITH_BODY = MAX_COLLIDERS - BODY_COLLIDER_SLOTS
MAX_ROUTES = int(LIMITS["maxRoutes"])
MAX_COLLIDER_RADIUS = float(LIMITS["maxColliderRadius"])
WARN_COLLIDER_RADIUS = float(LIMITS["warnColliderRadius"])
MAX_COLLIDER_COORD = float(LIMITS["maxColliderCoord"])

SETTINGS_ORDER = tuple(_TABLE["settingsOrder"])
SETTINGS_BY_NAME = {entry["name"]: entry for entry in SETTINGS_ORDER}
SETTINGS_FLOATS = sum(3 if entry["kind"] in ("curve", "vec3") else 1 for entry in SETTINGS_ORDER)
PUBLIC_FIELDS = tuple(entry["name"] for entry in SETTINGS_ORDER if entry["public"])
DEFAULT_PRESET = str(_TABLE["defaultPreset"])
PRESETS = _TABLE["presets"]

ALL_BODY_SHAPES = 0xFFFF
SUPPORT_NONE = 0
SUPPORT_OWN_COLLIDER = 1
SUPPORT_BODY_SHAPE = 2
WELD_M = 1e-6
SPEC = "kiln-strands-1;"

_ALLOWED_STRAND_KEYS = ("rootJoint", "tipJoint", "preset", *PUBLIC_FIELDS, "colliders")


class StrandError(Exception):
    """Bad strands input. The message starts with the field path."""


@dataclass(frozen=True)
class StrandCollider:
    """A sphere or capsule collider in glTF bind model space (metres). Converted to game space (-x, y, z) on KST1 encode."""
    kind: str  # "sphere" or "capsule"
    joint_a: str
    joint_b: str
    a: tuple[float, float, float]
    b: tuple[float, float, float]
    radius: float


@dataclass(frozen=True)
class StrandSpec:
    """One parsed and resolved strand from boneSets.*.strands or a boneSet cook step."""
    root_joint: str
    tip_joint: str
    preset: str
    settings: tuple[float, ...]  # length SETTINGS_FLOATS (32), canonical doubles in kiln::strands::v1::Settings order
    body_shapes: int  # 16-bit mask of Kiln body shape indices (0 = no body shapes, 0xFFFF = all)
    colliders: tuple[StrandCollider, ...]
    outward: tuple[float, float, float] = (0.0, 0.0, 0.0)  # glTF axes, from preset table only
    body_shapes_left_out: tuple[int, ...] = ()  # sorted shape indices omitted from 0xFFFF by preset choice
    where: str = field(default="", compare=False)

    @property
    def uses_body(self):
        return self.body_shapes != 0


@dataclass(frozen=True)
class StrandSupport:
    """Cook-chosen support surface and outward direction (glTF axes; mirrored to game space on KST1 encode)."""
    kind: int = SUPPORT_NONE
    index: int = 0
    outward: tuple[float, float, float] = (0.0, 0.0, 0.0)

    @property
    def report_value(self):
        if self.kind == SUPPORT_NONE:
            return "none"
        if self.kind == SUPPORT_OWN_COLLIDER:
            return f"collider:{self.index}"
        return f"body:{self.index}"


def choose_support(strand, chain, own_colliders, own_mask):
    """Choose a strand's broad support collider and outward direction (support defaults to none until FOR-KILN.md defines the rule; outward comes from the preset table)."""
    return StrandSupport(SUPPORT_NONE, 0, strand.outward)


def collider_limit_message(where, count, any_body):
    if any_body:
        return (
            f"{where}: {count} distinct custom colliders across the set: when any strand uses \"body\", "
            f"the solver's {MAX_COLLIDERS} collider slots leave at most {MAX_OWN_COLLIDERS_WITH_BODY} for a set's own colliders"
        )
    return f"{where}: {count} distinct custom colliders across the set: at most {MAX_COLLIDERS} are supported"


def _at(where, key):
    return f"{where}[{key}]" if isinstance(key, int) else f"{where}.{key}" if where else key


def _canon(v):
    """Canonical finite float with -0.0 normalized to +0.0 so Python and C# agree byte-for-byte."""
    f = float(v)
    return 0.0 if f == 0.0 else f


def _shown(v):
    return str(v).removesuffix(".0")


def _keys(v, where, allowed, required=()):
    if not isinstance(v, dict):
        raise StrandError(f"{where}: expected an object")
    bad = [k for k in v if k not in allowed]
    if bad:
        raise StrandError(f"{_at(where, bad[0])}: not a field here (known: {', '.join(allowed)})")
    for k in required:
        if k not in v:
            raise StrandError(f"{_at(where, k)}: missing")


def _num(v, where, lo, hi, open_low=False):
    if isinstance(v, bool) or not isinstance(v, (int, float)):
        raise StrandError(f"{where}: {v!r} is not a number")
    try:
        f = float(v)
    except OverflowError:
        f = math.inf if v > 0 else -math.inf
    if not math.isfinite(f) or (f <= lo if open_low else f < lo) or f > hi:
        raise StrandError(f"{where}: {_shown(f)} is outside {'(' if open_low else '['}{lo:g}, {hi:g}]")
    return _canon(f)


def _joint_name(v, where):
    if not isinstance(v, str) or not v:
        raise StrandError(f"{where}: {v!r} is not a joint name")
    return v


def _parse_end(v, where, typed=False):
    allowed = ("type", "x", "y", "z", "radius", "joint") if typed else ("x", "y", "z", "radius", "joint")
    _keys(v, where, allowed, ("x", "y", "z", "radius", "joint"))
    x = _num(v["x"], _at(where, "x"), -MAX_COLLIDER_COORD, MAX_COLLIDER_COORD)
    y = _num(v["y"], _at(where, "y"), -MAX_COLLIDER_COORD, MAX_COLLIDER_COORD)
    z = _num(v["z"], _at(where, "z"), -MAX_COLLIDER_COORD, MAX_COLLIDER_COORD)
    r = _num(v["radius"], _at(where, "radius"), 0.0, MAX_COLLIDER_RADIUS, open_low=True)
    j = _joint_name(v["joint"], _at(where, "joint"))
    return (x, y, z), r, j


def _parse_collider(v, where):
    if not isinstance(v, dict):
        raise StrandError(f'{where}: expected an object with "type": "sphere" or "capsule"')
    kind = v.get("type")
    if kind == "sphere":
        pt, r, j = _parse_end(v, where, typed=True)
        return StrandCollider("sphere", j, j, pt, pt, r)
    if kind == "capsule":
        _keys(v, where, ("type", "a", "b"), ("a", "b"))
        pt_a, r_a, j_a = _parse_end(v["a"], _at(where, "a"), typed=False)
        pt_b, r_b, j_b = _parse_end(v["b"], _at(where, "b"), typed=False)
        if r_a != r_b:
            raise StrandError(f"{_at(where, 'b')}.radius: both ends of a strand capsule must have the same radius ({_shown(r_a)} vs {_shown(r_b)})")
        if j_a == j_b and math.dist(pt_a, pt_b) <= WELD_M:
            raise StrandError(f"{where}: both ends of the capsule are at one point on the same joint: make it a sphere")
        return StrandCollider("capsule", j_a, j_b, pt_a, pt_b, r_a)
    raise StrandError(f'{_at(where, "type")}: {kind!r}: a collider is "sphere" or "capsule"')


def _preset_body_shapes(base, preset):
    raw = base.get("bodyShapesLeftOut")
    if raw is None:
        return ALL_BODY_SHAPES, ()
    if not isinstance(raw, (list, tuple)):
        raise AssertionError(f"preset {preset!r}: bodyShapesLeftOut must be a list of integers in [0, {BODY_COLLIDER_SLOTS - 1}]")
    left_out = []
    for i, x in enumerate(raw):
        if isinstance(x, bool) or not isinstance(x, int) or not (0 <= x < BODY_COLLIDER_SLOTS):
            raise AssertionError(f"preset {preset!r}.bodyShapesLeftOut[{i}]: {x!r} is outside [0, {BODY_COLLIDER_SLOTS - 1}]")
        left_out.append(x)
    left_out = tuple(sorted(set(left_out)))
    mask = ALL_BODY_SHAPES
    for n in left_out:
        mask &= ~(1 << n)
    return mask, left_out


def _parse_colliders(v, where, preset_mask, preset_left_out):
    if v is None:
        return preset_mask, preset_left_out, ()
    if v == "body":
        return ALL_BODY_SHAPES, (), ()
    if v == "none":
        return 0, (), ()
    if isinstance(v, list):
        return 0, (), tuple(_parse_collider(item, f"{where}[{i}]") for i, item in enumerate(v))
    raise StrandError(f'{where}: expected "body", "none", or a list of spheres and capsules')


def _parse_curve(v, where, lo, hi, scalar_only=False):
    if scalar_only:
        val = _num(v, where, lo, hi)
        return (val, val, val)
    if isinstance(v, list):
        if len(v) != 3:
            raise StrandError(f"{where}: expected a number or a [root, middle, tip] list of 3 numbers in [{lo:g}, {hi:g}]")
        return tuple(_num(x, f"{where}[{i}]", lo, hi) for i, x in enumerate(v))
    val = _num(v, where, lo, hi)
    return (val, val, val)


def parse_strand(v, where):
    """Parse one strand entry and resolve its preset + overrides to SETTINGS_FLOATS canonical floats."""
    _keys(v, where, _ALLOWED_STRAND_KEYS, ("rootJoint", "tipJoint"))
    root = _joint_name(v["rootJoint"], _at(where, "rootJoint"))
    tip = _joint_name(v["tipJoint"], _at(where, "tipJoint"))
    if root == tip:
        raise StrandError(f"{_at(where, 'tipJoint')}: {tip!r} is the root too: a strand has {MIN_BONES} to {MAX_BONES} bones")

    preset_raw = v.get("preset")
    if preset_raw is None:
        preset = DEFAULT_PRESET
    elif isinstance(preset_raw, str) and preset_raw in PRESETS:
        preset = preset_raw
    else:
        raise StrandError(f"{_at(where, 'preset')}: {preset_raw!r} is not a strand preset (known: {', '.join(PRESETS)})")

    base = PRESETS[preset]
    flat = []
    for entry in SETTINGS_ORDER:
        name = entry["name"]
        kind = entry["kind"]
        lo, hi = float(entry["min"]), float(entry["max"])
        if entry["public"] and v.get(name) is not None:
            vals = _parse_curve(v[name], _at(where, name), lo, hi, scalar_only=bool(entry.get("scalarInput")))
            flat.extend(vals)
        elif kind == "curve":
            flat.extend(_canon(x) for x in base[name])
        elif kind == "scalar":
            flat.append(_canon(base[name]))
        elif kind == "vec3":
            flat.extend(_canon(x) for x in base[name])
        else:
            raise AssertionError(f"unknown setting kind {kind!r}")

    raw_out = base.get("outward")
    if raw_out is None:
        outward = (0.0, 0.0, 0.0)
    else:
        if not isinstance(raw_out, list) or len(raw_out) != 3:
            raise AssertionError(f"preset {preset!r}: outward must be a list of 3 numbers")
        outward = tuple(_num(x, f"preset {preset!r}.outward[{i}]", -MAX_COLLIDER_COORD, MAX_COLLIDER_COORD) for i, x in enumerate(raw_out))

    preset_mask, preset_left_out = _preset_body_shapes(base, preset)
    body_shapes, left_out, cols = _parse_colliders(v.get("colliders"), _at(where, "colliders"), preset_mask, preset_left_out)
    return StrandSpec(root_joint=root, tip_joint=tip, preset=preset, settings=tuple(flat),
                      body_shapes=body_shapes, colliders=cols, outward=outward,
                      body_shapes_left_out=left_out, where=where)


def parse_strands(raw, where):
    """Parse a boneSet's strands list (without requiring a glTF file)."""
    if raw is None:
        return ()
    if not isinstance(raw, (list, tuple)):
        raise StrandError(f"{where}: expected a list of strands")
    if len(raw) > MAX_STRANDS:
        raise StrandError(f"{where}: {len(raw)} strands: a bone set takes at most {MAX_STRANDS}")
    out = tuple(parse_strand(item, f"{where}[{i}]") for i, item in enumerate(raw))
    pairs = {}
    for s in out:
        key = (s.root_joint, s.tip_joint)
        if key in pairs:
            raise StrandError(f"{s.where}: the strand {s.root_joint!r} to {s.tip_joint!r} is already declared in {pairs[key]}")
        pairs[key] = s.where
    distinct = []
    for s in out:
        for c in s.colliders:
            if c not in distinct:
                distinct.append(c)
    any_body = any(s.uses_body for s in out)
    col_limit = MAX_OWN_COLLIDERS_WITH_BODY if any_body else MAX_COLLIDERS
    if len(distinct) > col_limit:
        raise StrandError(collider_limit_message(where, len(distinct), any_body))
    return out


def warnings(strands):
    """Preliminary working-range warnings (matching Kiln.Blocks' BoneStrands.Check)."""
    said = []
    for s in strands:
        idx = 0
        for entry in SETTINGS_ORDER:
            name = entry["name"]
            kind = entry["kind"]
            n = 3 if kind in ("curve", "vec3") else 1
            vals = s.settings[idx:idx + n]
            idx += n
            if not entry["public"] or "warnMin" not in entry:
                continue
            wlo, whi = float(entry["warnMin"]), float(entry["warnMax"])
            for v in vals:
                if v < wlo or v > whi:
                    said.append(f"{_at(s.where, name)}: {_shown(v)} is outside the preliminary working range [{wlo:g}, {whi:g}]")
                    break
        for i, c in enumerate(s.colliders):
            if c.radius > WARN_COLLIDER_RADIUS:
                said.append(f"{_at(s.where, 'colliders')}[{i}].radius: {_shown(c.radius)} is above {WARN_COLLIDER_RADIUS:g} m; larger collider radii are untested")
    return said


# ------------------------------------------------------------------------------------------------ spec bytes ----
#
# Canonical request bytes identical between tools/modelcook/cook/strands.py and managed/services/Kiln.Blocks/Items/BoneStrands.cs.
# Uses the same typed framing as physics.py / NpcPhysics.cs:
#   kiln-strands-1; + l<N>[ l5[ rootJoint, tipJoint, l32[settings...], l3[outward...], l2[body_shapes, l<M>[colliders...]] ], ... ]

def _spec(v, out):
    if v is None:
        out += b"n;"
    elif isinstance(v, bool):
        raise TypeError("a bool has no spec form")
    elif isinstance(v, int):
        out += f"i{v};".encode()
    elif isinstance(v, float):
        v = _canon(v)
        out += f"d{struct.unpack('>Q', struct.pack('>d', v))[0]:016x};".encode()
    elif isinstance(v, str):
        b = v.encode("utf-8")
        out += f"s{len(b)}:".encode() + b + b";"
    else:
        out += f"l{len(v)}[".encode()
        for x in v:
            _spec(x, out)
        out += b"]"


def _collider_spec(c):
    if c.kind == "sphere":
        return ["sphere", c.a[0], c.a[1], c.a[2], c.radius, c.joint_a]
    return ["capsule", [c.a[0], c.a[1], c.a[2], c.radius, c.joint_a], [c.b[0], c.b[1], c.b[2], c.radius, c.joint_b]]


def spec_bytes(strands):
    """Canonical request bytes of a bone set's strands list, matching Kiln.Blocks BoneStrands.SpecBytes byte-for-byte."""
    rows = [[s.root_joint, s.tip_joint, list(s.settings), list(s.outward),
             [s.body_shapes, [_collider_spec(c) for c in s.colliders]]]
            for s in strands]
    out = bytearray(SPEC.encode("ascii"))
    _spec(rows, out)
    return bytes(out)


def spec_hash(strands):
    return hashlib.sha256(spec_bytes(strands)).hexdigest()


# --------------------------------------------------------------------------------------------- GUID & binary ----

def _norm_guid(g):
    return guid_text(guid_bytes(g))


def companion_guid(mod, source_guid, set_key):
    """Stable UUIDv5 for the companion RenderModel of `source_guid` on strand set `set_key` (`was` or set name)."""
    return derive(mod, "strand-model", f"{_norm_guid(source_guid)}:{set_key}")


def companion_stem(stem, comp_guid):
    """Cooked file stem for a companion model, distinct from the rest model's stem."""
    return f"{stem}-strand-{_norm_guid(comp_guid)[:8]}"


def encode_kst1(strands, strand_joints, colliders, collider_masks, routes, strand_supports=None):
    """Encode the KST1 tagged extension block appended after KBN1 bone names (FORMAT.md section 2).

    strands:         sequence of StrandSpec (1..76)
    strand_joints:   sequence of (root_joint_idx, tip_joint_idx) per strand
    colliders:       sequence of (joint_a_idx, joint_b_idx, a_gltf, b_gltf, radius) (0..32, or 0..16 when any strand uses body)
    collider_masks:  sequence of u32 bitmasks per strand
    routes:          sequence of (source_guid_str, companion_guid_str), sorted by source GUID bytes ascending
    strand_supports: optional sequence of StrandSupport per strand (defaults to StrandSupport() = none/0/zero outward)
    """
    if not 1 <= len(strands) <= MAX_STRANDS:
        raise StrandError(f"KST1 strand count {len(strands)} outside [1, {MAX_STRANDS}]")
    any_body = any(s.uses_body for s in strands)
    col_limit = MAX_OWN_COLLIDERS_WITH_BODY if any_body else MAX_COLLIDERS
    if len(colliders) > col_limit:
        raise StrandError(collider_limit_message("KST1", len(colliders), any_body))
    if len(routes) > MAX_ROUTES:
        raise StrandError(f"KST1 route count {len(routes)} exceeds {MAX_ROUTES}")
    if strand_supports is None:
        strand_supports = tuple(StrandSupport(SUPPORT_NONE, 0, s.outward) for s in strands)
    if len(strand_supports) != len(strands):
        raise StrandError(f"KST1 strand_supports count {len(strand_supports)} != strand count {len(strands)}")

    ordered_routes = sorted(((guid_bytes(src), guid_bytes(comp)) for src, comp in routes), key=lambda r: r[0])

    payload = bytearray(struct.pack("<HHHHI", len(strands), len(colliders), len(ordered_routes), 0, 0))
    for s, (root_j, tip_j), mask, sup in zip(strands, strand_joints, collider_masks, strand_supports, strict=True):
        body_shapes = int(s.body_shapes)
        if not (0 <= body_shapes <= ALL_BODY_SHAPES):
            raise StrandError(f"KST1 strand body_shapes mask {body_shapes:#x} outside [0, 0xffff]")
        if sup.kind not in (SUPPORT_NONE, SUPPORT_OWN_COLLIDER, SUPPORT_BODY_SHAPE):
            raise StrandError(f"KST1 strand support kind {sup.kind!r} must be 0, 1 or 2")
        if sup.kind == SUPPORT_NONE and sup.index != 0:
            raise StrandError("KST1 strand support index must be 0 when support kind is none")
        if sup.kind == SUPPORT_OWN_COLLIDER and not (0 <= sup.index < len(colliders)):
            raise StrandError("KST1 strand support index references a collider past collider_count")
        if sup.kind == SUPPORT_BODY_SHAPE:
            if body_shapes == 0:
                raise StrandError("KST1 strand body support requires body_shapes != 0")
            if not (0 <= sup.index < BODY_COLLIDER_SLOTS):
                raise StrandError(f"KST1 strand body support index {sup.index} must be below {BODY_COLLIDER_SLOTS}")
        gout = FB.to_game(sup.outward)
        if any(not math.isfinite(c) or abs(c) > MAX_COLLIDER_COORD for c in gout):
            raise StrandError("KST1 strand outward vector is out of range")
        payload += struct.pack(
            "<HHIHHBBH3f",
            root_j, tip_j, mask, body_shapes, len(s.settings),
            sup.kind, sup.index, 0,
            _canon(gout[0]), _canon(gout[1]), _canon(gout[2]),
        )
        payload += struct.pack(f"<{len(s.settings)}f", *s.settings)
    for ja, jb, a_gltf, b_gltf, radius in colliders:
        ga = FB.to_game(a_gltf)
        gb = FB.to_game(b_gltf)
        payload += struct.pack(
            "<HH3f3ff", ja, jb, _canon(ga[0]), _canon(ga[1]), _canon(ga[2]),
            _canon(gb[0]), _canon(gb[1]), _canon(gb[2]), _canon(radius),
        )
    for src_b, comp_b in ordered_routes:
        payload += src_b
        payload += comp_b

    return struct.pack("<4sHHI", b"KST1", FORMAT, SOLVER_VERSION, len(payload)) + bytes(payload)
