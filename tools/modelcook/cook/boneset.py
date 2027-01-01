# SPDX-License-Identifier: MIT
"""Bones of a mod's own on the player's skeleton (blocks/*.json "boneSets", docs/kiln/modding/models.md#own-bones). A set is read from one glTF
file made from `kiln skeleton player`: all 102 of the player's bones, and the mod's own hanging below any of them. The cook writes what a game
needs of it, <set>.kbones, and binds the models that name the set to it.

The own bones get joint numbers from 102, parents first, siblings in the file's order. Their rest is where the file has them in the character's
space, stored relative to the parent's rest: the game's for a bone of the player's, so a file whose player bones an editor turned or moved still
has the mod's bones where its author sees them.

A set whose own bones all swing by themselves needs no pose of its own: its models are cooked on the player's skeleton, their chains hang on the
player's bones, and they work in the game's own slots too. Any other set has a skeleton of its own, and its models are cooked on that. The game
binds a model only to a pose of the skeleton the model names, so this is one choice for the whole set.

<set>.kbones, little-endian (native/services/visuals/own_pose_core.h reads it):
  char[4] "KBN1"; u16 version 1; u16 game_joints 102; u16 own; u16 flags (1: every own bone swings); u8 skeleton[16] (the set's own);
  u8 cloth_collider[16] (0: none); u32 number;                                                                          48 bytes
  own x { u16 parent (joint number); u16 flags (1: swings); f32 rot[4] (x, y, z, w), pos[3], scale[3]; u32 name_offset (from the file's start) }
  the names, zero-terminated UTF-8;
  then a KST1 for a set with strands (strands.py), and a KRG1 for one with followProportions, adjustable or springs (rig.py).

Kiln poses the bones of a set with either block itself. Its models are cooked twice: a resting model on the player's skeleton, which every game can
draw and which goes into the game's own slots, and a companion on the set's skeleton, which Kiln draws in its place.
"""
import difflib
import hashlib
import math
import re
import struct
from dataclasses import dataclass, field, replace
from pathlib import Path

from anicook.gltfdoc import mat_to_quat
from anicook.graphgen import derive
from kfc import modjson as J
from kfc.adding import sum  # match Python 3.14 float rounding across 3.10+
from kfc.animgraph import joint_name_hash
from kfc.blob import Decoder
from kfc.blobwrite import Encoder
from kfc.util import fnv1a32, guid_bytes

from . import bodybones as B, chains as CH, gltf, physics as PH, rig as RI, skin as SK, steps as S, strands as ST

GAME_JOINTS = B.JOINTS
MAX_OWN = 255 - GAME_JOINTS  # 153: chains and colliders hold joint numbers in a u8
HIERARCHY = "keen::ModelHierarchyResource"
MOVED_M = 0.002  # a bone of the player's further than this from where the game has it is said (refused in a rest pose file)
REST_LINK_TOL_M = 0.001  # a link in a rest pose file may differ from bind by at most 1 mm (scale included)
SAME_POSE_POS_M = 1e-5  # 0.01 mm: rest pose warning threshold against bind
SAME_POSE_ANGLE_DEG = 0.01  # 0.01 degrees: rest pose warning threshold against bind
NAME = re.compile(r"[A-Za-z0-9_]+", re.ASCII)
BODY = "reference_body"  # what `kiln skeleton player` names the game's body it puts in to model around
PLAYERS_NAMES = re.compile(r"j\d", re.ASCII)  # j and a digit: the player's bones


class BoneSetError(Exception):
    pass


def number(full):
    """The number a bone set or a clip goes by in the game: FNV-1a 32 of "mod:name" in UTF-8. 0 stands for none."""
    n = fnv1a32(full.encode("utf-8"))
    if not n:
        raise BoneSetError(f"the name {full} comes to the number 0, which stands for none: rename the block")
    return n


def player_bone(name):
    """The joint of the player's a node name stands for ("j17", "j17_Head", as Kiln.Blocks reads names too); None for any other."""
    if name in B.GROUPS or name in B.BOTH_SIDES or name == "Body":
        return None
    found = B.joints(name)
    return found[0] if found is not None and len(found) == 1 else None


@dataclass
class Bones:
    """A glTF file's nodes as bones: the player's and the mod's own. `world` is each node's rest in the game's space (x mirrored)."""
    file: str
    doc: dict
    buffers: list
    names: list
    above: list  # each node's nearest bone above it, or None
    player: dict  # joint -> node
    own: list  # nodes, parents first, siblings in the file's order
    world: list
    loose: list  # nodes that look like bones and hang on none of the player's
    bodies: list  # the nodes of the game's own body in the file


def read_bones(path):
    """The bones of a glTF file: every node below a bone of the player's that is no mesh, camera or light is a bone of the mod's own, the
    player's are told by their names. BoneSetError for what is not such a file; what a set or a clip needs of the bones is checked by its caller."""
    fname = Path(path).name
    try:
        doc, buffers = gltf._load(path)
        nodes = doc.get("nodes", [])
        names = [str(n.get("name") or "") for n in nodes]
        parent = [None] * len(nodes)
        for i, n in enumerate(nodes):
            for c in n.get("children", []):
                if not 0 <= c < len(nodes) or parent[c] is not None:
                    raise BoneSetError(f"{fname}: its nodes are not a tree (node {c})")
                parent[c] = i
        order = [i for i in range(len(nodes)) if parent[i] is None]
        for i in order:  # grows as it goes: every node below a root, once
            order.extend(nodes[i].get("children", []))
        if len(order) != len(nodes):
            raise BoneSetError(f"{fname}: its nodes are not a tree")
        world = [SK._mirror(m) for m in gltf.world_matrices(nodes)]
        thing = [any(k in n for k in ("mesh", "camera")) or "KHR_lights_punctual" in (n.get("extensions") or {}) for n in nodes]
        for skin in doc.get("skins", []):
            joints = skin.get("joints")
            if not isinstance(joints, list) or any(type(i) is not int or not 0 <= i < len(nodes) for i in joints):
                raise BoneSetError(f"{fname}: a skin has invalid joints, so export the armature again")
    except gltf.GltfError as e:  # Also a ValueError on newer cooks, which include the file and the remedy.
        raise BoneSetError(str(e) if str(e).startswith(fname) else f"{fname}: {e}, so export the model again") from e
    except (OSError, ValueError, KeyError, IndexError, TypeError, AttributeError, ArithmeticError, RecursionError, struct.error) as e:
        raise BoneSetError(f"{fname}: not a glTF file the cook can read ({e}), so export the model again") from e
    joint = [player_bone(n) for n in names]
    player, own, bone, above = {}, [], [False] * len(nodes), [None] * len(nodes)
    stack = [(i, None, False) for i in reversed([i for i in range(len(nodes)) if parent[i] is None])]
    while stack:  # depth first, children in the file's order: parents come before what hangs on them
        i, nearest, below_player = stack.pop()
        above[i] = nearest
        if joint[i] is not None:
            if joint[i] in player:
                raise BoneSetError(f"{fname}: two bones stand for {B.name(joint[i])} ({names[player[joint[i]]]!r} and {names[i]!r}): the player has one of each")
            player[joint[i]] = i
            bone[i] = True
        elif below_player and names[i] and not thing[i]:
            own.append(i)
            bone[i] = True
        down = (i if bone[i] else nearest, below_player or joint[i] is not None)
        stack.extend((c, *down) for c in reversed(nodes[i].get("children", [])))
    for skin in doc.get("skins", []):
        for i in skin.get("joints", []):
            if isinstance(i, int) and 0 <= i < len(nodes) and not bone[i] and not thing[i]:
                if not names[i] and any(j is not None for j in joint):
                    raise BoneSetError(f"{fname}: a bone (node {i}) has no name: give it one of its own")
                raise BoneSetError(f"{fname}: bone {names[i]!r} hangs on no bone of the player's: parent it to one (or to one of yours that does)")
    # what holds no mesh, camera or bone of the player's and hangs on none of them: a second root of an armature, most likely
    holds = [thing[i] or joint[i] is not None for i in range(len(nodes))]
    for i in reversed(order):
        if holds[i] and parent[i] is not None:
            holds[parent[i]] = True
    held = set()
    for i in order:
        if joint[i] is not None or parent[i] in held:
            held.add(i)
    # a file with a skin names its bones in it (one that hangs on nothing was refused above): what else is loose there is an empty object
    skinned = any(joint[i] is not None for skin in doc.get("skins", []) for i in skin.get("joints", []) if isinstance(i, int) and 0 <= i < len(nodes))
    loose = [] if skinned else [i for i in order if names[i] and not holds[i] and i not in held]
    bodies = [names[i] for i, n in enumerate(nodes) if "mesh" in n and names[i].startswith(BODY)]
    return Bones(fname, doc, buffers, names, above, player, own, world, loose, bodies)


