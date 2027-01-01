// SPDX-License-Identifier: MIT
// gate: exempt offline cook (the words of a SPIR-V module handed in, never game memory)
// Grafts Kiln's linked solid surface module (kiln_solid_dispatch from link_solid_module) into the game's Model_GBuffer_*GpuCulling2*
// fragment shaders (docs/re/shaders.md 8).
//
// Structural matching only (no size or hash checks). Works on all four reachable Model_GBuffer_*GpuCulling2* variants (Instanced and
// Meshlet/MeshletEmulation, release v0 and debug v1) as well as copies already patched by mesh_glow, subsurface_mark and/or overlay_patch:
//   - Verifies PbrRfxRenderMaterial (ArrayStride 244, uint32 flags at +0xf0, albedoMaps[0] at +0x14), RenderInstanceData (ArrayStride 128,
//     member 3 highlight word at +40), and RenderGBufferConstants (Uniform Block with float time at +0xbc, exposure at +0x240/+20,
//     PackedShaderWorldPositionUniform uvec3 cameraPosition at +0x330/+0).
//   - Audits EVERY use of material.flags in fs_main: each must be OpBitwiseAnd with a constant uint32 having (mask & kSolidTagMask) == 0.
//   - Locates the translucency merge block immediately before the highlight block (where all 7 surface values are complete with zero
//     earlier uses), inserts `if ((material.flags & kSolidTagMask) != 0)` with OpSelectionMerge DontFlatten, computes the context inputs
//     and derivatives inside the branch, calls kiln_solid_dispatch (with DontInline stripped from all grafted functions so GPU drivers
//     avoid call-stack spills on non-mod pixels; docs/re/shaders.md 8.3), and merges the 7 outputs via OpPhi.
#include <algorithm>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "../../ui/spirv_uses.h"
#include "vfxcook.h"

namespace kvb {
namespace {

using Words = std::vector<uint32_t>;

constexpr uint32_t kMagic = 0x07230203u;
constexpr uint32_t kMinVersion = 0x00010400u, kMaxVersion = 0x00010600u;
constexpr size_t kMaxGameWords = size_t{1} << 22;

// kiln-game-value: kept: structural SPIR-V shape of keen::PbrRfxRenderMaterial (244 B, flags at +0xf0, albedoMaps[0] at +0x14),
// keen::RenderInstanceData (128 B, member 3 at +40), and keen::RenderGBufferConstants (time +0xbc, exposure +0x240/+20, camPos +0x330/+0).
// Checked structurally before any rewrite; any layout change refuses cleanly.
constexpr uint32_t kPbrStride = 244, kPbrOffFlags = 0xf0, kPbrOffAlbedo = 0x14;
constexpr uint32_t kInstStride = 128, kInstOffM3 = 40;
constexpr uint32_t kConstOffTime = 0xbc, kConstOffExpStruct = 0x240, kConstOffExpField = 20, kConstOffCamPos = 0x330;

// SPIR-V opcodes
enum : uint32_t {
    OpNop = 0, OpUndef = 1, OpSourceContinued = 2, OpSource = 3, OpSourceExtension = 4, OpName = 5, OpMemberName = 6, OpString = 7, OpLine = 8,
    OpExtension = 10, OpExtInstImport = 11, OpExtInst = 12, OpMemoryModel = 14, OpEntryPoint = 15, OpExecutionMode = 16, OpCapability = 17,
    OpTypeVoid = 19, OpTypeBool = 20, OpTypeInt = 21, OpTypeFloat = 22, OpTypeVector = 23, OpTypeMatrix = 24, OpTypeImage = 25,
    OpTypeSampler = 26, OpTypeSampledImage = 27, OpTypeArray = 28, OpTypeRuntimeArray = 29, OpTypeStruct = 30, OpTypePointer = 32,
    OpTypeFunction = 33, OpTypeForwardPointer = 39, OpConstantTrue = 41, OpConstantFalse = 42, OpConstant = 43, OpConstantComposite = 44,
    OpConstantNull = 46, OpFunction = 54, OpFunctionParameter = 55, OpFunctionEnd = 56, OpFunctionCall = 57, OpVariable = 59, OpLoad = 61,
    OpStore = 62, OpAccessChain = 65, OpInBoundsAccessChain = 66, OpDecorate = 71, OpMemberDecorate = 72, OpDecorationGroup = 73,
    OpGroupDecorate = 74, OpGroupMemberDecorate = 75, OpVectorExtractDynamic = 77, OpVectorInsertDynamic = 78, OpVectorShuffle = 79,
    OpCompositeConstruct = 80, OpCompositeExtract = 81, OpCompositeInsert = 82, OpCopyObject = 83, OpSampledImage = 86,
    OpImageSampleImplicitLod = 87, OpConvertSToF = 111, OpBitcast = 124, OpFNegate = 127, OpFAdd = 129, OpFMul = 133,
    OpVectorTimesScalar = 142, OpDot = 148, OpSelect = 169, OpINotEqual = 171, OpShiftRightLogical = 194, OpBitwiseAnd = 199,
    OpFwidth = 209, OpPhi = 245, OpLoopMerge = 246, OpSelectionMerge = 247, OpLabel = 248, OpBranch = 249, OpBranchConditional = 250,
    OpSwitch = 251, OpKill = 252, OpReturn = 253, OpReturnValue = 254, OpUnreachable = 255, OpNoLine = 317, OpModuleProcessed = 330,
    OpExecutionModeId = 331, OpDecorateId = 332, OpCopyLogical = 400, OpTerminateInvocation = 4416, OpDecorateString = 5632,
    OpMemberDecorateString = 5633,
};
// Storage classes & decorations & GLSL.std.450 opcodes
constexpr uint32_t kScInput = 1, kScUniform = 2, kScOutput = 3, kScPrivate = 6, kScFunction = 7, kScStorageBuffer = 12;
constexpr uint32_t kFragment = 4;
constexpr uint32_t kDecBlock = 2, kDecArrayStride = 6, kDecBuiltIn = 11, kDecFlat = 14, kDecLocation = 30, kDecOffset = 35, kDecNoContraction = 42;
constexpr uint32_t kBuiltInFrontFacing = 17;
constexpr uint32_t kGlslFMix = 46, kGlslLength = 66, kGlslCross = 68, kGlslNormalize = 69;

std::string text_of(const uint32_t* w, size_t words) {
    const char* s = reinterpret_cast<const char*>(w);
    return std::string(s, strnlen(s, words * 4));
}

size_t string_words(const uint32_t* w, size_t max) {
    for (size_t i = 0; i < max; ++i)
        for (int b = 0; b < 4; ++b)
            if (((w[i] >> (8 * b)) & 0xff) == 0) return i + 1;
    return 0;
}

bool is_head_op(uint32_t op) {
    return op == OpCapability || op == OpExtension || op == OpExtInstImport || op == OpMemoryModel || op == OpExecutionMode ||
           op == OpExecutionModeId || op == OpString || op == OpSource || op == OpSourceContinued || op == OpSourceExtension ||
           op == OpName || op == OpMemberName || op == OpModuleProcessed || op == OpDecorate || op == OpMemberDecorate ||
           op == OpDecorateId || op == OpDecorateString || op == OpMemberDecorateString || op == OpDecorationGroup ||
           op == OpGroupDecorate || op == OpGroupMemberDecorate;
}

// Lightweight raw SPIR-V reader for general modules (including Model_GBuffer's full instruction set) and linked solid modules.
struct RawInst {
    uint32_t off = 0, op = 0, wc = 0;
};

struct RawBlock {
    uint32_t label = 0;
    size_t label_inst = 0;
    size_t body_begin = 0, body_end = 0;  // instruction indices inside module.insts (after OpLabel, up to next OpLabel/OpFunctionEnd)
};

struct RawFunc {
    uint32_t id = 0, ret = 0, type = 0;
    size_t def_inst = 0, end_inst = 0;
    std::vector<size_t> params;
    std::vector<RawBlock> blocks;
};

struct RawModule {
    const uint32_t* w = nullptr;
    size_t n = 0;
    uint32_t version = 0, bound = 0;
    std::vector<RawInst> insts;
    std::vector<size_t> caps, entries, annotations, globals;
    std::vector<RawFunc> funcs;
    std::unordered_map<uint32_t, size_t> func_by_id;
    std::unordered_map<uint32_t, size_t> def_inst;        // result id -> index in insts
    std::unordered_map<uint32_t, std::string> names;
    std::map<uint32_t, std::map<uint32_t, uint32_t>> dec;
    std::map<std::pair<uint32_t, uint32_t>, std::map<uint32_t, uint32_t>> mdec;
    uint32_t glsl = 0;

    const uint32_t* at(size_t idx) const { return w + insts[idx].off; }

    const RawInst* def(uint32_t id) const {
        const auto it = def_inst.find(id);
        return it == def_inst.end() ? nullptr : &insts[it->second];
    }
    const uint32_t* def_words(uint32_t id) const {
        const auto it = def_inst.find(id);
        return it == def_inst.end() ? nullptr : w + insts[it->second].off;
    }

    uint32_t decoration(uint32_t id, uint32_t d) const {
        const auto it = dec.find(id);
        if (it == dec.end()) return UINT32_MAX;
        const auto jt = it->second.find(d);
        return jt == it->second.end() ? UINT32_MAX : jt->second;
    }
    uint32_t member_decoration(uint32_t id, uint32_t member, uint32_t d) const {
        const auto it = mdec.find({id, member});
        if (it == mdec.end()) return UINT32_MAX;
        const auto jt = it->second.find(d);
        return jt == it->second.end() ? UINT32_MAX : jt->second;
    }

