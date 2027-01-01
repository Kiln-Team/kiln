# SPDX-License-Identifier: MIT
"""Bones of a mod's own that follow the body's proportions, take a character's own shape, or swing on a spring: the block
fields "followProportions", "adjustable", "bones" and "springs" of a bone set, and the KRG1 block they become in <set>.kbones.
Since 0.2.0-dev.33.46 (mod API 0.2.86). Since 1.0.5 "followSprings": the set of another mod whose tuning its springs take over.

SETTINGS is the one table of a spring's numbers: their order in the file, their ranges and defaults. The same table stands in
managed/services/Kiln.Blocks/Items/BoneRig.cs, native/services/visuals/strand_file_core.h and schema/kiln-blocks.schema.json,
and the tests hold them together. docs/re/bone-layer.md describes the file.

KRG1, little-endian, after the names of a KBN1 and after its KST1 when there is one:
  char[4] "KRG1"; u16 version 1; u16 spring solver 1; u32 payload bytes; then the payload:
  u16 bodies (1 or 2); u16 0; u32 flags (1: the bind pose, the female rest and the routes are here, which is so without a KST1; 2, since 1.0.5: the
  name of the set its springs follow is at the end, and a Kiln before 1.0.5 refuses the file);
  u32 routes; u32 0; u8 flags of each own bone (1: follows, 2: adjustable), zeros to a multiple of 4;
  with flag 1: own x { f32 turn[4], place[3] } the bind pose, and once more for a female body's rest;
  bodies x { u16 springs; u16 0; springs x { u16 joint; u16 settings; u32 flags (1: scaleWithBoneSize); f32 settings[] } };
  routes x { u8 source[16], companion[16] };
  with flag 2: u16 bytes; the name "<mod id>:<set>" in UTF-8, zeros to a multiple of 4.
"""
import math
import re
import struct
from dataclasses import dataclass, field

from kfc.adding import sum  # match Python 3.14 float rounding across 3.10+
from kfc.util import guid_bytes

from . import bodybones as B, strands as ST

GAME_JOINTS = B.JOINTS
FORMAT = 1
SPRING_SOLVER = 1
MAX_ROUTES = 16384  # a set with strands keeps strands.MAX_ROUTES
HAS_RESTS, FOLLOWS_SPRINGS = 1, 2  # of the block
FOLLOWS, ADJUSTABLE = 1, 2
SCALE_WITH_BONE_SIZE = 1

# The numbers of a spring in the file's order: (field, how many, lowest, highest, default). Four more follow them, the frame's turn.
SETTINGS = (
    ("stiffness", 1, 0.5, 200.0, 16.0),
    ("damping", 1, 0.05, 4.0, 0.85),
    ("inertia", 3, 0.0, 10.0, 1.0),
    ("gravityScale", 1, -10.0, 10.0, 0.0),
    ("wind", 1, 0.0, 10.0, 0.0),
    ("drag", 1, 0.0, 50.0, 0.0),
    ("tilt", 1, 0.0, 90.0, 0.0),
    ("maxTilt", 1, 0.0, 90.0, 10.0),
    ("squash", 1, 0.0, 1.0, 0.0),
    ("maxSquash", 1, 0.0, 0.5, 0.05),
    ("minOffset", 3, -1.0, 0.0, -0.02),
    ("maxOffset", 3, 0.0, 1.0, 0.02),
)
SETTINGS_FLOATS = sum(n for _, n, *_ in SETTINGS) + 4
INERTIA = ("linear", "vertical", "angular")
FIELDS = ("followProportions", "adjustable", "bones", "springs", "followSprings")  # what a bone set takes beside its strands
FULL_NAME = re.compile(r"[a-z0-9][a-z0-9._-]{0,63}:[A-Za-z0-9_.-]+")  # how one mod names a set of another: "<mod id>:<set>"
RULES = ("followProportions", "adjustable")
FEMALE_FIELDS = ("rest", "springs", "strands")
SPRING_FIELDS = ("bone", *(name for name, *_ in SETTINGS), "scaleWithBoneSize")