def body_warning(fname, bodies):
    """The game's own body, left in a file that a package ships: [] or the one line that says so. kiln pack says it too (KILN048)."""
    if not bodies:
        return []
    return [f"{fname}: it still holds {', '.join(repr(b) for b in bodies[:3])}, the game's own body, and a mod's files ship with it: delete it from the file before "
            "you give the mod to anybody (`kiln skeleton player --body none` writes a skeleton without one)"]


@dataclass
class OwnSet:
    full: str  # "mod:set"
    number: int
    guid: str  # the set's own skeleton
    names: list  # the own bones', in joint order (joint 102 + i)
    parents: list  # the joint each hangs on
    bind: list  # each one's bind in the character's space (the game's), 4x4 rows
    rest: list  # body 0's resting pose relative to its parent: (position, quaternion x y z w) (KBN1 own rows + skeleton defaultPose)
    chains: tuple  # physics.Chain, the swinging lines
    swinging: set  # the joints that swing
    warnings: list
    where: str = ""  # the block or step that says it
    mod: str = ""
    key: str = ""  # was or set name (used to derive skeleton and companion GUIDs)
    bind_local: list = field(default_factory=list)  # own bones' bind relative to parent (defaults to self.rest when omitted)
    rest_world: list = field(default_factory=list)  # body 0's resting pose world matrices (defaults to self.bind)
    strands: tuple = ()  # body 0's strands.StrandSpec
    strand_joints: tuple = ()  # body 0's (root_joint_idx, tip_joint_idx) per strand
    strand_chains: tuple = ()  # body 0's tuple of joint indices [root, ..., tip] per strand
    strand_colliders: tuple = ()  # body 0's deduplicated (joint_a, joint_b, a_gltf, b_gltf, radius)
    strand_masks: tuple = ()  # body 0's u32 collider bitmask per strand
    strand_supports: tuple = ()  # body 0's strands.StrandSupport per strand
    strand_baked: tuple = ()  # body 0's expanded 32-float tuples per strand (post bendStiffness/delay baking)
    bodies: tuple = ()  # 1 or 2 strands.StrandBody entries ([0] default/male, [1] optional female); without strands they hold the rests
    routes: list = field(default_factory=list)  # [(source_guid, companion_guid)]
    rig: RI.Rig = RI.Rig()
    rig_flags: tuple = ()  # rig.FOLLOWS and ADJUSTABLE of each own bone
    rig_springs: tuple = ()  # per body: (joint, rig.Spring, the turn from its anchor's axes at the bind pose to the character's upright ones)
    sealed: str = ""  # the file's hash once every route is in (seal)
    _companions: dict = field(default_factory=dict)  # routes, by source

    @property
    def has_strands(self):
        return bool(self.strands) or any(b.strands for b in self.bodies)

    @property
    def has_rig(self):
        return self.rig.used

    @property
    def kiln_poses(self):
        """Whether Kiln poses its bones: its models are then a resting model and a companion each, with a route between them."""
        return self.has_strands or self.has_rig

    @property
    def has_female(self):
        return len(self.bodies) > 1

    @property
    def swings_only(self):
        return not self.kiln_poses and len(self.swinging) == len(self.names)

    @property
    def max_routes(self):
        return ST.MAX_ROUTES if self.has_strands else RI.MAX_ROUTES

    def add_route(self, source_guid, companion_guid):
        src, comp = S._norm_guid(source_guid), S._norm_guid(companion_guid)
        if not any(guid_bytes(src)) or not any(guid_bytes(comp)) or src == comp:
            raise BoneSetError(f"{self.full}: give the model and its {'strand ' if self.has_strands else ''}companion distinct, nonzero GUIDs")
        if len(self._companions) != len(self.routes):  # a set made by hand (tests)
            self._companions = dict(self.routes)
        existing_comp = self._companions.get(src)
        if existing_comp is not None:
            if existing_comp != comp:
                raise BoneSetError(f"{self.full}: model {src} already routes to {existing_comp}, cannot also route to {comp}")
            return
        if len(self.routes) >= self.max_routes:
            kind = "a bone set with strands" if self.has_strands else "a bone set"
            raise BoneSetError(f"{self.full}: {kind} is worn by at most {self.max_routes} models, looks that differ only in materials counted each: "
                               f"split the models across sets with at most {self.max_routes} routes each")
        self.routes.append((src, comp))
        self._companions[src] = comp
        self.sealed = ""

    def sorted_routes(self):
        return sorted(self.routes, key=lambda r: guid_bytes(r[0]))

    def _effective_bodies(self):
        if self.bodies:
            return self.bodies
        baked = self.strand_baked
        if not baked:
            # Synthetic OwnSet (e.g. cooked_bones.py): compute rest link lengths from rest_world, bind, or parent-local rest translations.
            world = self.rest_world or self.bind
            computed = []
            for si, (st_s, chain) in enumerate(zip(self.strands, self.strand_chains, strict=True)):
                if world:
                    length = sum(math.dist(CH.pos(world[a - GAME_JOINTS]), CH.pos(world[b - GAME_JOINTS])) for a, b in zip(chain, chain[1:]))
                else:
                    length = sum(math.hypot(*self.rest[b - GAME_JOINTS][0]) for b in chain[1:])
                computed.append(ST.bake_settings(st_s, si, length))
            baked = tuple(computed)
        return (ST.StrandBody(
            rest_local=tuple(self.rest),
            strands=self.strands,
            strand_joints=self.strand_joints,
            colliders=self.strand_colliders,
            collider_masks=self.strand_masks,
            supports=self.strand_supports,
            baked_settings=baked,
            rest_world=tuple(self.rest_world or self.bind),
            strand_chains=self.strand_chains,
        ),)

    def file(self):
        """<set>.kbones (KBN1, plus the KST1 of a set with strands and the KRG1 of one with rig.py's fields)."""
        out = bytearray(struct.pack("<4sHHHH16s16sI", b"KBN1", 1, GAME_JOINTS, len(self.names), 1 if self.swings_only else 0, guid_bytes(self.guid), bytes(16),
                                    self.number))
        at = len(out) + 48 * len(self.names)
        blob = bytearray()
        for i, (name, parent, (pos, rot)) in enumerate(zip(self.names, self.parents, self.rest)):
            out += struct.pack("<HH4f3f3fI", parent, 1 if GAME_JOINTS + i in self.swinging else 0, *rot, *pos, 1.0, 1.0, 1.0, at + len(blob))
            blob += name.encode("utf-8") + b"\0"
        base = bytes(out + blob)
        bind_local = self.bind_local or self.rest
        if self.has_strands:
            base += ST.encode_kst1(bind_local, self._effective_bodies(), self.sorted_routes())
        if self.has_rig:
            female = self.bodies[1].rest_local if self.has_female else None
            own = () if self.has_strands else ((bind_local, female), self.sorted_routes())
            base += RI.encode(self.rig_flags, self.rig_springs, *own, follow=self.rig.follow_springs)
        return base

    def seal(self):
        """The file, after the last route is in: its hash, which every model of the set says, is worked out once."""
        data = self.file()
        self.sealed = hashlib.sha256(data).hexdigest()
        return data

    def _said(self, **peer):
        """What <stem>.model.json says of the set, for the resting model and the companion of a set Kiln poses."""
        said = {"name": self.full, "number": self.number, "hash": self.sealed or hashlib.sha256(self.file()).hexdigest(), "swingsOnly": False}
        if self.has_strands:
            said["hasStrands"] = True
        if self.has_rig:
            said["hasRig"] = True
        return {**said, **peer}

    def below(self, joint):
        """An own bone and those hanging below it, as joints."""
        out = {joint}
        for i, parent in enumerate(self.parents):  # parents come first
            if parent in out:
                out.add(GAME_JOINTS + i)
        return out

    def fold_map(self):
        """Maps each own bone name to its nearest player ancestor joint (< 102) for the REST model."""
        folded = {}
        for i, name in enumerate(self.names):
            p = self.parents[i]
            while p >= GAME_JOINTS:
                p = self.parents[p - GAME_JOINTS]
            folded[name] = p
        return folded

    def rest_target(self, player, companion_guid, *, female=False):
        """Folded 102-joint target for the REST model of a set Kiln poses (bakes own-bone rest deformation when rest != bind, then folds weights onto player ancestors)."""
        t = SK.Target(player.guid, player.names, player.bind, f"the player's skeleton (rest pose of {self.full})", player.parents)
        t.joint_count, t.game_joints, t.game_guid = GAME_JOINTS, GAME_JOINTS, player.guid
        t.fold_to = self.fold_map()
        t.fold_bind = dict(zip(self.names, self.bind))
        use_female = bool(female and self.has_female)
        bodies = self._effective_bodies()
        body = bodies[1] if use_female else bodies[0]
        rest_w = body.rest_world or self.rest_world or self.bind
        if rest_w and self.bind and _poses_differ(rest_w, self.bind):
            t.rest_bake = {
                name: SK._mirror(CH.mul(rw, CH.inv_rigid(bw)))
                for name, rw, bw in zip(self.names, rest_w, self.bind)
            }
            t.fold_real = {name: GAME_JOINTS + i for i, name in enumerate(self.names)}
        t.bone_set = self._said(companion=S._norm_guid(companion_guid))
        if use_female and t.rest_bake is not None:
            t.bone_set["body"] = "female"
        return t

    def companion_target(self, player, source_guid, *, female=False):
        """Full 102+N target for the COMPANION model of a set Kiln poses (real own joints in bind pose, no chain records)."""
        t = player.with_own(self.names, self.bind, self.parents, self.guid, GAME_JOINTS + len(self.names), f"the skeleton of {self.full}")
        t.bone_set = self._said(source=S._norm_guid(source_guid))
        t.strand_companion = True
        if self.has_rig:
            i = 1 if female and self.has_female else 0
            at_rest = self.bodies[i].rest_world
            rest = tuple((_rows(CH.mul(r, CH.inv_rigid(b))), _rows(r)) for r, b in zip(at_rest, self.bind)) if _poses_differ(at_rest, self.bind) else None
            t.room = RI.room(self.rig_flags, {joint: spring for joint, spring, _ in self.rig_springs[i]}, rest)
        return t

    def target(self, player):
        """What a model of the set is bound to. `player`: the player's skeleton (skin.Target with parents)."""
        if self.swings_only:
            t = player.with_own(self.names, self.bind, self.parents, player.guid, GAME_JOINTS, f"the player's skeleton and the bones of {self.full}")
        else:
            t = player.with_own(self.names, self.bind, self.parents, self.guid, GAME_JOINTS + len(self.names), f"the skeleton of {self.full}")
        t.bone_set = {"name": self.full, "number": self.number, "hash": hashlib.sha256(self.file()).hexdigest(), "swingsOnly": self.swings_only}
        if not self.swings_only:
            t.bone_set["notSwinging"] = [n for i, n in enumerate(self.names) if GAME_JOINTS + i not in self.swinging]
        return t


