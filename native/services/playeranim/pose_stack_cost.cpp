// SPDX-License-Identifier: MIT
// gate: exempt kiln record (pure pose-stack scratch verifier over decoded AnimationGraphResource2_0 value trees; no game memory access)
// See pose_stack_cost.h. Implements the exact same algorithm as tools/animcook/anicook/posestack.py.
#include "pose_stack_cost.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <set>
#include <unordered_map>
#include <unordered_set>

#include "services/kiln_limits_util.hpp"

namespace kpa {
namespace {

using kiln::limits_util::checked_add;
using kiln::limits_util::checked_align_up;
using kiln::limits_util::checked_mul;

constexpr uint64_t kMaxActiveTransitions = 8;
constexpr double kBlendZeroEps = 1e-6;

struct Cost {
    uint64_t peak = 0;
    uint64_t exit = 0;
};

bool add_checked(uint64_t a, uint64_t b, uint64_t* out, std::string* err) {
    if (checked_add(a, b, out)) return true;
    *err = "pose stack calculation overflow";
    return false;
}

bool mul_checked(uint64_t a, uint64_t b, uint64_t* out, std::string* err) {
    if (checked_mul(a, b, out)) return true;
    *err = "pose stack calculation overflow";
    return false;
}

// Extract node type name (Enum name or Str) or empty string if unknown/numeric.
std::string node_kind_of(const Value& node, bool* has_type, std::string* raw_desc) {
    *has_type = false;
    const Value* t = node.get("type");
    if (!t) return {};
    if (t->k == VK::Enum && t->name >= 0) {
        *has_type = true;
        return std::string(t->enum_name());
    }
    if (t->k == VK::Str) {
        *has_type = true;
        return t->s;
    }
    if (t->k == VK::Enum || t->k == VK::Int) {
        *has_type = true;
        *raw_desc = std::to_string(t->u);
        return {};
    }
    return {};
}

// Read a HashKey32 field (`{"value": u32}`) or integer; returns false if present but malformed.
bool read_ref_opt(const Value& obj, std::string_view field, uint64_t* out, bool required, std::string* err) {
    const Value* v = obj.get(field);
    if (!v || v->k == VK::None) {
        if (required) {
            *err = "a node has no '" + std::string(field) + "'";
            return false;
        }
        *out = 0;
        return true;
    }
    if (v->k == VK::Struct) {
        const Value* inner = v->get("value");
        if (!inner || inner->k != VK::Int) {
            *err = "malformed reference field '" + std::string(field) + "'";
            return false;
        }
        if (inner->sign && static_cast<int64_t>(inner->u) < 0) {
            *err = "negative reference id in '" + std::string(field) + "'";
            return false;
        }
        *out = inner->u;
        return true;
    }
    if (v->k == VK::Int) {
        if (v->sign && static_cast<int64_t>(v->u) < 0) {
            *err = "negative reference id in '" + std::string(field) + "'";
            return false;
        }
        *out = v->u;
        return true;
    }
    *err = "malformed reference field '" + std::string(field) + "'";
    return false;
}

bool read_bool_opt(const Value& obj, std::string_view field, bool def, bool* out, std::string* err) {
    const Value* v = obj.get(field);
    if (!v || v->k == VK::None) {
        *out = def;
        return true;
    }
    if (v->k == VK::Bool) {
        *out = v->u != 0;
        return true;
    }
    if (v->k == VK::Int) {
        *out = v->u != 0;
        return true;
    }
    *err = "malformed boolean field '" + std::string(field) + "'";
    return false;
}

bool read_float_opt(const Value& obj, std::string_view field, bool* present, double* out, std::string* err) {
    const Value* v = obj.get(field);
    if (!v || v->k == VK::None) {
        *present = false;
        *out = 0.0;
        return true;
    }
    *present = true;
    if (v->k == VK::Float) {
        *out = v->f;
        return true;
    }
    if (v->k == VK::Int) {
        *out = v->sign ? static_cast<double>(static_cast<int64_t>(v->u)) : static_cast<double>(v->u);
        return true;
    }
    *err = "malformed float field '" + std::string(field) + "'";
    return false;
}

bool read_additive_nonzero(const Value& obj, bool* out, std::string* err) {
    const Value* v = obj.get("additiveType");
    if (!v || v->k == VK::None) {
        *out = false;
        return true;
    }
    if (v->k == VK::Enum) {
        *out = v->name >= 0 ? (v->enum_name() != "None") : (v->u != 0);
        return true;
    }
    if (v->k == VK::Str) {
        *out = (v->s != "None");
        return true;
    }
    if (v->k == VK::Int) {
        *out = (v->u != 0);
        return true;
    }
    *err = "malformed additiveType field";
    return false;
}

// Pass-through pose nodes (evaluate single input pose in place, 0 extra stack frames).
const char* passthrough_field(std::string_view kind) {
    if (kind == "PoseResult") return "input";
    if (kind == "StateMachineState") return "poseResult";
    if (kind == "Container") return "poseResult";
    if (kind == "ContainerInput") return "inputPose";
    if (kind == "CharacterToLocalPose") return "inputPoseCS";
    if (kind == "LocalToCharacterPose") return "inputPoseLS";
    if (kind == "RotateBone") return "inputPose";
    if (kind == "OffsetBone") return "inputPose";
    if (kind == "ConstraintOrientation") return "inputPose";
    if (kind == "RetargetSolver") return "inputPose";
    return nullptr;
}

bool is_leaf_one(std::string_view kind) {
    return kind == "EmptyOverridePose" || kind == "EmptyAdditivePose" || kind == "PostProcessInput";
}

bool is_ik_solver(std::string_view kind) {
    return kind == "IKSolver" || kind == "BipedFeetIKSolver" || kind == "GenericFeetIKSolver";
}

// Exhaustive non-pose AnimationNodeType values (6..24, 27..40, 44..54, 71, 72) verified from anim-types.json
// and evalPoseNode (C 0x92d910): these never push onto JointStack.
bool is_known_non_pose(std::string_view kind) {
    static const std::unordered_set<std::string_view> kNonPose = {
        "FloatConstant",         "Float3Constant",           "FloatMultiply",
        "SaveCachedFloatValue",  "UseCachedFloatValue",      "FloatParameter",
        "GameplayStateProgression", "AnimationStateProgression",
        "IsRightFootDominant",   "IsRightFootNext",          "IntConstant",
        "IntParameter",          "UintConstant",             "UintParameter",
        "BoolConstant",          "BoolParameter",            "BoolIniDebug",
        "IDConstant",            "IDParameter",              "StateMachineTransition",
        "BoolNegate",            "BoolAnd",                  "BoolOr",
        "BoolOrMultiple",        "BoolEquals",               "FloatCurve",
        "FloatRemap",            "FloatGreaterThan",         "FloatLessThan",
        "FloatEquals",           "FloatGreaterThanConstant", "FloatLessThanConstant",
        "FloatEqualsConstant",   "SelectFloatByParameterId", "IdEquals",
        "IdEqualsConstant",      "IdParameterEqualsConstant","IdParameterEqualsConstantList",
        "IntEquals",             "IntEqualsConstant",        "UintEquals",
        "UintEqualsConstant",    "IsOverlayActive",          "IsOverlayActiveList",
        "RelevantAnimTimeRatio", "RelevantAnimTimeRemainingRatio",
    };
    return kNonPose.count(kind) != 0;
}

// Combine two sequential pose evaluations `first` then `second` with a binary blend pop (1 pose popped if both > 0).
bool combine_seq(Cost a, Cost b, Cost* out, std::string* err) {
    uint64_t seq_peak = 0;
    if (!add_checked(a.exit, b.peak, &seq_peak, err)) return false;
    uint64_t sum_exit = 0;
    if (!add_checked(a.exit, b.exit, &sum_exit, err)) return false;
    out->peak = std::max(a.peak, seq_peak);
    out->exit = (a.exit > 0 && b.exit > 0) ? (sum_exit - 1) : sum_exit;
    return true;
}

// Combine two blend items where either direction (A then B, or B then A) may be evaluated.
bool combine_pair_both(Cost a, Cost b, Cost* out, std::string* err) {
    Cost ab{}, ba{};
    if (!combine_seq(a, b, &ab, err) || !combine_seq(b, a, &ba, err)) return false;
    out->peak = std::max(ab.peak, ba.peak);
    out->exit = std::max(ab.exit, ba.exit);
    return true;
}

struct GraphIndex {
    std::unordered_map<uint64_t, const Value*> by_id;
    std::unordered_map<uint64_t, Cost> memo;
    std::unordered_map<uint64_t, uint8_t> state;  // 0=unvisited, 1=visiting, 2=done
    std::unordered_map<uint64_t, std::unordered_set<uint64_t>> must_cache;
    std::unordered_map<uint64_t, std::unordered_set<uint64_t>> uses_cache;

