// SPDX-License-Identifier: MIT
// gate: exempt offline cook (the words of a SPIR-V module handed in, never game memory)
// Grafts Kiln's linked cut module (kiln_cut_dispatch from link_cut_module) into the game's depth and shadow passes, so that a solid
// material's own shader can leave pixels out (KILN_CUT, since 1.1.1; docs/re/shader-cut-and-pictures.md). Eight shaders, each matched by its
// shape, never by size or hash; whatever doesn't match in one of them is refused with a reason and stays the game's own:
//   - the fragment shaders of Model_Visibility_{Discard,HashedAlpha}_* (four) and Model_Shadow_{Discard,HashedAlpha}_* (one): at the end of the
//     first block, where the record, the UV and the position are there and no pixel of the quad is gone yet, `if (tag != 0)` asks the module
//     whether there is nothing here. The kill itself goes before the shader's one return.
//   - the vertex, the emulation and the mesh shader of Model_Shadow_{Discard,HashedAlpha}_*: their location 3 is the posed position. On a
//     material with Kiln's tag it becomes the bind position, which the depth and the G-buffer pass hand on.
// The G-buffer pass needs no cut: it draws only where the depth pass left its depth. A hook's c.uv is the model's own UV everywhere: the depth
// shaders scale it themselves, the shadow pass's vertex shader has done it already, so there it is divided again.
#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "spv_graft.h"

namespace kvb {
namespace {

// kiln-game-value: kept: structural SPIR-V shape of keen::PbrRfxRenderMaterial (244 B), the float `time` at +0x4c of both passes' constants
// (set 1, binding 4) and the mesh's quantization (scale at +0, offset at +0x10). Checked structurally before any rewrite; any layout
// change refuses cleanly.
constexpr uint32_t kMaterialStride = 244, kInstanceStride = 128, kPassTime = 0x4c, kPassSet = 1, kPassBinding = 4, kMeshOffsetAt = 0x10;
constexpr uint32_t kEarlyFragmentTests = 9;

class CutGrafter : ModuleGrafter {
public:
    CutGrafter(const RawModule& game, const RawModule& cut) : ModuleGrafter(game, cut, "cut module", "kiln_cut_dispatch") {}

    CutGraftInfo run(Words* out) {
        CutGraftInfo info;
        info.pass = find_pass();
        if (info.pass == CutPass::none) {
            info.why = "no shader of the depth or the shadow pass of models";
            return info;
        }
        find_types();
        if (!f32_ || !u32_ || !bool_t_ || !v2_ || !v3_ || !v4_ || !f_.glsl) info.why = "missing core types";
        else if (info.pass == CutPass::shadow_geometry) {
            info.why = match_geometry();
            if (info.why.empty()) info.why = emit_geometry(out);
        } else {
            info.why = match_fragment(info.pass);
            if (info.why.empty()) info.why = match_dispatch();
            if (info.why.empty()) info.why = emit_fragment(out);
        }
        if (!info.why.empty()) {
            out->clear();
            return info;
        }
        info.grafted = true;
        info.functions = static_cast<uint32_t>(std::count(reach_.begin(), reach_.end(), 1));
        info.privates = static_cast<uint32_t>(privates_.size());
        info.bound = next_;
        info.pictures = pictures_.why.empty() ? static_cast<uint32_t>(reads_.size()) : 0;
        if (!reads_.empty()) info.no_pictures = pictures_.why;
        return info;
    }

private:
    const RawFunc* fn_ = nullptr;
    std::map<uint32_t, uint32_t> inputs_, outputs_;           // location -> variable
    uint32_t materials_ = 0, layout_ = 0;                     // the material table and its record's struct (with the offsets)
    uint32_t record_ = 0;                                     // the pixel's or the vertex's record, loaded whole
    std::vector<uint32_t> flags_, scale_;                     // the literals that take its flags and texCoordScaling[0] out
    uint32_t pass_block_ = 0, time_member_ = 0;               // the pass's constants, where this shader has them itself
    // fragment
    uint32_t uv_ = 0, position_ = 0;
    bool scaled_ = false;                                     // uv_ comes multiplied by texCoordScaling[0]
    size_t ask_at_ = SIZE_MAX, return_at_ = SIZE_MAX;         // instructions
    uint32_t dispatch_id_ = 0;
    std::vector<uint32_t> dispatch_params_;
    // geometry
    uint32_t posed_ = 0, bind_ = 0;
    size_t hand_on_ = SIZE_MAX, pick_at_ = SIZE_MAX;          // the instruction that hands posed_ on; where the choice goes