def skeleton(s, types, player):
    """<set>.skeleton, the skeleton of a set that does not only swing: the game's ModelHierarchyResource of the player with the set's bones after
    its 102 in every list that has an entry per joint, under the set's own GUID. It is made of the game's data, so it is made on the player's
    machine and ships with no mod."""
    value, n, m = player.hierarchy, GAME_JOINTS, len(s.names)
    aligned, was = (n + m + 3) & ~3, value["defaultPose"]["alignedJointCount"]
    pad = aligned - n - m

    def four(*v):
        return {"data": list(struct.pack("<4f", *v))}

    def v3(v):
        return dict(zip("xyz", map(float, v)))

    # the pose as the game keeps it: all rotations, then all places, then all sizes, each block to a multiple of four joints
    old = value["defaultPose"]["data"]
    pose = old[:n] + [four(*rot) for _, rot in s.rest] + [four(0, 0, 0, 1)] * pad
    pose += old[was:was + n] + [four(*pos, 0) for pos, _ in s.rest] + [four(0, 0, 0, 0)] * pad
    pose += old[2 * was:2 * was + n] + [four(1, 1, 1, 1)] * (m + pad)
    joints = value["defaultPoseJoints"][:n]
    joints += [{"orientation": dict(zip("xyzw", map(float, rot))), "position": v3(pos), "scale": v3((1, 1, 1))} for pos, rot in s.rest]
    joints += [{"orientation": dict(zip("xyzw", (0.0, 0.0, 0.0, 1.0))), "position": v3((0, 0, 0)), "scale": v3((1, 1, 1))} for _ in range(pad)]
    new = dict(value, hierarchyId=s.guid, jointNames=value["jointNames"][:n] + [joint_name_hash(x) for x in s.names],
               jointParentIndices=value["jointParentIndices"][:n] + s.parents,
               skinToJointMatrices=value["skinToJointMatrices"][:n] + [CH._matrix43(CH.f32m(CH.inv_rigid(b))) for b in s.bind],
               jointCount=n + m, defaultPose={"data": pose, "alignedJointCount": aligned}, defaultPoseJoints=joints)
    encoder, th = Encoder(types), types.get(HIERARCHY)
    data = encoder.encode(HIERARCHY, new)
    if encoder.encode(HIERARCHY, Decoder(types, max_array=1 << 26).decode(th, data)) != data:
        raise BoneSetError(f"{s.full}: this game's skeleton does not come out of its own reader as written: nothing of it is written. Report this as a bug of the cook")
    return data


