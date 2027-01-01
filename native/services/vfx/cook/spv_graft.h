// SPDX-License-Identifier: MIT
// gate: exempt offline cook (the words of a SPIR-V module handed in, never game memory)
// What the grafts of Kiln's linked solid modules into the game's shaders share (solid_graft.cpp: kiln_solid_dispatch into Model_GBuffer,
// cut_graft.cpp: kiln_cut_dispatch into the depth and the shadow pass): a raw SPIR-V reader for shaders with the game's full instruction set, the copy of a module's functions under new ids next
// to the game's, and the bodies of its picture reads (kiln_picture, docs/re/shader-cut-and-pictures.md 5).
#pragma once
#include <algorithm>
#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "vfxcook.h"

namespace kvb {
namespace {

using Words = std::vector<uint32_t>;

constexpr uint32_t kMagic = 0x07230203u;
constexpr uint32_t kMinVersion = 0x00010400u, kMaxVersion = 0x00010600u;
constexpr size_t kMaxGameWords = size_t{1} << 22;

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
    OpImageSampleImplicitLod = 87, OpImageSampleExplicitLod = 88, OpConvertFToU = 109, OpConvertSToF = 111, OpConvertUToF = 112, OpBitcast = 124, OpFNegate = 127,
    OpIAdd = 128, OpFAdd = 129, OpFMul = 133, OpFDiv = 136,
    OpVectorTimesScalar = 142, OpDot = 148, OpSelect = 169, OpIEqual = 170, OpINotEqual = 171, OpShiftRightLogical = 194, OpBitwiseAnd = 199,
    OpDPdx = 207, OpDPdy = 208, OpFwidth = 209, OpPhi = 245, OpLoopMerge = 246, OpSelectionMerge = 247, OpLabel = 248, OpBranch = 249, OpBranchConditional = 250,
    OpSwitch = 251, OpKill = 252, OpReturn = 253, OpReturnValue = 254, OpUnreachable = 255, OpNoLine = 317, OpModuleProcessed = 330,
    OpExecutionModeId = 331, OpDecorateId = 332, OpCopyLogical = 400, OpTerminateInvocation = 4416, OpDecorateString = 5632,
    OpMemberDecorateString = 5633,
};
// Storage classes & decorations & GLSL.std.450 opcodes
constexpr uint32_t kScUniformConstant = 0, kScInput = 1, kScUniform = 2, kScOutput = 3, kScPrivate = 6, kScFunction = 7, kScStorageBuffer = 12;
constexpr uint32_t kVertex = 0, kFragment = 4, kMesh = 5365;
constexpr uint32_t kDecBlock = 2, kDecArrayStride = 6, kDecBuiltIn = 11, kDecFlat = 14, kDecLocation = 30, kDecBinding = 33, kDecSet = 34, kDecOffset = 35, kDecNoContraction = 42,
                   kDecNonUniform = 5300;
constexpr uint32_t kBuiltInFrontFacing = 17;
constexpr uint32_t kGlslLog2 = 30, kGlslUMin = 38, kGlslFClamp = 43, kGlslNClamp = 81;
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

// One of Kiln's linked modules (f: `s_`) on its way into one of the game's shaders (`f_`). A graft matches the game's shader and hands over
// where; this copies what the module's entry function reaches.
class ModuleGrafter {
protected:
    ModuleGrafter(const RawModule& fs, const RawModule& sm, const char* module_name, const char* dispatch_name)
        : f_(fs), s_(sm), module_name_(module_name), dispatch_name_(dispatch_name) {}

    const RawModule& f_;
    const RawModule& s_;
    const char *module_name_, *dispatch_name_;  // in messages
    // the game shader's own types
    uint32_t f32_ = 0, i32_ = 0, u32_ = 0, bool_t_ = 0, v2_ = 0, v3_ = 0, v4_ = 0, uv3_ = 0, uv4_ = 0;
    std::vector<uint8_t> reach_;  // the module's functions that come along

    void find_types() {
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
    }