    bool chain(const RawInst* in) const { return in && (in->op == OpAccessChain || in->op == OpInBoundsAccessChain); }

    // ---- 1. Which of the shaders is it?
    // An interface variable of this component count: 0 a uint, else a float vector. A mesh shader's outputs are arrays, one element a vertex.
    bool holds(uint32_t var, uint32_t storage, uint32_t n) const {
        const RawInst* v = f_.def(var);
        uint32_t t = v ? f_.pointee(f_.w[v->off + 1], storage) : 0;
        const RawInst* d = f_.def(t);
        if (d && d->op == OpTypeArray && storage == kScOutput) t = f_.w[d->off + 2];
        return n ? f_.is_vec(t, n, &RawModule::is_f32) : f_.is_u32(t);
    }
    bool shadow_handover(const std::map<uint32_t, uint32_t>& io, uint32_t storage) const {
        return io.size() == 4 && io.count(0) && io.count(1) && io.count(2) && io.count(3) && holds(io.at(0), storage, 0) && holds(io.at(1), storage, 2) &&
               holds(io.at(2), storage, 0) && holds(io.at(3), storage, 3);
    }

    CutPass find_pass() {
        if (f_.version < kMinVersion || f_.version > kMaxVersion || f_.entries.size() != 1 || f_.funcs.size() != 1) return CutPass::none;
        fn_ = &f_.funcs[0];
        const uint32_t stage = f_.at(f_.entries[0])[1];
        if ((stage != kFragment && stage != kVertex && stage != kMesh) || fn_->id != f_.at(f_.entries[0])[2] || fn_->blocks.empty()) return CutPass::none;
        bool instances = false;  // the ground's plants and the building chunks have passes of their own, without them
        for (size_t gi : f_.globals) {
            const RawInst& in = f_.insts[gi];
            const uint32_t* x = f_.at(gi);
            if (in.op != OpVariable || in.wc < 4) continue;
            const uint32_t location = f_.decoration(x[2], kDecLocation);
            if (x[3] == kScInput && location != UINT32_MAX) inputs_[location] = x[2];
            else if (x[3] == kScOutput && location != UINT32_MAX) outputs_[location] = x[2];
            else if (x[3] == kScStorageBuffer) {
                const RawInst* block = f_.def(f_.pointee(x[1], kScStorageBuffer));
                if (!block || block->op != OpTypeStruct || block->wc != 3) continue;
                const uint32_t table = f_.w[block->off + 2], stride = f_.decoration(table, kDecArrayStride);
                const RawInst* t = f_.def(table);
                if (!t || t->op != OpTypeRuntimeArray) continue;
                instances |= stride == kInstanceStride;
                if (stride != kMaterialStride || materials_) continue;
                materials_ = x[2];
                layout_ = f_.w[t->off + 2];
            }
        }
        if (!materials_ || !instances) return CutPass::none;
        // The G-buffer writes six pictures; the depth pass one number beside its depth, the shadow pass nothing.
        if (stage == kFragment) return outputs_.empty() ? CutPass::shadow : outputs_.size() == 1 ? CutPass::depth : CutPass::none;
        return shadow_handover(outputs_, kScOutput) ? CutPass::shadow_geometry : CutPass::none;
    }