    bool is_f32(uint32_t id) const {
        const RawInst* d = def(id);
        return d && d->op == OpTypeFloat && d->wc == 3 && w[d->off + 2] == 32;
    }
    bool is_u32(uint32_t id) const {
        const RawInst* d = def(id);
        return d && d->op == OpTypeInt && d->wc == 4 && w[d->off + 2] == 32 && w[d->off + 3] == 0;
    }
    bool is_i32(uint32_t id) const {
        const RawInst* d = def(id);
        return d && d->op == OpTypeInt && d->wc == 4 && w[d->off + 2] == 32 && w[d->off + 3] == 1;
    }
    bool is_bool(uint32_t id) const {
        const RawInst* d = def(id);
        return d && d->op == OpTypeBool && d->wc == 2;
    }
    bool is_void(uint32_t id) const {
        const RawInst* d = def(id);
        return d && d->op == OpTypeVoid && d->wc == 2;
    }
    bool is_vec(uint32_t id, uint32_t n_comp, bool (RawModule::*comp)(uint32_t) const) const {
        const RawInst* d = def(id);
        return d && d->op == OpTypeVector && d->wc == 4 && w[d->off + 3] == n_comp && (this->*comp)(w[d->off + 2]);
    }
    uint32_t pointee(uint32_t ptr_id, uint32_t sc) const {
        const RawInst* d = def(ptr_id);
        return d && d->op == OpTypePointer && d->wc == 4 && w[d->off + 2] == sc ? w[d->off + 3] : 0;
    }
    bool const_u32(uint32_t id, uint32_t* out) const {
        const RawInst* d = def(id);
        if (!d || d->op != OpConstant || d->wc != 4 || !is_u32(w[d->off + 1])) return false;
        *out = w[d->off + 3];
        return true;
    }
    bool const_i32(uint32_t id, int32_t* out) const {
        const RawInst* d = def(id);
        if (!d || d->op != OpConstant || d->wc != 4 || !is_i32(w[d->off + 1])) return false;
        std::memcpy(out, &w[d->off + 3], 4);
        return true;
    }
    bool const_f32(uint32_t id, float* out) const {
        const RawInst* d = def(id);
        if (!d || d->op != OpConstant || d->wc != 4 || !is_f32(w[d->off + 1])) return false;
        std::memcpy(out, &w[d->off + 3], 4);
        return true;
    }

    static uint32_t result_word(uint32_t op, uint32_t wc) {
        if (op == OpExtInstImport || op == OpLabel || (op >= OpTypeVoid && op < OpTypeForwardPointer)) return wc >= 2 ? 1 : 0;
        switch (op) {
            case OpNop: case OpSourceContinued: case OpSource: case OpSourceExtension: case OpName: case OpMemberName: case OpLine:
            case OpExtension: case OpMemoryModel: case OpEntryPoint: case OpExecutionMode: case OpCapability: case OpFunctionEnd:
            case OpStore: case OpDecorate: case OpMemberDecorate: case OpGroupDecorate: case OpGroupMemberDecorate:
            case OpLoopMerge: case OpSelectionMerge: case OpBranch: case OpBranchConditional: case OpSwitch: case OpKill:
            case OpReturn: case OpReturnValue: case OpUnreachable: case OpNoLine: case OpModuleProcessed: case OpExecutionModeId:
            case OpDecorateId: case OpTerminateInvocation: case OpDecorateString: case OpMemberDecorateString:
            case OpTypeForwardPointer:
                return 0;
            case OpString: case OpDecorationGroup:
                return wc >= 2 ? 1 : 0;
            default:
                // Most value-producing opcodes have result type at 1, result id at 2.
                return wc >= 3 ? 2 : 0;
        }
    }

    std::string parse(const uint32_t* words, size_t count) {
        if (!words || count < 5 || count > kMaxGameWords) return "not SPIR-V";
        if (words[0] != kMagic) return "not SPIR-V";
        if (words[1] < 0x00010000u || words[1] > kMaxVersion) return "unsupported SPIR-V version";
        if (words[3] == 0 || words[3] > kMaxSurfaceIdBound || words[4] != 0) return "invalid SPIR-V header";
        w = words;
        n = count;
        version = words[1];
        bound = words[3];
        bool in_fn = false;
        size_t cur_fn = 0;
        for (size_t off = 5; off < n;) {
            const uint32_t op = w[off] & 0xffffu, wc = w[off] >> 16;
            if (wc == 0 || off + wc > n) return "truncated SPIR-V instruction";
            const size_t idx = insts.size();
            insts.push_back({static_cast<uint32_t>(off), op, wc});
            const uint32_t rw = result_word(op, wc);
            if (rw) {
                const uint32_t rid = w[off + rw];
                if (rid == 0 || rid >= bound) return "id out of bound";
                def_inst.emplace(rid, idx);
            }
            if (op == OpCapability && wc == 2) {
                caps.push_back(idx);
            } else if (op == OpExtInstImport && wc >= 3) {
                if (text_of(w + off + 2, wc - 2) == "GLSL.std.450") glsl = w[off + 1];
            } else if (op == OpEntryPoint && wc >= 4) {
                entries.push_back(idx);
            } else if (op == OpName && wc >= 3) {
                names[w[off + 1]] = text_of(w + off + 2, wc - 2);
            } else if (op == OpDecorate && wc >= 3) {
                annotations.push_back(idx);
                dec[w[off + 1]].emplace(w[off + 2], wc >= 4 ? w[off + 3] : 1u);
            } else if (op == OpMemberDecorate && wc >= 4) {
                annotations.push_back(idx);
                mdec[{w[off + 1], w[off + 2]}].emplace(w[off + 3], wc >= 5 ? w[off + 4] : 1u);
            } else if (op == OpFunction) {
                if (in_fn || wc != 5) return "malformed OpFunction";
                in_fn = true;
                cur_fn = funcs.size();
                RawFunc f;
                f.ret = w[off + 1];
                f.id = w[off + 2];
                f.type = w[off + 4];
                f.def_inst = idx;
                func_by_id[f.id] = cur_fn;
                funcs.push_back(std::move(f));
            } else if (op == OpFunctionParameter) {
                if (!in_fn || wc != 3) return "malformed OpFunctionParameter";
                funcs[cur_fn].params.push_back(idx);
            } else if (op == OpLabel) {
                if (!in_fn || wc != 2) return "malformed OpLabel";
                RawFunc& fn = funcs[cur_fn];
                if (!fn.blocks.empty()) fn.blocks.back().body_end = idx;
                fn.blocks.push_back({w[off + 1], idx, idx + 1, idx + 1});
            } else if (op == OpFunctionEnd) {
                if (!in_fn || wc != 1) return "malformed OpFunctionEnd";
                RawFunc& fn = funcs[cur_fn];
                if (!fn.blocks.empty()) fn.blocks.back().body_end = idx;
                fn.end_inst = idx;
                in_fn = false;
            } else if (!in_fn && !is_head_op(op)) {
                globals.push_back(idx);
            }
            off += wc;
        }
        if (in_fn) return "unterminated OpFunction";
        return "";
    }
};

// Remap operand IDs for function-body instructions copied from Kiln's linked solid module (hook allowlist subset only).
bool remap_solid_body_inst(uint32_t op, Words& ins, const std::function<uint32_t(uint32_t)>& map_id) {
    const uint32_t wc = static_cast<uint32_t>(ins.size());
    switch (op) {
        case OpNop: case OpNoLine: case OpReturn: case OpUnreachable:
            return true;
        case OpLine:
            return false;  // caller drops debug lines
        case OpLabel: case OpBranch: case OpReturnValue:
            if (wc != 2) return false;
            ins[1] = map_id(ins[1]);
            return true;
        case OpSelectionMerge:
            if (wc != 3) return false;
            ins[1] = map_id(ins[1]);
            return true;
        case OpLoopMerge:
            if (wc != 4) return false;
            ins[1] = map_id(ins[1]);
            ins[2] = map_id(ins[2]);
            return true;
        case OpBranchConditional:
            if (wc != 4 && wc != 6) return false;
            ins[1] = map_id(ins[1]);
            ins[2] = map_id(ins[2]);
            ins[3] = map_id(ins[3]);
            return true;
        case OpSwitch:
            if (wc < 3 || (wc - 3) % 2 != 0) return false;
            ins[1] = map_id(ins[1]);
            ins[2] = map_id(ins[2]);
            for (uint32_t k = 4; k < wc; k += 2) ins[k] = map_id(ins[k]);
            return true;
        case OpPhi:
            if (wc < 5 || (wc - 3) % 2 != 0) return false;
            for (uint32_t k = 1; k < wc; ++k) ins[k] = map_id(ins[k]);
            return true;
        case OpVariable:
            if (wc != 4 && wc != 5) return false;
            ins[1] = map_id(ins[1]);
            ins[2] = map_id(ins[2]);
            if (wc == 5) ins[4] = map_id(ins[4]);
            return true;
        case OpLoad:
            if (wc < 4) return false;
            ins[1] = map_id(ins[1]);
            ins[2] = map_id(ins[2]);
            ins[3] = map_id(ins[3]);
            return true;
        case OpStore:
            if (wc < 3) return false;
            ins[1] = map_id(ins[1]);
            ins[2] = map_id(ins[2]);
            return true;
        case OpExtInst:
            if (wc < 5) return false;
            ins[1] = map_id(ins[1]);
            ins[2] = map_id(ins[2]);
            ins[3] = map_id(ins[3]);
            for (uint32_t k = 5; k < wc; ++k) ins[k] = map_id(ins[k]);
            return true;
        case OpVectorShuffle: case OpCompositeInsert:
            if (wc < 5) return false;
            ins[1] = map_id(ins[1]);
            ins[2] = map_id(ins[2]);
            ins[3] = map_id(ins[3]);
            ins[4] = map_id(ins[4]);
            return true;
        case OpCompositeExtract:
            if (wc < 5) return false;
            ins[1] = map_id(ins[1]);
            ins[2] = map_id(ins[2]);
            ins[3] = map_id(ins[3]);
            return true;
        default:
            // OpFunctionCall, OpAccessChain, OpCompositeConstruct, OpUndef, arithmetic/logic/compare/conversion/bitcast:
            // w[1]=type, w[2]=result, w[3..]=value/function IDs (all IDs!).
            if (wc < 3) return false;
            for (uint32_t k = 1; k < wc; ++k) ins[k] = map_id(ins[k]);
            return true;
    }
}

// Collect IDs referenced by a solid-module function-body instruction (type/value/callee/extset IDs, excluding labels & its own result).
void collect_solid_body_refs(uint32_t op, const uint32_t* w, uint32_t wc, std::set<uint32_t>& needed, std::set<uint32_t>& locals) {
    switch (op) {
        case OpNop: case OpNoLine: case OpLine: case OpReturn: case OpUnreachable: case OpBranch: case OpSelectionMerge: case OpLoopMerge:
            return;
        case OpLabel:
            locals.insert(w[1]);
            return;
        case OpReturnValue:
            needed.insert(w[1]);
            return;
        case OpBranchConditional: case OpSwitch:
            needed.insert(w[1]);
            return;
        case OpStore:
            needed.insert(w[1]);
            needed.insert(w[2]);
            return;
        case OpVariable:
            needed.insert(w[1]);
            locals.insert(w[2]);
            if (wc == 5) needed.insert(w[4]);
            return;
        case OpLoad: case OpCompositeExtract:
            needed.insert(w[1]);
            locals.insert(w[2]);
            needed.insert(w[3]);
            return;
        case OpVectorShuffle: case OpCompositeInsert:
            needed.insert(w[1]);
            locals.insert(w[2]);
            needed.insert(w[3]);
            needed.insert(w[4]);
            return;
        case OpExtInst:
            needed.insert(w[1]);
            locals.insert(w[2]);
            for (uint32_t k = 5; k < wc; ++k) needed.insert(w[k]);
            return;
        case OpPhi:
            needed.insert(w[1]);
            locals.insert(w[2]);
            for (uint32_t k = 3; k < wc; k += 2) needed.insert(w[k]);
            return;
        case OpFunctionCall:
            needed.insert(w[1]);
            locals.insert(w[2]);
            for (uint32_t k = 4; k < wc; ++k) needed.insert(w[k]);
            return;
        default:
            if (wc >= 3) {
                needed.insert(w[1]);
                locals.insert(w[2]);
                for (uint32_t k = 3; k < wc; ++k) needed.insert(w[k]);
            }
            return;
    }
}

class SolidGrafter {
public:
    SolidGrafter(const RawModule& fs, const RawModule& sm) : f_(fs), s_(sm) {}