    bool require_node(uint64_t id, const Value** out, std::string* err) const {
        const auto it = by_id.find(id);
        if (it == by_id.end()) {
            *err = "missing referenced node " + hex8(id);
            return false;
        }
        *out = it->second;
        return true;
    }

    // Collect every pose-child node id that must be evaluated before computing `node`'s own cost.
    bool collect_children(const Value& node, std::vector<uint64_t>* kids, std::string* err) const {
        bool has_type = false;
        std::string raw_desc;
        const std::string kind = node_kind_of(node, &has_type, &raw_desc);
        if (!has_type) {
            *err = "a node has no 'type'";
            return false;
        }
        if (kind.empty()) {
            *err = "a node of the kind " + (raw_desc.empty() ? std::string("unknown") : raw_desc);
            return false;
        }
        if (is_leaf_one(kind) || kind == "SampleAnimationClip" || is_known_non_pose(kind)) return true;
        if (const char* f = passthrough_field(kind)) {
            uint64_t r = 0;
            if (!read_ref_opt(node, f, &r, /*required=*/true, err)) return false;
            if (r != 0) kids->push_back(r);
            return true;
        }
        if (is_ik_solver(kind)) {
            uint64_t r = 0;
            if (!read_ref_opt(node, "inputPose", &r, /*required=*/true, err)) return false;
            if (r != 0) kids->push_back(r);
            return true;
        }
        if (kind == "SaveCachedPose") {
            uint64_t r = 0;
            if (!read_ref_opt(node, "inputPose", &r, /*required=*/true, err)) return false;
            if (r != 0) kids->push_back(r);
            return true;
        }
        if (kind == "UseCachedPose") {
            uint64_t r = 0;
            if (!read_ref_opt(node, "cachedPose", &r, /*required=*/true, err)) return false;
            if (r != 0) kids->push_back(r);
            return true;
        }
        if (kind == "LayerBlend" || kind == "LayerBlendCharacterSpace") {
            const bool cs = kind == "LayerBlendCharacterSpace" || node.get("baseCS") != nullptr;
            uint64_t b = 0, l = 0;
            if (!read_ref_opt(node, cs ? "baseCS" : "base", &b, /*required=*/true, err)) return false;
            if (!read_ref_opt(node, cs ? "layerCS" : "layer", &l, /*required=*/true, err)) return false;
            if (b != 0) kids->push_back(b);
            if (l != 0) kids->push_back(l);
            return true;
        }
        if (kind == "BlendSpace_1D") {
            const Value* items = node.get("items");
            if (!items || items->k != VK::List) {
                *err = "BlendSpace_1D has no 'items' list";
                return false;
            }
            for (const Value& it : items->items) {
                if (it.k != VK::Struct) {
                    *err = "malformed BlendSpace_1D item";
                    return false;
                }
                const Value* mode = it.get("mode");
                bool is_regular = false;
                bool is_advanced = false;
                if (mode && mode->k != VK::None) {
                    if (mode->k == VK::Enum && mode->name >= 0) {
                        is_regular = (mode->enum_name() == "Regular");
                        is_advanced = (mode->enum_name() == "Advanced");
                    } else if (mode->k == VK::Str) {
                        is_regular = (mode->s == "Regular");
                        is_advanced = (mode->s == "Advanced");
                    } else if (mode->k == VK::Int || mode->k == VK::Enum) {
                        is_regular = (mode->u == 0);
                        is_advanced = (mode->u == 1);
                    } else {
                        *err = "malformed BlendSpace_1D item mode";
                        return false;
                    }
                    if (!is_regular && !is_advanced) {
                        *err = "unknown BlendSpace_1D item mode";
                        return false;
                    }
                }
                uint64_t inp = 0;
                if (!read_ref_opt(it, "inputId", &inp, /*required=*/false, err)) return false;
                if (!is_regular && inp != 0) kids->push_back(inp);
            }
            return true;
        }
        if (kind == "SelectPoseByBool") {
            uint64_t a = 0, b = 0;
            if (!read_ref_opt(node, "inputA", &a, /*required=*/true, err)) return false;
            if (!read_ref_opt(node, "inputB", &b, /*required=*/true, err)) return false;
            if (a != 0) kids->push_back(a);
            if (b != 0) kids->push_back(b);
            return true;
        }
        if (kind == "SelectPoseByUint" || kind == "SelectPoseByParameterId") {
            const Value* poses = node.get("inputPoses");
            if (!poses || poses->k != VK::List) {
                *err = kind + " has no 'inputPoses' list";
                return false;
            }
            for (const Value& x : poses->items) {
                uint64_t r = 0;
                if (x.k == VK::Struct) {
                    const Value* iv = x.get("value");
                    if (!iv || iv->k != VK::Int || (iv->sign && static_cast<int64_t>(iv->u) < 0)) {
                        *err = "malformed inputPoses entry in " + kind;
                        return false;
                    }
                    r = iv->u;
                } else if (x.k == VK::Int && !(x.sign && static_cast<int64_t>(x.u) < 0)) {
                    r = x.u;
                } else {
                    *err = "malformed inputPoses entry in " + kind;
                    return false;
                }
                if (r != 0) kids->push_back(r);
            }
            return true;
        }
        if (kind == "StateMachine") {
            const Value* states = node.get("states");
            if (!states || states->k != VK::List) {
                *err = "StateMachine has no 'states' list";
                return false;
            }
            for (const Value& s : states->items) {
                uint64_t sid = 0;
                if (s.k == VK::Struct) {
                    const Value* iv = s.get("value");
                    if (!iv || iv->k != VK::Int || (iv->sign && static_cast<int64_t>(iv->u) < 0)) {
                        *err = "malformed state reference in StateMachine";
                        return false;
                    }
                    sid = iv->u;
                } else if (s.k == VK::Int && !(s.sign && static_cast<int64_t>(s.u) < 0)) {
                    sid = s.u;
                } else {
                    *err = "malformed state reference in StateMachine";
                    return false;
                }
                if (sid != 0) kids->push_back(sid);
            }
            uint64_t entry = 0;
            if (!read_ref_opt(node, "entryState", &entry, /*required=*/false, err)) return false;
            if (entry != 0) kids->push_back(entry);

            // Validate and collect targets of active globalTransitions
            const Value* gts = node.get("globalTransitions");
            const Value* ngt_v = node.get("numGlobalTransitions");
            uint64_t ngt = 0;
            if (ngt_v && ngt_v->k != VK::None) {
                if (ngt_v->k != VK::Int || (ngt_v->sign && static_cast<int64_t>(ngt_v->u) < 0)) {
                    *err = "malformed numGlobalTransitions in StateMachine";
                    return false;
                }
                ngt = ngt_v->u;
            }
            if (ngt > 0) {
                if (!gts || gts->k != VK::List || ngt > gts->items.size()) {
                    *err = "numGlobalTransitions exceeds globalTransitions length";
                    return false;
                }
                for (uint64_t i = 0; i < ngt; ++i) {
                    const Value& gt = gts->items[static_cast<size_t>(i)];
                    if (gt.k != VK::Struct) {
                        *err = "malformed globalTransitions entry";
                        return false;
                    }
                    uint64_t to = 0;
                    if (!read_ref_opt(gt, "toState", &to, /*required=*/false, err)) return false;
                    if (to != 0) kids->push_back(to);
                }
            }
            // Validate and collect targets/sources of local transitions
            const Value* trans = node.get("transitions");
            if (trans && trans->k != VK::None) {
                if (trans->k != VK::List) {
                    *err = "malformed transitions list in StateMachine";
                    return false;
                }
                for (const Value& t : trans->items) {
                    uint64_t tid = 0;
                    if (t.k == VK::Struct) {
                        const Value* iv = t.get("value");
                        if (!iv || iv->k != VK::Int || (iv->sign && static_cast<int64_t>(iv->u) < 0)) {
                            *err = "malformed transition reference in StateMachine";
                            return false;
                        }
                        tid = iv->u;
                    } else if (t.k == VK::Int && !(t.sign && static_cast<int64_t>(t.u) < 0)) {
                        tid = t.u;
                    } else {
                        *err = "malformed transition reference in StateMachine";
                        return false;
                    }
                    if (tid == 0) continue;
                    const Value* tn = nullptr;
                    if (!require_node(tid, &tn, err)) return false;
                    bool thas = false;
                    std::string traw;
                    if (node_kind_of(*tn, &thas, &traw) != "StateMachineTransition") {
                        *err = "StateMachine transition " + hex8(tid) + " is not a StateMachineTransition";
                        return false;
                    }
                    uint64_t fs = 0, ts = 0;
                    if (!read_ref_opt(*tn, "fromState", &fs, /*required=*/false, err)) return false;
                    if (!read_ref_opt(*tn, "toState", &ts, /*required=*/false, err)) return false;
                    if (fs != 0) kids->push_back(fs);
                    if (ts != 0) kids->push_back(ts);
                }
            }
            return true;
        }
        *err = "a node of the kind " + kind;
        return false;
    }