class RigError(Exception):
    """A bone set's rig fields are wrong. The message starts with the field's path."""


@dataclass(frozen=True)
class Spring:
    """One spring as the block says it: `values` holds SETTINGS' floats, the offsets in the character's upright axes as the glTF file has them."""
    bone: str
    values: tuple
    scale_with_bone_size: bool = False
    where: str = field(default="", compare=False)

    def get(self, name):
        at = 0
        for key, n, *_ in SETTINGS:
            if key == name:
                return self.values[at] if n == 1 else self.values[at:at + n]
            at += n
        raise KeyError(name)

    def tilt_limit(self):
        """The most it turns the bone, in degrees."""
        return self.get("maxTilt") if self.get("tilt") > 0 else 0.0

    def squash_limit(self):
        """The most it stretches or squashes the bone, as a share of its size."""
        return self.get("maxSquash") if self.get("squash") > 0 else 0.0

    def travel(self):
        """The farthest it takes the bone from its place, in metres."""
        return math.hypot(*(max(-a, b) for a, b in zip(self.get("minOffset"), self.get("maxOffset"))))


@dataclass(frozen=True)
class Rig:
    """The rig fields of a bone set as its block says them. The names in them are looked up in boneset.read, which knows the bones."""
    follow: bool = False
    adjustable: bool = False
    rules: tuple = ()  # (bone, followProportions or None, adjustable or None): the exceptions of "bones"
    springs: tuple = ()
    female_springs: tuple | None = None  # None: the set's
    follow_springs: str | None = None  # the full name of the set whose tuning its springs take over

    @property
    def used(self):
        """Whether the set gets a KRG1. False for one without the fields, and for one that only says false: its file stays as it was."""
        return self.follow or self.adjustable or bool(self.springs) or bool(self.female_springs) or any(True in rule[1:] for rule in self.rules)

    def body(self, female):
        return self.female_springs if female and self.female_springs is not None else self.springs

    def flags(self, names):
        """The flags of each own bone: the set's, and what "bones" says of single ones."""
        rules = {bone: said for bone, *said in self.rules}
        out = []
        for name in names:
            follow, adjustable = (whole if one is None else one for one, whole in zip(rules.get(name, (None, None)), (self.follow, self.adjustable)))
            out.append((FOLLOWS if follow else 0) | (ADJUSTABLE if adjustable else 0))
        return tuple(out)


def _at(where, key):
    return f"{where}.{key}" if where else key


def _bool(v, where):
    if not isinstance(v, bool):
        raise RigError(f"{where}: {v!r} is not true or false")
    return v


def _number(v, where, lo, hi):
    try:
        return ST._num(v, where, lo, hi)
    except ST.StrandError as e:
        raise RigError(str(e)) from e


def _object(v, where, allowed, required=()):
    try:
        ST._keys(v, where, allowed, required)
    except ST.StrandError as e:
        raise RigError(str(e)) from e


def _values(v, where):
    out = []
    for name, n, lo, hi, default in SETTINGS:
        got, at = v.get(name), f"{where}.{name}"
        if got is None:
            out += [default] * n
        elif n == 1:
            out.append(_number(got, at, lo, hi))
        elif name == "inertia" and not isinstance(got, list):
            if isinstance(got, dict):
                _object(got, at, INERTIA)
                out += [default if got.get(k) is None else _number(got[k], f"{at}.{k}", lo, hi) for k in INERTIA]
            else:
                out += [_number(got, at, lo, hi)] * n
        elif name == "inertia" or not isinstance(got, list) or len(got) != n:
            raise RigError(f"{at}: expected " + ('one number or {"linear", "vertical", "angular"}' if name == "inertia" else "[x, y, z] in metres"))
        else:
            out += [_number(x, f"{at}[{i}]", lo, hi) for i, x in enumerate(got)]
    return tuple(out)