    // ---- 2. What both kinds take: the record and the pass's constants
    std::string match_record() {
        for (size_t i = fn_->def_inst; i < fn_->end_inst; ++i) {
            const RawInst& in = f_.insts[i];
            const uint32_t* x = f_.at(i);
            if (in.op == OpLoad && x[1] == layout_) {
                const RawInst* from = f_.def(x[3]);
                if (!chain(from) || f_.w[from->off + 3] != materials_ || record_) return "the material's record isn't loaded as it was";
                record_ = x[2];
            } else if (in.op == OpCopyLogical && record_ && x[3] == record_) {
                record_ = x[2];
            }
        }
        if (!record_) return "the material's record isn't loaded as it was";
        flags_ = record_path(layout_, kPbrFlags, 0);
        const RawInst* s = f_.def(layout_);
        for (uint32_t m = 0; s->op == OpTypeStruct && m + 2 < s->wc; ++m) {
            if (f_.member_decoration(layout_, m, kDecOffset) != kPbrTexCoordScaling) continue;
            const RawInst* pair = f_.def(f_.w[s->off + 2 + m]);
            if (pair && pair->op == OpTypeArray && f_.is_vec(f_.w[pair->off + 2], 2, &RawModule::is_f32)) scale_ = {m, 0};
        }
        return flags_.empty() || scale_.empty() ? "the material's record has another layout" : "";
    }

    // The pass's constants in this shader: false when it has some, but no float where the time was.
    bool match_constants() {
        for (size_t gi : f_.globals) {
            const RawInst& in = f_.insts[gi];
            const uint32_t* x = f_.at(gi);
            if (in.op != OpVariable || x[3] != kScUniform || f_.decoration(x[2], kDecSet) != kPassSet || f_.decoration(x[2], kDecBinding) != kPassBinding) continue;
            const uint32_t block = f_.pointee(x[1], kScUniform);
            const RawInst* s = f_.def(block);
            for (uint32_t m = 0; s && s->op == OpTypeStruct && m + 2 < s->wc; ++m)
                if (f_.member_decoration(block, m, kDecOffset) == kPassTime && f_.is_f32(f_.w[s->off + 2 + m])) {
                    pass_block_ = x[2];
                    time_member_ = m;
                    return true;
                }
            return false;
        }
        return true;
    }

    // ---- 3. The fragment shaders
    std::string match_fragment(CutPass pass) {
        for (const RawInst& in : f_.insts)
            if (in.op == OpExecutionMode && in.wc >= 3 && f_.w[in.off + 2] == kEarlyFragmentTests) return "it writes its depth before it runs";
        const bool shadow = pass == CutPass::shadow;
        const auto flat = [&](uint32_t location) { return f_.decoration(inputs_.at(location), kDecFlat) != UINT32_MAX; };
        if (shadow ? !shadow_handover(inputs_, kScInput)
                   : inputs_.size() != 4 || !inputs_.count(0) || !inputs_.count(1) || !inputs_.count(2) || !inputs_.count(3) || !holds(inputs_.at(0), kScInput, 0) ||
                         !holds(inputs_.at(1), kScInput, 4) || !holds(inputs_.at(2), kScInput, 2) || !holds(inputs_.at(3), kScInput, 3))
            return "its inputs aren't the ones it had";
        if (!flat(0)) return "the material's index isn't flat";
        if (std::string why = match_record(); !why.empty()) return why;
        if (!match_constants()) return "the pass's constants have no time where it was";

        const RawBlock& first = fn_->blocks[0];
        for (size_t i = first.body_begin; i < first.body_end; ++i) {
            const uint32_t* x = f_.at(i);
            if (f_.insts[i].op != OpLoad) continue;
            if (x[3] == inputs_.at(shadow ? 1 : 2) && !uv_) uv_ = x[2];
            else if (x[3] == inputs_.at(3) && !position_) position_ = x[2];
        }
        const auto in_first = [&](uint32_t id) {
            const auto it = f_.def_inst.find(id);
            return it != f_.def_inst.end() && it->second >= first.body_begin && it->second < first.body_end;
        };
        if (!uv_ || !position_ || !in_first(record_)) return "the record, the UV or the position isn't read at its start";
        ask_at_ = first.body_end - 1;
        if (ask_at_ > first.body_begin && f_.insts[ask_at_ - 1].op == OpSelectionMerge) --ask_at_;
        if (f_.insts[first.body_end - 1].op != OpBranch && f_.insts[first.body_end - 1].op != OpBranchConditional) return "its first block ends another way";

        size_t kills = 0;
        for (size_t i = fn_->def_inst; i < fn_->end_inst; ++i) {
            const uint32_t op = f_.insts[i].op;
            kills += op == OpKill;
            if (op == OpTerminateInvocation || op == OpReturn) {
                if (op != OpReturn || return_at_ != SIZE_MAX) return "it has more than one way out";
                return_at_ = i;
            }
        }
        if (return_at_ == SIZE_MAX || !kills) return "it doesn't discard as it did";

        // Its read of layer 0's colour says how it samples, and whether its UV comes scaled.
        std::vector<uint32_t> albedo = record_path(layout_, kPbrAlbedoMap, 0);
        for (size_t i = fn_->def_inst; i < fn_->end_inst; ++i) {
            const uint32_t* x = f_.at(i);
            if (f_.insts[i].op != OpImageSampleImplicitLod) continue;
            const RawInst* both = f_.def(x[3]);
            const uint32_t* image = both && both->op == OpSampledImage ? loaded_through(f_.w[both->off + 3], 5) : nullptr;
            if (!image || albedo.empty() || taken_from(record_, image[4]) != albedo) continue;
            const RawInst* at = f_.def(x[4]);
            if (x[4] == uv_) scaled_ = true;
            else if (!at || at->op != OpFMul || f_.w[at->off + 3] != uv_ || taken_from(record_, f_.w[at->off + 4]) != scale_) return "its UV isn't scaled as it was";
            match_pictures(record_, layout_, x[3], false);
            return "";
        }
        return "it doesn't read the colour's alpha as it did";
    }