    static Cost cost_from(const std::unordered_map<uint64_t, Cost>& table, uint64_t id) {
        if (id == 0) return {0, 0};
        return table.at(id);
    }

    bool compute_cache_sets(uint64_t nid, const Value& node, std::string* err) {
        bool has_type = false;
        std::string raw_desc;
        const std::string kind = node_kind_of(node, &has_type, &raw_desc);
        std::unordered_set<uint64_t> mc, uc;
        if (kind == "SaveCachedPose") {
            uint64_t r = 0;
            bool freeze = false, silent = false;
            if (!read_ref_opt(node, "inputPose", &r, true, err) ||
                !read_bool_opt(node, "freezePoseAfterFirstEvaluation", false, &freeze, err) ||
                !read_bool_opt(node, "silentEvaluateWhileFrozen", false, &silent, err))
                return false;
            if (r != 0) {
                mc = must_cache[r];
                uc = uses_cache[r];
            }
            if (!(freeze && silent)) mc.insert(nid);
        } else if (kind == "UseCachedPose") {
            uint64_t r = 0;
            if (!read_ref_opt(node, "cachedPose", &r, true, err)) return false;
            if (r != 0) {
                mc = must_cache[r];
                uc = uses_cache[r];
                uc.insert(r);
            }
        } else if (const char* f = passthrough_field(kind)) {
            uint64_t r = 0;
            if (!read_ref_opt(node, f, &r, true, err)) return false;
            if (r != 0) {
                mc = must_cache[r];
                uc = uses_cache[r];
            }
        } else if (is_ik_solver(kind)) {
            uint64_t r = 0;
            if (!read_ref_opt(node, "inputPose", &r, true, err)) return false;
            if (r != 0) {
                mc = must_cache[r];
                uc = uses_cache[r];
            }
        } else if (kind == "LayerBlend" || kind == "LayerBlendCharacterSpace") {
            const bool cs = kind == "LayerBlendCharacterSpace" || node.get("baseCS") != nullptr;
            uint64_t b = 0, l = 0;
            if (!read_ref_opt(node, cs ? "baseCS" : "base", &b, true, err) ||
                !read_ref_opt(node, cs ? "layerCS" : "layer", &l, true, err))
                return false;
            // LayerBlend unconditionally evaluates base before layer (C 0x930fe0..0x930ff7 & 0x93115c).
            if (b != 0) {
                mc = must_cache[b];
                uc = uses_cache[b];
            }
            if (l != 0) uc.insert(uses_cache[l].begin(), uses_cache[l].end());
        } else {
            std::vector<uint64_t> kids;
            if (!collect_children(node, &kids, err)) return false;
            for (uint64_t k : kids) uc.insert(uses_cache[k].begin(), uses_cache[k].end());
        }
        must_cache[nid] = std::move(mc);
        uses_cache[nid] = std::move(uc);
        return true;
    }