    // Whether every way from the start of the game's function to instruction `before`, in block `to`, passes the instruction that makes `id`.
    bool on_every_way(const RawFunc& fn, uint32_t id, size_t to, size_t before) const {
        const auto it = f_.def_inst.find(id);
        if (it == f_.def_inst.end() || it->second < fn.blocks[0].body_begin || it->second >= before) return false;
        size_t from = 0;
        while (from < fn.blocks.size() && it->second >= fn.blocks[from].body_end) ++from;
        if (from == 0 || from == to) return true;
        std::unordered_map<uint32_t, size_t> by_label;
        for (size_t bi = 0; bi < fn.blocks.size(); ++bi) by_label[fn.blocks[bi].label] = bi;
        std::vector<uint8_t> seen(fn.blocks.size(), 0);
        std::vector<size_t> todo{0};
        seen[0] = seen[from] = 1;  // around `from`
        while (!todo.empty()) {
            const RawBlock& b = fn.blocks[todo.back()];
            todo.pop_back();
            if (b.body_end == b.body_begin) return false;
            const RawInst& t = f_.insts[b.body_end - 1];
            const uint32_t* x = f_.at(b.body_end - 1);
            const auto go = [&](uint32_t label) {
                const auto next = by_label.find(label);
                if (next != by_label.end() && !seen[next->second]) seen[next->second] = 1, todo.push_back(next->second);
            };
            if (t.op == OpBranch) go(x[1]);
            else if (t.op == OpBranchConditional) go(x[2]), go(x[3]);
            else if (t.op == OpSwitch)
                for (uint32_t k = 2; k < t.wc; k += 2) go(x[k]);  // the default, then every label after its 32-bit literal
        }
        return !seen[to];
    }

    // ---- what the grafted shader gets besides the game's own words
    uint32_t next_ = 0;
    std::unordered_map<uint32_t, uint32_t> smap_;
    std::map<std::string, uint32_t> type_table_;
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> const_table_;
    std::vector<uint32_t> privates_, interface_;  // the entry names both: the module's memory, and what of the game's a graft reads anew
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
    uint32_t ensure_null(uint32_t ty) {
        const auto it = nulls_.find(ty);
        if (it != nulls_.end()) return it->second;
        const uint32_t id = fresh();
        new_globals_.insert(new_globals_.end(), {3u << 16 | OpConstantNull, ty, id});
        nulls_[ty] = id;
        return id;
    }
    std::map<uint32_t, uint32_t> nulls_;
    Words new_decorations_;

    // The module's entry function, by name, and whether the game's shader can take the module at all.
    std::string find_dispatch(uint32_t* id) const {
        if (s_.version > f_.version) return std::string(module_name_) + " is a newer SPIR-V than the game shader";
        for (size_t ci : s_.caps) {
            const uint32_t cap = s_.at(ci)[1];
            if (std::none_of(f_.caps.begin(), f_.caps.end(), [&](size_t fci) { return f_.at(fci)[1] == cap; }))
                return std::string(module_name_) + " needs capability " + std::to_string(cap) + ", which the game shader lacks";
        }
        for (const RawFunc& fn : s_.funcs) {
            const auto it = s_.names.find(fn.id);
            if (it == s_.names.end() || it->second.rfind(std::string(dispatch_name_) + "(", 0) != 0) continue;
            if (*id) return std::string("two ") + dispatch_name_ + " in " + module_name_ + " (Kiln's bug)";
            *id = fn.id;
        }
        return *id ? "" : std::string("no ") + dispatch_name_ + " in " + module_name_ + " (Kiln's bug)";
    }

    // Which functions the module's function `root` reaches.
    std::string reach_from(uint32_t root) {
        reach_.assign(s_.funcs.size(), 0);
        std::vector<size_t> todo{s_.func_by_id.at(root)};
        while (!todo.empty()) {
            const size_t fi = todo.back();
            todo.pop_back();
            if (reach_[fi]) continue;
            reach_[fi] = 1;
            for (const RawBlock& b : s_.funcs[fi].blocks)
                for (size_t i = b.body_begin; i < b.body_end; ++i)
                    if (s_.insts[i].op == OpFunctionCall && s_.insts[i].wc >= 4) {
                        const auto it = s_.func_by_id.find(s_.at(i)[3]);
                        if (it == s_.func_by_id.end()) return std::string("call to missing function in ") + module_name_;
                        todo.push_back(it->second);
                    }
        }
        return "";
    }

    // The game shader's undecorated types and scalar constants, so that ensure_* finds them.
    void index_game() {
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
    }