    std::string match_dispatch() {
        if (std::string why = find_dispatch(&dispatch_id_); !why.empty()) return why;
        const RawInst* ft = s_.def(s_.funcs[s_.func_by_id.at(dispatch_id_)].type);
        if (!ft || ft->op != OpTypeFunction || ft->wc != 7 || !s_.is_bool(s_.w[ft->off + 2])) return "kiln_cut_dispatch has another signature (Kiln's bug)";
        const uint32_t* p = s_.w + ft->off + 3;
        if (!s_.is_u32(s_.pointee(p[0], kScFunction)) || !s_.is_vec(s_.pointee(p[1], kScFunction), 2, &RawModule::is_f32) ||
            !s_.is_vec(s_.pointee(p[2], kScFunction), 3, &RawModule::is_f32) || !s_.is_f32(s_.pointee(p[3], kScFunction)))
            return "kiln_cut_dispatch has another signature (Kiln's bug)";
        dispatch_params_.assign(p, p + 4);
        if (std::string why = reach_from(dispatch_id_); !why.empty()) return why;
        return find_reads();
    }

    // A value taken out of the record.
    uint32_t take(uint32_t type, const std::vector<uint32_t>& path, Words* to) {
        const uint32_t id = fresh();
        to->insert(to->end(), {static_cast<uint32_t>(4 + path.size()) << 16 | OpCompositeExtract, type, id, record_});
        to->insert(to->end(), path.begin(), path.end());
        return id;
    }
    // Whether the material has Kiln's tag. *bits: the tag, where it stands in the flags.
    uint32_t tagged(uint32_t* bits, Words* to) {
        const uint32_t flags = take(u32_, flags_, to), is = fresh();
        *bits = fresh();
        to->insert(to->end(), {5u << 16 | OpBitwiseAnd, u32_, *bits, flags, ensure_const(u32_, kSolidTagMask)});
        to->insert(to->end(), {5u << 16 | OpINotEqual, bool_t_, is, *bits, ensure_const(u32_, 0)});
        return is;
    }

