// Link shadow-only SPIR-V uses to the variable binding of the selected
// descriptor layout. This preserves ordinary sampling and image queries on
// the original array. The original shader is never submitted for execution
// if an array comparison cannot be resolved.
#pragma once

#include <cstring>
#include <unordered_map>
#include "cube_array.hpp"
#include "../gpu/spirv.hpp"

namespace pntvk::cube_array {
using namespace spv;
using Code = std::vector<u32>;
using Word = const u32*;

// SPIR-V tokens outside PocketNT's writer.
constexpr u32 dim_cube = 3, in_bounds = 66, copy_object = 83, op_image = 100;
constexpr u32 return_value = 254;
constexpr u32 image_query = 50, non_uniform = 5300, cap_non_uniform = 5301;
constexpr u32 runtime_array = 5302, non_uniform_sampled = 5307;
constexpr u32 round_even = 2, exp_2 = 29, f_clamp = 43;  // GLSL.std.450
constexpr u32 id_limit = 0x003fffff;
inline u32 op(Word p) { return *p & 0xffff; }
inline u32 size(Word p) { return *p >> 16; }
inline bool array_type(Word p) {
    return p && op(p) == OpTypeImage && size(p) >= 9 && p[3] == dim_cube && p[5];
}
inline bool compare(Word p) {
    return op(p) == OpImageSampleDrefImplicitLod || op(p) == OpImageSampleDrefExplicitLod || op(p) == OpImageDrefGather;
}

inline bool inspect(Word words, size_t count, bool enabled, Code& deferred) {
    if (count < 5 || !words[3] || words[3] > id_limit) return false;
    bool arrays = false;
    for (auto p = words + 5, end = words + count; p < end; p += size(p)) {
        if (!size(p) || size_t(end - p) < size(p)) return false;
        if (op(p) == OpFunction && !arrays) break;
        if (array_type(p)) {
            if (!enabled) return false;
            arrays = true;
        }
        if (arrays && compare(p)) {
            deferred.assign(words, end);
            break;
        }
    }
    return true;
}

class Rewrite {
    const Layouts& layouts;
    using List = std::initializer_list<u32>;
    Code decorations, globals, body, helpers;
    std::map<Code, u32> signatures;
    std::unordered_map<u32, u32> loaded;
    std::unordered_map<u32, Word> defs;
    std::vector<Word> types;
    struct Location { u32 set = UINT32_MAX, binding = UINT32_MAX; };
    std::unordered_map<u32, Location> bindings;
    std::map<u32, u32> variables;
    std::map<u32, u32> constants;
    u32 next = 0, glsl = 0, fp = 0, uint = 0, u3 = 0, f3 = 0, f4 = 0, zero = 0;
    u32 cube = 0, sampled = 0, array_ptr = 0, item_ptr = 0;
    bool import = false;
    u32 stride = 0;

    // GLSL helper functions can receive a sampler (or a separate image)
    // as a parameter. Pass a scalar set number and descriptor offset.
    // Maleoon 916 can fail compiling a pointer to a runtime array of
    // descriptors as a function argument. Keep those pointers global.
    struct Parameter {
        u32 function, ordinal;
        u32 selector = 0, base = 0, sets = 0;
    };
    struct Routine {
        Word declaration = nullptr;
        u32 added_type = 0;
        std::vector<u32> parameters;
        std::vector<Word> calls;
        std::vector<u32> extra;
    };
    std::map<u32, Routine> routines;
    std::unordered_map<u32, Parameter> parameters;

    static void put(Code& dst, u32 opcode, List args) {
        dst.push_back((u32(args.size() + 1) << 16) | opcode);
        dst.insert(dst.end(), args);
    }

    static void string_op(Code& dst, u32 opcode, u32 id, const char* text) {
        const auto len = std::strlen(text) + 1, words = (len + 3) / 4;
        dst.push_back((u32(1 + (id != 0) + words) << 16) | opcode);
        if (id) dst.push_back(id);
        const auto pos = dst.size();
        dst.resize(pos + words);
        std::memcpy(dst.data() + pos, text, len);
    }

    Word definition(u32 id) const {
        auto it = defs.find(id);
        return it == defs.end() ? nullptr : it->second;
    }

    u32 type(u32 opcode, List args) {
        for (auto p : types)
            if (op(p) == opcode && size(p) == args.size() + 2 && std::equal(args.begin(), args.end(), p + 2))
                return p[1];
        const u32 id = next++;
        globals.push_back((u32(args.size() + 2) << 16) | opcode);
        globals.push_back(id);
        globals.insert(globals.end(), args);
        return id;
    }