    bool eval_with_cached(uint64_t root_id, const std::unordered_set<uint64_t>& cached_set, Cost* out, std::string* err) const {
        if (root_id == 0) {
            *out = {0, 0};
            return true;
        }
        std::unordered_map<uint64_t, Cost> local_memo;
        struct Frame {
            uint64_t id;
            const Value* node;
            std::vector<uint64_t> kids;
            size_t next_kid = 0;
        };
        std::vector<Frame> stack;
        auto push = [&](uint64_t id) -> bool {
            if (local_memo.count(id)) return true;
            // Fast path: if no UseCachedPose inside `id` hits `cached_set`, reuse top-level memo.
            const auto u_it = uses_cache.find(id);
            bool overlaps = false;
            if (u_it != uses_cache.end()) {
                for (uint64_t cid : u_it->second) {
                    if (cached_set.count(cid)) {
                        overlaps = true;
                        break;
                    }
                }
            }
            if (!overlaps) {
                local_memo[id] = memo.at(id);
                return true;
            }
            const Value* n = by_id.at(id);
            bool has_type = false;
            std::string raw_desc;
            const std::string kind = node_kind_of(*n, &has_type, &raw_desc);
            if (kind == "UseCachedPose") {
                uint64_t r = 0;
                if (!read_ref_opt(*n, "cachedPose", &r, true, err)) return false;
                if (r != 0 && cached_set.count(r)) {
                    local_memo[id] = {1, 1};
                    return true;
                }
            }
            std::vector<uint64_t> kids;
            if (!collect_children(*n, &kids, err)) return false;
            stack.push_back(Frame{id, n, std::move(kids), 0});
            return true;
        };
        if (!push(root_id)) return false;
        while (!stack.empty()) {
            Frame& top = stack.back();
            if (top.next_kid < top.kids.size()) {
                const uint64_t child = top.kids[top.next_kid++];
                if (!push(child)) return false;
                continue;
            }
            Cost c{};
            if (!compute_node(*top.node, local_memo, cached_set, &c, err)) return false;
            local_memo[top.id] = c;
            stack.pop_back();
        }
        *out = local_memo.at(root_id);
        return true;
    }