def _check_players(bones, player):
    """All 102 of the player's bones, each hanging where the game has it. -> warnings."""
    f, names = bones.file, bones.names
    missing = [B.name(j) for j in range(GAME_JOINTS) if j not in bones.player]
    if missing:
        more = f" and {len(missing) - 6} more" if len(missing) > 6 else ""
        raise BoneSetError(f"{f}: the player's bones {', '.join(missing[:6])}{more} are missing: the file of a set has all {GAME_JOINTS}, as `kiln skeleton player` writes them")
    joint_of = {node: j for j, node in bones.player.items()}
    moved = []
    for j in range(GAME_JOINTS):
        node = bones.player[j]
        up = bones.above[node]
        want = player.parents[j]
        if up is not None and up not in joint_of:
            raise BoneSetError(f"{f}: the player's bone {names[node]!r} hangs on your bone {names[up]!r}: a bone of the player's never hangs on one of yours")
        if (None if up is None else joint_of[up]) != want:
            raise BoneSetError(f"{f}: the player's bone {names[node]!r} hangs on {'no bone' if up is None else repr(names[up])}; the game's hangs on "
                               f"{'no bone' if want is None else B.name(want)}: leave the player's bones as `kiln skeleton player` wrote them")
        if math.dist([bones.world[node][r][3] for r in range(3)], [player.bind[j][r][3] for r in range(3)]) > MOVED_M:
            moved.append(names[node])
    if not moved:
        return []
    return [f"{f}: {len(moved)} of the player's bones are more than 2 mm from where the game has them ({', '.join(moved[:5])}{' ...' if len(moved) > 5 else ''}): "
            "the game poses them from its own skeleton, so a mesh weighted around the moved places shifts by the difference. Don't move the player's bones"]


def _check_own(bones):
    f, names = bones.file, bones.names
    if not bones.own:
        raise BoneSetError(f"{f}: it has no bone of your own: hang your bones below the player's")
    seen = set()
    for node in bones.own:
        n = names[node]
        if not NAME.fullmatch(n) or PLAYERS_NAMES.match(n):
            raise BoneSetError(f"{f}: bone {n!r}: name a bone of yours with letters, digits and _ only, and not \"j\" with a digit after it (those are the player's). "
                               "A name ending in .001 is an editor's copy of a bone: rename it")
        if n in seen:
            raise BoneSetError(f"{f}: two bones are named {n!r}: every bone of yours has a name of its own")
        seen.add(n)
    if len(bones.own) > MAX_OWN:
        raise BoneSetError(f"{f}: {len(bones.own)} bones of your own: a set takes {MAX_OWN}. Delete bones that carry nothing, or split the set")


def _local(parent_bind, bind):
    """A rigid bind relative to its parent's: (position, quaternion)."""
    m = CH.mul(CH.inv_rigid(parent_bind), bind)
    return tuple(m[r][3] for r in range(3)), mat_to_quat([row[:3] for row in m[:3]])


def _rows(m):
    return tuple(tuple(row) for row in m)


def _poses_differ(a, b):
    """True when any own bone moves by >= 0.01 mm or turns by >= 0.01 degrees between poses `a` and `b`."""
    if len(a) != len(b):
        return True
    for ma, mb in zip(a, b):
        if math.dist(CH.pos(ma), CH.pos(mb)) >= SAME_POSE_POS_M:
            return True
        # Near zero, acos(trace) amplifies float32 quaternion rounding into a visible turn.
        # The skew part of A^T B cancels exactly when the exported rotations are identical.
        trace = sum(ma[r][c] * mb[r][c] for r in range(3) for c in range(3))
        skew = [sum(ma[r][i] * mb[r][j] - ma[r][j] * mb[r][i] for r in range(3))
                for i, j in ((1, 2), (2, 0), (0, 1))]
        if math.degrees(math.atan2(math.hypot(*skew), trace - 1.0)) >= SAME_POSE_ANGLE_DEG:
            return True
    return False


def _check_strand_transforms(bones, where):
    for node in [*bones.player.values(), *bones.own]:
        if not all(math.isfinite(x) for row in bones.world[node] for x in row):
            raise BoneSetError(f"{where}: {bones.file}: bone {bones.names[node]!r} has a non-finite transform, correct it and export again")


def _check_strand_positions(names, local, where):
    for name, (pos, _) in zip(names, local, strict=True):
        if any(abs(x) > 100 for x in pos):
            raise BoneSetError(f"{where}: move bone {name!r} within 100 m of its parent on every axis")


def _check_rest_colliders(strands, names, bind, rest, where):
    # configure() scales a capsule by the mean change in maximum axis length at its two ends.
    # A player joint keeps its bind pose. Check before the general unit-scale error hides the field.
    def width(m):
        return max(math.hypot(*(m[r][c] for r in range(3))) for c in range(3))

    ratios = {n: width(r) / width(b) for n, b, r in zip(names, bind, rest, strict=True)}
    for strand in strands:
        for i, col in enumerate(strand.colliders):
            scale = (ratios.get(col.joint_a, 1.0) + ratios.get(col.joint_b, 1.0)) * 0.5
            if scale >= 10 / ST.MIN_COLLIDER_RADIUS or CH.f32(CH.f32(col.radius) * CH.f32(scale)) >= 10:
                raise BoneSetError(f"{strand.where}.colliders[{i}].radius: the scaled radius in {where} reaches 10 m or more, "
                                   "so apply the armature's scale and keep the radius below 10 m at rest")