    u32 constant(u32 value) {
        auto& id = constants[value];
        if (!id) {
            id = next++;
            put(globals, OpConstant, {uint, id, value});
        }
        return id;
    }

    u32 compute(u32 opcode, u32 result_type, List args) {
        const u32 id = next++;
        body.insert(body.end(), {(u32(args.size() + 3) << 16) | opcode, result_type, id});
        body.insert(body.end(), args);
        return id;
    }

    u32 varying(u32 id) {
        put(decorations, OpDecorate, {id, non_uniform});
        return id;
    }

    void prepare() {
        if (sampled) return;
        if (!glsl) {
            glsl = next++;
            import = true;
        }
        fp = type(OpTypeFloat, {32});
        uint = type(OpTypeInt, {32, 0});
        u3 = type(OpTypeVector, {uint, 3});
        f3 = type(OpTypeVector, {fp, 3});
        f4 = type(OpTypeVector, {fp, 4});
        cube = type(OpTypeImage, {fp, dim_cube, 1, 0, 0, 1, 0});
        sampled = type(OpTypeSampledImage, {cube});
        const u32 array = type(OpTypeRuntimeArray, {sampled});
        array_ptr = type(OpTypePointer, {UniformConstant, array});
        item_ptr = type(OpTypePointer, {UniformConstant, sampled});
        zero = next++;
        put(globals, OpConstant, {fp, zero, 0});
    }

    u32 variable(u32 set) {
        auto& id = variables[set];
        if (!id) {
            id = next++;
            put(globals, OpVariable, {array_ptr, id, UniformConstant});
            put(decorations, OpDecorate, {id, DescriptorSet, set});
            put(decorations, OpDecorate, {id, Binding, layouts[set]->binding});
        }
        return id;
    }

    struct Source {
        u32 set = 0, binding = 0, index = 0, sampler = 0, parameter = 0;
    };

    bool source(u32 id, Source& src) const {
        // Vulkan 1.0 has no variable pointers or nested arrays of resource
        // descriptors. Trace both combined and separate image/sampler form.
        for (size_t limit = defs.size(); limit; --limit) {
            auto p = definition(id);
            if (!p) return false;
            if (op(p) == OpFunctionParameter) {
                src.parameter = id;
                return parameters.count(id) != 0;
            }
            if (op(p) == OpVariable) {
                auto it = bindings.find(id);
                if (it == bindings.end()) return false;
                src.set = it->second.set;
                src.binding = it->second.binding;
                return src.set < layouts.size() && layouts[src.set];
            }
            if (size(p) < 4) return false;
            switch (op(p)) {
            case OpAccessChain:
            case in_bounds:
                if (size(p) != 5 || src.index) return false;
                src.index = p[4];
                break;
            case OpSampledImage:
                if (size(p) != 5 || src.sampler) return false;
                src.sampler = p[4];
                break;
            case OpLoad:
            case copy_object:
            case op_image:
                break;
            default: return false;
            }
            id = p[3];
        }
        return false;
    }

    u32 signature(const Code& args) {
        for (auto p : types)
            if (op(p) == OpTypeFunction && size(p) == args.size() + 2 &&
                std::equal(args.begin(), args.end(), p + 2)) return p[1];
        auto& id = signatures[args];
        if (!id) {
            id = next++;
            globals.insert(globals.end(), {(u32(args.size() + 2) << 16) | OpTypeFunction, id});
            globals.insert(globals.end(), args.begin(), args.end());
        }
        return id;
    }

    // On this driver an opaque pointer into a descriptor array indexed
    // dynamically must not cross a function call either. Pass the sampled
    // image by value. A shader using the image for a size query or a
    // regular sample then observes the same descriptor as the caller.
    u32 descriptor_value(u32 pointer_type) const {
        const auto ptr = definition(pointer_type);
        if (!ptr || op(ptr) != OpTypePointer || size(ptr) != 4 || ptr[2] != UniformConstant) return 0;
        auto image = definition(ptr[3]);
        if (image && op(image) == OpTypeSampledImage && size(image) == 3) image = definition(image[2]);
        return array_type(image) ? ptr[3] : 0;
    }

