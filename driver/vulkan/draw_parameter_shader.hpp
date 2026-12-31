// On affected hosts the hardware fetches the correct vertices, but the
// vertex shader sees the last direct draw's BaseVertex and BaseInstance.
// Keep indirect data on the GPU. A small helper reads the two parameters
// at DrawIndex * stride from the original argument buffer. Zero stride
// selects the driver's normal direct-draw values.
#pragma once

#include <algorithm>
#include <unordered_map>
#include "../common/vk_protocol.hpp"
#include "../gpu/spirv.hpp"

namespace pntvk::draw_parameters {
using namespace spv;

constexpr u32 private_bytes = 16;

// Additional Khronos SPIR-V tokens beyond those in PocketNT's writer.
constexpr u32 cap_draw_parameters = 4427, draw_index = 4426;
constexpr u32 cap_physical = 5347, address_physical = 5348, physical = 5349;
constexpr u32 op_return_value = 254, op_copy_object = 83;

class Rewrite {
    using Word = const u32*;
    static u32 opcode(Word p) { return *p & 0xffff; }
    static u32 length(Word p) { return *p >> 16; }

    u32 next = 0;
    u32 uint_type = 0, bool_type = 0, pair_type = 0;
    u32 draw = 0, draw_type = 0, draw_ptr = 0;
    u32 push = 0, push_type = 0, push_word = 0, first_member = 0;
    u32 address_type = 0, word_ptr = 0, array_type = 0, buffer_type = 0;
    u32 fn = 0, fn_type = 0, zero = 0, one = 0, member[3]{};
    Word types = nullptr, functions = nullptr, extensions = nullptr;
    std::unordered_map<u32, Word> definitions;
    std::unordered_map<u32, u32> inputs;

    u32 id() { return next++; }
    Word definition(u32 index) const {
        const auto it = definitions.find(index);
        return it == definitions.end() ? nullptr : it->second;
    }

    // Reject malformed instruction lengths before following any IDs. Only
    // collect definitions in modules using DrawParameters.
    bool scan(Word begin, Word end) {
        for (auto p = begin; p != end; p += length(p)) {
            const auto op = opcode(p), n = length(p);
            if (!n || size_t(end - p) < n) return false;
            if (!extensions && op != OpCapability) extensions = p;
            if (op == OpMemoryModel && (n != 3 || p[1] != 0)) return false;
            if (op == OpDecorate && n == 4 && p[2] == BuiltIn) {
                if (p[3] == BBaseVertex || p[3] == BBaseInstance) inputs[p[1]] = p[3];
                if (p[3] == draw_index) {
                    if (draw && draw != p[1]) return false;
                    draw = p[1];
                }
            }
            if (op == OpFunction && !functions) functions = p;
            if (functions) {
                // An aliased pointer must use the same correction as the
                // original Input variable.
                if (op == op_copy_object && n == 4) {
                    const auto it = inputs.find(p[3]);
                    if (it != inputs.end()) inputs[p[2]] = it->second;
                }
                continue;
            }
            if (op >= OpTypeVoid && op <= OpTypeFunction) {
                if (n < 2 || !p[1] || p[1] >= next) return false;
                if (!types) types = p;
                definitions[p[1]] = p;
                if (op == OpTypeInt && n == 4 && p[2] == 32 && !p[3]) uint_type = p[1];
                if (op == OpTypeBool) bool_type = p[1];
            } else if (op == OpVariable) {
                if (n < 4 || !p[2] || p[2] >= next) return false;
                definitions[p[2]] = p;
                if (p[3] == PushConstant) {
                    if (push) return false;
                    push = p[2];
                }
            }
        }
        return extensions && types && functions;
    }

    u32 pointee(u32 variable, u32 storage) const {
        const auto var = definition(variable);
        if (!var || opcode(var) != OpVariable || length(var) < 4 || var[3] != storage) return 0;
        const auto ptr = definition(var[1]);
        if (!ptr || opcode(ptr) != OpTypePointer || length(ptr) != 4 || ptr[2] != storage) return 0;
        return ptr[3];
    }

    bool int32(u32 type) const {
        const auto t = definition(type);
        return t && opcode(t) == OpTypeInt && length(t) == 4 && t[2] == 32;
    }

