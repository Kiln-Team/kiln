# SPDX-License-Identifier: MIT
"""Kiln's own hair and strand physics settings, preset expansion, support selection, spec bytes, and KST1 binary encoder.

Single source of truth for presets: tools/modelcook/cook/strand_presets.json (exact copy of core/strand_presets.json,
also embedded by managed/services/Kiln.Blocks).
Matches kiln::strands::v1 (core/strand_types.h, strand_pose.h, PRESETS.md, FOR-KILN.md) and
native/services/visuals/strand_file_core.h.
"""
import hashlib
import json
import math
import struct
from dataclasses import dataclass, field
from pathlib import Path

from anicook.graphgen import derive
from kfc.adding import sum  # match Python 3.14 float rounding across 3.10+
from kfc.util import guid_bytes, guid_text

from . import fabric as FB

_TABLE_PATH = Path(__file__).resolve().parent / "strand_presets.json"
PRESETS = json.loads(_TABLE_PATH.read_text(encoding="utf-8"))

FORMAT = 1
SOLVER_VERSION = 1
MIN_BODIES = 1
MAX_BODIES = 2
MIN_BONES = 2
MAX_BONES = 153
MAX_STRANDS = MAX_BONES // 2  # 76
MAX_COLLIDERS = 32
BODY_COLLIDER_SLOTS = 16
MAX_OWN_COLLIDERS_WITH_BODY = MAX_COLLIDERS - BODY_COLLIDER_SLOTS  # 16
MAX_ROUTES = 4096
MIN_COLLIDER_RADIUS = 0.01
MAX_COLLIDER_RADIUS = 0.50
MAX_COLLIDER_COORD = 100.0
MAX_OUTWARD_COORD = 1000.0
MAX_POSE_COORD = 1000.0
MAX_LINK_LENGTH = 10.0

DEFAULT_PRESET = "hair"

# Flat kiln::strands::v1::Settings order (32 floats) with exact PRESETS.md / strand_pose.h accepted ranges and warning thresholds.
SETTINGS_ORDER = (
    {"name": "bendStiffness", "kind": "curve",  "public": True,  "min": 0.0,   "max": 32.0,  "warnMin": 2.0,  "warnMax": 32.0},
    {"name": "damping",       "kind": "curve",  "public": True,  "min": 0.0,   "max": 30.0,  "warnMin": 1.0,  "warnMax": 30.0},
    {"name": "lag",           "kind": "curve",  "public": True,  "min": 0.0,   "max": 3.0},
    {"name": "gravityScale",  "kind": "curve",  "public": True,  "min": -10.0, "max": 10.0,  "warnMin": -3.0, "warnMax": 3.0},
    {"name": "inertia",       "kind": "curve",  "public": True,  "min": 0.0,   "max": 10.0},
    {"name": "wind",          "kind": "curve",  "public": True,  "min": 0.0,   "max": 10.0},
    {"name": "radius",        "kind": "curve",  "public": True,  "min": 0.0,   "max": 0.5,   "warnMin": 0.0,  "warnMax": 0.1},
    {"name": "cohesion",      "kind": "curve",  "public": True,  "min": 0.0,   "max": 1.0},
    {"name": "delay",         "kind": "scalar", "public": False, "min": 0.0,   "max": 0.5},
    {"name": "drag",          "kind": "scalar", "public": False, "min": 0.0,   "max": 10.0},
    {"name": "angular",       "kind": "scalar", "public": False, "min": 0.0,   "max": 10.0},
    {"name": "maxSlope",      "kind": "scalar", "public": False, "min": 0.01,  "max": 4.0},
    {"name": "lift",          "kind": "scalar", "public": False, "min": -4.0,  "max": 4.0},
    {"name": "axisResponse",  "kind": "vec3",   "public": False, "min": 0.0,   "max": 32.0},
)
SETTINGS_BY_NAME = {entry["name"]: entry for entry in SETTINGS_ORDER}
SETTINGS_FLOATS = sum(3 if entry["kind"] in ("curve", "vec3") else 1 for entry in SETTINGS_ORDER)
PUBLIC_FIELDS = tuple(entry["name"] for entry in SETTINGS_ORDER if entry["public"])
DELAY_INDEX = 24  # 8 curves * 3 floats