    bool forward(Word begin, Word end) {
        if (parameters.empty()) return true;
        std::vector<u32> work;
        auto require = [&](u32 id) {
            if (!id) return;
            auto& param = parameters.at(id);
            if (param.selector) return;
            prepare();
            param.selector = next++;
            param.base = next++;
            routines[param.function].extra.push_back(id);
            work.push_back(id);
        };
        for (auto p = begin; p < end; p += size(p)) {
            if (!compare(p) || size(p) < 6) continue;
            auto value = definition(p[3]);
            auto type = value ? definition(value[1]) : nullptr;
            if (!type || size(type) < 3 || !array_type(definition(type[2]))) continue;
            Source src;
            if (!source(p[3], src)) return false;
            require(src.parameter);
        }
        // Propagate through nested calls, including multiple different
        // descriptor sets passed to the same helper at different call sites.
        static_assert(kMaxBoundSets <= 32);
        std::unordered_map<u32, Code> users;
        std::unordered_map<u32, u32> value_types;
        for (size_t i = 0; i < work.size(); ++i) {
            auto& param = parameters.at(work[i]);
            const auto& fn = routines.at(param.function);
            for (auto call : fn.calls) {
                Source arg;
                if (4 + param.ordinal >= size(call) || !source(call[4 + param.ordinal], arg) || arg.sampler)
                    return false;
                // Only convert pointer types that reach a shadow helper
                // through a dynamically indexed access chain. Convert all
                // forwarding signatures for the same type consistently.
                if (arg.index && (!definition(arg.index) || op(definition(arg.index)) != OpConstant)) {
                    const auto pointer = definition(work[i])[1];
                    if (const auto type = descriptor_value(pointer)) value_types.emplace(pointer, type);
                }
                if (arg.parameter) {
                    require(arg.parameter);
                    users[arg.parameter].push_back(work[i]);
                } else {
                    if (arg.set >= kMaxBoundSets) return false;
                    param.sets |= 1u << arg.set;
                }
            }
        }
        // Only reference the actual sets reaching this parameter. Layouts
        // for other stages can be absent or lack the private binding.
        for (size_t i = 0; i < work.size(); ++i) {
            const auto mask = parameters.at(work[i]).sets;
            for (auto dest : users[work[i]]) {
                auto& sets = parameters.at(dest).sets;
                if (mask & ~sets) {
                    sets |= mask;
                    work.push_back(dest);
                }
            }
        }
        if (work.empty()) return true;
        for (auto p = begin; p < end; p += size(p)) {
            if (op(p) == OpFunctionParameter && size(p) == 3 && value_types.count(p[1])) {
                loaded.emplace(p[2], value_types.at(p[1]));
            } else if (op(p) == copy_object && size(p) == 4 && loaded.count(p[3])) {
                loaded.emplace(p[2], loaded.at(p[3]));
            }
        }
        for (auto& [_, fn] : routines) {
            if (fn.extra.empty() && std::none_of(fn.parameters.begin(), fn.parameters.end(),
                                                 [&](u32 id) { return loaded.count(id); })) continue;
            if (!fn.declaration || size(fn.declaration) != 5) return false;
            auto decl = definition(fn.declaration[4]);
            if (!decl || op(decl) != OpTypeFunction || size(decl) != fn.parameters.size() + 3 ||
                size(decl) + 2 * fn.extra.size() > 0xffff) return false;
            Code args(decl + 2, decl + size(decl));
            for (u32 id : fn.parameters)
                if (loaded.count(id)) args[1 + parameters.at(id).ordinal] = loaded.at(id);
            args.insert(args.end(), 2 * fn.extra.size(), uint);
            fn.added_type = signature(args);
        }
        return next <= id_limit;
    }

    bool address(const Source& src, u32& selector, u32& base) {
        if (!stride) return false;
        if (src.parameter) {
            const auto& param = parameters.at(src.parameter);
            selector = param.selector;
            base = param.base;
            if (!selector || !base) return false;
        } else {
            const auto field = layouts[src.set]->field(src.binding);
            if (!field) return false;
            selector = constant(src.set);
            base = constant(field->first * stride);
        }
        if (src.index) {
            const u32 element = compute(OpBitcast, uint, {src.index});
            const u32 delta = compute(OpIMul, uint, {element, constant(stride)});
            base = compute(OpIAdd, uint, {base, delta});
        }
        return true;
    }