    bool compute_node(const Value& node, const std::unordered_map<uint64_t, Cost>& table,
                      const std::unordered_set<uint64_t>& cached_set, Cost* out, std::string* err) const {
        auto cost_of = [&](uint64_t id) { return cost_from(table, id); };
        bool has_type = false;
        std::string raw_desc;
        const std::string kind = node_kind_of(node, &has_type, &raw_desc);
        if (is_known_non_pose(kind)) {
            *out = {0, 0};
            return true;
        }
        if (is_leaf_one(kind)) {
            *out = {1, 1};
            return true;
        }
        if (const char* f = passthrough_field(kind)) {
            uint64_t r = 0;
            if (!read_ref_opt(node, f, &r, /*required=*/true, err)) return false;
            *out = cost_of(r);
            return true;
        }
        if (kind == "SampleAnimationClip") {
            bool additive = false;
            if (!read_additive_nonzero(node, &additive, err)) return false;
            *out = {additive ? 2ull : 1ull, 1ull};
            return true;
        }
        if (is_ik_solver(kind)) {
            uint64_t r = 0;
            if (!read_ref_opt(node, "inputPose", &r, /*required=*/true, err)) return false;
            const Cost in = cost_of(r);
            uint64_t work = 0;
            if (!add_checked(in.exit, 1, &work, err)) return false;
            *out = {std::max(in.peak, work), in.exit};
            return true;
        }
        if (kind == "SaveCachedPose") {
            uint64_t r = 0;
            if (!read_ref_opt(node, "inputPose", &r, /*required=*/true, err)) return false;
            const Cost in = (r != 0) ? cost_of(r) : Cost{1, 1};
            bool freeze = false, silent = false;
            if (!read_bool_opt(node, "freezePoseAfterFirstEvaluation", false, &freeze, err)) return false;
            if (!read_bool_opt(node, "silentEvaluateWhileFrozen", false, &silent, err)) return false;
            if (freeze && silent) {
                uint64_t pushed = 0;
                if (!add_checked(in.exit, 1, &pushed, err)) return false;
                *out = {std::max(in.peak, pushed), pushed};
            } else {
                *out = {std::max<uint64_t>(1, in.peak), std::max<uint64_t>(1, in.exit)};
            }
            return true;
        }
        if (kind == "UseCachedPose") {
            uint64_t r = 0;
            if (!read_ref_opt(node, "cachedPose", &r, /*required=*/true, err)) return false;
            if (r != 0 && cached_set.count(r)) {
                *out = {1, 1};
                return true;
            }
            *out = (r != 0) ? cost_of(r) : Cost{1, 1};
            return true;
        }
        if (kind == "LayerBlend" || kind == "LayerBlendCharacterSpace") {
            const bool cs = kind == "LayerBlendCharacterSpace" || node.get("baseCS") != nullptr;
            uint64_t b = 0, l = 0;
            if (!read_ref_opt(node, cs ? "baseCS" : "base", &b, /*required=*/true, err)) return false;
            if (!read_ref_opt(node, cs ? "layerCS" : "layer", &l, /*required=*/true, err)) return false;
            const Cost cb = cost_of(b);
            Cost cl = cost_of(l);
            if (b != 0 && l != 0) {
                const auto mc_it = must_cache.find(b);
                const auto uc_it = uses_cache.find(l);
                if (mc_it != must_cache.end() && !mc_it->second.empty() && uc_it != uses_cache.end() && !uc_it->second.empty()) {
                    bool newly_cached = false;
                    for (uint64_t cid : mc_it->second) {
                        if (!cached_set.count(cid) && uc_it->second.count(cid)) {
                            newly_cached = true;
                            break;
                        }
                    }
                    if (newly_cached) {
                        std::unordered_set<uint64_t> next_cached = cached_set;
                        next_cached.insert(mc_it->second.begin(), mc_it->second.end());
                        if (!eval_with_cached(l, next_cached, &cl, err)) return false;
                    }
                }
            }
            return combine_seq(cb, cl, out, err);
        }
        if (kind == "BlendSpace_1D") {
            const Value& items = *node.get("items");
            std::vector<Cost> ic;
            ic.reserve(items.items.size());
            for (const Value& it : items.items) {
                const Value* mode = it.get("mode");
                bool is_regular = false;
                if (mode && mode->k != VK::None) {
                    if (mode->k == VK::Enum && mode->name >= 0) is_regular = (mode->enum_name() == "Regular");
                    else if (mode->k == VK::Str) is_regular = (mode->s == "Regular");
                    else is_regular = (mode->u == 0);
                }
                uint64_t inp = 0;
                if (!read_ref_opt(it, "inputId", &inp, /*required=*/false, err)) return false;
                if (is_regular) ic.push_back({1, 1});
                else if (inp != 0) ic.push_back(cost_of(inp));
                else if (mode && mode->k != VK::None) ic.push_back({0, 0});  // Advanced with null input
                else ic.push_back({1, 1});  // Raw graph omitting mode with inputId=0 -> Regular clip
            }
            Cost base{0, 0};
            if (ic.size() == 1) {
                base = ic[0];
            } else if (ic.size() >= 2) {
                bool circular = false;
                if (!read_bool_opt(node, "circularInputValue", false, &circular, err)) return false;
                for (size_t i = 0; i + 1 < ic.size(); ++i) {
                    Cost pair{};
                    if (!combine_pair_both(ic[i], ic[i + 1], &pair, err)) return false;
                    base.peak = std::max(base.peak, pair.peak);
                    base.exit = std::max(base.exit, pair.exit);
                }
                if (circular) {
                    Cost wrap{};
                    if (!combine_pair_both(ic.back(), ic.front(), &wrap, err)) return false;
                    base.peak = std::max(base.peak, wrap.peak);
                    base.exit = std::max(base.exit, wrap.exit);
                }
            }
            bool direct = false;
            if (!read_bool_opt(node, "allowDirectBlending", false, &direct, err)) return false;
            if (direct) {
                if (!add_checked(base.peak, 1, &base.peak, err)) return false;
                base.exit = std::max<uint64_t>(1, base.exit);
            }
            bool additive = false;
            if (!read_additive_nonzero(node, &additive, err)) return false;
            if (additive) {
                uint64_t add_peak = 0;
                if (!add_checked(base.exit, 1, &add_peak, err)) return false;
                base.peak = std::max(base.peak, add_peak);
            }
            *out = base;
            return true;
        }
        if (kind == "SelectPoseByBool") {
            uint64_t a = 0, b = 0;
            if (!read_ref_opt(node, "inputA", &a, /*required=*/true, err)) return false;
            if (!read_ref_opt(node, "inputB", &b, /*required=*/true, err)) return false;
            const Cost ca = cost_of(a), cb = cost_of(b);
            Cost res{std::max(ca.peak, cb.peak), std::max(ca.exit, cb.exit)};
            bool has_ta = false, has_tb = false;
            double ta = 0.0, tb = 0.0;
            if (!read_float_opt(node, "blendTimeA", &has_ta, &ta, err)) return false;
            if (!read_float_opt(node, "blendTimeB", &has_tb, &tb, err)) return false;
            const bool blend_a = !has_ta || !(std::fabs(ta) <= kBlendZeroEps);
            const bool blend_b = !has_tb || !(std::fabs(tb) <= kBlendZeroEps);
            if (blend_a) {
                Cost ab{};
                if (!combine_seq(ca, cb, &ab, err)) return false;
                res.peak = std::max(res.peak, ab.peak);
                res.exit = std::max(res.exit, ab.exit);
            }
            if (blend_b) {
                Cost ba{};
                if (!combine_seq(cb, ca, &ba, err)) return false;
                res.peak = std::max(res.peak, ba.peak);
                res.exit = std::max(res.exit, ba.exit);
            }
            *out = res;
            return true;
        }
        if (kind == "SelectPoseByUint" || kind == "SelectPoseByParameterId") {
            const Value& poses = *node.get("inputPoses");
            std::vector<Cost> cs;
            cs.reserve(poses.items.size());
            for (const Value& x : poses.items) {
                const uint64_t r = x.k == VK::Struct ? x.get("value")->u : x.u;
                cs.push_back(cost_of(r));
            }
            if (cs.empty()) {
                *out = {0, 0};
                return true;
            }
            Cost res{0, 0};
            for (const Cost& c : cs) {
                res.peak = std::max(res.peak, c.peak);
                res.exit = std::max(res.exit, c.exit);
            }
            bool has_bt = false;
            double bt = 0.0;
            if (!read_float_opt(node, "blendTime", &has_bt, &bt, err)) return false;
            const bool blends = cs.size() >= 2 && (!has_bt || !(std::fabs(bt) <= kBlendZeroEps));
            if (blends) {
                // O(k): track top-2 indices by exit and top-2 indices by peak, then combine every ordered pair i != j.
                size_t e1 = 0, e2 = 1;
                if (cs[e2].exit > cs[e1].exit) std::swap(e1, e2);
                size_t p1 = 0, p2 = 1;
                if (cs[p2].peak > cs[p1].peak) std::swap(p1, p2);
                for (size_t i = 2; i < cs.size(); ++i) {
                    if (cs[i].exit > cs[e1].exit) { e2 = e1; e1 = i; }
                    else if (cs[i].exit > cs[e2].exit) { e2 = i; }
                    if (cs[i].peak > cs[p1].peak) { p2 = p1; p1 = i; }
                    else if (cs[i].peak > cs[p2].peak) { p2 = i; }
                }
                const size_t cand[4] = {e1, e2, p1, p2};
                for (size_t i : cand) {
                    for (size_t j : cand) {
                        if (i == j) continue;
                        Cost ab{};
                        if (!combine_seq(cs[i], cs[j], &ab, err)) return false;
                        res.peak = std::max(res.peak, ab.peak);
                        res.exit = std::max(res.exit, ab.exit);
                    }
                }
            }
            *out = res;
            return true;
        }
        if (kind == "StateMachine") {
            std::vector<uint64_t> all_states;
            const Value& states = *node.get("states");
            for (const Value& s : states.items) {
                const uint64_t sid = s.k == VK::Struct ? s.get("value")->u : s.u;
                if (sid != 0) all_states.push_back(sid);
            }
            uint64_t entry = 0;
            if (!read_ref_opt(node, "entryState", &entry, /*required=*/false, err)) return false;
            if (entry != 0) all_states.push_back(entry);

            bool has_global_timed = false;
            bool has_timed = false;
            bool has_inst = false;
            std::vector<uint64_t> timed_to, inst_to, local_from;

            const Value* gts = node.get("globalTransitions");
            const Value* ngt_v = node.get("numGlobalTransitions");
            const uint64_t ngt = (ngt_v && ngt_v->k == VK::Int) ? ngt_v->u : 0;
            for (uint64_t i = 0; i < ngt; ++i) {
                const Value& gt = gts->items[static_cast<size_t>(i)];
                uint64_t to = 0;
                if (!read_ref_opt(gt, "toState", &to, /*required=*/false, err)) return false;
                if (to != 0) all_states.push_back(to);
                bool has_d = false;
                double d = 0.0;
                if (!read_float_opt(gt, "duration", &has_d, &d, err)) return false;
                const bool is_timed = has_d && (d > 0.0);  // NaN and <= 0 take the instant (jbe) branch
                if (is_timed) {
                    has_timed = true;
                    has_global_timed = true;
                    if (to != 0) timed_to.push_back(to);
                } else {
                    has_inst = true;
                    if (to != 0) inst_to.push_back(to);
                }
            }
            if (const Value* trans = node.get("transitions"); trans && trans->k == VK::List) {
                for (const Value& t : trans->items) {
                    const uint64_t tid = t.k == VK::Struct ? t.get("value")->u : t.u;
                    if (tid == 0) continue;
                    const Value& tn = *by_id.at(tid);
                    uint64_t fs = 0, ts = 0;
                    if (!read_ref_opt(tn, "fromState", &fs, /*required=*/false, err)) return false;
                    if (!read_ref_opt(tn, "toState", &ts, /*required=*/false, err)) return false;
                    if (fs != 0) all_states.push_back(fs);
                    if (ts != 0) all_states.push_back(ts);
                    bool has_d = false;
                    double d = 0.0;
                    if (!read_float_opt(tn, "duration", &has_d, &d, err)) return false;
                    const bool is_timed = has_d && (d > 0.0);
                    if (is_timed) {
                        has_timed = true;
                        if (fs != 0) local_from.push_back(fs);
                        if (ts != 0) timed_to.push_back(ts);
                    } else {
                        has_inst = true;
                        if (ts != 0) inst_to.push_back(ts);
                    }
                }
            }

            uint64_t max_p_s = 0, max_e_s = 0;
            for (uint64_t sid : all_states) {
                const Cost c = cost_of(sid);
                max_p_s = std::max(max_p_s, c.peak);
                max_e_s = std::max(max_e_s, c.exit);
            }
            // Proved from StateMachine eval (C 0x9350b9..0x935172, 0x9360c9):
            //   - When no timed (duration > 0) transition exists, at most one instant transition runs in a frame:
            //     0x9350c2 skips 0x92d320 (fromState not evaluated), 0x936085 evaluates toState at entry depth,
            //     and 0x9360c9 skips 0x920ee0 (no pop). So peak = max_p_s, exit = max_e_s.
            //   - When timed transitions exist: up to 8 active transitions can chain (0x9349db).
            //     fromState pushes d_0; each timed transition to u pops 1 (leaking max(0, E(u)-1));
            //     an instant transition in the chain skips 0x920ee0 (leaving its pose unpopped, +1 pose on stack
            //     for any subsequent transition or cached pass 0x92ce70).
            if (!has_timed) {
                *out = {max_p_s, max_e_s};
                return true;
            }
            uint64_t d0 = 1;
            const auto& from_src = (has_global_timed || local_from.empty()) ? all_states : local_from;
            for (uint64_t sid : from_src) d0 = std::max(d0, cost_of(sid).exit);

            uint64_t max_p_timed = 0, leak_timed = 0;
            for (uint64_t u : timed_to) {
                const Cost c = cost_of(u);
                max_p_timed = std::max(max_p_timed, c.peak);
                if (c.exit > 1) leak_timed = std::max(leak_timed, c.exit - 1);
            }
            uint64_t max_p_inst = 0, max_e_inst = 0;
            for (uint64_t v : inst_to) {
                const Cost c = cost_of(v);
                max_p_inst = std::max(max_p_inst, c.peak);
                max_e_inst = std::max(max_e_inst, c.exit);
            }

            // 0x92ce70 cache pass before the main transition loop: leaks only when child states leak (d0 > 1 or leak_timed > 0).
            uint64_t cache_leak = 0;
            if (d0 > 1 || leak_timed > 0) {
                uint64_t eight_leaks = 0;
                if (!mul_checked(kMaxActiveTransitions, leak_timed, &eight_leaks, err)) return false;
                if (!add_checked(d0 - 1, eight_leaks, &cache_leak, err)) return false;
            }

            uint64_t seven_leaks = 0, eight_leaks = 0;
            if (!mul_checked(kMaxActiveTransitions - 1, leak_timed, &seven_leaks, err)) return false;
            if (!mul_checked(kMaxActiveTransitions, leak_timed, &eight_leaks, err)) return false;

            uint64_t base7 = 0, t_peak = 0, t_exit = 0;
            if (!add_checked(cache_leak, d0, &base7, err)) return false;
            uint64_t pre_timed = 0;
            if (!add_checked(base7, seven_leaks, &pre_timed, err)) return false;
            if (!add_checked(pre_timed, max_p_timed, &t_peak, err)) return false;
            if (!add_checked(base7, eight_leaks, &t_exit, err)) return false;

            uint64_t best_peak = std::max(max_p_s, t_peak);
            uint64_t best_exit = std::max(max_e_s, t_exit);

            if (has_inst) {
                uint64_t pre_inst = 0, i_peak = 0, i_exit = 0;
                if (!add_checked(pre_timed, 1, &pre_inst, err)) return false;
                const uint64_t max_p_any = std::max(max_p_timed, max_p_inst);
                if (!add_checked(pre_inst, max_p_any, &i_peak, err)) return false;
                if (!add_checked(pre_timed, std::max<uint64_t>(1, max_e_inst), &i_exit, err)) return false;
                best_peak = std::max(best_peak, i_peak);
                best_exit = std::max(best_exit, i_exit);
            }
            *out = {best_peak, best_exit};
            return true;
        }
        *err = "a node of the kind " + kind;
        return false;
    }