ALL_BODY_SHAPES = 0xFFFF
SUPPORT_NONE = 0
SUPPORT_OWN_COLLIDER = 1
SUPPORT_BODY_SHAPE = 2
WELD_M = 1e-6
SPEC = "kiln-strands-1;"

BODY_SHAPE_NAMES = {
    0: "scalp",
    1: "face",
    2: "neck",
    3: "back",
    4: "chest",
    5: "shoulder",
    6: "upper arm",
    7: "shoulder",
    8: "upper arm",
    9: "rear",
    10: "side",
    11: "side",
    12: "front",
    13: "curls",
}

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
    """One parsed strand from boneSets.*.strands or a boneSet cook step (before index/length baking)."""
    root_joint: str
    tip_joint: str
    preset: str
    settings: tuple[float, ...]  # length SETTINGS_FLOATS (32); delay slot is 0.0 placeholder when delay_from_length
    body_shapes: int  # 16-bit mask of Kiln body shape indices (0 = no body shapes, 0xFFFF = all)
    colliders: tuple[StrandCollider, ...]
    outward: tuple[float, float, float] = (0.0, 0.0, 0.0)  # glTF upright rest axes, from preset table only
    leave_out: tuple[int, ...] = ()  # sorted shape indices omitted from 0xFFFF by preset choice
    bend_stiffness_explicit: bool = False  # True if recipe explicitly set bendStiffness (no index variation)
    delay_from_length: bool = True  # True if preset has delay: "length"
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
        name = BODY_SHAPE_NAMES.get(self.index)
        return f"body:{self.index} ({name})" if name else f"body:{self.index}"


@dataclass(frozen=True)
class StrandBody:
    """One body's resting pose, strands, colliders, supports and baked settings in a KST1 file."""
    rest_local: tuple  # own x (pos, rot) relative to parent, game space
    strands: tuple  # StrandSpec
    strand_joints: tuple  # (root_joint_idx, tip_joint_idx) per strand
    colliders: tuple  # (joint_a, joint_b, a_gltf, b_gltf, radius)
    collider_masks: tuple  # u32 bitmask per strand
    supports: tuple = ()  # StrandSupport per strand
    baked_settings: tuple = ()  # 32-float tuples per strand
    rest_world: tuple = ()  # own x 4x4 world matrix, game space (cook internal)
    strand_chains: tuple = ()  # tuple of joint indices [root, ..., tip] per strand (cook internal)


def from_game(v):
    """Game bind model space -> glTF upright rest space before X mirror (involution of fabric.to_game)."""
    return (_canon(-v[0]), _canon(v[1]), _canon(v[2]))


def bake_settings(strand, index, rest_length_m):
    """Expand a parsed StrandSpec into 32 final float64 settings per PRESETS.md (round to float32 last on KST1 pack).

    - index: 0-based strand index in the file's strand list (after carriers precede dependants).
    - rest_length_m: sum L of rest link lengths along the strand in metres.
    """
    vals = list(strand.settings)
    if not strand.bend_stiffness_explicit:
        factor = 1.0 + 0.08 * math.sin(2.4 * index)
        vals[0] = _canon(vals[0] * factor)
        vals[1] = _canon(vals[1] * factor)
        vals[2] = _canon(vals[2] * factor)
    if strand.delay_from_length:
        base = min(max(0.61 * rest_length_m, 0.095), 0.26)
        vals[DELAY_INDEX] = _canon(base * 1.055 * (1.0 + 0.09 * math.sin(1.7 * index)))
    return tuple(vals)