    bool call(Word p, const Routine& fn) {
        const auto n = size(p) + 2 * fn.extra.size();
        if (n > 0xffff) return false;
        Code args;
        for (auto id : fn.extra) {
            const auto i = 4 + parameters.at(id).ordinal;
            Source src;
            u32 selector, base;
            if (i >= size(p) || !source(p[i], src) || !address(src, selector, base)) return false;
            args.insert(args.end(), {selector, base});
        }
        if (size(p) != 4 + fn.parameters.size()) return false;
        Code invocation(p, p + size(p));
        invocation[0] = (u32(n) << 16) | OpFunctionCall;
        for (auto id : fn.parameters) {
            auto& arg = invocation[4 + parameters.at(id).ordinal];
            if (loaded.count(id) && !loaded.count(arg)) arg = compute(OpLoad, loaded.at(id), {arg});
        }
        body.insert(body.end(), invocation.begin(), invocation.end());
        body.insert(body.end(), args.begin(), args.end());
        return true;
    }

    // Use Vulkan's preferred roundTiesToEven, relative to the bound
    // view. The native size query already accounts for subranges.
    u32 cube_index(Word p, u32 original, u32 base) {
        const u32 image = compute(op_image, original, {p[3]});
        const u32 extent = compute(OpImageQuerySizeLod, u3, {image, constant(0)});
        const u32 count = compute(OpCompositeExtract, uint, {extent, 2});
        const u32 last = compute(OpConvertUToF, fp, {compute(OpISub, uint, {count, constant(1)})});
        const u32 w = compute(OpCompositeExtract, fp, {p[4], 3});
        const u32 rounded = compute(OpExtInst, fp, {glsl, round_even, w});
        const u32 layer = compute(OpConvertFToU, uint, {compute(OpExtInst, fp, {glsl, f_clamp, rounded, zero, last})});
        return compute(OpIAdd, uint, {base, layer});
    }

    struct Sample {
        u32 sampler, coord, ref, lod, dx, dy;
    };

    void sample(u32 result_type, u32 id, const Sample& s, u32 index, u32 set) {
        const u32 ptr = varying(compute(OpAccessChain, item_ptr, {variable(set), index}));
        u32 alias = varying(compute(OpLoad, sampled, {ptr}));
        if (s.sampler) {
            const auto texture = varying(compute(op_image, cube, {alias}));
            alias = varying(compute(OpSampledImage, sampled, {texture, s.sampler}));
        }
        if (s.dx)
            put(body, OpImageSampleDrefExplicitLod, {result_type, id, alias, s.coord, s.ref, 4, s.dx, s.dy});
        else if (s.lod)
            put(body, OpImageSampleDrefExplicitLod, {result_type, id, alias, s.coord, s.ref, 2, s.lod});
        else
            put(body, OpImageDrefGather, {result_type, id, alias, s.coord, s.ref});
    }

    bool dispatch(Word p, Sample s, u32 selector, u32 index, u32 sets) {
        if (!sets) return false;
        if (!(sets & (sets - 1))) {
            sample(p[1], p[2], s, varying(index), u32(__builtin_ctz(sets)));
            return true;
        }

        // A helper can be called with descriptors from distinct sets. Use
        // a small numeric dispatch function, preserving the original CFG
        // (including loop headers and Phi edges). Never sample an unbound
        // descriptor from another set. All gradients are computed upstream.
        const u32 fn = next++;
        Code inputs{p[1]}, call_args{p[1], p[2], fn}, params;
        auto argument = [&](u32& value, u32 type) {
            inputs.push_back(type);
            call_args.push_back(value);
            value = next++;
            put(params, OpFunctionParameter, {type, value});
        };
        argument(selector, uint);
        argument(index, uint);
        argument(s.coord, op(p) == OpImageDrefGather ? f3 : f4);
        argument(s.ref, fp);
        if (s.lod) argument(s.lod, fp);
        if (s.dx) {
            argument(s.dx, f3);
            argument(s.dy, f3);
        }
        if (s.sampler) argument(s.sampler, type(OpTypeSampler, {}));
        body.push_back((u32(call_args.size() + 1) << 16) | OpFunctionCall);
        body.insert(body.end(), call_args.begin(), call_args.end());

        body.swap(helpers);
        put(body, OpFunction, {p[1], fn, 0, signature(inputs)});
        body.insert(body.end(), params.begin(), params.end());
        put(body, OpLabel, {next++});
        const u32 merge = next++;
        put(body, OpSelectionMerge, {merge, 0});
        const auto pos = body.size();
        body.insert(body.end(), {0, selector, merge});
        for (u32 pending = sets; pending; pending &= pending - 1)
            body.insert(body.end(), {u32(__builtin_ctz(pending)), next++});
        const auto end = body.size();
        body[pos] = (u32(end - pos) << 16) | OpSwitch;
        varying(index);
        for (size_t i = pos + 3; i < end; i += 2) {
            const u32 set = body[i], label = body[i + 1], value = next++;
            put(body, OpLabel, {label});
            sample(p[1], value, s, index, set);
            put(body, return_value, {value});
        }
        put(body, OpLabel, {merge});
        put(body, OpUnreachable, {});
        put(body, OpFunctionEnd, {});
        body.swap(helpers);
        return true;
    }