    SolidGraftInfo run(Words* out) {
        SolidGraftInfo info;
        if ((info.why = match_interface()).size()) {
            info.verdict = SolidGraft::not_gbuffer;
            return info;
        }
        info.verdict = SolidGraft::refused;
        if ((info.why = match_body()).size() || (info.why = match_dispatch()).size() || (info.why = emit(out)).size()) {
            out->clear();
            return info;
        }
        info.verdict = SolidGraft::grafted;
        info.functions = static_cast<uint32_t>(std::count(reach_.begin(), reach_.end(), 1));
        info.privates = static_cast<uint32_t>(privates_.size());
        info.bound = next_;
        return info;
    }

private:
    const RawModule& f_;
    const RawModule& s_;

    // Game shader matched handles
    uint32_t entry_id_ = 0;
    const RawFunc* fn_ = nullptr;
    uint32_t f32_ = 0, i32_ = 0, u32_ = 0, bool_t_ = 0, v2_ = 0, v3_ = 0, v4_ = 0, uv3_ = 0, uv4_ = 0;
    uint32_t mat_var_ = 0, mat_struct_ = 0, mat_flags_member_ = UINT32_MAX, mat_albedo_member_ = UINT32_MAX;
    uint32_t inst_var_ = 0, inst_struct_ = 0, inst_m3_member_ = UINT32_MAX;
    uint32_t const_var_ = 0, const_struct_ = 0;
    uint32_t time_member_ = UINT32_MAX, exp_struct_member_ = UINT32_MAX, exp_field_member_ = UINT32_MAX, cam_member_ = UINT32_MAX;
    uint32_t in_cam_rel_ = 0, in_vnorm_ = 0, in_vtang_ = 0, in_vcol_ = 0, in_uv_ = 0, in_bindpos_ = 0, in_ff_ = 0;

    // Matched SSA values in fs_main
    uint32_t v_cam_rel_ = 0, v_vnorm_ = 0, v_vtang_ = 0, v_vcol_ = 0, v_uv_ = 0, v_bindpos_ = 0, v_ff_ = 0;
    uint32_t v_mat_flags_ = 0, v_inst_m3_ = 0, v_vertex_n_ = 0, v_tangent_ = 0, v_bitangent_ = 0, v_exposure_ = 0, v_albedo0_ = 0;
    size_t site_block_idx_ = SIZE_MAX, insert_inst_idx_ = SIZE_MAX;
    uint32_t site_label_ = 0;
    uint32_t orig_vals_[7] = {};  // albedo, ao, normal, roughness, emissive, metallic, reflectance

    // Solid surface module matched handles
    uint32_t dispatch_id_ = 0;
    std::vector<uint32_t> dispatch_params_;
    std::vector<uint8_t> reach_;

    // Emission state
    uint32_t next_ = 0;
    std::unordered_map<uint32_t, uint32_t> smap_;
    std::map<std::string, uint32_t> type_table_;
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> const_table_;
    std::vector<uint32_t> privates_;
    Words new_globals_;

    uint32_t fresh() { return next_++; }
    uint32_t mapped(uint32_t sid) {
        const auto it = smap_.find(sid);
        if (it != smap_.end()) return it->second;
        const uint32_t id = fresh();
        smap_[sid] = id;
        return id;
    }
    static std::string tkey(uint32_t op, const uint32_t* args, size_t n) {
        std::string k = std::to_string(op);
        for (size_t i = 0; i < n; ++i) k += "," + std::to_string(args[i]);
        return k;
    }
    uint32_t ensure_type(uint32_t op, std::vector<uint32_t> ops) {
        const std::string k = tkey(op, ops.data(), ops.size());
        const auto it = type_table_.find(k);
        if (it != type_table_.end()) return it->second;
        const uint32_t id = fresh();
        new_globals_.push_back(static_cast<uint32_t>(2 + ops.size()) << 16 | op);
        new_globals_.push_back(id);
        new_globals_.insert(new_globals_.end(), ops.begin(), ops.end());
        type_table_[k] = id;
        return id;
    }
    uint32_t ensure_const(uint32_t ty, uint32_t bits) {
        const auto it = const_table_.find({ty, bits});
        if (it != const_table_.end()) return it->second;
        const uint32_t id = fresh();
        new_globals_.insert(new_globals_.end(), {4u << 16 | OpConstant, ty, id, bits});
        const_table_[{ty, bits}] = id;
        return id;
    }
    uint32_t ensure_fconst(float v) {
        uint32_t bits = 0;
        std::memcpy(&bits, &v, 4);
        return ensure_const(f32_, bits);
    }

    // ---- 1. Is this one of the 4 Model_GBuffer_*GpuCulling2* fragment shaders?
    std::string match_interface() {
        if (f_.version < kMinVersion || f_.version > kMaxVersion) return "SPIR-V version outside 1.4..1.6";
        if (f_.entries.size() != 1 || f_.funcs.size() != 1 || !f_.glsl) return "not a single-function fragment shader with GLSL.std.450";
        const uint32_t* ep = f_.at(f_.entries[0]);
        const uint32_t ep_wc = f_.insts[f_.entries[0]].wc;
        if (ep[1] != kFragment) return "not a fragment shader";
        const size_t nw = string_words(ep + 3, ep_wc - 3);
        if (!nw || text_of(ep + 3, nw) != "fs_main") return "entry point is not fs_main";
        entry_id_ = ep[2];
        fn_ = &f_.funcs[0];
        if (fn_->id != entry_id_ || !fn_->params.empty() || !f_.is_void(fn_->ret)) return "entry function mismatch";

        // Identify scalar/vector types used by the game shader
        for (size_t gi : f_.globals) {
            const RawInst& in = f_.insts[gi];
            const uint32_t* x = f_.at(gi);
            if (in.op == OpTypeFloat && in.wc == 3 && x[2] == 32 && !f32_) f32_ = x[1];
            else if (in.op == OpTypeInt && in.wc == 4 && x[2] == 32 && x[3] == 1 && !i32_) i32_ = x[1];
            else if (in.op == OpTypeInt && in.wc == 4 && x[2] == 32 && x[3] == 0 && !u32_) u32_ = x[1];
            else if (in.op == OpTypeBool && in.wc == 2 && !bool_t_) bool_t_ = x[1];
            else if (in.op == OpTypeVector && in.wc == 4) {
                if (x[3] == 2 && f_.is_f32(x[2]) && !v2_) v2_ = x[1];
                else if (x[3] == 3 && f_.is_f32(x[2]) && !v3_) v3_ = x[1];
                else if (x[3] == 4 && f_.is_f32(x[2]) && !v4_) v4_ = x[1];
                else if (x[3] == 3 && f_.is_u32(x[2]) && !uv3_) uv3_ = x[1];
                else if (x[3] == 4 && f_.is_u32(x[2]) && !uv4_) uv4_ = x[1];
            }
        }
        if (!f32_ || !i32_ || !u32_ || !bool_t_ || !v2_ || !v3_ || !v4_ || !uv3_ || !uv4_) return "missing core types";

        // Scan global variables for g_rfxMaterials (stride 244), g_instanceData (stride 128), g_constants, and fragment inputs/outputs
        std::map<uint32_t, std::pair<uint32_t, uint32_t>> inputs_by_loc;  // loc -> (var_id, pointee_type)
        uint32_t output_count = 0;
        for (size_t gi : f_.globals) {
            const RawInst& in = f_.insts[gi];
            if (in.op != OpVariable || in.wc < 4) continue;
            const uint32_t* x = f_.at(gi);
            const uint32_t ptr_t = x[1], var_id = x[2], sc = x[3];
            const uint32_t to = f_.pointee(ptr_t, sc);
            if (!to) continue;
            if (sc == kScInput) {
                if (f_.decoration(var_id, kDecBuiltIn) == kBuiltInFrontFacing && f_.is_bool(to)) in_ff_ = var_id;
                const uint32_t loc = f_.decoration(var_id, kDecLocation);
                if (loc != UINT32_MAX) inputs_by_loc[loc] = {var_id, to};
            } else if (sc == kScOutput) {
                if (f_.decoration(var_id, kDecLocation) < 6) ++output_count;
            } else if (sc == kScStorageBuffer) {
                const RawInst* bt = f_.def(to);
                if (!bt || bt->op != OpTypeStruct || bt->wc != 3) continue;
                const uint32_t rta_id = f_.w[bt->off + 2];
                const RawInst* rta = f_.def(rta_id);
                if (!rta || rta->op != OpTypeRuntimeArray || rta->wc != 3) continue;
                const uint32_t stride = f_.decoration(rta_id, kDecArrayStride);
                const uint32_t elem = f_.w[rta->off + 2];
                const RawInst* est = f_.def(elem);
                if (!est || est->op != OpTypeStruct) continue;
                if (stride == kPbrStride) {
                    if (mat_var_) return "multiple 244-byte material buffers";
                    mat_var_ = var_id;
                    mat_struct_ = elem;
                    const uint32_t nm = est->wc - 2;
                    for (uint32_t m = 0; m < nm; ++m) {
                        const uint32_t off = f_.member_decoration(elem, m, kDecOffset);
                        if (off == kPbrOffFlags && f_.is_u32(f_.w[est->off + 2 + m])) mat_flags_member_ = m;
                        if (off == kPbrOffAlbedo) mat_albedo_member_ = m;
                    }
                } else if (stride == kInstStride) {
                    if (inst_var_) return "multiple 128-byte instance buffers";
                    inst_var_ = var_id;
                    inst_struct_ = elem;
                    const uint32_t nm = est->wc - 2;
                    for (uint32_t m = 0; m < nm; ++m) {
                        if (f_.member_decoration(elem, m, kDecOffset) == kInstOffM3 && f_.is_u32(f_.w[est->off + 2 + m]))
                            inst_m3_member_ = m;
                    }
                }
            } else if (sc == kScUniform) {
                const RawInst* st = f_.def(to);
                if (!st || st->op != OpTypeStruct || f_.decoration(to, kDecBlock) == UINT32_MAX) continue;
                uint32_t tm = UINT32_MAX, em = UINT32_MAX, ef = UINT32_MAX, cm = UINT32_MAX;
                const uint32_t nm = st->wc - 2;
                for (uint32_t m = 0; m < nm; ++m) {
                    const uint32_t off = f_.member_decoration(to, m, kDecOffset);
                    const uint32_t mt = f_.w[st->off + 2 + m];
                    if (off == kConstOffTime && f_.is_f32(mt)) tm = m;
                    if (off == kConstOffExpStruct) {
                        const RawInst* es = f_.def(mt);
                        if (es && es->op == OpTypeStruct) {
                            for (uint32_t s = 0; s < es->wc - 2; ++s)
                                if (f_.member_decoration(mt, s, kDecOffset) == kConstOffExpField && f_.is_f32(f_.w[es->off + 2 + s])) {
                                    em = m;
                                    ef = s;
                                }
                        }
                    }
                    if (off == kConstOffCamPos) {
                        const RawInst* cs = f_.def(mt);
                        if (cs && cs->op == OpTypeStruct && cs->wc >= 3 && f_.member_decoration(mt, 0, kDecOffset) == 0 &&
                            f_.is_vec(f_.w[cs->off + 2], 3, &RawModule::is_u32))
                            cm = m;
                    }
                }
                if (tm != UINT32_MAX && em != UINT32_MAX && cm != UINT32_MAX) {
                    if (const_var_) return "multiple G-buffer constants uniforms";
                    const_var_ = var_id;
                    const_struct_ = to;
                    time_member_ = tm;
                    exp_struct_member_ = em;
                    exp_field_member_ = ef;
                    cam_member_ = cm;
                }
            }
        }
        if (!mat_var_ || !inst_var_ || !const_var_ || output_count < 6) return "not a Model_GBuffer_GpuCulling2 fragment shader";
        if (mat_flags_member_ == UINT32_MAX || mat_albedo_member_ == UINT32_MAX || inst_m3_member_ == UINT32_MAX)
            return "PbrRfxRenderMaterial or RenderInstanceData layout mismatch";
        if (!in_ff_) return "missing FrontFacing input";

        // Match v0 (loc 0=flat uint, loc 1..6 = camRel, vnorm, vtang, vcol, uv, bindPos) or v1 Debug (loc 1=extra flat uint, loc 2..7)
        auto loc_ok = [&](uint32_t loc, bool (RawModule::*pred)(uint32_t) const, uint32_t n_comp) -> uint32_t {
            const auto it = inputs_by_loc.find(loc);
            if (it == inputs_by_loc.end()) return 0;
            return f_.is_vec(it->second.second, n_comp, pred) ? it->second.first : 0;
        };
        auto loc_flat_u32 = [&](uint32_t loc) -> bool {
            const auto it = inputs_by_loc.find(loc);
            return it != inputs_by_loc.end() && f_.is_u32(it->second.second) && f_.decoration(it->second.first, kDecFlat) != UINT32_MAX;
        };
        if (!loc_flat_u32(0)) return "location 0 is not flat uint";
        const uint32_t base = loc_flat_u32(1) ? 2u : 1u;
        in_cam_rel_ = loc_ok(base + 0, &RawModule::is_f32, 3);
        in_vnorm_ = loc_ok(base + 1, &RawModule::is_f32, 3);
        in_vtang_ = loc_ok(base + 2, &RawModule::is_f32, 4);
        in_vcol_ = loc_ok(base + 3, &RawModule::is_f32, 4);
        in_uv_ = loc_ok(base + 4, &RawModule::is_f32, 2);
        in_bindpos_ = loc_ok(base + 5, &RawModule::is_f32, 4);
        if (!in_cam_rel_ || !in_vnorm_ || !in_vtang_ || !in_vcol_ || !in_uv_ || !in_bindpos_)
            return "fragment input locations do not match Model_GBuffer";
        return "";
    }