    bool allocate_ids() {
        if (push) {
            push_type = pointee(push, PushConstant);
            const auto type = definition(push_type);
            if (!type || opcode(type) != OpTypeStruct || length(type) > 65532) return false;
            first_member = length(type) - 2;
        } else {
            push = id();
            push_type = id();
        }
        if (!uint_type) uint_type = id();
        if (!bool_type) bool_type = id();
        if (draw) {
            draw_type = pointee(draw, Input);
            if (!int32(draw_type)) return false;
        } else {
            draw = id();
            draw_type = uint_type;
        }
        // SPIR-V non-aggregate types must be unique.
        for (auto p = types; p != functions; p += length(p)) {
            const auto op = opcode(p), n = length(p);
            if (op == OpTypeVector && n == 4 && p[2] == uint_type && p[3] == 2) pair_type = p[1];
            if (op == OpTypePointer && n == 4) {
                if (p[2] == Input && p[3] == draw_type) draw_ptr = p[1];
                if (p[2] == PushConstant && p[3] == uint_type) push_word = p[1];
            }
            if (op == OpTypeFunction && n == 5 && p[2] == uint_type && p[3] == uint_type && p[4] == uint_type)
                fn_type = p[1];
        }
        if (!pair_type) pair_type = id();
        if (!draw_ptr) draw_ptr = id();
        if (!push_word) push_word = id();
        if (!fn_type) fn_type = id();
        fn = id();
        address_type = id();
        word_ptr = id();
        array_type = id();
        buffer_type = id();
        zero = id();
        one = id();
        for (auto& item : member) item = id();
        return true;
    }

    void emit(u32 op, std::initializer_list<u32> args) {
        code.push_back((u32(args.size() + 1) << 16) | op);
        code.insert(code.end(), args.begin(), args.end());
    }

    void annotations(u32 offset) {
        if (!definition(draw)) emit(OpDecorate, {draw, BuiltIn, draw_index});
        if (!definition(push)) emit(OpDecorate, {push_type, Block});
        for (u32 i = 0; i < 3; ++i)
            emit(OpMemberDecorate, {push_type, first_member + i, Offset, offset + 4 * i});
        emit(OpDecorate, {array_type, ArrayStride, 4});
        emit(OpDecorate, {buffer_type, Block});
        emit(OpMemberDecorate, {buffer_type, 0, Offset, 0});
        emit(OpMemberDecorate, {buffer_type, 0, NonWritable});
        // The original uint declaration may follow the push structure.
        emit(OpTypeInt, {uint_type, 32, 0});
    }

    void declarations() {
        if (!definition(bool_type)) emit(OpTypeBool, {bool_type});
        if (!definition(pair_type)) emit(OpTypeVector, {pair_type, uint_type, 2});
        if (!definition(draw_ptr)) emit(OpTypePointer, {draw_ptr, Input, draw_type});
        if (!definition(draw)) emit(OpVariable, {draw_ptr, draw, Input});
        if (!definition(push)) {
            auto ptr = id();
            emit(OpTypeStruct, {push_type, uint_type, uint_type, uint_type});
            emit(OpTypePointer, {ptr, PushConstant, push_type});
            emit(OpVariable, {ptr, push, PushConstant});
        }
        if (!definition(push_word)) emit(OpTypePointer, {push_word, PushConstant, uint_type});
        for (u32 i = 0; i < 3; ++i) emit(OpConstant, {uint_type, member[i], first_member + i});
        emit(OpConstant, {uint_type, zero, 0});
        emit(OpConstant, {uint_type, one, 1});
        emit(OpTypeRuntimeArray, {array_type, uint_type});
        emit(OpTypeStruct, {buffer_type, array_type});
        emit(OpTypePointer, {address_type, physical, buffer_type});
        emit(OpTypePointer, {word_ptr, physical, uint_type});
        if (!definition(fn_type)) emit(OpTypeFunction, {fn_type, uint_type, uint_type, uint_type});
    }

    void helper() {
        const auto native = id(), field = id(), start = id(), access = id(), finish = id();
        emit(OpFunction, {uint_type, fn, 0, fn_type});
        emit(OpFunctionParameter, {uint_type, native});
        emit(OpFunctionParameter, {uint_type, field});
        emit(OpLabel, {start});
        u32 words[3];
        for (u32 i = 0; i < 3; ++i) {
            auto ptr = id();
            words[i] = id();
            emit(OpAccessChain, {push_word, ptr, push, member[i]});
            emit(OpLoad, {uint_type, words[i], ptr});
        }
        auto indirect = id();
        emit(OpINotEqual, {bool_type, indirect, words[2], zero});
        emit(OpSelectionMerge, {finish, 0});
        emit(OpBranchConditional, {indirect, access, finish});
        emit(OpLabel, {access});
        const auto pair = id(), address = id(), ordinal = id();
        emit(OpCompositeConstruct, {pair_type, pair, words[0], words[1]});
        emit(OpBitcast, {address_type, address, pair});
        emit(OpLoad, {draw_type, ordinal, draw});
        auto index = ordinal;
        if (draw_type != uint_type) {
            index = id();
            emit(OpBitcast, {uint_type, index, ordinal});
        }
        const auto row = id(), element = id(), ptr = id(), value = id(), result = id();
        emit(OpIMul, {uint_type, row, index, words[2]});
        emit(OpIAdd, {uint_type, element, row, field});
        emit(OpAccessChain, {word_ptr, ptr, address, zero, element});
        emit(OpLoad, {uint_type, value, ptr, 2, 4});  // Aligned 4
        emit(OpBranch, {finish});
        emit(OpLabel, {finish});
        emit(OpPhi, {uint_type, result, native, start, value, access});
        emit(op_return_value, {result});
        emit(OpFunctionEnd, {});
    }