def parse_springs(raw, where):
    if not isinstance(raw, list | tuple):
        raise RigError(f"{where}: expected a list of springs")
    out, seen = [], {}
    for i, v in enumerate(raw):
        at = f"{where}[{i}]"
        _object(v, at, SPRING_FIELDS, ("bone",))
        bone = v["bone"]
        if not isinstance(bone, str) or not bone:
            raise RigError(f"{at}.bone: {bone!r} is not a bone's name")
        if bone in seen:
            raise RigError(f"{at}.bone: {bone!r} has a spring already ({seen[bone]}): a bone takes one")
        seen[bone] = at
        scales = False if v.get("scaleWithBoneSize") is None else _bool(v["scaleWithBoneSize"], f"{at}.scaleWithBoneSize")
        spring = Spring(bone, _values(v, at), scales, at)
        if spring.get("wind") > 0 and spring.get("drag") == 0:
            raise RigError(f"{at}.wind: wind takes hold through drag: give drag a number above 0")
        out.append(spring)
    return tuple(out)


def parse(block, where):
    """The rig fields of a bone set's block or step."""
    whole = [False if block.get(k) is None else _bool(block[k], _at(where, k)) for k in RULES]
    rules = []
    if block.get("bones") is not None:
        at = _at(where, "bones")
        if not isinstance(block["bones"], dict):
            raise RigError(f'{at}: expected {{"your_bone": {{"followProportions": false}}}}')
        for bone, rule in block["bones"].items():
            _object(rule, f"{at}.{bone}", RULES)
            rules.append((bone, *(None if rule.get(k) is None else _bool(rule[k], f"{at}.{bone}.{k}") for k in RULES)))
    springs = () if block.get("springs") is None else parse_springs(block["springs"], _at(where, "springs"))
    female = block.get("female")
    female_springs = None
    if isinstance(female, dict) and female.get("springs") is not None:
        female_springs = parse_springs(female["springs"], _at(where, "female.springs"))
    other = block.get("followSprings")
    if other is not None:
        at = _at(where, "followSprings")
        if not isinstance(other, str) or not FULL_NAME.fullmatch(other):
            raise RigError(f'{at}: {other!r} is no bone set\'s full name: write "<mod id>:<set>"')
        if not springs and not female_springs:
            raise RigError(f'{at}: followSprings is only for bone sets with springs: add springs or remove "followSprings"')
    return Rig(*whole, tuple(rules), springs, female_springs, other)


def file_values(spring, frame):
    """The floats of the file: the offsets with x mirrored into the game's space, where the lowest and the highest x change places, and the
    turn from the anchor's axes at the bind pose to the character's upright ones."""
    v = list(spring.values)
    (lx, ly, lz), (hx, hy, hz) = spring.get("minOffset"), spring.get("maxOffset")
    v[-6:] = [-hx, ly, lz, -lx, hy, hz]
    return [ST._canon(x) for x in (*v, *frame)]


def encode(flags, bodies, rests=None, routes=(), follow=None):
    """The KRG1 block. bodies: per body [(joint, Spring, frame quaternion x y z w)]; rests: None beside a KST1, whose bind pose, rests and
    routes are the set's, else (bind pose, the female body's rest or None), each own x (position, quaternion) relative to the parent. follow: the full
    name of the set whose tuning the springs take over."""
    if not 1 <= len(bodies) <= 2:
        raise RigError(f"KRG1 body count {len(bodies)} must be 1 or 2")
    if rests is None and routes:
        raise RigError("KRG1: the routes of a set with strands are in its KST1")
    if len(routes) > MAX_ROUTES:
        raise RigError(f"KRG1 route count {len(routes)} exceeds {MAX_ROUTES}")
    own = len(flags)
    out = bytearray(struct.pack("<HHIII", len(bodies), 0, (HAS_RESTS if rests is not None else 0) | (FOLLOWS_SPRINGS if follow else 0), len(routes), 0))
    out += bytes(flags) + bytes(-own % 4)
    if rests is not None:
        bind, female = rests
        if (female is not None) != (len(bodies) == 2):
            raise RigError("KRG1: a female body has a rest of its own")
        for pose, name in ((bind, "bind"), (female, "female rest")):
            if pose is None:
                continue
            if len(pose) != own:
                raise RigError(f"KRG1 {name}: {len(pose)} bones, the set has {own}")
            try:
                out += ST._pack_pose_joints(pose, f"KRG1 {name}")
            except ST.StrandError as e:
                raise RigError(str(e)) from e
    for springs in bodies:
        ordered = sorted(springs, key=lambda s: s[0])
        out += struct.pack("<HH", len(ordered), 0)
        for joint, spring, frame in ordered:
            values = file_values(spring, frame)
            out += struct.pack(f"<HHI{len(values)}f", joint, len(values), SCALE_WITH_BONE_SIZE if spring.scale_with_bone_size else 0, *values)
    for source, companion in sorted((guid_bytes(a), guid_bytes(b)) for a, b in routes):
        out += source + companion
    if follow:
        name = follow.encode("utf-8")
        out += struct.pack("<H", len(name)) + name
        out += bytes(-len(out) % 4)
    return struct.pack("<4sHHI", b"KRG1", FORMAT, SPRING_SOLVER, len(out)) + bytes(out)