    // ---- 2. Locate entry loads, audit material.flags, find translucency merge site and all 7 surface SSA values
    std::string match_body() {
        if (fn_->blocks.size() < 4) return "too few blocks in fs_main";
        const RawBlock& b0 = fn_->blocks[0];

        // Entry-block loads of fragment inputs, material struct, instance struct
        uint32_t mat_loaded = 0, inst_loaded = 0;
        for (size_t i = b0.body_begin; i < b0.body_end; ++i) {
            const RawInst& in = f_.insts[i];
            const uint32_t* x = f_.at(i);
            if (in.op == OpLoad && in.wc >= 4) {
                const uint32_t ptr = x[3], res = x[2];
                if (ptr == in_cam_rel_ && !v_cam_rel_) v_cam_rel_ = res;
                else if (ptr == in_vnorm_ && !v_vnorm_) v_vnorm_ = res;
                else if (ptr == in_vtang_ && !v_vtang_) v_vtang_ = res;
                else if (ptr == in_vcol_ && !v_vcol_) v_vcol_ = res;
                else if (ptr == in_uv_ && !v_uv_) v_uv_ = res;
                else if (ptr == in_bindpos_ && !v_bindpos_) v_bindpos_ = res;
                else if (ptr == in_ff_ && !v_ff_) v_ff_ = res;
                else if (x[1] == mat_struct_) {
                    const RawInst* ac = f_.def(ptr);
                    if (ac && (ac->op == OpAccessChain || ac->op == OpInBoundsAccessChain) && ac->wc == 6 && f_.w[ac->off + 3] == mat_var_) {
                        if (mat_loaded) return "multiple loads of PbrRfxRenderMaterial";
                        mat_loaded = res;
                    }
                } else if (x[1] == inst_struct_) {
                    const RawInst* ac = f_.def(ptr);
                    if (ac && (ac->op == OpAccessChain || ac->op == OpInBoundsAccessChain) && ac->wc == 6 && f_.w[ac->off + 3] == inst_var_) {
                        if (inst_loaded) return "multiple loads of RenderInstanceData";
                        inst_loaded = res;
                    }
                }
            } else if (in.op == OpCopyLogical && in.wc == 4) {
                if (mat_loaded && x[3] == mat_loaded) mat_loaded = x[2];
                if (inst_loaded && x[3] == inst_loaded) inst_loaded = x[2];
            } else if (in.op == OpCompositeExtract && in.wc == 5) {
                if (mat_loaded && x[3] == mat_loaded && x[4] == mat_flags_member_ && !v_mat_flags_) v_mat_flags_ = x[2];
                if (inst_loaded && x[3] == inst_loaded && x[4] == inst_m3_member_ && !v_inst_m3_) v_inst_m3_ = x[2];
            }
        }
        if (!v_cam_rel_ || !v_vnorm_ || !v_vtang_ || !v_vcol_ || !v_uv_ || !v_bindpos_ || !v_ff_ || !v_mat_flags_ || !v_inst_m3_)
            return "missing entry-block loads in fs_main";

        // Audit EVERY use of material.flags across fs_main: must be OpBitwiseAnd with a constant disjoint from kSolidTagMask!
        for (const RawBlock& b : fn_->blocks) {
            for (size_t i = b.body_begin; i < b.body_end; ++i) {
                const RawInst& in = f_.insts[i];
                const uint32_t* x = f_.at(i);
                if (in.op == OpKill || in.op == OpTerminateInvocation) return "fragment shader contains discard/kill";
                bool uses_flags = false;
                kui::spirv::for_each_ssa_use_slot(in.op, in.wc, [&](uint32_t k) {
                    if (x[k] == v_mat_flags_) uses_flags = true;
                });
                if (!uses_flags) continue;
                if (in.op != OpBitwiseAnd || in.wc != 5) return "material.flags is used by a non-mask instruction";
                const uint32_t other = (x[3] == v_mat_flags_) ? x[4] : x[3];
                uint32_t mask = 0;
                if (!f_.const_u32(other, &mask)) return "material.flags is masked by a non-constant";
                if ((mask & kSolidTagMask) != 0)
                    return "material.flags reads reserved solid tag bits (mask 0x" + hex8(mask) + ")";
            }
        }

        // Find tangent, bitangent, vertexNormal, exposure, and layer-0 albedo sample (for coverage = albedo0.a)
        uint32_t neg_vnorm = 0, tang_w = 0, cross_nt = 0, albedo_arr = 0, albedo0_struct = 0, albedo0_handle = 0;
        for (const RawBlock& b : fn_->blocks) {
            for (size_t i = b.body_begin; i < b.body_end; ++i) {
                const RawInst& in = f_.insts[i];
                const uint32_t* x = f_.at(i);
                if (in.op == OpVectorShuffle && in.wc == 8 && x[3] == v_vtang_ && x[4] == v_vtang_) {
                    if (x[5] == 0 && x[6] == 1 && x[7] == 2 && !v_tangent_) v_tangent_ = x[2];
                    if (x[5] == 3 && x[6] == 3 && x[7] == 3 && !tang_w) tang_w = x[2];
                } else if (in.op == OpExtInst && in.wc == 7 && x[3] == f_.glsl && x[4] == kGlslCross && x[5] == v_vnorm_ && v_tangent_ && x[6] == v_tangent_ && !cross_nt) {
                    cross_nt = x[2];
                } else if (in.op == OpFMul && in.wc == 5 && tang_w && cross_nt && ((x[3] == tang_w && x[4] == cross_nt) || (x[4] == tang_w && x[3] == cross_nt)) && !v_bitangent_) {
                    v_bitangent_ = x[2];
                } else if (in.op == OpFNegate && in.wc == 4 && x[3] == v_vnorm_ && !neg_vnorm) {
                    neg_vnorm = x[2];
                } else if (in.op == OpPhi && in.wc == 7 && neg_vnorm && !v_vertex_n_ &&
                           ((x[3] == v_vnorm_ && x[5] == neg_vnorm) || (x[5] == v_vnorm_ && x[3] == neg_vnorm))) {
                    v_vertex_n_ = x[2];
                } else if (in.op == OpLoad && in.wc >= 4 && x[1] == f32_ && !v_exposure_) {
                    const RawInst* ac = f_.def(x[3]);
                    int32_t m0 = -1, m1 = -1;
                    if (ac && (ac->op == OpAccessChain || ac->op == OpInBoundsAccessChain) && ac->wc == 6 && f_.w[ac->off + 3] == const_var_ &&
                        f_.const_i32(f_.w[ac->off + 4], &m0) && f_.const_i32(f_.w[ac->off + 5], &m1) &&
                        static_cast<uint32_t>(m0) == exp_struct_member_ && static_cast<uint32_t>(m1) == exp_field_member_) {
                        v_exposure_ = x[2];
                    }
                } else if (in.op == OpCompositeExtract && in.wc == 5) {
                    if (x[3] == mat_loaded && x[4] == mat_albedo_member_ && !albedo_arr) albedo_arr = x[2];
                    else if (albedo_arr && x[3] == albedo_arr && x[4] == 0 && !albedo0_struct) albedo0_struct = x[2];
                    else if (albedo0_struct && x[3] == albedo0_struct && x[4] == 0 && !albedo0_handle) albedo0_handle = x[2];
                } else if (in.op == OpImageSampleImplicitLod && in.wc >= 5 && albedo0_handle && !v_albedo0_) {
                    const RawInst* si = f_.def(x[3]);
                    if (si && si->op == OpSampledImage && si->wc == 5) {
                        const RawInst* ld = f_.def(f_.w[si->off + 3]);
                        const RawInst* ac = ld && ld->op == OpLoad ? f_.def(f_.w[ld->off + 3]) : nullptr;
                        if (ac && (ac->op == OpAccessChain || ac->op == OpInBoundsAccessChain) && ac->wc == 5 && f_.w[ac->off + 4] == albedo0_handle)
                            v_albedo0_ = x[2];
                    }
                }
            }
        }
        if (!v_tangent_ || !v_bitangent_ || !v_vertex_n_ || !v_exposure_ || !v_albedo0_)
            return "could not match tangent frame, exposure or layer-0 albedo sample";

        // Find the highlight block: hl_idx = inst_m3 & 255; hl_cond = hl_idx != 0; OpSelectionMerge hl_merge; OpBranchConditional hl_cond hl_body hl_merge
        size_t hl_merge_blk = SIZE_MAX, hl_body_blk = SIZE_MAX;
        uint32_t hl_cond = 0, hl_merge_label = 0, hl_body_label = 0;
        std::unordered_map<uint32_t, size_t> block_by_label;
        for (size_t bi = 0; bi < fn_->blocks.size(); ++bi) block_by_label[fn_->blocks[bi].label] = bi;

        for (size_t bi = 0; bi < fn_->blocks.size(); ++bi) {
            const RawBlock& b = fn_->blocks[bi];
            for (size_t i = b.body_begin; i + 3 < b.body_end; ++i) {
                const RawInst& i0 = f_.insts[i], &i1 = f_.insts[i + 1], &i2 = f_.insts[i + 2], &i3 = f_.insts[i + 3];
                const uint32_t *x0 = f_.at(i), *x1 = f_.at(i + 1), *x2 = f_.at(i + 2), *x3 = f_.at(i + 3);
                uint32_t mask = 0, zero = 1;
                if (i0.op == OpBitwiseAnd && i0.wc == 5 &&
                    ((x0[3] == v_inst_m3_ && f_.const_u32(x0[4], &mask)) || (x0[4] == v_inst_m3_ && f_.const_u32(x0[3], &mask))) &&
                    mask == 255u &&
                    i1.op == OpINotEqual && i1.wc == 5 &&
                    ((x1[3] == x0[2] && f_.const_u32(x1[4], &zero)) || (x1[4] == x0[2] && f_.const_u32(x1[3], &zero))) &&
                    zero == 0u &&
                    i2.op == OpSelectionMerge && i2.wc == 3 &&
                    i3.op == OpBranchConditional && i3.wc >= 4 && x3[1] == x1[2] && x3[3] == x2[1]) {
                    if (site_block_idx_ != SIZE_MAX) return "multiple highlight sites";
                    site_block_idx_ = bi;
                    site_label_ = b.label;
                    insert_inst_idx_ = i;  // right before hl_idx (and after any leading OpPhi in site block!)
                    hl_cond = x1[2];
                    hl_merge_label = x2[1];
                    hl_body_label = x3[2];
                }
            }
        }
        if (site_block_idx_ == SIZE_MAX || !block_by_label.count(hl_merge_label) || !block_by_label.count(hl_body_label))
            return "could not find highlight insertion site";
        // Ensure no OpPhi appears at or after insert_inst_idx_ in the site block
        for (size_t i = insert_inst_idx_; i < fn_->blocks[site_block_idx_].body_end; ++i)
            if (f_.insts[i].op == OpPhi) return "unexpected OpPhi after highlight check";
        hl_merge_blk = block_by_label.at(hl_merge_label);
        hl_body_blk = block_by_label.at(hl_body_label);

        // Extract albedo, emissive, ao from hl_merge (or its OpSelectionMerge target when mesh_glow split hl_merge), and normal from hl_body
        uint32_t hl_albedo = 0, hl_emissive = 0, hl_ao = 0;
        uint32_t albedo = 0, emissive = 0, ao = 0, normal = 0;
        auto scan_hl_ao = [&](size_t blk) {
            for (size_t i = fn_->blocks[blk].body_begin; i < fn_->blocks[blk].body_end; ++i) {
                const RawInst& in = f_.insts[i];
                const uint32_t* x = f_.at(i);
                if (in.op == OpSelect && in.wc == 6 && x[1] == f32_ && x[3] == hl_cond && !hl_ao) {
                    float half = 0.0f;
                    if (f_.const_f32(x[4], &half) && half == 0.5f) {
                        ao = x[5];
                        hl_ao = x[2];
                    }
                }
            }
        };
        for (size_t i = fn_->blocks[hl_merge_blk].body_begin; i < fn_->blocks[hl_merge_blk].body_end; ++i) {
            const RawInst& in = f_.insts[i];
            const uint32_t* x = f_.at(i);
            if (in.op == OpPhi && in.wc == 7 && x[1] == v3_) {
                uint32_t from_site = 0, from_body = 0;
                if (x[4] == site_label_ && x[6] == hl_body_label) from_site = x[3], from_body = x[5];
                else if (x[6] == site_label_ && x[4] == hl_body_label) from_site = x[5], from_body = x[3];
                else continue;
                const RawInst* bd = f_.def(from_body);
                if (bd && bd->op == OpFAdd && bd->wc == 5 && (f_.w[bd->off + 3] == from_site || f_.w[bd->off + 4] == from_site)) {
                    emissive = from_site;
                    hl_emissive = x[2];
                } else if (bd && bd->op == OpExtInst && bd->wc == 8 && f_.w[bd->off + 3] == f_.glsl && f_.w[bd->off + 4] == kGlslFMix &&
                           (f_.w[bd->off + 5] == from_site || f_.w[bd->off + 6] == from_site)) {
                    albedo = from_site;
                    hl_albedo = x[2];
                }
            }
        }
        scan_hl_ao(hl_merge_blk);
        if (!hl_ao) {
            for (size_t i = fn_->blocks[hl_merge_blk].body_begin; i < fn_->blocks[hl_merge_blk].body_end; ++i) {
                if (f_.insts[i].op == OpSelectionMerge && f_.insts[i].wc == 3) {
                    const auto it = block_by_label.find(f_.at(i)[1]);
                    if (it != block_by_label.end()) scan_hl_ao(it->second);
                }
            }
        }
        // In hl_body: dot(normal, -normalize(camRelPos))
        uint32_t norm_cam = 0, neg_cam = 0;
        for (size_t i = fn_->blocks[hl_body_blk].body_begin; i < fn_->blocks[hl_body_blk].body_end; ++i) {
            const RawInst& in = f_.insts[i];
            const uint32_t* x = f_.at(i);
            if (in.op == OpExtInst && in.wc == 6 && x[3] == f_.glsl && x[4] == kGlslNormalize && x[5] == v_cam_rel_) norm_cam = x[2];
            else if (in.op == OpFNegate && in.wc == 4 && norm_cam && x[3] == norm_cam) neg_cam = x[2];
            else if (in.op == OpDot && in.wc == 5 && neg_cam && !normal) {
                const uint32_t cand = (x[3] == neg_cam) ? x[4] : (x[4] == neg_cam ? x[3] : 0);
                const RawInst* nd = cand ? f_.def(cand) : nullptr;
                if (nd && nd->op == OpExtInst && nd->wc == 6 && f_.w[nd->off + 3] == f_.glsl && f_.w[nd->off + 4] == kGlslNormalize)
                    normal = cand;
            }
        }
        if (!albedo || !emissive || !ao || !normal || !hl_albedo || !hl_emissive || !hl_ao)
            return "could not identify albedo, emissive, ao and normal at highlight block";

        // Find weather merge block: the unique block after hl_merge with 6 OpPhis where fall-through incoming values include normal, hl_albedo, hl_ao.
        uint32_t roughness = 0, metallic = 0, reflectance = 0;
        size_t weather_blk = SIZE_MAX;
        for (size_t bi = hl_merge_blk + 1; bi < fn_->blocks.size(); ++bi) {
            const RawBlock& b = fn_->blocks[bi];
            std::vector<size_t> phis;
            for (size_t i = b.body_begin; i < b.body_end && f_.insts[i].op == OpPhi; ++i) phis.push_back(i);
            if (phis.size() != 6) continue;
            // All 6 phis share a common fall-through predecessor block (hl_merge_label or mesh_glow's merge label)
            std::set<uint32_t> common_preds;
            for (size_t pi = 0; pi < phis.size(); ++pi) {
                const RawInst& ph = f_.insts[phis[pi]];
                const uint32_t* x = f_.at(phis[pi]);
                std::set<uint32_t> ps;
                for (uint32_t k = 4; k < ph.wc; k += 2) ps.insert(x[k]);
                if (pi == 0) common_preds = std::move(ps);
                else {
                    std::set<uint32_t> inter;
                    for (uint32_t p : common_preds)
                        if (ps.count(p)) inter.insert(p);
                    common_preds = std::move(inter);
                }
            }
            for (uint32_t pred : common_preds) {
                bool has_n = false, has_a = false, has_ao = false;
                std::vector<std::pair<uint32_t, uint32_t>> f32_others;  // (phi_result, incoming_from_pred)
                for (size_t idx : phis) {
                    const RawInst& ph = f_.insts[idx];
                    const uint32_t* x = f_.at(idx);
                    uint32_t val = 0;
                    for (uint32_t k = 3; k + 1 < ph.wc; k += 2)
                        if (x[k + 1] == pred) val = x[k];
                    if (val == normal) has_n = true;
                    else if (val == hl_albedo) has_a = true;
                    else if (val == hl_ao) has_ao = true;
                    else if (x[1] == f32_) f32_others.emplace_back(x[2], val);
                }
                if (has_n && has_a && has_ao && f32_others.size() == 3) {
                    if (weather_blk != SIZE_MAX) return "multiple weather merge blocks";
                    weather_blk = bi;
                    // Identify roughness, metallic, reflectance by their exact G-buffer packing consumers after weather_blk
                    // Target 1: OpCompositeConstruct %v4 %octX %octY %w_rough %octSign
                    // Target 2: OpConvertFToU %uv4 (OpCompositeConstruct %v4 (w_metal*255+0.5) (w_refl*255+0.5) (trans*255+0.5) flags)
                    auto trace_scaled255 = [&](uint32_t id) -> uint32_t {
                        // Look for add = OpFAdd (OpFMul id 255.0) 0.5
                        for (size_t bj = bi; bj < fn_->blocks.size(); ++bj) {
                            for (size_t j = fn_->blocks[bj].body_begin; j < fn_->blocks[bj].body_end; ++j) {
                                const RawInst& in = f_.insts[j];
                                const uint32_t* x = f_.at(j);
                                float c255 = 0.0f;
                                if (in.op == OpFMul && in.wc == 5 &&
                                    ((x[3] == id && f_.const_f32(x[4], &c255)) || (x[4] == id && f_.const_f32(x[3], &c255))) && c255 == 255.0f) {
                                    const uint32_t mul_id = x[2];
                                    for (size_t k = j + 1; k < fn_->blocks[bj].body_end; ++k) {
                                        const RawInst& in2 = f_.insts[k];
                                        const uint32_t* y = f_.at(k);
                                        float c05 = 0.0f;
                                        if (in2.op == OpFAdd && in2.wc == 5 &&
                                            ((y[3] == mul_id && f_.const_f32(y[4], &c05)) || (y[4] == mul_id && f_.const_f32(y[3], &c05))) && c05 == 0.5f)
                                            return y[2];
                                    }
                                }
                            }
                        }
                        return 0;
                    };
                    for (const auto& [phi_res, in_val] : f32_others) {
                        const uint32_t scaled = trace_scaled255(phi_res);
                        for (size_t bj = bi; bj < fn_->blocks.size(); ++bj) {
                            for (size_t j = fn_->blocks[bj].body_begin; j < fn_->blocks[bj].body_end; ++j) {
                                const RawInst& in = f_.insts[j];
                                const uint32_t* x = f_.at(j);
                                if (in.op == OpCompositeConstruct && in.wc == 7 && x[1] == v4_) {
                                    if (x[5] == phi_res && !roughness) roughness = in_val;
                                    if (scaled && x[3] == scaled && !metallic) metallic = in_val;
                                    if (scaled && x[4] == scaled && !reflectance) reflectance = in_val;
                                }
                            }
                        }
                    }
                }
            }
        }
        if (!roughness || !metallic || !reflectance)
            return "could not identify roughness, metallic and reflectance from weather merge";

        // Reject any loop before or at the weather merge block (overlay_patch may live after it, before the final stores)
        for (size_t bi = 0; bi <= weather_blk; ++bi)
            for (size_t i = fn_->blocks[bi].body_begin; i < fn_->blocks[bi].body_end; ++i)
                if (f_.insts[i].op == OpLoopMerge) return "loop found before G-buffer packing";

        orig_vals_[0] = albedo;
        orig_vals_[1] = ao;
        orig_vals_[2] = normal;
        orig_vals_[3] = roughness;
        orig_vals_[4] = emissive;
        orig_vals_[5] = metallic;
        orig_vals_[6] = reflectance;

        // All 7 are distinct, made on every way to the insertion site, and have no use before it. What the hook only reads is there too.
        std::set<uint32_t> uniq(orig_vals_, orig_vals_ + 7);
        if (uniq.size() != 7) return "surface SSA values are not distinct";
        for (uint32_t id : orig_vals_)
            if (!reaches_site(id)) return "surface value not defined before insertion site";
        for (uint32_t id : {v_tangent_, v_bitangent_, v_vertex_n_, v_exposure_, v_albedo0_})
            if (!reaches_site(id)) return "tangent frame, exposure or layer-0 albedo sample not defined before insertion site";
        for (size_t bi = 0; bi <= site_block_idx_; ++bi) {
            const size_t stop = (bi == site_block_idx_) ? insert_inst_idx_ : fn_->blocks[bi].body_end;
            for (size_t i = fn_->blocks[bi].body_begin; i < stop; ++i) {
                const RawInst& in = f_.insts[i];
                const uint32_t* x = f_.at(i);
                bool bad = false;
                kui::spirv::for_each_ssa_use_slot(in.op, in.wc, [&](uint32_t k) {
                    if (uniq.count(x[k])) bad = true;
                });
                if (bad) return "surface value already used before insertion site";
            }
        }
        return "";
    }