    std::string emit_fragment(Words* out) {
        next_ = f_.bound;
        Words fns;
        if (std::string why = copy_module(&fns); !why.empty()) return why;

        const uint32_t u0 = ensure_const(u32_, 0);
        if (!pass_block_) {  // a view of the pass's constants with nothing but the time
            const uint32_t block = fresh();
            pass_block_ = fresh();
            new_globals_.insert(new_globals_.end(), {3u << 16 | OpTypeStruct, block, f32_});
            const uint32_t to_block = ensure_type(OpTypePointer, {kScUniform, block});
            new_globals_.insert(new_globals_.end(), {4u << 16 | OpVariable, to_block, pass_block_, kScUniform});
            new_decorations_.insert(new_decorations_.end(), {3u << 16 | OpDecorate, block, kDecBlock, 5u << 16 | OpMemberDecorate, block, 0u, kDecOffset, kPassTime});
            new_decorations_.insert(new_decorations_.end(), {4u << 16 | OpDecorate, pass_block_, kDecSet, kPassSet, 4u << 16 | OpDecorate, pass_block_, kDecBinding, kPassBinding});
            interface_.push_back(pass_block_);
        }

        Words variables, ask, leave;
        uint32_t params[4], bits = 0;
        for (int k = 0; k < 4; ++k) {
            params[k] = fresh();
            variables.insert(variables.end(), {4u << 16 | OpVariable, mapped(dispatch_params_[k]), params[k], kScFunction});
        }
        const uint32_t first = fn_->blocks[0].label, asked = fresh(), join = fresh(), hole = fresh(), held = fresh();
        const uint32_t is = tagged(&bits, &ask);
        ask.insert(ask.end(), {3u << 16 | OpSelectionMerge, join, 2u /* DontFlatten */, 4u << 16 | OpBranchConditional, is, asked, join, 2u << 16 | OpLabel, asked});
        const uint32_t tag = fresh(), at = fresh(), time = fresh();
        ask.insert(ask.end(), {5u << 16 | OpShiftRightLogical, u32_, tag, bits, ensure_const(u32_, kSolidTagShift)});
        uint32_t uv = uv_;
        if (scaled_) {
            const uint32_t scale = take(v2_, scale_, &ask);
            uv = fresh();
            ask.insert(ask.end(), {5u << 16 | OpFDiv, v2_, uv, uv_, scale});
        }
        hand_over_pictures(&ask);
        ask.insert(ask.end(), {5u << 16 | OpAccessChain, ensure_type(OpTypePointer, {kScUniform, f32_}), at, pass_block_, time_member_ ? ensure_const(u32_, time_member_) : u0});
        ask.insert(ask.end(), {4u << 16 | OpLoad, f32_, time, at});
        const uint32_t values[4] = {tag, uv, position_, time};
        for (int k = 0; k < 4; ++k) ask.insert(ask.end(), {3u << 16 | OpStore, params[k], values[k]});
        ask.insert(ask.end(), {8u << 16 | OpFunctionCall, bool_t_, hole, mapped(dispatch_id_), params[0], params[1], params[2], params[3]});
        const uint32_t no = fresh();
        new_globals_.insert(new_globals_.end(), {3u << 16 | OpConstantFalse, bool_t_, no});
        ask.insert(ask.end(), {2u << 16 | OpBranch, join, 2u << 16 | OpLabel, join, 7u << 16 | OpPhi, bool_t_, held, no, first, hole, asked});
        const uint32_t dead = fresh(), live = fresh();
        leave = {3u << 16 | OpSelectionMerge, live, 0u, 4u << 16 | OpBranchConditional, held, dead, live, 2u << 16 | OpLabel, dead, 1u << 16 | OpKill, 2u << 16 | OpLabel, live};

        Words o = head_and_globals(fn_->def_inst);
        for (size_t i = fn_->def_inst; i <= fn_->end_inst; ++i) {
            const RawInst& in = f_.insts[i];
            if (i == ask_at_) o.insert(o.end(), ask.begin(), ask.end());
            if (i == return_at_) o.insert(o.end(), leave.begin(), leave.end());
            const size_t start = o.size();
            o.insert(o.end(), f_.at(i), f_.at(i) + in.wc);
            if (in.op == OpPhi)  // what came from the first block comes from where the ways meet again
                for (uint32_t k = 4; k < in.wc; k += 2)
                    if (o[start + k] == first) o[start + k] = join;
            if (i == fn_->blocks[0].label_inst) o.insert(o.end(), variables.begin(), variables.end());
        }
        o.insert(o.end(), fns.begin(), fns.end());
        return finish(std::move(o), out);
    }