def choose_support(strand, root_gltf, tip_gltf):
    """Choose a strand's body support shape per PRESETS.md (upright rest space before X mirror, model midline X = 0).

    Selects at most one eligible body shape (kind 2 + shape number) only when the strand uses the body and the shape's
    bit is enabled in strand.body_shapes. Otherwise returns SUPPORT_NONE.
    """
    if strand.body_shapes == 0:
        return StrandSupport(SUPPORT_NONE, 0, strand.outward)

    rx, ry, rz = root_gltf
    px, py, pz = tip_gltf
    dy = py - ry
    dz = pz - rz
    side = 10 if rx > 0.0 else 11

    cand = None
    preset = strand.preset
    if preset in ("hair", "sideLock", "bob", "layeredHair"):
        if pz < -0.080 and dy < -0.260:
            cand = 9
        elif dz > 0.050 and dy < -0.170:
            cand = side
    elif preset == "curl":
        if dy <= -0.330:
            cand = 13
    elif preset in ("frontCurl", "looseCurl"):
        if dy <= -0.330 and pz >= 0.0:
            cand = 12
    elif preset == "templeCurl":
        if abs(px) > 0.160:
            cand = side
    elif preset == "braid":
        if ry >= 1.470 and pz < -0.080 and dy < -0.260:
            cand = 9

    if cand is not None and (strand.body_shapes & (1 << cand)) != 0:
        return StrandSupport(SUPPORT_BODY_SHAPE, cand, strand.outward)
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
    r = _num(v["radius"], _at(where, "radius"), MIN_COLLIDER_RADIUS, MAX_COLLIDER_RADIUS)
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
    raw = base.get("leaveOut")
    if raw is None:
        return ALL_BODY_SHAPES, ()
    if not isinstance(raw, (list, tuple)):
        raise AssertionError(f"preset {preset!r}: leaveOut must be a list of integers in [0, {BODY_COLLIDER_SLOTS - 1}]")
    left_out = []
    for i, x in enumerate(raw):
        if isinstance(x, bool) or not isinstance(x, int) or not (0 <= x < BODY_COLLIDER_SLOTS):
            raise AssertionError(f"preset {preset!r}.leaveOut[{i}]: {x!r} is outside [0, {BODY_COLLIDER_SLOTS - 1}]")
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


def _parse_curve(v, where, lo, hi):
    if isinstance(v, list):
        if len(v) != 3:
            raise StrandError(f"{where}: expected a number or a [root, middle, tip] list of 3 numbers in [{lo:g}, {hi:g}]")
        return tuple(_num(x, f"{where}[{i}]", lo, hi) for i, x in enumerate(v))
    val = _num(v, where, lo, hi)
    return (val, val, val)


def _preset_curve(raw, where):
    if isinstance(raw, list):
        if len(raw) != 3:
            raise AssertionError(f"{where}: preset curve must have 3 numbers")
        return tuple(_canon(x) for x in raw)
    val = _canon(raw)
    return (val, val, val)