    // Whether every way from the start of fs_main to the insertion site passes the instruction that makes `id`.
    bool reaches_site(uint32_t id) const {
        const auto it = f_.def_inst.find(id);
        if (it == f_.def_inst.end() || it->second < fn_->blocks[0].body_begin || it->second >= insert_inst_idx_) return false;
        size_t from = 0;
        while (from < fn_->blocks.size() && it->second >= fn_->blocks[from].body_end) ++from;
        if (from == 0 || from == site_block_idx_) return true;
        std::unordered_map<uint32_t, size_t> by_label;
        for (size_t bi = 0; bi < fn_->blocks.size(); ++bi) by_label[fn_->blocks[bi].label] = bi;
        std::vector<uint8_t> seen(fn_->blocks.size(), 0);
        std::vector<size_t> todo{0};
        seen[0] = seen[from] = 1;  // around `from`
        while (!todo.empty()) {
            const RawBlock& b = fn_->blocks[todo.back()];
            todo.pop_back();
            if (b.body_end == b.body_begin) return false;
            const RawInst& t = f_.insts[b.body_end - 1];
            const uint32_t* x = f_.at(b.body_end - 1);
            const auto go = [&](uint32_t label) {
                const auto to = by_label.find(label);
                if (to != by_label.end() && !seen[to->second]) seen[to->second] = 1, todo.push_back(to->second);
            };
            if (t.op == OpBranch) go(x[1]);
            else if (t.op == OpBranchConditional) go(x[2]), go(x[3]);
            else if (t.op == OpSwitch)
                for (uint32_t k = 2; k < t.wc; k += 2) go(x[k]);  // the default, then every label after its 32-bit literal
        }
        return !seen[site_block_idx_];
    }