def _read_rest_pose(rest_path, bind_file, bind_names, bind_parents, bind_world, player, where, strands):
    """Read and validate a resting-pose glTF file (no mesh needed) against the set's bind armature.
    Returns (rest_world_game, rest_local, warnings). Refuses missing own bones, changed parents, non-unit scale, any player bone
    moved > 2 mm and, for a set with strands, whose links keep their length, link-length changes > 1 mm (scale included)."""
    p = Path(rest_path)
    if not p.is_file():
        raise BoneSetError(f"{where}: {p.name} is not in the mod's folder: export the resting pose glTF there")
    try:
        rb = read_bones(p)
        moved = _check_players(rb, player)
    except BoneSetError as e:
        raise BoneSetError(f"{where}: {e}") from e
    _check_strand_transforms(rb, where)
    if moved:
        raise BoneSetError(f"{where}: {moved[0]}")
    by_name = {}
    for node in rb.own:
        n = rb.names[node]
        if n in by_name:
            raise BoneSetError(f"{where}: {rb.file}: two bones are named {n!r}: keep the same armature as {bind_file}")
        by_name[n] = node
    missing = [n for n in bind_names if n not in by_name]
    if missing:
        more = f" and {len(missing) - 6} more" if len(missing) > 6 else ""
        raise BoneSetError(
            f"{where}: {rb.file} is missing own bone(s) {', '.join(repr(n) for n in missing[:6])}{more} from {bind_file}: "
            f"export the resting pose from the same armature as {bind_file}")
    for n in by_name:
        if n not in bind_names:
            raise BoneSetError(f"{where}: {rb.file} has an extra bone {n!r}, so export the resting pose from the same armature as {bind_file}")
    joint = {node: j for j, node in rb.player.items()}
    joint.update((by_name[n], GAME_JOINTS + i) for i, n in enumerate(bind_names))
    rest_world = [rb.world[by_name[n]] for n in bind_names]
    _check_rest_colliders(strands, bind_names, bind_world, rest_world, f"{where} ({rb.file})")
    for i, n in enumerate(bind_names):
        node = by_name[n]
        up = rb.above[node]
        got = None if up is None else joint.get(up)
        want = bind_parents[i]
        if got != want:
            got_label = "no bone" if up is None else repr(rb.names[up])
            want_label = B.name(want) if want < GAME_JOINTS else repr(bind_names[want - GAME_JOINTS])
            raise BoneSetError(
                f"{where}: {rb.file}: bone {n!r} hangs on {got_label}, while in {bind_file} it hangs on {want_label}: "
                f"keep the same bone hierarchy as {bind_file}")
        parent_bind_w = player.bind[want] if want < GAME_JOINTS else bind_world[want - GAME_JOINTS]
        parent_rest_w = player.bind[want] if want < GAME_JOINTS else rest_world[want - GAME_JOINTS]
        bind_len = math.dist(CH.pos(bind_world[i]), CH.pos(parent_bind_w))
        rest_len = math.dist(CH.pos(rest_world[i]), CH.pos(parent_rest_w))
        diff = abs(rest_len - bind_len)
        if strands and diff > REST_LINK_TOL_M:
            want_label = B.name(want) if want < GAME_JOINTS else repr(bind_names[want - GAME_JOINTS])
            raise BoneSetError(
                f"{where}: {rb.file}: link from {want_label} to {n!r} is {rest_len * 1000:.1f} mm, which differs by "
                f"{diff * 1000:.1f} mm from {bind_file} ({bind_len * 1000:.1f} mm, limit 1 mm): only rotate own bones "
                "in the resting pose, without stretching or scaling them")
    for node in [*rb.player.values(), *(by_name[n] for n in bind_names)]:
        bad = CH.rigid_problem(rb.world[node])
        if bad:
            raise BoneSetError(
                f"{where}: {rb.file}: bone {rb.names[node]!r} is not at scale 1: {bad}. "
                "Apply the armature's transforms without scaling bones (in Blender: Ctrl+A, All Transforms)")
    rest_local = [_local(player.bind[p] if p < GAME_JOINTS else rest_world[p - GAME_JOINTS], w) for p, w in zip(bind_parents, rest_world)]
    _check_strand_positions(bind_names, rest_local, f"{where}: {rb.file}")
    warns = body_warning(rb.file, rb.bodies)
    if not _poses_differ(rest_world, bind_world):
        warns.append(f"{where}: {rb.file}: the rest file has the same pose as the model; was the pose exported?")
    return rest_world, rest_local, warns