    bool lower(Word p) {
        if (size(p) < 6) return false;
        const auto object = definition(p[3]);
        const auto resource = object ? definition(object[1]) : nullptr;
        if (!resource || op(resource) != OpTypeSampledImage || size(resource) != 3) return false;
        const auto original = definition(resource[2]);
        if (!original || op(original) != OpTypeImage) return false;
        if (!array_type(original)) {
            body.insert(body.end(), p, p + size(p));
            return true;
        }
        Source src;
        if (!source(p[3], src)) return false;
        prepare();
        u32 selector, base;
        if (!address(src, selector, base) || src.set >= kMaxBoundSets) return false;
        const auto sets = src.parameter ? parameters.at(src.parameter).sets : 1u << src.set;
        const auto index = cube_index(p, resource[2], base);
        const auto dir = compute(OpVectorShuffle, f3, {p[4], p[4], 0, 1, 2});
        Sample s{};
        s.sampler = src.sampler;
        s.coord = op(p) == OpImageDrefGather ? dir : compute(OpCompositeConstruct, f4, {dir, p[5]});
        s.ref = p[5];
        if (op(p) == OpImageSampleDrefImplicitLod) {
            // Neighboring lanes may choose different descriptors. Derive
            // explicit gradients from the original direction before sampling,
            // independent of quadDivergentImplicitLod and of the cube index.
            u32 dx = compute(OpDPdx, f3, {dir}), dy = compute(OpDPdy, f3, {dir});
            if (size(p) == 8 && p[6] == 1) {  // Bias
                const auto scale = compute(OpExtInst, fp, {glsl, exp_2, p[7]});
                dx = compute(OpVectorTimesScalar, f3, {dx, scale});
                dy = compute(OpVectorTimesScalar, f3, {dy, scale});
            } else if (size(p) != 6 && !(size(p) == 7 && !p[6])) return false;
            s.dx = dx;
            s.dy = dy;
        } else if (op(p) == OpImageSampleDrefExplicitLod) {
            if (size(p) == 8 && p[6] == 2) {
                s.lod = p[7];
            } else if (size(p) == 9 && p[6] == 4) {
                s.dx = p[7];
                s.dy = p[8];
            } else return false;
        } else if (size(p) != 6 && !(size(p) == 7 && !p[6])) return false;
        return dispatch(p, s, selector, index, sets);
    }

public:
    explicit Rewrite(const Layouts& layouts) : layouts(layouts) {
        for (const auto& layout : layouts) if (layout) { stride = layout->stride; break; }
    }