    // The reached functions into `fns` and what they name into new_globals_, under new ids.
    std::string copy_module(Words* fns) {
        index_game();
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
            if (reads_pictures(fi)) continue;  // Kiln writes that body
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
                return std::string(dispatch_name_) + " references unsupported global id " + std::to_string(id);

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
                if (x[3] != kScPrivate) return std::string(dispatch_name_) + " reaches a non-Private global variable";
                ins[1] = mapped(ins[1]);
                ins[2] = mapped(rid);
                if (in.wc == 5) ins[4] = mapped(ins[4]);
                privates_.push_back(ins[2]);
                new_globals_.insert(new_globals_.end(), ins.begin(), ins.end());
            } else {
                return "unexpected global opcode " + std::to_string(in.op) + " in " + module_name_;
            }
        }

        // 2. Emit reached solid module functions with FunctionControl = 0 (strip DontInline to eliminate GPU call-stack spills!)
        const auto map_id = [&](uint32_t sid) { return mapped(sid); };
        for (size_t fi = 0; fi < s_.funcs.size(); ++fi) {
            if (!reach_[fi]) continue;
            const RawFunc& fn = s_.funcs[fi];
            fns->insert(fns->end(), {5u << 16 | OpFunction, mapped(fn.ret), mapped(fn.id), 0u /* None: allow inlining */, mapped(fn.type)});
            for (size_t pi : fn.params) {
                const uint32_t* p = s_.at(pi);
                fns->insert(fns->end(), {3u << 16 | OpFunctionParameter, mapped(p[1]), mapped(p[2])});
            }
            if (reads_pictures(fi)) {
                picture_body(fn, fns);
                continue;
            }
            for (const RawBlock& b : fn.blocks) {
                fns->insert(fns->end(), {2u << 16 | OpLabel, mapped(b.label)});
                for (size_t i = b.body_begin; i < b.body_end; ++i) {
                    const uint32_t op = s_.insts[i].op;
                    if (op == OpLine || op == OpNoLine) continue;
                    Words ins(s_.at(i), s_.at(i) + s_.insts[i].wc);
                    if (!remap_solid_body_inst(op, ins, map_id))
                        return "unsupported instruction opcode " + std::to_string(op) + " in " + module_name_;
                    fns->insert(fns->end(), ins.begin(), ins.end());
                }
            }
            fns->push_back(1u << 16 | OpFunctionEnd);
        }
        return "";
    }

    // The grafted shader up to its first function: the game's own words with the entry naming what is new, then the new decorations and globals.
    Words head_and_globals(size_t first_function) const {
        Words o(f_.w, f_.w + 5);
        size_t first_global = f_.insts.size();
        for (size_t i = 0; i < f_.insts.size(); ++i) {
            const RawInst& in = f_.insts[i];
            if (in.op == OpEntryPoint) {
                Words ep(f_.at(i), f_.at(i) + in.wc);
                ep.insert(ep.end(), privates_.begin(), privates_.end());
                ep.insert(ep.end(), interface_.begin(), interface_.end());
                ep[0] = static_cast<uint32_t>(ep.size()) << 16 | OpEntryPoint;
                o.insert(o.end(), ep.begin(), ep.end());
            } else if (is_head_op(in.op)) {
                o.insert(o.end(), f_.at(i), f_.at(i) + in.wc);
            } else {
                first_global = i;
                break;
            }
        }
        // The module's NoContraction marks go along
        for (size_t ai : s_.annotations) {
            const RawInst& an = s_.insts[ai];
            const uint32_t* x = s_.at(ai);
            if (an.op == OpDecorate && an.wc == 3 && x[2] == kDecNoContraction && smap_.count(x[1]))
                o.insert(o.end(), {3u << 16 | OpDecorate, smap_.at(x[1]), kDecNoContraction});
        }
        o.insert(o.end(), new_decorations_.begin(), new_decorations_.end());
        for (size_t i = first_global; i < first_function; ++i) o.insert(o.end(), f_.at(i), f_.at(i) + f_.insts[i].wc);
        o.insert(o.end(), new_globals_.begin(), new_globals_.end());
        return o;
    }

    // ---- the material's own pictures (kiln_solid.hlsl, since 1.1.1) ----------------------------------------------------------------------
    // A record of one layer has the second layer's four map places free, and the list its maps ask for their size with: the cook puts a
    // material's "pictures" there (material.cpp). A read takes the rest from the game's shader: the table of every texture, the sampler the
    // game reads layer 0's colour with, and how that shader asks for a size step.
    struct Pictures {
        std::string why = "not looked for";  // "": a read has all it takes
        uint32_t record = 0;                 // the record, loaded whole
        std::vector<uint32_t> handle[4], list, layers;  // the literals that take a word out of it: the four textures, the list, the layer word
        uint32_t image_t = 0, image_ptr = 0, images = 0;
        uint32_t sampler_t = 0, sampler_ptr = 0, samplers = 0, sampler_at = 0;
        uint32_t bias_ptr = 0, bias_block = 0, bias_at = 0;          // the size step's bias
        uint32_t wish_ptr = 0, wishes = 0, wishes_at = 0;            // the lists; 0: this shader asks for nothing
    } pictures_;
    std::vector<size_t> reads_;  // the module's reached kiln_picture functions
    uint32_t handles_var_ = 0, list_var_ = 0;

    uint32_t private_var(uint32_t* var, uint32_t type) {
        if (*var) return *var;
        const uint32_t ptr = ensure_type(OpTypePointer, {kScPrivate, type});
        *var = fresh();
        new_globals_.insert(new_globals_.end(), {4u << 16 | OpVariable, ptr, *var, kScPrivate});
        privates_.push_back(*var);
        return *var;
    }
    uint32_t handles_var() { return private_var(&handles_var_, ensure_type(OpTypeVector, {u32_, 4})); }
    uint32_t list_var() { return private_var(&list_var_, u32_); }

    bool reads_pictures(size_t fi) const { return pictures_.why.empty() && std::find(reads_.begin(), reads_.end(), fi) != reads_.end(); }

    // The reached functions that are picture reads, held to the signature the linker checked the mods' calls against.
    std::string find_reads() {
        for (size_t fi = 0; fi < s_.funcs.size(); ++fi) {
            const auto name = s_.names.find(s_.funcs[fi].id);
            if (!reach_[fi] || name == s_.names.end() || name->second.rfind("kiln_picture(", 0) != 0) continue;
            const RawInst* ft = s_.def(s_.funcs[fi].type);
            bool ok = ft && ft->op == OpTypeFunction && (ft->wc == 5 || ft->wc == 6) && s_.is_vec(s_.w[ft->off + 2], 4, &RawModule::is_f32) &&
                      s_.is_u32(s_.pointee(s_.w[ft->off + 3], kScFunction));
            for (uint32_t k = 4; ok && k < ft->wc; ++k) ok = s_.is_vec(s_.pointee(s_.w[ft->off + k], kScFunction), 2, &RawModule::is_f32);
            if (!ok || s_.funcs[fi].params.size() != ft->wc - 3) return "kiln_picture has another signature (Kiln's bug)";
            reads_.push_back(fi);
        }
        return "";
    }

    // The literals that take the uint at `offset` out of the game's record: the member there, its `element` where it is a pair, and on through
    // structs around a single uint. Empty: the record has no such word.
    std::vector<uint32_t> record_path(uint32_t layout, uint32_t offset, uint32_t element) const {
        const RawInst* s = f_.def(layout);
        if (!s || s->op != OpTypeStruct) return {};
        for (uint32_t m = 0; m + 2 < s->wc; ++m) {
            if (f_.member_decoration(layout, m, kDecOffset) != offset) continue;
            std::vector<uint32_t> path{m};
            uint32_t t = f_.w[s->off + 2 + m];
            bool pair = element == 0;
            for (int depth = 0; depth < 4; ++depth) {
                if (f_.is_u32(t)) return pair ? path : std::vector<uint32_t>{};
                const RawInst* d = f_.def(t);
                uint32_t n = 0;
                if (d && d->op == OpTypeArray && d->wc == 4 && f_.decoration(t, kDecArrayStride) == 4 && f_.const_u32(f_.w[d->off + 3], &n) && element < n) {
                    path.push_back(element);
                    pair = true;
                } else if (d && d->op == OpTypeStruct && d->wc == 3) {
                    path.push_back(0);
                } else {
                    return {};
                }
                t = f_.w[d->off + 2];
            }
            return {};
        }
        return {};
    }
    // The same literals for a value the game's shader has taken out of `record` itself, step by step. Empty: it comes from somewhere else.
    std::vector<uint32_t> taken_from(uint32_t record, uint32_t id) const {
        std::vector<uint32_t> path;
        for (int depth = 0; depth < 8 && id != record; ++depth) {
            const RawInst* d = f_.def(id);
            if (!d || d->op != OpCompositeExtract || d->wc < 5) return {};
            path.insert(path.begin(), f_.w + d->off + 4, f_.w + d->off + d->wc);
            id = f_.w[d->off + 3];
        }
        return id == record ? path : std::vector<uint32_t>{};
    }
    // An OpLoad through an OpAccessChain of `wc` words: the chain. nullptr: the value is made another way.
    const uint32_t* loaded_through(uint32_t id, uint32_t wc) const {
        const RawInst* ld = f_.def(id);
        const RawInst* ac = ld && ld->op == OpLoad && ld->wc >= 4 ? f_.def(f_.w[ld->off + 3]) : nullptr;
        return ac && (ac->op == OpAccessChain || ac->op == OpInBoundsAccessChain) && ac->wc == wc ? f_.w + ac->off : nullptr;
    }

    // Finds all that in the game's shader. `record`: the value it loads the material's record into, `layout`: the buffer's own struct (with the
    // offsets), `sampled`: the OpSampledImage of its read of layer 0's colour, `asks`: whether this shader asks for size steps at all.
    // What doesn't match goes into pictures_.why, and the reads stay as they are: they read 0.
    void match_pictures(uint32_t record, uint32_t layout, uint32_t sampled, bool asks) {
        Pictures p;
        p.why = find_pictures(record, layout, sampled, asks, &p);
        pictures_ = p;
    }
    std::string find_pictures(uint32_t record, uint32_t layout, uint32_t sampled, bool asks, Pictures* p) const {
        for (const uint32_t cap : {5301u /* ShaderNonUniform */, 5307u /* SampledImageArrayNonUniformIndexing */})
            if (std::none_of(f_.caps.begin(), f_.caps.end(), [&](size_t ci) { return f_.at(ci)[1] == cap; }))
                return "the game's shader doesn't choose textures per pixel any more";
        p->record = record;
        constexpr uint32_t kPlaces[4] = {kPbrAlbedoMap, kPbrNormalMap, kPbrEmissiveMap, kPbrParamsMap};
        for (int k = 0; k < 4; ++k) p->handle[k] = record_path(layout, kPlaces[k], 1);
        p->list = record_path(layout, kPbrLayerFeedback, 1);
        p->layers = record_path(layout, kPbrLayerParameters, 0);
        if (p->list.empty() || p->layers.empty() || std::any_of(p->handle, p->handle + 4, [](const auto& h) { return h.empty(); }))
            return "the material's record has no second layer where it was";

        const RawInst* si = f_.def(sampled);
        if (!si || si->op != OpSampledImage || si->wc != 5) return "layer 0's colour isn't read as it was";
        const uint32_t *image = loaded_through(f_.w[si->off + 3], 5), *sampler = loaded_through(f_.w[si->off + 4], 5);
        if (!image || !sampler) return "layer 0's colour isn't read as it was";
        p->image_ptr = image[1];
        p->image_t = f_.pointee(image[1], kScUniformConstant);
        p->images = image[3];
        p->sampler_ptr = sampler[1];
        p->sampler_t = f_.pointee(sampler[1], kScUniformConstant);
        p->samplers = sampler[3];
        p->sampler_at = sampler[4];
        const RawInst *it = f_.def(p->image_t), *st = f_.def(p->sampler_t), *at = f_.def(p->sampler_at);
        if (!it || it->op != OpTypeImage || it->wc < 9 || !f_.is_f32(f_.w[it->off + 2]) || f_.w[it->off + 3] != 1 /* 2D */ || f_.w[it->off + 5] || f_.w[it->off + 6] ||
            f_.w[it->off + 7] != 1 /* sampled */ || !st || st->op != OpTypeSampler || !at || at->op != OpConstant)
            return "layer 0's colour isn't read as it was";
        if (!asks) return "";

        // OpStore wishes[list 0 + uint(clamp(0.5 * log2(|duv/dx|^2) + bias, 0, 15))] ~0, for layer 0's list
        const std::vector<uint32_t> list0 = record_path(layout, kPbrLayerFeedback, 0);
        for (const RawInst& in : f_.insts) {
            const uint32_t* x = f_.w + in.off;
            uint32_t all = 0;
            if (in.op != OpStore || in.wc != 3 || !f_.const_u32(x[2], &all) || all != UINT32_MAX) continue;
            const auto op_of = [&](uint32_t id, uint32_t op, uint32_t wc) -> const uint32_t* {
                const RawInst* d = f_.def(id);
                return d && d->op == op && d->wc == wc ? f_.w + d->off : nullptr;
            };
            const uint32_t* to = op_of(x[1], OpAccessChain, 6);
            const uint32_t* sum = to ? op_of(to[5], OpIAdd, 5) : nullptr;
            if (!sum || !f_.is_u32(f_.pointee(to[1], kScStorageBuffer)) || taken_from(record, sum[3]) != list0) continue;
            const uint32_t* step = op_of(sum[4], OpConvertFToU, 4);
            const uint32_t* held = step ? op_of(step[3], OpExtInst, 8) : nullptr;
            float lo = -1, hi = -1, half = 0;
            if (!held || held[3] != f_.glsl || held[4] != kGlslFClamp || !f_.const_f32(held[6], &lo) || !f_.const_f32(held[7], &hi) || lo != 0 || hi != 15) continue;
            const uint32_t* biased = op_of(held[5], OpFAdd, 5);
            const uint32_t* halved = biased ? op_of(biased[3], OpFMul, 5) : nullptr;
            const uint32_t* log = halved && f_.const_f32(halved[3], &half) && half == 0.5f ? op_of(halved[4], OpExtInst, 6) : nullptr;
            const uint32_t* bias = log && log[3] == f_.glsl && log[4] == kGlslLog2 ? loaded_through(biased[4], 5) : nullptr;
            const RawInst *b_at = bias ? f_.def(bias[4]) : nullptr, *t_at = f_.def(to[4]);
            if (!b_at || b_at->op != OpConstant || !t_at || t_at->op != OpConstant || !f_.is_f32(f_.pointee(bias[1], kScUniform))) continue;
            if (p->wishes && (p->wishes != to[3] || p->bias_block != bias[3] || p->bias_at != bias[4])) return "the size of layer 0's pictures is asked for in two ways";
            p->wish_ptr = to[1];
            p->wishes = to[3];
            p->wishes_at = to[4];
            p->bias_ptr = bias[1];
            p->bias_block = bias[3];
            p->bias_at = bias[4];
        }
        return p->wishes ? "" : "the size of layer 0's pictures isn't asked for as it was";
    }

    // Where the module is about to be called: the record's picture words into two private variables the reads take them from. A material with a
    // second layer has that layer's own maps there: its hook reads 0.
    void hand_over_pictures(Words* to) {
        if (reads_.empty() || !pictures_.why.empty()) return;
        const uint32_t uv4 = ensure_type(OpTypeVector, {u32_, 4});
        const auto word = [&](const std::vector<uint32_t>& path) {
            const uint32_t id = fresh();
            to->insert(to->end(), {static_cast<uint32_t>(4 + path.size()) << 16 | OpCompositeExtract, u32_, id, pictures_.record});
            to->insert(to->end(), path.begin(), path.end());
            return id;
        };
        uint32_t h[4];
        for (int k = 0; k < 4; ++k) h[k] = word(pictures_.handle[k]);
        const uint32_t list = word(pictures_.list), layers = word(pictures_.layers), all = fresh(), one = fresh(), held = fresh();
        to->insert(to->end(), {7u << 16 | OpCompositeConstruct, uv4, all, h[0], h[1], h[2], h[3]});
        to->insert(to->end(), {5u << 16 | OpIEqual, bool_t_, one, layers, ensure_const(u32_, 0)});
        to->insert(to->end(), {6u << 16 | OpSelect, uv4, held, one, all, ensure_null(uv4)});
        to->insert(to->end(), {3u << 16 | OpStore, handles_var(), held, 3u << 16 | OpStore, list_var(), list});
    }

    // kiln_picture(slot, uv[, footprint]): 0 without a picture there, else its texel as the game reads layer 0's colour, with the size step asked
    // for. The slot may differ from pixel to pixel, so everything that depends on it is marked NonUniform.
    void picture_body(const RawFunc& fn, Words* out) {
        const Pictures& p = pictures_;
        const uint32_t ptr_u = ensure_type(OpTypePointer, {kScPrivate, u32_}), sampled_t = ensure_type(OpTypeSampledImage, {p.image_t});
        const uint32_t zero4 = ensure_null(v4_), f0 = ensure_fconst(0.0f), u0 = ensure_const(u32_, 0), u3 = ensure_const(u32_, 3);
        const auto put = [&](std::initializer_list<uint32_t> words) { out->insert(out->end(), words); };
        std::vector<uint32_t> args;
        const uint32_t first = fresh(), some = fresh(), end = fresh();
        put({2u << 16 | OpLabel, first});
        for (size_t k = 0; k < fn.params.size(); ++k) {
            args.push_back(fresh());
            put({4u << 16 | OpLoad, k ? v2_ : u32_, args[k], mapped(s_.at(fn.params[k])[2])});
        }
        const uint32_t uv = args[1], dx = fresh(), dy = fresh();
        if (args.size() == 3) {
            const uint32_t across = fresh(), down = fresh();
            put({5u << 16 | OpCompositeExtract, f32_, across, args[2], 0u});
            put({5u << 16 | OpCompositeExtract, f32_, down, args[2], 1u});
            put({5u << 16 | OpCompositeConstruct, v2_, dx, across, f0});
            put({5u << 16 | OpCompositeConstruct, v2_, dy, f0, down});
        } else {
            put({4u << 16 | OpDPdx, v2_, dx, uv});
            put({4u << 16 | OpDPdy, v2_, dy, uv});
        }
        const uint32_t slot = fresh(), at = fresh(), handle = fresh(), given = fresh();
        put({7u << 16 | OpExtInst, u32_, slot, f_.glsl, kGlslUMin, args[0], u3});
        put({5u << 16 | OpAccessChain, ptr_u, at, handles_var(), slot});
        put({4u << 16 | OpLoad, u32_, handle, at});
        put({5u << 16 | OpINotEqual, bool_t_, given, handle, u0});
        put({3u << 16 | OpSelectionMerge, end, 2u /* DontFlatten */});
        put({4u << 16 | OpBranchConditional, given, some, end});
        put({2u << 16 | OpLabel, some});
        const uint32_t ip = fresh(), image = fresh(), sp = fresh(), sampler = fresh(), both = fresh(), texel = fresh();
        put({5u << 16 | OpAccessChain, p.image_ptr, ip, p.images, handle});
        put({4u << 16 | OpLoad, p.image_t, image, ip});
        put({5u << 16 | OpAccessChain, p.sampler_ptr, sp, p.samplers, p.sampler_at});
        put({4u << 16 | OpLoad, p.sampler_t, sampler, sp});
        put({5u << 16 | OpSampledImage, sampled_t, both, image, sampler});
        put({8u << 16 | OpImageSampleExplicitLod, v4_, texel, both, uv, 4u /* Grad */, dx, dy});
        for (const uint32_t id : {handle, ip, image, both}) new_decorations_.insert(new_decorations_.end(), {3u << 16 | OpDecorate, id, kDecNonUniform});
        if (p.wishes) {
            // as fs_main asks for layer 0's, but a uv that is no number asks for the full size instead of writing anywhere
            const uint32_t bp = fresh(), bias = fresh(), list = fresh(), d2 = fresh(), log = fresh(), half = fresh(), sum = fresh(), held = fresh(), step = fresh(),
                           place = fresh(), to = fresh();
            put({5u << 16 | OpAccessChain, p.bias_ptr, bp, p.bias_block, p.bias_at});
            put({4u << 16 | OpLoad, f32_, bias, bp});
            put({4u << 16 | OpLoad, u32_, list, list_var()});
            put({5u << 16 | OpDot, f32_, d2, dx, dx});
            put({6u << 16 | OpExtInst, f32_, log, f_.glsl, kGlslLog2, d2});
            put({5u << 16 | OpFMul, f32_, half, ensure_fconst(0.5f), log});
            put({5u << 16 | OpFAdd, f32_, sum, half, bias});
            put({8u << 16 | OpExtInst, f32_, held, f_.glsl, kGlslNClamp, sum, f0, ensure_fconst(15.0f)});
            put({4u << 16 | OpConvertFToU, u32_, step, held});
            put({5u << 16 | OpIAdd, u32_, place, list, step});
            put({6u << 16 | OpAccessChain, p.wish_ptr, to, p.wishes, p.wishes_at, place});
            put({3u << 16 | OpStore, to, ensure_const(u32_, UINT32_MAX)});
        }
        put({2u << 16 | OpBranch, end});
        const uint32_t result = fresh();
        put({2u << 16 | OpLabel, end});
        put({7u << 16 | OpPhi, v4_, result, zero4, first, texel, some});
        put({2u << 16 | OpReturnValue, result, 1u << 16 | OpFunctionEnd});
    }
};

}  // namespace
}  // namespace kvb