    // ---- 4. The shadow pass's vertex and mesh shaders
    // The first block's bind position: the mesh's three numbers times its scale, plus its offset.
    bool is_bind_position(uint32_t id) const {
        const auto op_of = [&](uint32_t v, uint32_t op, uint32_t wc) -> const uint32_t* {
            const RawInst* d = f_.def(v);
            return d && d->op == op && d->wc == wc ? f_.w + d->off : nullptr;
        };
        const uint32_t* sum = op_of(id, OpFAdd, 5);
        const uint32_t *product = sum ? op_of(sum[3], OpFMul, 5) : nullptr, *offset = sum ? op_of(sum[4], OpCompositeExtract, 5) : nullptr;
        const uint32_t *numbers = product ? op_of(product[3], OpCompositeConstruct, 6) : nullptr, *scale = product ? op_of(product[4], OpCompositeExtract, 5) : nullptr;
        if (!numbers || !scale || !offset || sum[1] != v3_ || scale[3] != offset[3]) return false;
        for (int k = 3; k < 6; ++k)
            if (!op_of(numbers[k], OpConvertUToF, 4)) return false;
        const uint32_t* copy = op_of(scale[3], OpCopyLogical, 4);
        const RawInst* load = f_.def(copy ? copy[3] : scale[3]);
        if (!load || load->op != OpLoad) return false;
        const uint32_t mesh = f_.w[load->off + 1];
        return f_.member_decoration(mesh, scale[4], kDecOffset) == 0 && f_.member_decoration(mesh, offset[4], kDecOffset) == kMeshOffsetAt;
    }

    std::string match_geometry() {
        if (std::string why = match_record(); !why.empty()) return why;
        if (!match_constants() || !pass_block_) return "the pass's constants have no time where it was";
        bool reads_time = false;
        for (const RawInst& in : f_.insts) {
            const uint32_t* c = f_.w + in.off;
            int32_t m = -1;
            uint32_t um = 0;
            if (chain(&in) && in.wc == 5 && c[3] == pass_block_ && f_.is_f32(f_.pointee(c[1], kScUniform)))
                reads_time |= (f_.const_i32(c[4], &m) && static_cast<uint32_t>(m) == time_member_) || (f_.const_u32(c[4], &um) && um == time_member_);
        }
        if (!reads_time) return "it doesn't read the time where it was";

        const uint32_t to = outputs_.at(3);
        for (size_t i = fn_->def_inst; i < fn_->end_inst; ++i) {
            const uint32_t* x = f_.at(i);
            if (f_.insts[i].op != OpStore) continue;
            const RawInst* p = f_.def(x[1]);
            if (x[1] != to && !(chain(p) && f_.w[p->off + 3] == to)) continue;
            if (hand_on_ != SIZE_MAX) return "it hands its position on twice";
            hand_on_ = i;
            posed_ = x[2];
        }
        const auto made_here = [&](uint32_t id) {
            const auto it = f_.def_inst.find(id);
            return it != f_.def_inst.end() && it->second > fn_->def_inst && it->second < fn_->end_inst ? it->second : SIZE_MAX;
        };
        if (hand_on_ == SIZE_MAX || made_here(posed_) == SIZE_MAX) return "it doesn't hand its position on as it did";
        // The emulation shader has a way out for vertices nobody sees: the position is a constant there.
        if (const size_t at = made_here(posed_); f_.insts[at].op == OpPhi) {
            uint32_t constants = 0, other = 0;
            for (uint32_t k = 3; k < f_.insts[at].wc; k += 2) {
                if (made_here(f_.at(at)[k]) == SIZE_MAX) ++constants;
                else if (other) other = UINT32_MAX;
                else other = f_.at(at)[k];
            }
            if (constants) {
                if (!other || other == UINT32_MAX) return "it doesn't hand its position on as it did";
                hand_on_ = at;
                posed_ = other;
            }
        }
        // Back from the posed position through every "or as it was" to the one the file has.
        std::set<uint32_t> seen;
        std::vector<uint32_t> todo{posed_};
        while (!todo.empty()) {
            const uint32_t id = todo.back();
            todo.pop_back();
            const size_t at = made_here(id);
            if (at == SIZE_MAX || !seen.insert(id).second) continue;
            if (f_.insts[at].op == OpPhi) {
                for (uint32_t k = 3; k < f_.insts[at].wc; k += 2) todo.push_back(f_.at(at)[k]);
            } else if (is_bind_position(id)) {
                if (bind_) return "it has two positions from the mesh";
                bind_ = id;
            }
        }
        if (!bind_) return "the position from the mesh isn't made as it was";
        // The choice stands right after the posed position is made.
        pick_at_ = made_here(posed_) + 1;
        while (f_.insts[pick_at_].op == OpPhi) ++pick_at_;
        size_t block = 0;
        while (block < fn_->blocks.size() && pick_at_ >= fn_->blocks[block].body_end) ++block;
        if (block == fn_->blocks.size() || !on_every_way(*fn_, bind_, block, pick_at_) || !on_every_way(*fn_, record_, block, pick_at_))
            return "the material or the position from the mesh isn't there yet where the position is handed on";
        return "";
    }