    bool entry_point(Word p, bool all_globals) {
        const auto n = length(p);
        if (n < 4) return false;
        auto list = p + 3;
        while (list != p + n && (*list & 0xff000000u)) ++list;
        if (list == p + n) return false;
        ++list;
        auto missing = [&](u32 var) { return std::find(list, p + n, var) == p + n; };
        const bool add_draw = missing(draw), add_push = all_globals && missing(push);
        if (n + add_draw + add_push > 65535) return false;
        code.push_back(((n + add_draw + add_push) << 16) | OpEntryPoint);
        code.insert(code.end(), p + 1, p + n);
        if (add_draw) code.push_back(draw);
        if (add_push) code.push_back(push);
        return true;
    }

    void replace_load(Word p, bool instance) {
        const auto original = id();
        code.insert(code.end(), p, p + length(p));
        code[code.size() - length(p) + 2] = original;
        auto native = original;
        if (p[1] != uint_type) {
            native = id();
            emit(OpBitcast, {uint_type, native, original});
        }
        const u32 result = p[1] == uint_type ? p[2] : id();
        emit(OpFunctionCall, {uint_type, result, fn, native, instance ? one : zero});
        if (p[1] != uint_type) emit(OpBitcast, {p[1], p[2], result});
    }

public:
    std::vector<u32> code;  // empty if the module needs no changes

    bool run(Word words, size_t count, u32 offset) {
        if (count < 5 || words[0] != 0x07230203 || !words[3] || words[3] > 0x003fffff) return false;
        next = words[3];
        const auto begin = words + 5, end = words + count;
        bool candidate = false;
        for (auto p = begin; p != end && opcode(p) == OpCapability; p += length(p)) {
            if (length(p) != 2 || end - p < 2 || p[1] == cap_physical) return false;
            if (p[1] == cap_draw_parameters) candidate = true;
        }
        if (!candidate) return true;
        if (!scan(begin, end)) return false;
        if (inputs.empty()) return true;
        if (!allocate_ids()) return false;
        code.reserve(count + 320);
        code.insert(code.end(), words, begin);
        emit(OpCapability, {cap_physical});
        for (auto p = begin; p != end; p += length(p)) {
            const auto op = opcode(p), n = length(p);
            if (p == extensions) {
                constexpr char name[] = "SPV_KHR_physical_storage_buffer";
                constexpr size_t size = (sizeof(name) + 3) / 4;
                code.push_back(((size + 1) << 16) | OpExtension);
                code.resize(code.size() + size);
                std::memcpy(&code[code.size() - size], name, sizeof(name));
            }
            if (p == types) annotations(offset);
            if (p == functions) declarations();
            if (op == OpMemoryModel) {
                emit(OpMemoryModel, {address_physical, p[2]});
            } else if (op == OpTypeInt && n >= 2 && p[1] == uint_type) {
                continue;
            } else if (op == OpEntryPoint && n >= 2 && p[1] == 0) {
                if (!entry_point(p, words[1] >= 0x00010400)) return false;
            } else if (op == OpTypeStruct && n >= 2 && p[1] == push_type) {
                code.push_back(((n + 3) << 16) | OpTypeStruct);
                code.insert(code.end(), p + 1, p + n);
                code.insert(code.end(), 3, uint_type);
            } else if (op == OpLoad && n >= 4 && inputs.count(p[3])) {
                if (!int32(p[1])) return false;
                replace_load(p, inputs.at(p[3]) == BBaseInstance);
            } else {
                code.insert(code.end(), p, p + n);
            }
        }
        helper();
        if (next > 0x003fffff) return false;
        code[3] = next;
        return true;
    }
};
}  // namespace pntvk::draw_parameters