    // Iterative explicit-stack post-order evaluation of `root_id`.
    bool eval_root(uint64_t root_id, Cost* out, std::string* err) {
        if (root_id == 0) {
            *out = {0, 0};
            return true;
        }
        const Value* root_node = nullptr;
        if (!require_node(root_id, &root_node, err)) return false;
        if (state[root_id] == 2) {
            *out = memo.at(root_id);
            return true;
        }

        struct Frame {
            uint64_t id;
            const Value* node;
            std::vector<uint64_t> kids;
            size_t next_kid = 0;
        };
        std::vector<Frame> stack;

        auto push = [&](uint64_t id) -> bool {
            const uint8_t st = state[id];
            if (st == 2) return true;
            if (st == 1) {
                *err = "a node that leads back to itself (cycle at " + hex8(id) + ")";
                return false;
            }
            const Value* n = nullptr;
            if (!require_node(id, &n, err)) return false;
            std::vector<uint64_t> kids;
            if (!collect_children(*n, &kids, err)) return false;
            state[id] = 1;
            stack.push_back(Frame{id, n, std::move(kids), 0});
            return true;
        };

        static const std::unordered_set<uint64_t> kEmptySet;
        if (!push(root_id)) return false;
        while (!stack.empty()) {
            Frame& top = stack.back();
            if (top.next_kid < top.kids.size()) {
                const uint64_t child = top.kids[top.next_kid++];
                if (!push(child)) return false;
                continue;
            }
            if (!compute_cache_sets(top.id, *top.node, err)) return false;
            Cost c{};
            if (!compute_node(*top.node, memo, kEmptySet, &c, err)) return false;
            memo[top.id] = c;
            state[top.id] = 2;
            stack.pop_back();
        }
        *out = memo.at(root_id);
        return true;
    }
};

}  // namespace

bool pose_stride_bytes(uint64_t joints, uint64_t* out_aligned, uint64_t* out_stride) noexcept {
    if (joints == 0 || joints > kMaxSkeletonJoints) return false;
    uint64_t aligned = 0, body = 0, stride = 0;
    if (!checked_align_up(joints, 4, &aligned) || !checked_mul(48, aligned, &body) || !checked_add(body, 16, &stride))
        return false;
    if (out_aligned) *out_aligned = aligned;
    if (out_stride) *out_stride = stride;
    return true;
}

uint64_t pose_stack_room(uint64_t joints, uint64_t capacity_bytes) noexcept {
    uint64_t stride = 0;
    if (!pose_stride_bytes(joints, nullptr, &stride) || stride == 0) return 0;
    return capacity_bytes / stride;
}

PoseStackNeed measure_pose_stack(const Value& graph, uint64_t joints) {
    PoseStackNeed out{};
    out.joints = joints;
    if (!pose_stride_bytes(joints, &out.aligned_joints, &out.pose_stride)) {
        out.error = "malformed skeleton joint count (" + std::to_string(joints) + ")";
        return out;
    }
    out.init_bytes = out.pose_stride;

    if (graph.k != VK::Struct) {
        out.error = "graph value is not a struct";
        return out;
    }
    const Value* defs = graph.get("nodeDefinitions");
    if (!defs || defs->k != VK::List) {
        out.error = "graph has no 'nodeDefinitions'";
        return out;
    }

    GraphIndex idx;
    idx.by_id.reserve(defs->items.size());
    for (const Value& w : defs->items) {
        const Value* v = nullptr;
        if (w.k == VK::Variant && !w.items.empty()) v = &w.items[0];
        else if (w.k == VK::Struct) v = w.get("value") ? w.get("value") : &w;
        if (!v || v->k != VK::Struct) {
            out.error = "malformed entry in nodeDefinitions";
            return out;
        }
        uint64_t nid = 0;
        if (!read_ref_opt(*v, "id", &nid, /*required=*/true, &out.error)) return out;
        if (!idx.by_id.emplace(nid, v).second) {
            out.error = "duplicate node id " + hex8(nid);
            return out;
        }
    }

    uint64_t root_id = 0, pp_id = 0;
    if (!read_ref_opt(graph, "rootNode", &root_id, /*required=*/true, &out.error)) return out;
    if (!read_ref_opt(graph, "postProcessRootNode", &pp_id, /*required=*/false, &out.error)) return out;

    uint64_t export_scratch = 0;
    if (!mul_checked(64, out.aligned_joints, &export_scratch, &out.error)) return out;

    auto measure_pass = [&](uint64_t pass_root, uint64_t* peak, uint64_t* exit_d, uint64_t* eval_b, uint64_t* exp_b,
                            uint64_t* need_b) -> bool {
        Cost c{};
        if (!idx.eval_root(pass_root, &c, &out.error)) return false;
        uint64_t ev = 0, exp_frames = 0, exp_base = 0, ex = 0;
        if (!mul_checked(c.peak, out.pose_stride, &ev, &out.error)) return false;
        if (!add_checked(c.exit, 1, &exp_frames, &out.error)) return false;
        if (!mul_checked(exp_frames, out.pose_stride, &exp_base, &out.error)) return false;
        if (!add_checked(exp_base, export_scratch, &ex, &out.error)) return false;
        *peak = c.peak;
        *exit_d = c.exit;
        *eval_b = ev;
        *exp_b = ex;
        *need_b = std::max({out.init_bytes, ev, ex});
        return true;
    };

    uint64_t p0 = 0, e0 = 0, ev0 = 0, ex0 = 0, n0 = 0;
    if (!measure_pass(root_id, &p0, &e0, &ev0, &ex0, &n0)) return out;

    out.peak_depth = p0;
    out.export_depth = e0;
    out.eval_bytes = ev0;
    out.export_bytes = ex0;
    out.need_bytes = n0;

    if (pp_id != 0) {
        uint64_t p1 = 0, e1 = 0, ev1 = 0, ex1 = 0, n1 = 0;
        if (!measure_pass(pp_id, &p1, &e1, &ev1, &ex1, &n1)) return out;
        out.peak_depth = std::max(out.peak_depth, p1);
        out.export_depth = std::max(out.export_depth, e1);
        out.eval_bytes = std::max(out.eval_bytes, ev1);
        out.export_bytes = std::max(out.export_bytes, ex1);
        out.need_bytes = std::max(out.need_bytes, n1);
    }

    out.node_costs.reserve(idx.memo.size());
    for (const auto& [nid, cost] : idx.memo) out.node_costs.emplace(nid, std::pair<uint64_t, uint64_t>{cost.peak, cost.exit});
    out.ok = true;
    return out;
}

bool hierarchy_joint_count(const TypeDb& types, const uint8_t* data, size_t len, uint64_t* out_joints) {
    if (!data || !out_joints) return false;
    const Type* ht = types.get(kHierarchyType);
    if (!ht) return false;
    uint64_t count = 0;
    bool found = false;
    for (const Field* f : types.all_fields(ht)) {
        if (f->name == "jointCount") {
            const Type* ft = types.resolve(f->t);
            if (!ft) return false;
            if (ft->kind == K_U32 && f->offset + 4 <= len) {
                uint32_t v = 0;
                std::memcpy(&v, data + f->offset, 4);
                count = v;
                found = true;
            } else if (ft->kind == K_U16 && f->offset + 2 <= len) {
                uint16_t v = 0;
                std::memcpy(&v, data + f->offset, 2);
                count = v;
                found = true;
            } else if (ft->kind == K_U64 && f->offset + 8 <= len) {
                uint64_t v = 0;
                std::memcpy(&v, data + f->offset, 8);
                count = v;
                found = true;
            }
        }
    }
    if (!found || count == 0 || count > kMaxSkeletonJoints) return false;
    *out_joints = count;
    return true;
}

std::optional<std::string> graph_hierarchy_guid(const Value& graph) {
    if (graph.k != VK::Struct) return std::nullopt;
    const Value* h = graph.get("hierarchy");
    if (!h) return std::nullopt;
    if (h->k == VK::Guid) {
        if (h->g.zero()) return std::nullopt;
        return h->g.text();
    }
    if (h->k == VK::Str && !h->s.empty() && h->s != "00000000-0000-0000-0000-000000000000") return h->s;
    return std::nullopt;
}

std::vector<std::string> graph_clip_guids(const Value& graph) {
    std::vector<std::string> out;
    if (graph.k != VK::Struct) return out;
    const Value* defs = graph.get("nodeDefinitions");
    if (!defs || defs->k != VK::List) return out;
    std::set<std::string> seen;
    auto take = [&](const Value* v) {
        if (!v) return;
        std::string g;
        if (v->k == VK::Guid && !v->g.zero()) g = v->g.text();
        else if (v->k == VK::Str && !v->s.empty() && v->s != "00000000-0000-0000-0000-000000000000") g = v->s;
        if (!g.empty() && seen.insert(g).second) out.push_back(std::move(g));
    };
    for (const Value& w : defs->items) {
        const Value* v = (w.k == VK::Variant && !w.items.empty()) ? &w.items[0] : (w.k == VK::Struct && w.get("value") ? w.get("value") : &w);
        if (!v || v->k != VK::Struct) continue;
        bool has_t = false;
        std::string raw;
        const std::string kind = node_kind_of(*v, &has_t, &raw);
        if (kind == "SampleAnimationClip") {
            take(v->get("animation"));
        } else if (kind == "BlendSpace_1D") {
            if (const Value* items = v->get("items"); items && items->k == VK::List) {
                for (const Value& it : items->items)
                    if (it.k == VK::Struct) take(it.get("animation"));
            }
        }
    }
    return out;
}

std::string format_pose_refusal(std::string_view mod, std::string_view graph_label, const PoseStackNeed& need,
                                uint64_t capacity_bytes) {
    std::string prefix;
    if (!mod.empty()) prefix += "mod " + std::string(mod) + ", ";
    prefix += "graph " + std::string(graph_label) + ": ";
    if (!need.ok) return prefix + "pose stack could not be proved (" + need.error + ")";
    char buf[512];
    std::snprintf(buf, sizeof buf,
                  "pose stack needs %llu bytes (peak %llu pose(s), export depth %llu -> %llu B, stride %llu B for %llu joint(s)), "
                  "above limit %llu bytes",
                  static_cast<unsigned long long>(need.need_bytes), static_cast<unsigned long long>(need.peak_depth),
                  static_cast<unsigned long long>(need.export_depth), static_cast<unsigned long long>(need.export_bytes),
                  static_cast<unsigned long long>(need.pose_stride), static_cast<unsigned long long>(need.joints),
                  static_cast<unsigned long long>(capacity_bytes));
    return prefix + buf;
}

}  // namespace kpa