# ------------------------------------------------------------------------------------------------ drawing bounds ----
#
# A companion's box, spheres and radius come from its vertices in the bind pose (rendermodel.build). The graphics card leaves a model out by its
# sphere and reads no pose (docs/re/bone-layer.md); what the box and a mesh's sphere are for wasn't read. So all of them are widened to hold what
# a set's springs can do, and one slider.

# kiln-game-value: not a game value: what is left free for one adjusted bone of a branch: twice its size, or a turn of 60 degrees, and 0.1 m of its place
SLIDER_SHARE, SLIDER_OFFSET = 1.0, 0.1
FARTHEST = 100.0  # metres: a set whose limits add up to more is drawn from everywhere


def room(flags, springs, rest):
    """What moves the vertices of a companion past its bind pose, for skin.Target.room: a row per own bone (metres its spring takes it, share of a
    vertex' distance from the bone that tilt and squash move it by, whether a slider may adjust it), and the bones' resting pose, None where that
    is the bind pose. None when nothing does. springs: {joint: Spring} of the body."""
    rows = []
    for i, f in enumerate(flags):
        s = springs.get(GAME_JOINTS + i)
        share = 2 * math.sin(math.radians(s.tilt_limit()) / 2) + s.squash_limit() if s else 0.0
        rows.append((s.travel() if s else 0.0, share, bool(f & ADJUSTABLE)))
    return (tuple(rows), rest) if rest is not None or any(any(r) for r in rows) else None


def _point(m, q):
    return tuple(m[r][0] * q[0] + m[r][1] * q[1] + m[r][2] * q[2] + m[r][3] for r in range(3))


def moved_box(target, vertices):
    """The box (min, max, game space) that holds `vertices`, [(place in the bind pose, joints it hangs on)], wherever target.room's springs and one
    slider take them; None when nothing moves any. A spring under a spring adds up, a slider counts once per branch."""
    rows, rest = target.room
    first = len(target) - len(rows)
    chains = {}

    def chain(j):
        got, at = [], j
        while at >= first:
            m = target.bind[at] if rest is None else rest[at - first][1]
            got.append(((m[0][3], m[1][3], m[2][3]), *rows[at - first]))
            at = target.parents[at]
        return got if rest is not None or any(any(x[1:]) for x in got) else None

    lo, hi = [math.inf] * 3, [-math.inf] * 3
    for q, joints in vertices:
        for j in joints:
            if j < first:
                continue
            if j not in chains:
                chains[j] = chain(j)
            bones = chains[j]
            if bones is None:
                continue
            at = q if rest is None else _point(rest[j - first][0], q)
            far = slider = 0.0
            for place, travel, share, adjustable in bones:
                away = math.dist(at, place)
                far += travel + (away + far) * share
                if adjustable:
                    slider = max(slider, SLIDER_OFFSET + away * SLIDER_SHARE)
            if slider:
                far = far * (1 + SLIDER_SHARE) + slider
            far = min(far, FARTHEST)
            for i in range(3):
                lo[i], hi[i] = min(lo[i], at[i] - far), max(hi[i], at[i] + far)
    return (lo, hi) if lo[0] <= hi[0] else None