    bool run(const Code& src, Code& result) {
        if (src.size() < 5 || src[0] != 0x07230203 || !src[3] || src[3] > id_limit) return false;
        next = src[3];
        const auto words = src.data(), end = words + src.size();
        const u32* functions = nullptr;
        u32 function = 0;
        for (auto p = words + 5; p < end; p += size(p)) {
            const auto n = size(p);
            if (!n || size_t(end - p) < n) return false;
            if (op(p) == OpExtInstImport && n >= 6 && !std::memcmp(p + 2, "GLSL.std.450", 13)) glsl = p[1];
            if (op(p) >= OpTypeVoid && op(p) <= OpTypeFunction && n >= 2) {
                defs[p[1]] = p;
                types.push_back(p);
            }
            if (op(p) == OpDecorate && n == 4) {
                if (p[2] == DescriptorSet) bindings[p[1]].set = p[3];
                if (p[2] == Binding) bindings[p[1]].binding = p[3];
            }
            if (op(p) == OpFunction && n == 5) {
                function = p[2];
                routines[function].declaration = p;
            } else if (op(p) == OpFunctionParameter && n == 3) {
                auto& fn = routines[function];
                parameters[p[2]] = {function, u32(fn.parameters.size())};
                fn.parameters.push_back(p[2]);
            } else if (op(p) == OpFunctionCall && n >= 4) {
                routines[p[3]].calls.push_back(p);
            }
            switch (op(p)) {
            case OpConstant: case OpVariable: case OpLoad: case OpAccessChain: case in_bounds:
            case OpSampledImage: case op_image: case copy_object: case OpFunctionParameter:
            case OpFunctionCall: case OpPhi: case OpSelect:
                if (n >= 3) defs[p[2]] = p;
                break;
            case OpFunction:
                if (!functions) functions = p;
                break;
            default: break;
            }
        }
        if (!functions || types.empty() || !forward(functions, end)) return false;
        Routine* active = nullptr;
        for (auto p = functions; p < end; p += size(p)) {
            if (op(p) == OpFunction && size(p) == 5) {
                active = &routines[p[2]];
                body.insert(body.end(), p, p + size(p));
                if (active->added_type) body.back() = active->added_type;
                continue;
            }
            if (op(p) == OpLabel && active) {
                for (auto id : active->extra) {
                    auto& param = parameters.at(id);
                    put(body, OpFunctionParameter, {uint, param.selector});
                    put(body, OpFunctionParameter, {uint, param.base});
                }
                active = nullptr;
            }
            if (op(p) == OpFunctionParameter && size(p) == 3 && loaded.count(p[2])) {
                put(body, OpFunctionParameter, {loaded.at(p[2]), p[2]});
            } else if (op(p) == copy_object && size(p) == 4 && loaded.count(p[2])) {
                put(body, copy_object, {loaded.at(p[2]), p[2], p[3]});
            } else if (op(p) == OpLoad && size(p) >= 4 && loaded.count(p[3])) {
                put(body, copy_object, {p[1], p[2], p[3]});
            } else if (op(p) == OpFunctionCall && size(p) >= 4 && routines[p[3]].added_type) {
                if (!call(p, routines[p[3]]) || next > id_limit) return false;
            } else if (compare(p)) {
                if (!lower(p) || next > id_limit) return false;
            } else body.insert(body.end(), p, p + size(p));
        }
        if (!sampled) return true;
        result.assign(words, words + 5);
        result[3] = next;
        auto p = words + 5;
        while (p < functions && op(p) == OpCapability) {
            result.insert(result.end(), p, p + size(p));
            p += size(p);
        }
        for (auto cap : {image_query, cap_non_uniform, runtime_array, non_uniform_sampled})
            put(result, OpCapability, {cap});
        string_op(result, OpExtension, 0, "SPV_EXT_descriptor_indexing");
        while (p < functions && op(p) == OpExtension) {
            result.insert(result.end(), p, p + size(p));
            p += size(p);
        }
        if (import) string_op(result, OpExtInstImport, glsl, "GLSL.std.450");
        for (; p < functions; p += size(p)) {
            if (p == types.front()) result.insert(result.end(), decorations.begin(), decorations.end());
            if (op(p) == OpEntryPoint && words[1] >= 0x00010400) {
                result.push_back(*p + (u32(variables.size()) << 16));
                result.insert(result.end(), p + 1, p + size(p));
                for (auto& [_, id] : variables) result.push_back(id);
            } else result.insert(result.end(), p, p + size(p));
        }
        result.insert(result.end(), globals.begin(), globals.end());
        result.insert(result.end(), body.begin(), body.end());
        result.insert(result.end(), helpers.begin(), helpers.end());
        return true;
    }
};

// A guest may use one shader with different legal set layouts. Link the
// private binding number and descriptor offsets for the active pipeline.
struct Linked {
    VkDevice device = VK_NULL_HANDLE;
    VkShaderModule module = VK_NULL_HANDLE;

    ~Linked() { if (module) vkDestroyShaderModule(device, module, nullptr); }

    template<class Shader>
    bool link(const Shader& shader, const Layouts& layouts, VkShaderModule& target) {
        target = shader.module;
        if (shader.deferred.empty()) return target != VK_NULL_HANDLE;
        Code code;
        if (!Rewrite(layouts).run(shader.deferred, code)) return false;
        const auto& binary = code.empty() ? shader.deferred : code;
        VkShaderModuleCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        ci.codeSize = binary.size() * sizeof(u32);
        ci.pCode = binary.data();
        device = shader.device;
        if (vkCreateShaderModule(device, &ci, nullptr, &target) != VK_SUCCESS) return false;
        module = target;
        return true;
    }
};
}  // namespace pntvk::cube_array