def read(path, player, mod, name, swing=(), was=None, where="", strands=(), rest=None, female=None, rig=None):
    """The set `name` of mod `mod` from the glTF at `path`. player: the player's skeleton (skin.Target with parents); swing: the block's lines
    as physics.json writes a chain; strands: the block's strand solver lines; rest: optional glTF holding body 0's resting pose;
    female: optional {"rest": path_or_None, "strands": list_or_None, "springs": list_or_None} for the female body; rig: the block's rig.FIELDS, as it
    writes them; was: the block's former name, which its skeleton's GUID stays with."""
    if not isinstance(swing, list | tuple):
        raise BoneSetError(f"{where}.swing: a list of lines")
    if strands is not None and not isinstance(strands, list | tuple):
        raise BoneSetError(f"{where}.strands: expected a list of strands")
    if swing and strands:
        raise BoneSetError(f"{where}: swing and strands cannot both be set on one bone set: keep one")
    rig = check_fields(dict(rig or {}, swing=swing, strands=strands, rest=rest, female=female), where)
    ours = bool(strands) or rig.used

    try:
        bones = read_bones(path)
    except BoneSetError as e:
        if not ours:
            raise
        raise BoneSetError(f"{where}.model: {e}") from e
    if ours:
        _check_strand_transforms(bones, f"{where}.model")
    warnings = _check_players(bones, player)
    _check_own(bones)
    for node in [*bones.player.values(), *bones.own]:
        bad = CH.rigid_problem(bones.world[node])
        if bad:
            raise BoneSetError(f"{bones.file}: bone {bones.names[node]!r} is not at scale 1: {bad}. Apply the armature's transforms (in Blender: Ctrl+A, All Transforms)")
    joint = {node: j for j, node in bones.player.items()}
    joint.update((node, GAME_JOINTS + i) for i, node in enumerate(bones.own))
    parents = [joint[bones.above[node]] for node in bones.own]
    bind = [bones.world[node] for node in bones.own]
    bind_local = [_local(player.bind[p] if p < GAME_JOINTS else bind[p - GAME_JOINTS], b) for p, b in zip(parents, bind)]
    names = [bones.names[node] for node in bones.own]
    if ours:
        _check_strand_positions(names, bind_local, f"{where}.model: {bones.file}")
    full = f"{mod}:{name}"
    if rig.follow_springs == full:
        raise BoneSetError(f'{where}.followSprings: "{full}" is this set itself: name the one whose springs it follows, or remove followSprings')
    try:
        chains = tuple(replace(PH.parse_chain(c, f"{where}.swing[{i}]"), from_set=True) for i, c in enumerate(swing))
    except PH.PhysicsError as e:
        raise BoneSetError(str(e)) from e
    try:
        parsed_strands = ST.parse_strands(strands, f"{where}.strands")
        parsed_female_strands = (
            ST.parse_strands(female["strands"], f"{where}.female.strands")
            if female is not None and female.get("strands") is not None
            else None
        )
    except ST.StrandError as e:
        raise BoneSetError(str(e)) from e
    for c in chains:
        for key, joint_name in (("rootJoint", c.root_joint), ("tipJoint", c.tip_joint)):
            if player_bone(joint_name) is not None:
                raise BoneSetError(f"{c.where}.{key}: {joint_name!r} is a bone of the player's, which the game's animations move, so it cannot swing: a line runs "
                                   "over bones of your own, and hangs on what its root hangs on")
            if joint_name not in names:
                raise BoneSetError(f"{c.where}.{key}: {joint_name!r} is no bone of your own in {bones.file} ({', '.join(names[:6])}{' ...' if len(names) > 6 else ''})")
    if bones.loose:
        said = [repr(bones.names[i]) for i in bones.loose]
        warnings.append(f"{bones.file}: {', '.join(said[:5])}{' ...' if len(said) > 5 else ''} {'hangs' if len(said) == 1 else 'hang'} on no bone of the player's, so "
                        f"{'it is no bone' if len(said) == 1 else 'they are no bones'} of the set: parent {'it' if len(said) == 1 else 'them'} to one if meant to be")
    warnings += body_warning(bones.file, bones.bodies)

    rest_world, rest_local = bind, bind_local
    if rest is not None:
        using_rest = parsed_strands
        if parsed_female_strands and female.get("rest") is None:
            using_rest += parsed_female_strands
        rw, rl, rw_warn = _read_rest_pose(rest, bones.file, names, parents, bind, player, f"{where}.rest", using_rest)
        warnings += [w for w in rw_warn if w not in warnings]
        if _poses_differ(rw, bind):
            rest_world, rest_local = rw, rl

    out = OwnSet(
        full, number(full), derive(mod, "bone-set", was or name), names, parents, bind, rest_local,
        chains, set(), warnings, where, mod=mod, key=was or name,
        bind_local=bind_local, rest_world=rest_world, rig=rig,
    )
    _check_rig_names(rig, names, bones.file, where)
    if ours:
        def body(strands, local, world, at, rest_field):
            if not strands:
                return ST.StrandBody(tuple(local), (), (), (), (), rest_world=tuple(world))
            return _build_strand_body(out, strands, local, world, bones.file, player, at, rest_field)

        rest_field = f"{where}.rest: {Path(rest).name}" if rest is not None else None
        body0 = body(parsed_strands, rest_local, rest_world, f"{where}.strands", rest_field)
        bodies = [body0]
        if female is not None and (female.get("rest") is not None or parsed_female_strands is not None or rig.female_springs is not None):
            fem_world, fem_local = rest_world, rest_local
            if female.get("rest") is not None:
                rest_field = f"{where}.female.rest: {Path(female['rest']).name}"
                fw, fl, fw_warn = _read_rest_pose(female["rest"], bones.file, names, parents, bind, player, f"{where}.female.rest",
                                                 parsed_female_strands or parsed_strands)
                out.warnings += [w for w in fw_warn if w not in out.warnings]
                if _poses_differ(fw, bind):
                    fem_world, fem_local = fw, fl
                else:
                    fem_world, fem_local = bind, bind_local
            fem_strands = parsed_female_strands if parsed_female_strands is not None else parsed_strands
            fem_where = f"{where}.female.strands" if parsed_female_strands is not None else f"{where}.strands"
            bodies.append(body(fem_strands, fem_local, fem_world, fem_where, rest_field))
        out.bodies = tuple(bodies)
        if rig.used:
            out.rig_flags = rig.flags(names)
            out.rig_springs = tuple(_springs(out, rig.body(bi > 0), b, player) for bi, b in enumerate(bodies))
        if not parsed_strands:
            return out
        out.strands = body0.strands
        out.strand_joints = body0.strand_joints
        out.strand_chains = body0.strand_chains
        out.strand_colliders = body0.colliders
        out.strand_masks = body0.collider_masks
        out.strand_supports = body0.supports
        out.strand_baked = body0.baked_settings
        return out
    if not chains:
        return out
    whole = player.with_own(names, bind, parents, out.guid, GAME_JOINTS + len(names), f"the player's skeleton and the bones of {full}")
    try:
        plan = CH.plan(PH.ModelPhysics(bones.file, chains=chains, where=where), whole, where)
    except CH.ChainError as e:
        raise BoneSetError(str(e)) from e
    out.warnings += [w for w in [*plan.warnings, *PH.warnings(PH.ModelPhysics(bones.file, chains=chains, where=where))] if w not in out.warnings]
    out.swinging = set(plan.simulated)
    for c in chains:
        for i, ball in enumerate(c.colliders):
            at = f"{c.where}.colliders[{i}].joint"
            j = None if ball.joint is None else S.joint_index(whole, ball.joint)
            if j is None:
                raise BoneSetError(f"{at}: {ball.joint!r} is no bone of the set ({bones.file}): name the bone the ball follows")
            if out.swings_only and j >= GAME_JOINTS:
                raise BoneSetError(f"{at}: {ball.joint!r} is a bone of your own, and every bone of this set swings: a ball follows the animated pose, "
                                   "so put it on a bone of the player's (j1_Pelvis, j15_Chest, ...)")
    return out