    // ---- 3. Verify linked solid surface module & find reachable functions from kiln_solid_dispatch
    std::string match_dispatch() {
        if (s_.version > f_.version) return "solid surface module is a newer SPIR-V than the game shader";
        for (size_t ci : s_.caps) {
            const uint32_t cap = s_.at(ci)[1];
            bool have = false;
            for (size_t fci : f_.caps) have |= (f_.at(fci)[1] == cap);
            if (!have) return "solid surface module needs capability " + std::to_string(cap) + ", which the game shader lacks";
        }
        for (const RawFunc& fn : s_.funcs) {
            const auto it = s_.names.find(fn.id);
            if (it != s_.names.end() && it->second.rfind("kiln_solid_dispatch(", 0) == 0) {
                if (dispatch_id_) return "two kiln_solid_dispatch in solid surface module (Kiln's bug)";
                dispatch_id_ = fn.id;
            }
        }
        if (!dispatch_id_) return "no kiln_solid_dispatch in solid surface module (Kiln's bug)";
        const RawFunc& d = s_.funcs[s_.func_by_id.at(dispatch_id_)];
        const RawInst* ft = s_.def(d.type);
        if (!ft || ft->op != OpTypeFunction || ft->wc != 16 || !s_.is_void(s_.w[ft->off + 2]))
            return "kiln_solid_dispatch has another signature (Kiln's bug)";
        // Params: (u32*, v4* x 11, f32*) all in Function storage class
        const uint32_t* fp = s_.w + ft->off + 3;
        bool sig_ok = s_.is_u32(s_.pointee(fp[0], kScFunction)) && s_.is_f32(s_.pointee(fp[12], kScFunction));
        for (int k = 1; k <= 11; ++k) sig_ok &= s_.is_vec(s_.pointee(fp[k], kScFunction), 4, &RawModule::is_f32);
        if (!sig_ok) return "kiln_solid_dispatch parameter types do not match (Kiln's bug)";
        dispatch_params_.assign(fp, fp + 13);

        reach_.assign(s_.funcs.size(), 0);
        std::vector<size_t> todo{s_.func_by_id.at(dispatch_id_)};
        while (!todo.empty()) {
            const size_t fi = todo.back();
            todo.pop_back();
            if (reach_[fi]) continue;
            reach_[fi] = 1;
            for (const RawBlock& b : s_.funcs[fi].blocks)
                for (size_t i = b.body_begin; i < b.body_end; ++i)
                    if (s_.insts[i].op == OpFunctionCall && s_.insts[i].wc >= 4) {
                        const auto it = s_.func_by_id.find(s_.at(i)[3]);
                        if (it == s_.func_by_id.end()) return "call to missing function in solid surface module";
                        todo.push_back(it->second);
                    }
        }
        return "";
    }