def parse_strand(v, where):
    """Parse one strand entry and resolve its preset + overrides (before index/length baking)."""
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
    bend_explicit = v.get("bendStiffness") is not None
    delay_from_length = False
    flat = []
    for entry in SETTINGS_ORDER:
        name = entry["name"]
        kind = entry["kind"]
        lo, hi = float(entry["min"]), float(entry["max"])
        if entry["public"] and v.get(name) is not None:
            flat.extend(_parse_curve(v[name], _at(where, name), lo, hi))
        elif kind == "curve":
            flat.extend(_preset_curve(base[name], f"preset {preset!r}.{name}"))
        elif kind == "scalar":
            raw_scalar = base[name]
            if name == "delay" and raw_scalar == "length":
                delay_from_length = True
                flat.append(0.0)
            else:
                flat.append(_canon(raw_scalar))
        elif kind == "vec3":
            raw_vec = base[name]
            if not isinstance(raw_vec, list) or len(raw_vec) != 3:
                raise AssertionError(f"preset {preset!r}.{name}: expected 3 numbers")
            flat.extend(_canon(x) for x in raw_vec)
        else:
            raise AssertionError(f"unknown setting kind {kind!r}")

    raw_out = base.get("outward")
    if raw_out is None:
        outward = (0.0, 0.0, 0.0)
    else:
        if not isinstance(raw_out, list) or len(raw_out) != 3:
            raise AssertionError(f"preset {preset!r}: outward must be a list of 3 numbers")
        outward = tuple(_num(x, f"preset {preset!r}.outward[{i}]", -MAX_OUTWARD_COORD, MAX_OUTWARD_COORD) for i, x in enumerate(raw_out))

    preset_mask, preset_left_out = _preset_body_shapes(base, preset)
    body_shapes, left_out, cols = _parse_colliders(v.get("colliders"), _at(where, "colliders"), preset_mask, preset_left_out)
    return StrandSpec(
        root_joint=root, tip_joint=tip, preset=preset, settings=tuple(flat),
        body_shapes=body_shapes, colliders=cols, outward=outward,
        leave_out=left_out, bend_stiffness_explicit=bend_explicit,
        delay_from_length=delay_from_length, where=where,
    )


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
    """PRESETS.md warning thresholds (matching Kiln.Blocks' BoneStrands.Check and strand_pose.h's check()).

    Warns below 2 bendStiffness, below 1 damping, above 0.1 m radius, or outside [-3, 3] gravityScale.
    """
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
                    field_at = _at(s.where, name)
                    if name == "bendStiffness":
                        said.append(f"{field_at}: {_shown(v)} is below {wlo:g} (very low bendStiffness can prevent settling)")
                    elif name == "damping":
                        said.append(f"{field_at}: {_shown(v)} is below {wlo:g} (very low damping can prevent settling)")
                    elif name == "radius":
                        said.append(f"{field_at}: {_shown(v)} is above {whi:g} m")
                    else:
                        said.append(f"{field_at}: {_shown(v)} is outside [{wlo:g}, {whi:g}]")
                    break
    return said


# ------------------------------------------------------------------------------------------------ spec bytes ----
#
# Canonical request bytes identical between tools/modelcook/cook/strands.py and managed/services/Kiln.Blocks/Items/BoneStrands.cs.
# Uses no transcendental functions so Python and C# agree bit-for-bit on every platform:
#   kiln-strands-1; + l<N>[ l7[ rootJoint, tipJoint, preset, bendExplicit, l32[settings|"length"...], l3[outward...], l2[body_shapes, l<M>[colliders...]] ], ... ]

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
    rows = []
    for s in strands:
        spec_settings = [
            "length" if (k == DELAY_INDEX and s.delay_from_length) else v
            for k, v in enumerate(s.settings)
        ]
        rows.append([
            s.root_joint,
            s.tip_joint,
            s.preset,
            1 if s.bend_stiffness_explicit else 0,
            spec_settings,
            list(s.outward),
            [s.body_shapes, [_collider_spec(c) for c in s.colliders]],
        ])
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


def _check_baked_settings(vals, where):
    if len(vals) != SETTINGS_FLOATS:
        raise StrandError(f"{where}: expected {SETTINGS_FLOATS} settings floats, got {len(vals)}")
    pos = 0
    for entry in SETTINGS_ORDER:
        n = 3 if entry["kind"] in ("curve", "vec3") else 1
        lo, hi = float(entry["min"]), float(entry["max"])
        for v in vals[pos:pos + n]:
            f = struct.unpack("<f", struct.pack("<f", _canon(v)))[0]
            if not math.isfinite(f) or f < lo or f > hi:
                raise StrandError(f"{where}.{entry['name']}: baked value {f:g} is outside [{lo:g}, {hi:g}]")
        pos += n


def _pack_pose_joints(joints, where):
    """Pack `own` x { f32 turn[4] (x, y, z, w), f32 place[3] (x, y, z) } in game space."""
    if not 1 <= len(joints) <= MAX_BONES:
        raise StrandError(f"{where}: own bone count {len(joints)} outside [1, {MAX_BONES}]")
    out = bytearray()
    for i, (pos, rot) in enumerate(joints):
        if len(pos) != 3 or len(rot) != 4:
            raise StrandError(f"{where}[{i}]: expected (pos[3], rot[4])")
        vals = (*rot, *pos)
        if any(not math.isfinite(float(v)) or abs(float(v)) > MAX_POSE_COORD for v in vals):
            raise StrandError(f"{where}[{i}]: pose value is out of range")
        norm2 = sum(float(v) * float(v) for v in rot)
        if norm2 < 0.25:
            raise StrandError(f"{where}[{i}]: pose rotation has no direction")
        out += struct.pack("<4f3f", *(_canon(v) for v in vals))
    return bytes(out)