def check_fields(block, where):
    """What a set's strands, rest, female and rig fields ask of each other, without a file: its rig.Rig. block: as blocks/*.json or the step has it."""
    try:
        rig = RI.parse(block, where)
    except RI.RigError as e:
        raise BoneSetError(str(e)) from e
    swing, strands, female = block.get("swing"), block.get("strands"), block.get("female")
    used = next((k for k in RI.FIELDS if block.get(k)), None)
    if swing and used:
        raise BoneSetError(f"{where}.{used}: {used} cannot be used with swing: the game moves swinging bones itself. Keep one")
    asks = "strands, followProportions, adjustable or springs"
    for key in ("rest", "female"):
        if block.get(key) is None:
            continue
        if key == "female":
            if not isinstance(female, dict):
                raise BoneSetError(f"{where}.female: expected an object with \"rest\", \"springs\" and/or \"strands\"")
            bad = [k for k in female if k not in RI.FEMALE_FIELDS]
            if bad:
                raise BoneSetError(f"{where}.female.{bad[0]}: not a field here (known: {', '.join(RI.FEMALE_FIELDS)})")
        if swing:
            raise BoneSetError(f"{where}.{key}: {key} cannot be used with swing: {key} is only for bone sets with {asks}")
        if not strands and not rig.used:
            raise BoneSetError(f"{where}.{key}: {key} is only for bone sets with {asks}: add one of them or remove \"{key}\"")
    if female is not None and female.get("strands") is not None:
        if not isinstance(female["strands"], list | tuple) or not female["strands"]:
            raise BoneSetError(f"{where}.female.strands: list at least one strand, or leave \"strands\" out to use the set's own")
        if not strands:
            raise BoneSetError(f"{where}.female.strands: the set has no strands of its own: give it \"strands\" too, for the other body")
    return rig


def _check_rig_names(rig, names, bind_file, where):
    asked = [(f"{where}.bones.{rule[0]}", rule[0]) for rule in rig.rules]
    asked += [(f"{s.where}.bone", s.bone) for s in (*rig.springs, *(rig.female_springs or ()))]
    for at, bone in asked:
        if bone in names:
            continue
        if player_bone(bone) is not None:
            raise BoneSetError(f"{at}: {bone!r} is a bone of the player's: only bones of your own take this")
        near = _nearest_bones(bone, names)
        hint = f"nearest: {', '.join(repr(x) for x in near)}" if near else f"{', '.join(names[:6])}{' ...' if len(names) > 6 else ''}"
        raise BoneSetError(f"{at}: {bone!r} is no bone of your own in {bind_file} ({hint})")


def _springs(out, springs, body, player):
    """One body's springs with their joints, ascending, so that a spring's parent comes before it, and the turn from their anchors' axes at the bind
    pose to the character's upright ones. An anchor of the player's has the axes the game's own skeleton gives it, whatever an editor made of them."""
    owner = {j: s for s, chain in zip(body.strands, body.strand_chains) for j in chain}
    made = []
    for spring in springs:
        i = out.names.index(spring.bone)
        strand = owner.get(GAME_JOINTS + i)
        if strand is not None:
            raise BoneSetError(f"{spring.where}.bone: {spring.bone!r} is a bone of the strand {strand.root_joint!r} to {strand.tip_joint!r} ({strand.where}): "
                               "a bone takes a spring or a strand")
        anchor = out.parents[i]
        axes = player.bind[anchor] if anchor < GAME_JOINTS else out.bind[anchor - GAME_JOINTS]
        made.append((GAME_JOINTS + i, spring, mat_to_quat([row[:3] for row in axes[:3]])))
    return tuple(sorted(made, key=lambda x: x[0]))


def _nearest_bones(bad_name, own_names, *, include_player=False):
    """Up to 3 nearest valid bone names for an error message (canonical player bone name first on j<digits> typos)."""
    found = []
    if include_player and (m := re.match(r"j(\d+)", bad_name, re.ASCII)):
        j = int(m[1])
        if 0 <= j < GAME_JOINTS:
            found.append(B.name(j))
    pool = list(own_names)
    if include_player:
        pool.extend(B.name(j) for j in range(GAME_JOINTS))
    for cand in difflib.get_close_matches(bad_name, pool, n=3, cutoff=0.45):
        if cand not in found:
            found.append(cand)
    return found[:3]


def _strand_collider_joint(name, own_idx):
    """Exact player bone name ('j3_KneeL') or short form ('j3'), or an own bone of this set; None for anything else."""
    j = player_bone(name)
    if j is not None:
        return j
    oi = own_idx.get(name)
    return GAME_JOINTS + oi if oi is not None else None