    std::string emit_geometry(Words* out) {
        next_ = f_.bound;
        index_game();
        Words choice;
        uint32_t bits = 0;
        const uint32_t is = tagged(&bits, &choice), picked = fresh();
        choice.insert(choice.end(), {6u << 16 | OpSelect, v3_, picked, is, bind_, posed_});
        Words o = head_and_globals(fn_->def_inst);
        for (size_t i = fn_->def_inst; i <= fn_->end_inst; ++i) {
            if (i == pick_at_) o.insert(o.end(), choice.begin(), choice.end());
            const RawInst& in = f_.insts[i];
            const size_t start = o.size();
            o.insert(o.end(), f_.at(i), f_.at(i) + in.wc);
            if (i != hand_on_) continue;
            if (in.op == OpStore) o[start + 2] = picked;
            else
                for (uint32_t k = 3; k < in.wc; k += 2)
                    if (o[start + k] == posed_) o[start + k] = picked;
        }
        return finish(std::move(o), out);
    }

    std::string finish(Words o, Words* out) {
        o[3] = next_;
        if (next_ > kMaxSurfaceIdBound) return "the grafted shader exceeds SPIR-V's id bound (" + std::to_string(next_) + ")";
        if ((o.size() - f_.n) * 4 > kMaxSurfaceModuleBytes) return "the graft would add more than " + std::to_string(kMaxSurfaceModuleBytes) + " bytes";
        *out = std::move(o);
        return "";
    }
};

}  // namespace

CutGraftInfo graft_cut(const uint32_t* code, size_t words, const uint8_t* cut, size_t cut_size, std::vector<uint32_t>* out) {
    CutGraftInfo info;
    out->clear();
    try {
        RawModule game, module;
        if (info.why = game.parse(code, words); !info.why.empty()) return info;
        Words cw;
        std::string bad;
        if (!cut || cut_size < 20 || cut_size % 4 || cut_size > kMaxSurfaceModuleBytes) {
            bad = "no cut module to graft";
        } else {
            cw.resize(cut_size / 4);
            std::memcpy(cw.data(), cut, cut_size);
            if (bad = module.parse(cw.data(), cw.size()); !bad.empty()) bad = "Kiln's cut module doesn't parse (" + bad + ")";
        }
        if (bad.empty()) return CutGrafter(game, module).run(out);
        const RawModule none;
        info = CutGrafter(game, none).run(out);
        out->clear();
        if (info.pass != CutPass::none) {
            const CutPass pass = info.pass;
            info = CutGraftInfo{};
            info.pass = pass;
            info.why = bad;
        }
        return info;
    } catch (const std::bad_alloc&) {
        throw;
    } catch (const std::exception& e) {
        out->clear();
        info.grafted = false;
        info.why = std::string("the cut graft failed (") + e.what() + ")";
        return info;
    }
}

}  // namespace kvb