def encode_kst1(bind_local, bodies, routes):
    """Encode the KST1 tagged extension block appended after KBN1 bone names (FORMAT.md section 2).

    bind_local: own x (pos, rot) bind pose relative to parent in game space (always written).
    bodies:     1 or 2 StrandBody entries ([0] default/male, whose rest is KBN1's own rows; [1] optional female,
                whose own rest pose is written right after its body header).
    routes:     sequence of (source_guid_str, companion_guid_str), sorted by source GUID bytes ascending.
    """
    if not MIN_BODIES <= len(bodies) <= MAX_BODIES:
        raise StrandError(f"KST1 body count {len(bodies)} must be 1 or 2")
    if len(routes) > MAX_ROUTES:
        raise StrandError(f"KST1 route count {len(routes)} exceeds {MAX_ROUTES}")

    own_count = len(bind_local)
    ordered_routes = sorted(((guid_bytes(src), guid_bytes(comp)) for src, comp in routes), key=lambda r: r[0])

    payload = bytearray(struct.pack("<HHII", len(bodies), len(ordered_routes), 0, 0))
    payload += _pack_pose_joints(bind_local, "KST1.bind")

    for bi, body in enumerate(bodies):
        strands = body.strands
        strand_joints = body.strand_joints
        colliders = body.colliders
        collider_masks = body.collider_masks
        if not 1 <= len(strands) <= MAX_STRANDS:
            raise StrandError(f"KST1 body {bi} strand count {len(strands)} outside [1, {MAX_STRANDS}]")
        any_body = any(s.uses_body for s in strands)
        col_limit = MAX_OWN_COLLIDERS_WITH_BODY if any_body else MAX_COLLIDERS
        if len(colliders) > col_limit:
            raise StrandError(collider_limit_message(f"KST1.bodies[{bi}]", len(colliders), any_body))
        strand_supports = body.supports or tuple(StrandSupport(SUPPORT_NONE, 0, s.outward) for s in strands)
        if len(strand_supports) != len(strands):
            raise StrandError(f"KST1 body {bi} strand_supports count {len(strand_supports)} != strand count {len(strands)}")
        baked_settings = body.baked_settings or tuple(s.settings for s in strands)
        if len(baked_settings) != len(strands):
            raise StrandError(f"KST1 body {bi} baked_settings count {len(baked_settings)} != strand count {len(strands)}")

        payload += struct.pack("<HHI", len(strands), len(colliders), 0)
        if bi > 0:
            if len(body.rest_local) != own_count:
                raise StrandError(f"KST1 body {bi} rest pose count {len(body.rest_local)} != own bone count {own_count}")
            payload += _pack_pose_joints(body.rest_local, f"KST1.bodies[{bi}].rest")

        for si, (s, (root_j, tip_j), mask, sup, vals) in enumerate(
            zip(strands, strand_joints, collider_masks, strand_supports, baked_settings, strict=True)
        ):
            _check_baked_settings(vals, f"KST1.bodies[{bi}].strands[{si}]")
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
                if (body_shapes & (1 << sup.index)) == 0:
                    raise StrandError(f"KST1 strand body support {sup.index} is excluded by body_shapes {body_shapes:#06x}")
            gout = FB.to_game(sup.outward)
            if any(not math.isfinite(c) or abs(c) > MAX_OUTWARD_COORD for c in gout):
                raise StrandError("KST1 strand outward vector is out of range")
            payload += struct.pack(
                "<HHIHHBBH3f",
                root_j, tip_j, mask, body_shapes, len(vals),
                sup.kind, sup.index, 0,
                _canon(gout[0]), _canon(gout[1]), _canon(gout[2]),
            )
            # Round to IEEE-754 float32 last (PRESETS.md).
            payload += struct.pack(f"<{len(vals)}f", *(_canon(v) for v in vals))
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