    // ---- 4. Emit the grafted SPIR-V module
    std::string emit(Words* out) {
        next_ = f_.bound;
        // Index the game shader's undecorated types & scalar constants for deduplication
        for (size_t gi : f_.globals) {
            const RawInst& in = f_.insts[gi];
            const uint32_t* x = f_.at(gi);
            if (in.op >= OpTypeVoid && in.op <= OpTypeFunction) {
                if (f_.dec.count(x[1]) && (in.op == OpTypeStruct || in.op == OpTypeArray || in.op == OpTypeRuntimeArray)) continue;
                type_table_.emplace(tkey(in.op, x + 2, in.wc - 2), x[1]);
            } else if (in.op == OpConstant && in.wc == 4) {
                const_table_.emplace(std::make_pair(x[1], x[3]), x[2]);
            }
        }
        if (s_.glsl) smap_[s_.glsl] = f_.glsl;

        // 1. Collect all globals needed by reached solid functions
        std::set<uint32_t> needed, locals;
        for (size_t fi = 0; fi < s_.funcs.size(); ++fi) {
            if (!reach_[fi]) continue;
            const RawFunc& fn = s_.funcs[fi];
            needed.insert(fn.ret);
            needed.insert(fn.type);
            for (size_t pi : fn.params) {
                const uint32_t* p = s_.at(pi);
                needed.insert(p[1]);
                locals.insert(p[2]);
            }
            for (const RawBlock& b : fn.blocks) {
                locals.insert(b.label);
                for (size_t i = b.body_begin; i < b.body_end; ++i)
                    collect_solid_body_refs(s_.insts[i].op, s_.at(i), s_.insts[i].wc, needed, locals);
            }
        }
        // Transitive closure over solid module globals
        std::unordered_map<uint32_t, size_t> sg_by_id;
        for (size_t gi : s_.globals) {
            const uint32_t rw = RawModule::result_word(s_.insts[gi].op, s_.insts[gi].wc);
            if (rw) sg_by_id[s_.at(gi)[rw]] = gi;
        }
        for (bool more = true; more;) {
            more = false;
            for (const auto& [id, gi] : sg_by_id) {
                if (!needed.count(id)) continue;
                const RawInst& in = s_.insts[gi];
                const uint32_t* x = s_.at(gi);
                auto add = [&](uint32_t ref) {
                    if (needed.insert(ref).second) more = true;
                };
                if (in.op == OpTypeVector || in.op == OpTypeMatrix) add(x[2]);
                else if (in.op == OpTypeArray) { add(x[2]); add(x[3]); }
                else if (in.op == OpTypeRuntimeArray) add(x[2]);
                else if (in.op == OpTypeStruct || in.op == OpTypeFunction) {
                    for (uint32_t k = 2; k < in.wc; ++k) add(x[k]);
                } else if (in.op == OpTypePointer) add(x[3]);
                else if (in.op == OpConstantTrue || in.op == OpConstantFalse || in.op == OpConstant || in.op == OpConstantNull || in.op == OpUndef) add(x[1]);
                else if (in.op == OpConstantComposite) {
                    for (uint32_t k = 1; k < in.wc; ++k)
                        if (k != 2) add(x[k]);
                } else if (in.op == OpVariable) {
                    add(x[1]);
                    if (in.wc == 5) add(x[4]);
                }
            }
        }
        for (uint32_t id : needed)
            if (!locals.count(id) && !sg_by_id.count(id))
                return "kiln_solid_dispatch references unsupported global id " + std::to_string(id);

        // Emit remapped solid module globals (deduplicating non-aggregate/non-decorated types)
        for (size_t gi : s_.globals) {
            const RawInst& in = s_.insts[gi];
            const uint32_t* x = s_.at(gi);
            const uint32_t rw = RawModule::result_word(in.op, in.wc);
            if (!rw) continue;
            const uint32_t rid = x[rw];
            if (!needed.count(rid)) continue;
            Words ins(x, x + in.wc);
            if (in.op >= OpTypeVoid && in.op <= OpTypeFunction) {
                if (in.op == OpTypeVector || in.op == OpTypeMatrix || in.op == OpTypeRuntimeArray) ins[2] = mapped(ins[2]);
                else if (in.op == OpTypeArray) { ins[2] = mapped(ins[2]); ins[3] = mapped(ins[3]); }
                else if (in.op == OpTypeStruct || in.op == OpTypeFunction) {
                    for (uint32_t k = 2; k < in.wc; ++k) ins[k] = mapped(ins[k]);
                } else if (in.op == OpTypePointer) ins[3] = mapped(ins[3]);
                const bool dedup = (in.op != OpTypeStruct && in.op != OpTypeArray && in.op != OpTypeRuntimeArray);
                const std::string kk = tkey(in.op, ins.data() + 2, in.wc - 2);
                if (dedup) {
                    const auto found = type_table_.find(kk);
                    if (found != type_table_.end() && !smap_.count(rid)) {
                        smap_[rid] = found->second;
                        continue;
                    }
                }
                ins[1] = mapped(rid);
                if (dedup) type_table_.emplace(kk, ins[1]);
                new_globals_.insert(new_globals_.end(), ins.begin(), ins.end());
            } else if (in.op == OpConstantTrue || in.op == OpConstantFalse || in.op == OpConstant || in.op == OpConstantNull || in.op == OpUndef) {
                ins[1] = mapped(ins[1]);
                ins[2] = mapped(rid);
                new_globals_.insert(new_globals_.end(), ins.begin(), ins.end());
            } else if (in.op == OpConstantComposite) {
                ins[1] = mapped(ins[1]);
                ins[2] = mapped(rid);
                for (uint32_t k = 3; k < in.wc; ++k) ins[k] = mapped(ins[k]);
                new_globals_.insert(new_globals_.end(), ins.begin(), ins.end());
            } else if (in.op == OpVariable) {
                if (x[3] != kScPrivate) return "kiln_solid_dispatch reaches a non-Private global variable";
                ins[1] = mapped(ins[1]);
                ins[2] = mapped(rid);
                if (in.wc == 5) ins[4] = mapped(ins[4]);
                privates_.push_back(ins[2]);
                new_globals_.insert(new_globals_.end(), ins.begin(), ins.end());
            } else {
                return "unexpected global opcode " + std::to_string(in.op) + " in solid surface module";
            }
        }

        // 2. Emit reached solid module functions with FunctionControl = 0 (strip DontInline to eliminate GPU call-stack spills!)
        Words fns;
        const auto map_id = [&](uint32_t sid) { return mapped(sid); };
        for (size_t fi = 0; fi < s_.funcs.size(); ++fi) {
            if (!reach_[fi]) continue;
            const RawFunc& fn = s_.funcs[fi];
            fns.insert(fns.end(), {5u << 16 | OpFunction, mapped(fn.ret), mapped(fn.id), 0u /* None: allow inlining */, mapped(fn.type)});
            for (size_t pi : fn.params) {
                const uint32_t* p = s_.at(pi);
                fns.insert(fns.end(), {3u << 16 | OpFunctionParameter, mapped(p[1]), mapped(p[2])});
            }
            for (const RawBlock& b : fn.blocks) {
                fns.insert(fns.end(), {2u << 16 | OpLabel, mapped(b.label)});
                for (size_t i = b.body_begin; i < b.body_end; ++i) {
                    const uint32_t op = s_.insts[i].op;
                    if (op == OpLine || op == OpNoLine) continue;
                    Words ins(s_.at(i), s_.at(i) + s_.insts[i].wc);
                    if (!remap_solid_body_inst(op, ins, map_id))
                        return "unsupported instruction opcode " + std::to_string(op) + " in solid surface module";
                    fns.insert(fns.end(), ins.begin(), ins.end());
                }
            }
            fns.push_back(1u << 16 | OpFunctionEnd);
        }

        // 3. New types & constants needed by the graft site in fs_main
        const uint32_t iv3 = ensure_type(OpTypeVector, {i32_, 3});
        const uint32_t ptr_u_f32 = ensure_type(OpTypePointer, {kScUniform, f32_});
        const uint32_t ptr_u_uv3 = ensure_type(OpTypePointer, {kScUniform, uv3_});
        const uint32_t c_tag_mask = ensure_const(u32_, kSolidTagMask);
        const uint32_t c_tag_shift = ensure_const(u32_, kSolidTagShift);
        const uint32_t c_u0 = ensure_const(u32_, 0u);
        const uint32_t c_i0 = ensure_const(i32_, 0u);
        const uint32_t c_time_m = ensure_const(i32_, time_member_);
        const uint32_t c_cam_m = ensure_const(i32_, cam_member_);
        const uint32_t c_cam_scale = ensure_fconst(1.0f / 131072.0f);
        const uint32_t c_f1 = ensure_fconst(1.0f);
        const uint32_t c_fm1 = ensure_fconst(-1.0f);

        // 13 Function-scope variables at entry block for kiln_solid_dispatch parameters
        uint32_t pvars[13] = {};
        Words entry_vars;
        for (int k = 0; k < 13; ++k) {
            pvars[k] = fresh();
            entry_vars.insert(entry_vars.end(), {4u << 16 | OpVariable, mapped(dispatch_params_[k]), pvars[k], kScFunction});
        }

        // 4. Build the graft branch + hook call + merge block with 7 OpPhis
        const uint32_t hook_label = fresh(), merge_label = fresh();
        uint32_t phi_ids[7] = {};
        for (int k = 0; k < 7; ++k) phi_ids[k] = fresh();

        Words graft;
        const uint32_t tag_bits = fresh(), has_tag = fresh();
        graft.insert(graft.end(), {5u << 16 | OpBitwiseAnd, u32_, tag_bits, v_mat_flags_, c_tag_mask});
        graft.insert(graft.end(), {5u << 16 | OpINotEqual, bool_t_, has_tag, tag_bits, c_u0});
        graft.insert(graft.end(), {3u << 16 | OpSelectionMerge, merge_label, 2u /* DontFlatten */});
        graft.insert(graft.end(), {4u << 16 | OpBranchConditional, has_tag, hook_label, merge_label});
        graft.insert(graft.end(), {2u << 16 | OpLabel, hook_label});

        const uint32_t tag_val = fresh();
        graft.insert(graft.end(), {5u << 16 | OpShiftRightLogical, u32_, tag_val, tag_bits, c_tag_shift});

        // time & worldPosition
        const uint32_t p_time = fresh(), v_time = fresh();
        graft.insert(graft.end(), {5u << 16 | OpAccessChain, ptr_u_f32, p_time, const_var_, c_time_m});
        graft.insert(graft.end(), {4u << 16 | OpLoad, f32_, v_time, p_time});

        const uint32_t p_cam = fresh(), cam_u3 = fresh(), cam_i3 = fresh(), cam_f3 = fresh(), cam_m = fresh(), world_pos = fresh();
        graft.insert(graft.end(), {6u << 16 | OpAccessChain, ptr_u_uv3, p_cam, const_var_, c_cam_m, c_i0});
        graft.insert(graft.end(), {4u << 16 | OpLoad, uv3_, cam_u3, p_cam});
        graft.insert(graft.end(), {4u << 16 | OpBitcast, iv3, cam_i3, cam_u3});
        graft.insert(graft.end(), {4u << 16 | OpConvertSToF, v3_, cam_f3, cam_i3});
        graft.insert(graft.end(), {5u << 16 | OpVectorTimesScalar, v3_, cam_m, cam_f3, c_cam_scale});
        graft.insert(graft.end(), {5u << 16 | OpFAdd, v3_, world_pos, v_cam_rel_, cam_m});

        // viewDirection, footprints, modelPos, coverage, frontFacing
        const uint32_t neg_cam = fresh(), view_dir = fresh(), uv_fw = fresh(), cam_fw = fresh(), world_fw = fresh();
        const uint32_t model_pos = fresh(), model_fw_v = fresh(), model_fw = fresh(), cov = fresh(), ff_sign = fresh();
        graft.insert(graft.end(), {4u << 16 | OpFNegate, v3_, neg_cam, v_cam_rel_});
        graft.insert(graft.end(), {6u << 16 | OpExtInst, v3_, view_dir, f_.glsl, kGlslNormalize, neg_cam});
        graft.insert(graft.end(), {4u << 16 | OpFwidth, v2_, uv_fw, v_uv_});
        graft.insert(graft.end(), {4u << 16 | OpFwidth, v3_, cam_fw, v_cam_rel_});
        graft.insert(graft.end(), {6u << 16 | OpExtInst, f32_, world_fw, f_.glsl, kGlslLength, cam_fw});
        graft.insert(graft.end(), {8u << 16 | OpVectorShuffle, v3_, model_pos, v_bindpos_, v_bindpos_, 0u, 1u, 2u});
        graft.insert(graft.end(), {4u << 16 | OpFwidth, v3_, model_fw_v, model_pos});
        graft.insert(graft.end(), {6u << 16 | OpExtInst, f32_, model_fw, f_.glsl, kGlslLength, model_fw_v});
        graft.insert(graft.end(), {5u << 16 | OpCompositeExtract, f32_, cov, v_albedo0_, 3u});
        graft.insert(graft.end(), {6u << 16 | OpSelect, f32_, ff_sign, v_ff_, c_f1, c_fm1});

        auto pack_v3_f1 = [&](uint32_t v3id, uint32_t f1id) -> uint32_t {
            const uint32_t c0 = fresh(), c1 = fresh(), c2 = fresh(), res = fresh();
            graft.insert(graft.end(), {5u << 16 | OpCompositeExtract, f32_, c0, v3id, 0u});
            graft.insert(graft.end(), {5u << 16 | OpCompositeExtract, f32_, c1, v3id, 1u});
            graft.insert(graft.end(), {5u << 16 | OpCompositeExtract, f32_, c2, v3id, 2u});
            graft.insert(graft.end(), {7u << 16 | OpCompositeConstruct, v4_, res, c0, c1, c2, f1id});
            return res;
        };
        auto pack_v2_v2 = [&](uint32_t a, uint32_t b) -> uint32_t {
            const uint32_t a0 = fresh(), a1 = fresh(), b0 = fresh(), b1 = fresh(), res = fresh();
            graft.insert(graft.end(), {5u << 16 | OpCompositeExtract, f32_, a0, a, 0u});
            graft.insert(graft.end(), {5u << 16 | OpCompositeExtract, f32_, a1, a, 1u});
            graft.insert(graft.end(), {5u << 16 | OpCompositeExtract, f32_, b0, b, 0u});
            graft.insert(graft.end(), {5u << 16 | OpCompositeExtract, f32_, b1, b, 1u});
            graft.insert(graft.end(), {7u << 16 | OpCompositeConstruct, v4_, res, a0, a1, b0, b1});
            return res;
        };

        const uint32_t p0 = pack_v2_v2(v_uv_, uv_fw);
        const uint32_t p1 = pack_v3_f1(world_pos, world_fw);
        const uint32_t p2 = pack_v3_f1(model_pos, model_fw);
        const uint32_t p3 = pack_v3_f1(view_dir, v_time);
        const uint32_t p4 = pack_v3_f1(v_vertex_n_, v_exposure_);
        const uint32_t p5 = pack_v3_f1(v_tangent_, cov);
        const uint32_t p6 = pack_v3_f1(v_bitangent_, ff_sign);
        const uint32_t p7 = v_vcol_;
        const uint32_t s0 = pack_v3_f1(orig_vals_[0], orig_vals_[1]);  // (albedo, ao)
        const uint32_t s1 = pack_v3_f1(orig_vals_[2], orig_vals_[3]);  // (normal, roughness)
        const uint32_t s2 = pack_v3_f1(orig_vals_[4], orig_vals_[5]);  // (emissive, metallic)
        const uint32_t s3 = orig_vals_[6];                             // reflectance

        const uint32_t arg_vals[13] = {tag_val, p0, p1, p2, p3, p4, p5, p6, p7, s0, s1, s2, s3};
        for (int k = 0; k < 13; ++k) graft.insert(graft.end(), {3u << 16 | OpStore, pvars[k], arg_vals[k]});

        const uint32_t call_res = fresh();
        const uint32_t void_t = mapped(s_.funcs[s_.func_by_id.at(dispatch_id_)].ret);
        graft.push_back(static_cast<uint32_t>(4 + 13) << 16 | OpFunctionCall);
        graft.insert(graft.end(), {void_t, call_res, mapped(dispatch_id_)});
        for (int k = 0; k < 13; ++k) graft.push_back(pvars[k]);

        const uint32_t os0 = fresh(), os1 = fresh(), os2 = fresh(), os3 = fresh();
        graft.insert(graft.end(), {4u << 16 | OpLoad, v4_, os0, pvars[9]});
        graft.insert(graft.end(), {4u << 16 | OpLoad, v4_, os1, pvars[10]});
        graft.insert(graft.end(), {4u << 16 | OpLoad, v4_, os2, pvars[11]});
        graft.insert(graft.end(), {4u << 16 | OpLoad, f32_, os3, pvars[12]});

        const uint32_t new_vals[7] = {fresh(), fresh(), fresh(), fresh(), fresh(), fresh(), os3};
        graft.insert(graft.end(), {8u << 16 | OpVectorShuffle, v3_, new_vals[0], os0, os0, 0u, 1u, 2u});
        graft.insert(graft.end(), {5u << 16 | OpCompositeExtract, f32_, new_vals[1], os0, 3u});
        graft.insert(graft.end(), {8u << 16 | OpVectorShuffle, v3_, new_vals[2], os1, os1, 0u, 1u, 2u});
        graft.insert(graft.end(), {5u << 16 | OpCompositeExtract, f32_, new_vals[3], os1, 3u});
        graft.insert(graft.end(), {8u << 16 | OpVectorShuffle, v3_, new_vals[4], os2, os2, 0u, 1u, 2u});
        graft.insert(graft.end(), {5u << 16 | OpCompositeExtract, f32_, new_vals[5], os2, 3u});
        graft.insert(graft.end(), {2u << 16 | OpBranch, merge_label});

        // Merge block + 7 OpPhis
        graft.insert(graft.end(), {2u << 16 | OpLabel, merge_label});
        const uint32_t val_types[7] = {v3_, f32_, v3_, f32_, v3_, f32_, f32_};
        for (int k = 0; k < 7; ++k)
            graft.insert(graft.end(), {7u << 16 | OpPhi, val_types[k], phi_ids[k], orig_vals_[k], site_label_, new_vals[k], hook_label});

        // 5. Assemble the full output module
        std::unordered_map<uint32_t, uint32_t> repl;
        for (int k = 0; k < 7; ++k) repl[orig_vals_[k]] = phi_ids[k];

        Words o(f_.w, f_.w + 5);
        size_t first_global = f_.insts.size();
        for (size_t i = 0; i < f_.insts.size(); ++i) {
            const RawInst& in = f_.insts[i];
            if (in.op == OpEntryPoint) {
                Words ep(f_.at(i), f_.at(i) + in.wc);
                ep.insert(ep.end(), privates_.begin(), privates_.end());
                ep[0] = static_cast<uint32_t>(ep.size()) << 16 | OpEntryPoint;
                o.insert(o.end(), ep.begin(), ep.end());
            } else if (is_head_op(in.op)) {
                o.insert(o.end(), f_.at(i), f_.at(i) + in.wc);
            } else {
                first_global = i;
                break;
            }
        }
        // Carry over NoContraction decorations for remapped solid module IDs
        for (size_t ai : s_.annotations) {
            const RawInst& an = s_.insts[ai];
            const uint32_t* x = s_.at(ai);
            if (an.op == OpDecorate && an.wc == 3 && x[2] == kDecNoContraction && smap_.count(x[1]))
                o.insert(o.end(), {3u << 16 | OpDecorate, smap_.at(x[1]), kDecNoContraction});
        }
        // Game globals, then new globals
        const size_t fn_start = fn_->def_inst;
        for (size_t i = first_global; i < fn_start; ++i)
            o.insert(o.end(), f_.at(i), f_.at(i) + f_.insts[i].wc);
        o.insert(o.end(), new_globals_.begin(), new_globals_.end());

        // fs_main with entry vars, graft block, and rewritten post-site uses
        for (size_t i = fn_start; i <= fn_->end_inst; ++i) {
            const RawInst& in = f_.insts[i];
            if (i == insert_inst_idx_) o.insert(o.end(), graft.begin(), graft.end());
            Words ins(f_.at(i), f_.at(i) + in.wc);
            if (i >= insert_inst_idx_) {
                kui::spirv::for_each_ssa_use_slot(in.op, in.wc, [&](uint32_t k) {
                    const auto it = repl.find(ins[k]);
                    if (it != repl.end()) ins[k] = it->second;
                });
                if (in.op == OpPhi) {
                    for (uint32_t k = 4; k < in.wc; k += 2)
                        if (ins[k] == site_label_) ins[k] = merge_label;
                }
            }
            o.insert(o.end(), ins.begin(), ins.end());
            if (i == fn_->blocks[0].label_inst) o.insert(o.end(), entry_vars.begin(), entry_vars.end());
        }
        // Append remapped solid module functions
        o.insert(o.end(), fns.begin(), fns.end());
        o[3] = next_;

        if (next_ > kMaxSurfaceIdBound) return "grafted G-buffer shader exceeds SPIR-V id bound (" + std::to_string(next_) + ")";
        if ((o.size() - f_.n) * 4 > kMaxSurfaceModuleBytes)
            return "grafted G-buffer shader would add more than " + std::to_string(kMaxSurfaceModuleBytes) + " bytes";
        *out = std::move(o);
        return "";
    }