def _build_strand_body(out, parsed_strands, rest_local, rest_world, bind_file, player, where, rest_field):
    """Validate one body's strand chains, carrier-before-dependant order, custom colliders, baked settings and supports (using that body's resting pose)."""
    names, parents, bind = out.names, out.parents, out.bind
    own_idx = {n: i for i, n in enumerate(names)}

    owner = [None] * len(names)
    strand_joints = []
    strand_chains = []
    for si, s in enumerate(parsed_strands):
        for field_name, jname in (("rootJoint", s.root_joint), ("tipJoint", s.tip_joint)):
            if player_bone(jname) is not None:
                raise BoneSetError(f"{s.where}.{field_name}: {jname!r} is a bone of the player's, which the game's animations move, so it cannot be on a strand: "
                                   "a strand runs over bones of your own, and hangs on what its root hangs on")
            if jname not in own_idx:
                near = _nearest_bones(jname, names, include_player=False)
                hint = f" (nearest: {', '.join(repr(x) for x in near)})" if near else f" ({', '.join(names[:6])}{' ...' if len(names) > 6 else ''})"
                raise BoneSetError(f"{s.where}.{field_name}: {jname!r} is no bone of your own in {bind_file}{hint}, so use a name from that armature")
        root_j = GAME_JOINTS + own_idx[s.root_joint]
        tip_j = GAME_JOINTS + own_idx[s.tip_joint]
        chain = []
        cur = tip_j
        while cur >= GAME_JOINTS:
            chain.append(cur)
            if cur == root_j:
                break
            cur = parents[cur - GAME_JOINTS]
        else:
            raise BoneSetError(f"{s.where}.tipJoint: {s.tip_joint!r} does not hang below {s.root_joint!r} in {bind_file}, so choose a tip farther down the same branch")
        chain.reverse()
        if not ST.MIN_BONES <= len(chain) <= ST.MAX_BONES:
            raise BoneSetError(f"{s.where}: {len(chain)} bones from {s.root_joint!r} to {s.tip_joint!r}: a strand takes {ST.MIN_BONES} to {ST.MAX_BONES} bones")
        for a, b in zip(chain, chain[1:]):
            seg = math.dist(CH.pos(bind[a - GAME_JOINTS]), CH.pos(bind[b - GAME_JOINTS]))
            if seg < ST.WELD_M:
                raise BoneSetError(f"{s.where}: bones {names[a - GAME_JOINTS]!r} and {names[b - GAME_JOINTS]!r} sit at the same place: keep each link at least 0.000001 m long")
            if seg > ST.MAX_LINK_LENGTH:
                raise BoneSetError(f"{s.where}: bones {names[a - GAME_JOINTS]!r} and {names[b - GAME_JOINTS]!r} are {seg:g} m apart: a strand link takes at most {ST.MAX_LINK_LENGTH:g} m")
            if rest_field:
                length = math.dist(CH.pos(rest_world[a - GAME_JOINTS]), CH.pos(rest_world[b - GAME_JOINTS]))
                if not ST.WELD_M <= length <= ST.MAX_LINK_LENGTH:
                    raise BoneSetError(f"{rest_field}: keep the resting link from {names[a - GAME_JOINTS]!r} to {names[b - GAME_JOINTS]!r} between 0.000001 and 10 m")
        for j in chain:
            prev = owner[j - GAME_JOINTS]
            if prev is not None:
                ps = parsed_strands[prev]
                raise BoneSetError(f"{s.where}: bone {names[j - GAME_JOINTS]!r} is already part of strand {prev} ({ps.root_joint!r} to {ps.tip_joint!r}) in {bind_file}, "
                                   "so shorten one of the paths because two strands cannot share a bone")
            owner[j - GAME_JOINTS] = si
        strand_joints.append((root_j, tip_j))
        strand_chains.append(tuple(chain))

    # A strand may hang on a bone of another strand of the same set, provided the carrying strand comes earlier in the list.
    for si, (s, (root_j, _)) in enumerate(zip(parsed_strands, strand_joints)):
        anc = parents[root_j - GAME_JOINTS]
        while anc >= GAME_JOINTS:
            carrier = owner[anc - GAME_JOINTS]
            if carrier is not None and carrier >= si:
                cs = parsed_strands[carrier]
                raise BoneSetError(
                    f"{s.where}: strand {si} ({s.root_joint!r} to {s.tip_joint!r}) hangs on bone {names[anc - GAME_JOINTS]!r} of strand {carrier} "
                    f"({cs.root_joint!r} to {cs.tip_joint!r}), which comes later in the list: put the carrying strand first")
            anc = parents[anc - GAME_JOINTS]

    # Deduplicate custom colliders across this body and compute 32-bit masks.
    # Bodies where any strand uses "body" reserve 16 of the solver's 32 slots for Kiln's body shapes.
    any_body = any(s.uses_body for s in parsed_strands)
    col_limit = ST.MAX_OWN_COLLIDERS_WITH_BODY if any_body else ST.MAX_COLLIDERS
    colliders = []
    col_index = {}
    masks = []

    def _check_collider_order(si, s, joint_idx, field_path):
        anc = joint_idx
        while anc >= GAME_JOINTS:
            carrier = owner[anc - GAME_JOINTS]
            if carrier is not None and carrier >= si:
                cs = parsed_strands[carrier]
                raise BoneSetError(
                    f"{field_path}: strand {si} ({s.root_joint!r} to {s.tip_joint!r}) cannot use a collider on bone {names[anc - GAME_JOINTS]!r} "
                    f"of strand {carrier} ({cs.root_joint!r} to {cs.tip_joint!r}): put the carrying strand first or attach the collider to an earlier bone")
            anc = parents[anc - GAME_JOINTS]

    for si, s in enumerate(parsed_strands):
        mask = 0
        for ci, col in enumerate(s.colliders):
            at_a = f"{s.where}.colliders[{ci}].{'a.' if col.kind == 'capsule' else ''}joint"
            ja = _strand_collider_joint(col.joint_a, own_idx)
            if ja is None:
                near = _nearest_bones(col.joint_a, names, include_player=True)
                hint = f" (nearest: {', '.join(repr(x) for x in near)})" if near else ""
                raise BoneSetError(f"{at_a}: {col.joint_a!r} is no bone of the set ({bind_file}){hint}: name a bone of the player or of this set")
            _check_collider_order(si, s, ja, at_a)
            jb = ja if col.kind == "sphere" else _strand_collider_joint(col.joint_b, own_idx)
            if jb is None:
                near = _nearest_bones(col.joint_b, names, include_player=True)
                hint = f" (nearest: {', '.join(repr(x) for x in near)})" if near else ""
                raise BoneSetError(f"{s.where}.colliders[{ci}].b.joint: {col.joint_b!r} is no bone of the set ({bind_file}){hint}: name a bone of the player or of this set")
            if col.kind == "capsule":
                _check_collider_order(si, s, jb, f"{s.where}.colliders[{ci}].b.joint")
            if col.kind == "capsule" and ja == jb and math.dist(col.a, col.b) <= ST.WELD_M:
                raise BoneSetError(f"{s.where}.colliders[{ci}]: both ends of the capsule are at one point on the same joint: make it a sphere")
            rec = (ja, jb, col.a, col.b, col.radius)
            idx = col_index.get(rec)
            if idx is None:
                idx = len(colliders)
                if idx >= col_limit:
                    raise BoneSetError(ST.collider_limit_message(where, idx + 1, any_body))
                col_index[rec] = idx
                colliders.append(rec)
            mask |= 1 << idx
        masks.append(mask)

    # Length for delay and support selection (P, D, root) come from THIS body's resting pose.
    baked_list = []
    supports = []
    for si, (s, chain) in enumerate(zip(parsed_strands, strand_chains, strict=True)):
        length = sum(math.dist(CH.pos(rest_world[a - GAME_JOINTS]), CH.pos(rest_world[b - GAME_JOINTS])) for a, b in zip(chain, chain[1:]))
        baked_list.append(ST.bake_settings(s, si, length))
        root_gltf = ST.from_game(CH.pos(rest_world[chain[0] - GAME_JOINTS]))
        tip_gltf = ST.from_game(CH.pos(rest_world[chain[-1] - GAME_JOINTS]))
        supports.append(ST.choose_support(s, root_gltf, tip_gltf))
    out.warnings += [w for w in ST.warnings(parsed_strands) if w not in out.warnings]
    return ST.StrandBody(
        rest_local=tuple(rest_local),
        strands=parsed_strands,
        strand_joints=tuple(strand_joints),
        colliders=tuple(colliders),
        collider_masks=tuple(masks),
        supports=tuple(supports),
        baked_settings=tuple(baked_list),
        rest_world=tuple(rest_world),
        strand_chains=tuple(strand_chains),
    )


def steps_from_blocks(mod_dir, *, blocks=None):
    """The steps the "boneSets" of a mod's blocks/*.json ask for, each name once: a later definition of a name replaces an earlier one, as the block
    loader does (kiln lint says so). A file the block names that isn't there is the block loader's to say: the cook leaves the set out."""
    out = {}
    root = Path(mod_dir).resolve()
    for f, doc in J.block_documents(mod_dir) if blocks is None else blocks:
        sets = doc.get("boneSets")
        for name, b in (sets or {}).items() if isinstance(sets, dict) else ():
            model = b.get("model") if isinstance(b, dict) else None
            out.pop(name, None)
            if not isinstance(model, str) or not (root / model).resolve().is_relative_to(root) or not (root / model).is_file():
                continue
            st = {"op": "boneSet", "name": name, "model": model, "from": f"blocks/{f.name}: boneSets.{name}"}
            for k in ("swing", "strands", "rest", "female", *RI.FIELDS, "was"):
                if b.get(k) is not None:
                    st[k] = b[k]
            out[name] = st
    return list(out.values())