    static std::string hex8(uint32_t v) {
        char b[16];
        std::snprintf(b, sizeof b, "%08x", v);
        return b;
    }
};

}  // namespace

SolidGraftInfo graft_solid_surface(const uint32_t* fs, size_t fs_words, const uint8_t* solid, size_t solid_size, std::vector<uint32_t>* out) {
    SolidGraftInfo info;
    out->clear();
    try {
        RawModule f;
        if (std::string why = f.parse(fs, fs_words); !why.empty()) {
            info.why = why;
            return info;
        }
        if (!solid || solid_size < 20 || solid_size % 4 || solid_size > kMaxSurfaceModuleBytes) {
            RawModule empty;
            SolidGrafter probe(f, empty);
            Words ignored;
            info = probe.run(&ignored);
            if (info.verdict != SolidGraft::not_gbuffer) info = SolidGraftInfo{SolidGraft::refused, "no solid surface module to graft"};
            return info;
        }
        Words sw(solid_size / 4);
        std::memcpy(sw.data(), solid, solid_size);
        RawModule s;
        if (std::string why = s.parse(sw.data(), sw.size()); !why.empty()) {
            SolidGrafter probe(f, s);
            Words ignored;
            info = probe.run(&ignored);
            if (info.verdict != SolidGraft::not_gbuffer) info = SolidGraftInfo{SolidGraft::refused, "Kiln's solid surface module doesn't parse (" + why + ")"};
            return info;
        }
        SolidGrafter g(f, s);
        return g.run(out);
    } catch (const std::bad_alloc&) {
        throw;
    } catch (const std::exception& e) {
        out->clear();
        return SolidGraftInfo{SolidGraft::refused, std::string("the solid graft failed (") + e.what() + ")"};
    }
}

}  // namespace kvb
