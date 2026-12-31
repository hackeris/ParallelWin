#include "dxbc.hpp"

#include <algorithm>
#include <array>

#include "spirv.hpp"

namespace dxbc {
namespace {

bool g_pack_cube_reference = false;
bool g_block_distances = false;
bool g_check_buffers = false, g_kill = false, g_work = false, g_no_clip = false, g_no_cull = false;
u32 g_view_bits = 27;

using namespace spv;

// Instructions, as the bytecode numbers them (D3D10_SB_OPCODE_TYPE, D3D11_SB_OPCODE_TYPE).
enum Code : u32 {
    ADD, AND, BREAK, BREAKC, CALL, CALLC, CASE, CONTINUE, CONTINUEC, CUT, DEFAULT, DERIV_RTX, DERIV_RTY, DISCARD, DIV, DP2, DP3, DP4, ELSE,
    EMIT, EMITTHENCUT, ENDIF, ENDLOOP, ENDSWITCH, EQ, EXP, FRC, FTOI, FTOU, GE, IADD, IF, IEQ, IGE, ILT, IMAD, IMAX, IMIN, IMUL, INE, INEG,
    ISHL, ISHR, ITOF, LABEL, LD, LD_MS, LOG, LOOP, LT, MAD, MIN, MAX, CUSTOMDATA, MOV, MOVC, MUL, NE, NOP, NOT, OR, RESINFO, RET, RETC,
    ROUND_NE, ROUND_NI, ROUND_PI, ROUND_Z, RSQ, SAMPLE, SAMPLE_C, SAMPLE_C_LZ, SAMPLE_L, SAMPLE_D, SAMPLE_B, SQRT, SWITCH, SINCOS, UDIV, ULT,
    UGE, UMUL, UMAD, UMAX, UMIN, USHR, UTOF, XOR, DCL_RESOURCE, DCL_CONSTANT_BUFFER, DCL_SAMPLER, DCL_INDEX_RANGE, DCL_GS_OUTPUT_TOPOLOGY,
    DCL_GS_INPUT, DCL_MAX_VERTICES, DCL_INPUT, DCL_INPUT_SGV, DCL_INPUT_SIV, DCL_INPUT_PS, DCL_INPUT_PS_SGV, DCL_INPUT_PS_SIV, DCL_OUTPUT,
    DCL_OUTPUT_SGV, DCL_OUTPUT_SIV, DCL_TEMPS, DCL_INDEXABLE_TEMP, DCL_GLOBAL_FLAGS, RESERVED0, LOD, GATHER4, SAMPLE_POS, SAMPLE_INFO,
    RESERVED1, HS_DECLS, HS_CONTROL_POINT_PHASE, HS_FORK_PHASE, HS_JOIN_PHASE, EMIT_STREAM, CUT_STREAM, EMITTHENCUT_STREAM, INTERFACE_CALL,
    BUFINFO, DERIV_RTX_COARSE, DERIV_RTX_FINE, DERIV_RTY_COARSE, DERIV_RTY_FINE, GATHER4_C, GATHER4_PO, GATHER4_PO_C, RCP, F32TOF16,
    F16TOF32, UADDC, USUBB, COUNTBITS, FIRSTBIT_HI, FIRSTBIT_LO, FIRSTBIT_SHI, UBFE, IBFE, BFI, BFREV, SWAPC, DCL_STREAM, DCL_FUNCTION_BODY,
    DCL_FUNCTION_TABLE, DCL_INTERFACE, DCL_INPUT_CONTROL_POINTS, DCL_OUTPUT_CONTROL_POINTS, DCL_TESS_DOMAIN, DCL_TESS_PARTITIONING,
    DCL_TESS_OUTPUT_PRIMITIVE, DCL_HS_MAX_TESSFACTOR, DCL_HS_FORK_INSTANCES, DCL_HS_JOIN_INSTANCES, DCL_THREAD_GROUP, DCL_UAV_TYPED,
    DCL_UAV_RAW, DCL_UAV_STRUCTURED, DCL_TGSM_RAW, DCL_TGSM_STRUCTURED, DCL_RESOURCE_RAW, DCL_RESOURCE_STRUCTURED, LD_UAV_TYPED,
    STORE_UAV_TYPED, LD_RAW, STORE_RAW, LD_STRUCTURED, STORE_STRUCTURED, ATOMIC_AND, ATOMIC_OR, ATOMIC_XOR, ATOMIC_CMP_STORE, ATOMIC_IADD,
    ATOMIC_IMAX, ATOMIC_IMIN, ATOMIC_UMAX, ATOMIC_UMIN, IMM_ALLOC, IMM_CONSUME, IMM_IADD, IMM_AND, IMM_OR, IMM_XOR, IMM_EXCH, IMM_CMP_EXCH,
    IMM_IMAX, IMM_IMIN, IMM_UMAX, IMM_UMIN, SYNC, EVAL_SNAPPED = 203, EVAL_SAMPLE_INDEX, EVAL_CENTROID, DCL_GS_INSTANCES,
};
static_assert(SYNC == 190 && LD_RAW == 165 && DCL_RESOURCE == 88 && LOD == 108 && DCL_THREAD_GROUP == 155);

enum Operands : u32 {
    TEMP, INPUT, OUTPUT, INDEXABLE_TEMP, IMMEDIATE32, IMMEDIATE64, SAMPLER, RESOURCE, CONSTANT_BUFFER, IMMEDIATE_CONSTANT_BUFFER, LABEL_,
    INPUT_PRIMITIVEID, OUTPUT_DEPTH, NUL, RASTERIZER, OUTPUT_COVERAGE_MASK, STREAM, FUNCTION_BODY, FUNCTION_TABLE, INTERFACE, FUNCTION_INPUT,
    FUNCTION_OUTPUT, OUTPUT_CONTROL_POINT_ID, INPUT_FORK_INSTANCE_ID, INPUT_JOIN_INSTANCE_ID, INPUT_CONTROL_POINT, OUTPUT_CONTROL_POINT,
    INPUT_PATCH_CONSTANT, INPUT_DOMAIN_POINT, THIS_POINTER, UNORDERED_ACCESS_VIEW, THREAD_GROUP_SHARED_MEMORY, INPUT_THREAD_ID,
    INPUT_THREAD_GROUP_ID, INPUT_THREAD_ID_IN_GROUP, INPUT_COVERAGE_MASK, INPUT_THREAD_ID_IN_GROUP_FLATTENED, INPUT_GS_INSTANCE_ID,
    OUTPUT_DEPTH_GREATER_EQUAL, OUTPUT_DEPTH_LESS_EQUAL,
};

// System values (D3D10_SB_NAME).
enum Name : u32 {
    N_POSITION = 1, N_CLIP, N_CULL, N_LAYER, N_VIEWPORT, N_VERTEX_ID, N_PRIMITIVE_ID, N_INSTANCE_ID, N_FRONT_FACE, N_SAMPLE_INDEX,
    N_QUAD_U0, N_QUAD_V0, N_QUAD_U1, N_QUAD_V1, N_QUAD_IN_U, N_QUAD_IN_V, N_TRI_U, N_TRI_V, N_TRI_W, N_TRI_IN, N_LINE_DETAIL, N_LINE_DENSITY,
};

enum T : u8 { F, I, U };  // how an instruction reads or writes its registers

struct Index {
    u32 imm = 0;
    bool relative = false;
    u32 rel_type = 0, rel_reg = 0, rel_sub = 0, rel_comp = 0;  // a component of r# or x#[]
};
struct Operand {
    u32 type = NUL;
    u32 comps = 4;                      // 0, 1 or 4
    u32 mode = 0;                       // 0 mask, 1 swizzle, 2 one component
    u32 mask = 0xF;
    std::array<u8, 4> swizzle{0, 1, 2, 3};
    bool neg = false, abs = false;
    u32 dims = 0;
    Index idx[3];
    u32 imm[4] = {};
};

int count(u32 mask) { return __builtin_popcount(mask); }

struct Failure {
    std::string why;
};

class Translator {
public:
    Translator(const u32* code, u32 words, const Key& key, u32 set, Info& info) : code_(code), end_(words), key_(key), set_(set), info_(info) {}

    std::vector<u32> run() {
        stage_ = Stage(code_[0] >> 16);
        if (!key_.gs_xfb_block) declare_stream_out();
        info_ = {};
        info_.stage = stage_;
        end_ = std::min(end_, code_[1]);
        m_.cap(1);  // Shader
        prescan();
        at_ = 2;
        while (at_ < end_) instruction();
        close_function();
        return entry();
    }

    std::string error;

private:
    Module m_;
    const u32* code_;
    u32 end_, at_ = 0;
    const Key& key_;
    u32 set_;
    Info& info_;
    Stage stage_;

    // --- what was declared ---
    struct Resource {
        Kind kind = Kind::Texture;
        Dim dim = Unknown;
        T t = F;
        u32 image = 0, var = 0, stride = 0;
        u32 parts = 1;  // of a typed buffer
        u32 counter = 0;
    };
    std::map<u32, Resource> shadow_cubes_;
    std::map<u32, u32> cbs_, samplers_, white_;
    u32 constant_limits_ = 0;
    std::map<u32, Resource> srvs_, uavs_, groups_;
    std::map<u32, u32> uav_use_;  // 1 read, 2 atomic, 4 its counter
    u32 icb_ = 0;
    bool calls_ = false;
    bool index_in_ = false, index_out_ = false, index_pc_ = false;

    // --- registers ---
    struct Reg {
        u32 var = 0;          // where the shader reads or writes it
        Storage storage = Private;
        u32 link = 0;         // its Input or Output variable
        u32 link_type = 0;    // F, I or U
        u32 mode = 0;         // interpolation
        struct System { u32 name, mask; };
        std::vector<System> system;
        bool plain = false;   // it has other components too, that go from stage to stage
    };
    std::map<u32, Reg> in_, out_, pc_;  // pc: patch constants
    u32 in_array_ = 0, out_array_ = 0;
    u32 vertices_ = 0;                  // of an input primitive or patch
    std::map<u32, u32> builtin_;        // variables
    std::map<u32, u32> special_;        // operand type -> private or input variable (vec4 or scalar uint)
    u32 depth_ = 0, mask_ = 0;
    std::vector<std::pair<u32, StreamOut>> so_;

    // --- functions ---
    u32 temps_n_ = 0;
    std::vector<u32> temps_;
    struct IndexTemp { u32 size = 0, var = 0; };
    std::map<u32, IndexTemp> x_;
    bool in_function_ = false, open_ = false;
    std::vector<u32> bodies_;           // the functions the entry point calls, in order
    std::map<u32, u32> labels_;
    struct Phase { u32 fn, instances; bool control; };
    std::vector<Phase> phases_;
    u32 phase_ = 0;                     // HS_*_PHASE
    u32 phase_instances_ = 1;
    u32 instance_ = 0;                  // private variable: fork or join instance

    struct Nest {
        enum { If, Loop, Switch } kind = If;
        u32 merge = 0, other = 0, header = 0;
        bool has_else = false;
        size_t patch = 0;               // Switch: where its instruction goes
        u32 selector = 0, def = 0;
        std::vector<std::pair<u32, u32>> cases;
        size_t last_case = 0;           // the code size right after a case label
        u32 last_label = 0;
    };
    std::vector<Nest> blocks_;

    // --- tessellation and geometry ---
    u32 tess_domain_ = 0, tess_part_ = 0, tess_out_ = 0, out_points_ = 0, gs_out_ = 0, gs_max_ = 0, gs_in_ = 0, gs_instances_ = 1;
    u32 early_z_ = 0;

    [[noreturn]] void fail(const std::string& s) { throw Failure{s}; }

    // ---- reading ----

    static u32 opcode(u32 t) { return t & 0x7FF; }
    u32 length(u32 at) const {
        u32 t = code_[at];
        return opcode(t) == CUSTOMDATA ? std::max(2u, code_[at + 1]) : std::max(1u, t >> 24 & 0x7F);
    }

    void prescan() {
        for (u32 at = 2; at < end_; at += length(at)) {
            u32 op = opcode(code_[at]);
            if (op == CALL || op == CALLC || op == LABEL) calls_ = true;
            if (op == DCL_INDEX_RANGE) {
                u32 save = at_;
                at_ = at + 1;
                Operand o = operand();
                at_ = save;
                if (o.type == INPUT || o.type == INPUT_CONTROL_POINT) index_in_ = true;
                else if (o.type == OUTPUT) (stage_ == Stage::Hull ? index_pc_ : index_out_) = true;
                else if (o.type == INPUT_PATCH_CONSTANT) index_pc_ = true;
            }
            u32 use = op == LD_UAV_TYPED ? 1 : op >= ATOMIC_AND && op <= IMM_UMIN && op != IMM_ALLOC && op != IMM_CONSUME ? 2 : 0;
            if (op == IMM_ALLOC || op == IMM_CONSUME) {
                u32 save = at_;
                at_ = at + 1;
                skip_extended(code_[at]);
                operand();
                uav_use_[operand().idx[0].imm] |= 4;
                at_ = save;
            }
            if (use) {
                u32 save = at_;
                at_ = at + 1;
                skip_extended(code_[at]);
                int n = op == LD_UAV_TYPED ? 3 : op >= IMM_IADD ? 2 : 1;
                for (int i = 0; i < n; ++i) {
                    Operand o = operand();
                    if (o.type == UNORDERED_ACCESS_VIEW) uav_use_[o.idx[0].imm] |= use;
                }
                at_ = save;
            }
        }
    }
    void skip_extended(u32 t) {
        while (t >> 31) t = code_[at_++];
    }

    Operand operand() {
        Operand o;
        u32 t = code_[at_++];
        u32 nc = t & 3;
        o.comps = nc == 0 ? 0 : nc == 1 ? 1 : 4;
        o.mode = t >> 2 & 3;
        o.type = t >> 12 & 0xFF;
        o.dims = t >> 20 & 3;
        if (o.comps == 4) {
            if (o.mode == 0) o.mask = t >> 4 & 0xF;
            else if (o.mode == 1) for (int i = 0; i < 4; ++i) o.swizzle[i] = t >> (4 + 2 * i) & 3;
            else o.swizzle.fill(t >> 4 & 3);
        } else {
            o.mask = 1;
            o.swizzle.fill(0);
        }
        for (u32 e = t; e >> 31;) {
            e = code_[at_++];
            if ((e & 0x3F) == 1) {
                u32 mod = e >> 6 & 0xFF;
                o.neg = mod & 1;
                o.abs = mod & 2;
            }
        }
        if (o.type == IMMEDIATE32) {
            if (o.comps == 4) for (int i = 0; i < 4; ++i) o.imm[i] = code_[at_++];
            else for (u32 v = code_[at_++], i = 0; i < 4; ++i) o.imm[i] = v;
            if (o.comps == 4 && o.mode == 0) o.swizzle = {0, 1, 2, 3};
            return o;
        }
        if (o.type == IMMEDIATE64) fail("double precision");
        for (u32 d = 0; d < o.dims; ++d) {
            u32 rep = t >> (22 + 3 * d) & 7;
            Index& x = o.idx[d];
            if (rep == 0 || rep == 3) x.imm = code_[at_++];
            else if (rep == 1 || rep == 4) x.imm = code_[at_ + 1], at_ += 2;
            if (rep >= 2) {
                Operand r = operand();
                x.relative = true;
                x.rel_type = r.type;
                x.rel_reg = r.idx[0].imm;
                x.rel_sub = r.idx[1].imm;
                x.rel_comp = r.swizzle[0];
                if (r.type != TEMP && r.type != INDEXABLE_TEMP) fail("an index that is not a temporary register");
                if (r.type == INDEXABLE_TEMP && r.idx[1].relative) fail("an index of an index");
            }
        }
        return o;
    }

    // ---- types ----

    u32 type(T t, int n) { return t == F ? m_.f32(n) : t == I ? m_.sint(n) : m_.uint(n); }
    u32 as(u32 v, T from, T to, int n) { return from == to ? v : m_.op(OpBitcast, type(to, n), {v}); }
    u32 number(u32 bits, T t) { return t == F ? float_bits(bits) : t == I ? m_.ci(int32_t(bits)) : m_.cu(bits); }
    u32 float_bits(u32 bits) {
        float v;
        std::memcpy(&v, &bits, 4);
        return m_.cf(v);
    }
    u32 fs(float v, int n) { return m_.splat(m_.cf(v), m_.f32(n), n); }
    u32 us(u32 v, int n) { return m_.splat(m_.cu(v), m_.uint(n), n); }
    u32 is(int32_t v, int n) { return m_.splat(m_.ci(v), m_.sint(n), n); }
    u32 vec(const std::vector<u32>& parts, T t) {
        return parts.size() == 1 ? parts[0] : m_.op(OpCompositeConstruct, type(t, int(parts.size())), parts);
    }
    u32 part(u32 v, u32 c, T t) { return m_.op(OpCompositeExtract, type(t, 1), {v, c}); }

    // ---- functions and blocks ----

    void begin() {  // the first instruction of a function
        if (in_function_) {
            if (!open_) {  // after a break or return: nobody gets here, but it has to be a block
                m_.label(m_.id());
                open_ = true;
            }
            return;
        }
        u32 fn = m_.id();
        start_function(fn);
        if (stage_ == Stage::Hull) phases_.push_back({fn, phase_instances_, phase_ == HS_CONTROL_POINT_PHASE});
        else bodies_.push_back(fn);
    }
    void start_function(u32 fn) {
        u32 v = m_.void_();
        m_.put(OpFunction, {v, fn, 0, m_.type(OpTypeFunction, {v})});
        m_.label(m_.id());
        in_function_ = open_ = true;
        if (calls_ && !temps_.empty()) return;
        temps_.assign(temps_n_, 0);
        for (u32& t : temps_) t = local(m_.f32(4));
        for (auto& [i, x] : x_) x.var = local(m_.array(m_.f32(4), x.size));
    }
    u32 local(u32 t) {
        if (calls_) return m_.global(Private, t);  // subroutines share them
        u32 p = m_.pointer(Function, t), r = m_.id();
        m_.put(OpVariable, {p, r, Function});
        return r;
    }
    Storage local_storage() const { return calls_ ? Private : Function; }
    void close_function() {
        if (!in_function_) return;
        if (open_) m_.put(OpReturn, {});
        m_.put(OpFunctionEnd, {});
        in_function_ = open_ = false;
        blocks_.clear();
    }
    void branch(u32 to) {
        if (open_) m_.put(OpBranch, {to});
        open_ = false;
    }
    void label(u32 l) {
        m_.label(l);
        open_ = true;
    }

    // ---- operands ----

    u32 index(const Index& x) {
        if (!x.relative) return m_.cu(x.imm);
        u32 p;
        if (x.rel_type == TEMP) {
            p = m_.op(OpAccessChain, m_.pointer(local_storage(), m_.f32()), {temp(x.rel_reg), m_.cu(x.rel_comp)});
        } else {
            p = m_.op(OpAccessChain, m_.pointer(local_storage(), m_.f32()), {x_[x.rel_reg].var, m_.cu(x.rel_sub), m_.cu(x.rel_comp)});
        }
        u32 v = m_.op(OpBitcast, m_.uint(), {m_.op(OpLoad, m_.f32(), {p})});
        return x.imm ? m_.op(OpIAdd, m_.uint(), {v, m_.cu(x.imm)}) : v;
    }
    u32 temp(u32 i) {
        if (i >= temps_.size()) fail("a temporary register that was not declared");
        return temps_[i];
    }

    struct Place {
        u32 pointer = 0;  // to a vector of four
        Storage storage = Private;
        T t = F;
        u32 value = 0;    // or this scalar, in every component
        u32 in_range = 0; // zero the result of a read outside the visible window
    };

    // Only the bounded shader variant needs a limits table. Its contents
    // may change on each draw without creating a variant per window size.
    u32 constant_limit(u32 i) {
        if (!constant_limits_) {
            const u32 a = m_.own_type(OpTypeArray, {m_.uint(4), m_.cu(4)});
            m_.decorate(a, ArrayStride, {16});
            const u32 block = m_.own_type(OpTypeStruct, {a});
            m_.decorate(block, Block);
            m_.decorate_member(block, 0, Offset, {0});
            constant_limits_ = m_.global(Uniform, block);
            slot(Kind::ConstantLimits, Buffer, 0, kConstantLimits, constant_limits_);
        }
        const u32 p = m_.op(OpAccessChain, m_.pointer(Uniform, m_.uint()),
                            {constant_limits_, m_.cu(0), m_.cu(i / 4), m_.cu(i % 4)});
        return m_.op(OpLoad, m_.uint(), {p});
    }

    u32 patch_vertex(const Index& x) { return index(x); }

    Place place(const Operand& o) {
        Place p;
        auto chain = [&](u32 var, Storage s, std::vector<u32> path) {
            std::vector<u32> a{var};
            a.insert(a.end(), path.begin(), path.end());
            p.pointer = m_.op(OpAccessChain, m_.pointer(s, m_.f32(4)), a);
            p.storage = s;
        };
        switch (o.type) {
        case TEMP:
            p.pointer = temp(o.idx[0].imm);
            p.storage = local_storage();
            return p;
        case INDEXABLE_TEMP: chain(x_[o.idx[0].imm].var, local_storage(), {index(o.idx[1])}); return p;
        case CONSTANT_BUFFER: {
            auto it = cbs_.find(o.idx[0].imm);
            if (it == cbs_.end()) fail("a constant buffer that was not declared");
            u32 at = index(o.idx[1]);
            if (key_.limit_constants) {
                const u32 i = o.idx[0].imm;
                u32 n = constant_limit(i);
                if (o.idx[1].relative) n = m_.glsl(UMin, m_.uint(), {n, m_.cu(info_.constants[i])});
                p.in_range = m_.op(OpULessThan, m_.bool_(), {at, n});
                // Never issue a speculative read into a neighbouring allocation.
                at = m_.op(OpSelect, m_.uint(), {p.in_range, at, m_.cu(0)});
            }
            chain(it->second, Uniform, {m_.cu(0), at});
            return p;
        }
        case IMMEDIATE_CONSTANT_BUFFER: chain(icb_, Private, {index(o.idx[0])}); return p;
        case INPUT:
        case INPUT_CONTROL_POINT: {
            if (o.dims == 2) {  // [vertex][register]
                if (o.idx[1].relative) {
                    if (!in_array_) fail("indexed inputs");
                    chain(in_array_, Private, {index(o.idx[0]), index(o.idx[1])});
                    return p;
                }
                chain(input(o.idx[1].imm).link, Input, {index(o.idx[0])});
                return p;
            }
            if (in_array_) {
                chain(in_array_, Private, {index(o.idx[0])});
                return p;
            }
            Reg& r = input(o.idx[0].imm);
            p.pointer = r.var;
            p.storage = r.storage;
            return p;
        }
        case OUTPUT_CONTROL_POINT: chain(output(o.idx[1].imm).link, Output, {index(o.idx[0])}); return p;
        case INPUT_PATCH_CONSTANT:
            if (index_pc_) chain(patch_array(), Private, {index(o.idx[0])});
            else p.pointer = patch(o.idx[0].imm);
            return p;
        case OUTPUT: {
            if (stage_ == Stage::Hull && phase_ != HS_CONTROL_POINT_PHASE) {
                if (index_pc_) chain(patch_array(), Private, {index(o.idx[0])});
                else p.pointer = patch(o.idx[0].imm);
                return p;
            }
            if (out_array_) {
                chain(out_array_, Private, {index(o.idx[0])});
                return p;
            }
            Reg& r = output(o.idx[0].imm);
            if (stage_ == Stage::Hull && g_block_distances) {
                if (!r.var) r.var = m_.global(Private, m_.f32(4), m_.null(m_.f32(4)));
                p.pointer = r.var;
                p.storage = Private;
            } else if (stage_ == Stage::Hull) chain(r.link, Output, {invocation()});
            else p.pointer = r.var, p.storage = r.storage;
            return p;
        }
        case INPUT_DOMAIN_POINT:
        case INPUT_THREAD_ID:
        case INPUT_THREAD_GROUP_ID:
        case INPUT_THREAD_ID_IN_GROUP: p.pointer = special_[o.type]; return p;
        case OUTPUT_CONTROL_POINT_ID: p.value = invocation(); p.t = U; return p;
        case INPUT_FORK_INSTANCE_ID:
        case INPUT_JOIN_INSTANCE_ID: p.value = m_.op(OpLoad, m_.uint(), {instance()}); p.t = U; return p;
        case INPUT_PRIMITIVEID: p.value = builtin_uint(BPrimitiveId); p.t = U; return p;
        case INPUT_GS_INSTANCE_ID: p.value = invocation(); p.t = U; return p;
        case INPUT_THREAD_ID_IN_GROUP_FLATTENED: p.value = builtin_uint(BLocalInvocationIndex); p.t = U; return p;
        case INPUT_COVERAGE_MASK: {
            u32 v = builtin(BSampleMask, Input, m_.array(m_.sint(), 1), true);
            u32 q = m_.op(OpAccessChain, m_.pointer(Input, m_.sint()), {v, m_.cu(0)});
            p.value = m_.op(OpBitcast, m_.uint(), {m_.op(OpLoad, m_.sint(), {q})});
            p.t = U;
            return p;
        }
        }
        fail("operand type " + std::to_string(o.type));
    }

    // The components of a source an instruction with this mask reads, with its modifiers.
    u32 src(const Operand& o, u32 mask, T t) {
        int n = count(mask);
        u32 c[4], k = 0;
        for (u32 i = 0; i < 4; ++i)
            if (mask >> i & 1) c[k++] = o.swizzle[i];
        u32 v;
        T have = t;
        if (o.type == IMMEDIATE32) {
            std::vector<u32> parts;
            for (int i = 0; i < n; ++i) parts.push_back(number(o.imm[o.comps == 4 ? c[i] : 0], t));
            v = n == 1 ? parts[0] : m_.constant(type(t, n), parts);
        } else {
            Place p = place(o);
            have = p.t;
            if (p.value) {
                v = n == 1 ? p.value : m_.op(OpCompositeConstruct, type(p.t, n), std::vector<u32>(n, p.value));
            } else if (n == 1 && p.storage == Input && arrayed_input()) {
                // Mali's compiler gets one component of a vertex's input wrong, or crashes: it takes whole vectors well.
                v = m_.op(OpCompositeExtract, m_.f32(), {m_.op(OpLoad, m_.f32(4), {p.pointer}), c[0]});
            } else if (n == 1) {
                u32 q = m_.op(OpAccessChain, m_.pointer(p.storage, m_.f32()), {p.pointer, m_.cu(c[0])});
                v = m_.op(OpLoad, m_.f32(), {q});
            } else {
                v = m_.op(OpLoad, m_.f32(4), {p.pointer});
                bool whole = n == 4 && c[0] == 0 && c[1] == 1 && c[2] == 2 && c[3] == 3;
                if (!whole) {
                    std::vector<u32> a{v, v};
                    a.insert(a.end(), c, c + n);
                    v = m_.op(OpVectorShuffle, m_.f32(n), a);
                }
            }
            v = as(v, have, t, n);
            if (p.in_range) {
                u32 valid = p.in_range;
                if (n != 1) valid = m_.op(OpCompositeConstruct, m_.bool_(n), std::vector<u32>(n, valid));
                v = m_.op(OpSelect, type(t, n), {valid, v, m_.null(type(t, n))});
            }
        }
        if (o.abs) v = m_.glsl(FAbs, type(F, n), {t == F ? v : as(v, t, F, n)}), v = as(v, F, t, n);
        if (o.neg) v = t == F ? m_.op(OpFNegate, type(F, n), {v}) : m_.op(OpSNegate, type(t, n), {v});
        return v;
    }
    u32 scalar(const Operand& o, T t) { return src(o, 1, t); }

    void store(const Operand& o, u32 v, T t, bool saturate = false) {
        if (o.type == NUL) return;
        int n = count(o.mask);
        if (saturate) v = m_.glsl(NClamp, type(F, n), {v, fs(0, n), fs(1, n)});
        if (o.type == OUTPUT_DEPTH || o.type == OUTPUT_DEPTH_GREATER_EQUAL || o.type == OUTPUT_DEPTH_LESS_EQUAL) {
            m_.put(OpStore, {depth_, as(v, t, F, 1)});
            return;
        }
        if (o.type == OUTPUT_COVERAGE_MASK) {
            u32 q = m_.op(OpAccessChain, m_.pointer(Output, m_.sint()), {mask_, m_.cu(0)});
            m_.put(OpStore, {q, as(v, t, I, 1)});
            return;
        }
        v = as(v, t, F, n);
        Place p = place(o);
        if (!p.pointer) fail("a destination that cannot be written");
        if (n == 4) {
            m_.put(OpStore, {p.pointer, v});
        } else if (n == 1) {
            u32 q = m_.op(OpAccessChain, m_.pointer(p.storage, m_.f32()), {p.pointer, m_.cu(u32(__builtin_ctz(o.mask)))});
            m_.put(OpStore, {q, v});
        } else {
            u32 old = m_.op(OpLoad, m_.f32(4), {p.pointer});
            std::vector<u32> a{old, v};
            for (u32 i = 0, k = 4; i < 4; ++i) a.push_back(o.mask >> i & 1 ? k++ : i);
            m_.put(OpStore, {p.pointer, m_.op(OpVectorShuffle, m_.f32(4), a)});
        }
    }
    // A result of four components, through the swizzle of the resource it came from.
    void store4(const Operand& to, const Operand& res, u32 v, T t) {
        if (to.type == NUL) return;
        std::vector<u32> a{v, v};
        for (u32 i = 0; i < 4; ++i)
            if (to.mask >> i & 1) a.push_back(res.swizzle[i]);
        int n = count(to.mask);
        store(to, n == 1 ? part(v, a[2], t) : m_.op(OpVectorShuffle, type(t, n), a), t);
    }

    // ---- inputs and outputs ----

    u32 builtin(u32 b, Storage s, u32 t, bool flat = false) {
        u32& v = builtin_[b | u32(s) << 16];
        if (!v) {
            v = m_.global(s, t);
            m_.decorate(v, BuiltIn, {b});
            if (flat && stage_ == Stage::Pixel && s == Input) m_.decorate(v, Flat);
        }
        return v;
    }
    u32 blend_push_ = 0, subpass_image_ = 0;
    u32 blend_argument(u32 i) {
        if (!blend_push_) {
            const u32 block = m_.own_type(OpTypeStruct, {m_.f32(4), m_.uint(), m_.uint(), m_.uint()});
            m_.decorate(block, Block);
            m_.decorate_member(block, 0, Offset, {0});
            m_.decorate_member(block, 1, Offset, {16});
            m_.decorate_member(block, 2, Offset, {20});
            m_.decorate_member(block, 3, Offset, {24});
            blend_push_ = m_.global(PushConstant, block);
        }
        const u32 type = i ? m_.uint() : m_.f32(4);
        const u32 address = m_.op(OpAccessChain, m_.pointer(PushConstant, type), {blend_push_, m_.cu(i)});
        return m_.op(OpLoad, type, {address});
    }

    u32 builtin_uint(u32 b) {
        if (b == BPrimitiveId && stage_ == Stage::Pixel && key_.tile_blend.subpass)
            return blend_argument(1);  // pre-split primitive number, per instance
        u32 v = builtin(b, Input, m_.sint(), true);
        if (b == BPrimitiveId && stage_ == Stage::Pixel) m_.cap(2);  // Geometry
        return m_.op(OpBitcast, m_.uint(), {m_.op(OpLoad, m_.sint(), {v})});
    }
    u32 invocation() { return builtin_uint(BInvocationId); }
    u32 instance() {
        if (!instance_) instance_ = m_.global(Private, m_.uint());
        return instance_;
    }

    bool arrayed_input() const { return stage_ == Stage::Geometry || stage_ == Stage::Hull || stage_ == Stage::Domain; }

    Reg& input(u32 i) {
        Reg& r = in_[i];
        if (r.var || r.link) return r;
        T t = stage_ == Stage::Vertex && i < 32 ? T(key_.in[i] == 1 ? U : key_.in[i] == 2 ? I : F) : F;
        r.link_type = t;
        if ((key_.zero_inputs & (1u << (i & 31))) || key_.stepped.contains(i)) {
            r.var = m_.global(Private, m_.f32(4));
            return r;
        }
        if (r.system.empty() || r.plain || arrayed_input()) {
            u32 ty = type(t, 4);
            if (arrayed_input()) ty = m_.array(ty, std::max(vertices_, 1u));
            r.link = m_.global(Input, ty);
            m_.decorate(r.link, Location, {i});
            info_.inputs |= 1u << (i & 31);
            if (stage_ == Stage::Pixel) interpolation(r.link, r.mode);
        }
        if (r.system.empty() && t == F && !index_in_ && !(key_.opaque_inputs & (1u << (i & 31)))) {
            r.var = r.link;
            r.storage = Input;
        } else if (!arrayed_input()) {
            r.var = m_.global(Private, m_.f32(4));
        }
        return r;
    }
    void interpolation(u32 var, u32 mode) {
        if (mode == 1) m_.decorate(var, Flat);
        if (mode == 4 || mode == 5 || mode == 7) m_.decorate(var, NoPerspective);
        if (mode == 3 || mode == 5) m_.decorate(var, Centroid);
        if (mode == 6 || mode == 7) {
            m_.cap(35);  // SampleRateShading
            m_.decorate(var, Sample);
        }
    }

    Reg& output(u32 i) {
        Reg& r = out_[i];
        if (r.var || r.link) return r;
        T t = stage_ == Stage::Pixel && i < 8 ? T(key_.out[i] == 1 ? U : key_.out[i] == 2 ? I : F) : F;
        r.link_type = t;
        for (auto& s : r.system)
            if (s.name == N_CLIP) info_.clip[i & 31] |= s.mask;
        bool linked = r.system.empty() || r.plain || (g_no_clip && info_.clip[i & 31]) || key_.link_all || stage_ == Stage::Hull;
        const bool tile_output = stage_ == Stage::Pixel && i < 2 &&
                                 (key_.tile_blend.enabled() || key_.second_rgb || key_.second_alpha);
        if (linked && !(tile_output && i == 1)) {
            u32 ty = type(t, 4);
            if (stage_ == Stage::Hull) ty = m_.array(ty, std::max(out_points_, 1u));
            r.link = m_.global(Output, ty);
            if (stage_ == Stage::Pixel && key_.dual_source && i == 1) {
                m_.decorate(r.link, Location, {0});
                m_.decorate(r.link, spv::Index, {1});
            } else {
                m_.decorate(r.link, Location, {stage_ == Stage::Pixel && key_.second_first && i < 2 ? 1 - i : i});
                if (stage_ == Stage::Pixel && key_.dual_source && i == 0) m_.decorate(r.link, spv::Index, {0});
            }
            info_.outputs |= 1u << (i & 31);
        }
        if (stage_ == Stage::Hull) return r;
        const bool packed = stage_ == Stage::Pixel && i < 8 && ((key_.snorm8 | key_.alpha_in_red) & (1u << i));
        bool direct = !packed && !tile_output && r.system.empty() && t == F && !index_out_ && key_.so.empty();
        if (direct) {
            r.var = r.link;
            r.storage = Output;
        } else {
            r.var = m_.global(Private, m_.f32(4), stage_ == Stage::Pixel ? 0 : m_.null(m_.f32(4)));
        }
        return r;
    }

    u32 patch_array_ = 0;
    u32 patch_array() {
        if (!patch_array_) patch_array_ = m_.global(Private, m_.array(m_.f32(4), 32));
        return patch_array_;
    }
    u32 patch(u32 i) {
        Reg& r = pc_[i];
        if (!r.var) r.var = m_.global(Private, m_.f32(4));
        return r.var;
    }

    // Puts scalar v (float) into component c of a register variable.
    void put_component(u32 var, u32 c, u32 v) {
        u32 q = m_.op(OpAccessChain, m_.pointer(Private, m_.f32()), {var, m_.cu(c)});
        m_.put(OpStore, {q, v});
    }
    u32 get_component(u32 var, Storage s, u32 c) {
        u32 q = m_.op(OpAccessChain, m_.pointer(s, m_.f32()), {var, m_.cu(c)});
        return m_.op(OpLoad, m_.f32(), {q});
    }

    // An indirect argument buffer can be written by an earlier dispatch.
    // Load it with the same queue visibility as the DrawIndirect command.
    // BaseVertex (or firstVertex) is always the word before firstInstance.
    u32 arguments_ = 0, first_instance_ = 0;
    std::map<u32, u32> instance_buffers_;
    u32 read_word(u32 buffer, u32 index) {
        const auto at = m_.op(OpAccessChain, m_.pointer(StorageBuffer, m_.uint()), {buffer, m_.cu(0), index});
        return m_.op(OpLoad, m_.uint(), {at});
    }
    u32 draw_parameter(bool vertex) {
        if (!arguments_) {
            arguments_ = m_.global(StorageBuffer, words_block(true));
            slot(Kind::Arguments, Buffer, 0, kArguments, arguments_);
        }
        if (vertex) return read_word(arguments_, m_.cu(key_.first_instance - 1));
        if (!first_instance_) first_instance_ = read_word(arguments_, m_.cu(key_.first_instance));
        return first_instance_;
    }

    // Fetch attributes that exceed the host's divisor, location or
    // binding limits. VertexIndex already includes the signed BaseVertex.
    // For a nonunit divisor add the base *after* dividing the relative ID.
    // Use aligned storage-buffer words even for byte and half-word inputs.
    u32 stepped_attribute(u32 reg, const SteppedInput& e) {
        if (!e.bytes) return m_.null(m_.f32(4));
        auto& buffer = instance_buffers_[e.slot];
        if (!buffer) {
            buffer = m_.global(StorageBuffer, words_block(true));
            slot(Kind::Instance, Buffer, e.slot, kInstances, buffer);
        }
        const auto u = m_.uint(), f = m_.f32();
        const bool direct = e.per_vertex || e.step == 1;
        if (!direct && !first_instance_) {
            if (key_.first_instance) draw_parameter(false);
            else {
                m_.cap(4427);  // DrawParameters
                const auto base = m_.op(OpLoad, m_.sint(), {builtin(BBaseInstance, Input, m_.sint())});
                first_instance_ = m_.op(OpBitcast, u, {base});
                // A dual-source list may be issued one primitive at a time.
                // Subtract its per-issue offset to keep the original base.
                if (key_.list_offsets)
                    first_instance_ = m_.op(OpISub, u, {first_instance_, m_.op(OpBitcast, u, {blend_argument(3)})});
            }
        }
        const u32 first = first_instance_;
        u32 index = first;
        if (direct) {
            const u32 id = builtin(e.per_vertex ? BVertexIndex : BInstanceIndex, Input, m_.sint());
            index = m_.op(OpBitcast, u, {m_.op(OpLoad, m_.sint(), {id})});
        } else if (e.step) {
            const auto instance = m_.op(OpBitcast, u, {m_.op(OpLoad, m_.sint(), {builtin(BInstanceIndex, Input, m_.sint())})});
            const auto relative = m_.op(OpISub, u, {instance, first});
            index = m_.op(OpIAdd, u, {first, m_.op(OpUDiv, u, {relative, m_.cu(e.step)})});
        }
        const auto words = m_.op(OpArrayLength, u, {buffer, 0});
        u32 address = m_.cu(e.offset), valid = 0;
        if (e.stride) {
            const auto bytes = m_.op(OpShiftLeftLogical, u, {words, m_.cu(2)});
            const auto room = m_.op(OpISub, u, {bytes, m_.cu(e.offset + e.bytes + e.padding)});
            const auto last = m_.op(OpUDiv, u, {room, m_.cu(e.stride)});
            valid = m_.op(OpULessThanEqual, m_.bool_(), {index, last});
            if (!direct && e.step) valid = m_.op(OpLogicalAnd, m_.bool_(), {valid, m_.op(OpUGreaterThanEqual, m_.bool_(), {index, first})});
            const auto safe = m_.op(OpSelect, u, {valid, index, m_.cu(0)});
            address = m_.op(OpIAdd, u, {address, m_.op(OpIMul, u, {safe, m_.cu(e.stride)})});
        }
        const auto start = m_.op(OpShiftRightLogical, u, {address, m_.cu(2)});
        u32 data[4]{};
        for (u32 i = 0; i * 4 < e.bytes; ++i) {
            const auto at = i ? m_.op(OpIAdd, u, {start, m_.cu(i)}) : start;
            auto value = read_word(buffer, at);
            if ((e.offset | e.stride) & 3) {
                const auto shift = m_.op(OpIMul, u, {m_.op(OpBitwiseAnd, u, {address, m_.cu(3)}), m_.cu(8)});
                value = m_.op(OpShiftRightLogical, u, {value, shift});
                if (e.bytes > 1 && (e.bytes > 2 || ((e.stride | e.offset) & 1))) {
                    const auto next = m_.op(OpIAdd, u, {at, m_.cu(1)});
                    const auto has_next = m_.op(OpULessThan, m_.bool_(), {next, words});
                    const auto hi = read_word(buffer, m_.op(OpSelect, u, {has_next, next, at}));
                    const auto right = m_.op(OpISub, u, {m_.cu(32), shift});
                    const auto high = m_.op(OpShiftLeftLogical, u, {hi, m_.op(OpBitwiseAnd, u, {right, m_.cu(31)})});
                    const auto moved = m_.op(OpINotEqual, m_.bool_(), {shift, m_.cu(0)});
                    value = m_.op(OpBitwiseOr, u, {value, m_.op(OpSelect, u, {moved, high, m_.cu(0)})});
                }
            }
            data[i] = value;
        }
        const auto format = e.format;
        const bool packed = format >= 23 && format <= 26;
        const bool half = format == 10 || format == 34 || format == 54;
        const bool snorm = format == 13 || format == 31 || format == 37 || format == 51 || format == 58 || format == 63;
        const bool bgra = format == 87 || format == 88 || format == 90 || format == 92;
        const bool xrgb = format == 88 || format == 92;
        const u32 width = (format >= 27 && format <= 32) || (format >= 48 && format <= 52) || (format >= 60 && format <= 64) || bgra ? 8 :
                          (format >= 9 && format <= 14) || (format >= 33 && format <= 38) || (format >= 53 && format <= 59) ? 16 : 32;
        const bool integer = key_.in[reg] != 0;
        const bool sign = key_.in[reg] == 2 || snorm;
        const u32 channels = packed ? (format == 26 ? 3 : 4) : e.bytes * 8 / width;
        u32 values[] = {m_.cf(0), m_.cf(0), m_.cf(0), integer ? float_bits(1) : m_.cf(1)};
        for (u32 i = 0; i < channels; ++i) {
            if (xrgb && i == 3) continue;
            const u32 at = packed ? i * (format == 26 ? 11 : 10) : i * width;
            const u32 bits = !packed ? width : format == 26 ? (i == 2 ? 10 : 11) : (i == 3 ? 2 : 10);
            u32 v = data[at / 32];
            if (bits == 32) v = m_.op(OpBitcast, f, {v});
            else {
                if (sign) v = m_.op(OpBitcast, m_.sint(), {v});
                v = m_.op(sign ? OpBitFieldSExtract : OpBitFieldUExtract, sign ? m_.sint() : u,
                          {v, m_.cu(at % 32), m_.cu(bits)});
                if (integer) v = m_.op(OpBitcast, f, {v});
                else if (half || format == 26) {
                    // R11G11B10_FLOAT has the half exponent and no sign bit.
                    if (!half) v = m_.op(OpShiftLeftLogical, u, {v, m_.cu(15 - bits)});
                    v = part(m_.glsl(UnpackHalf2x16, m_.f32(2), {v}), 0, F);
                } else {
                    const auto scale = m_.cf(1.f / float((1u << (bits - u32(sign))) - 1u));
                    v = m_.op(OpFMul, f, {m_.op(sign ? OpConvertSToF : OpConvertUToF, f, {v}), scale});
                    if (sign) v = m_.glsl(NMax, f, {v, m_.cf(-1.f)});
                }
            }
            values[bgra && i < 3 ? 2 - i : i] = v;
        }
        const auto vec = m_.f32(4);
        const auto result = m_.op(OpCompositeConstruct, vec, {values[0], values[1], values[2], values[3]});
        return valid ? m_.op(OpSelect, vec, {m_.op(OpCompositeConstruct, m_.bool_(4), {valid, valid, valid, valid}), result, m_.null(vec)}) : result;
    }

    // The Maleoon tessellator bisects a four-corner quad along the
    // other diagonal. Rotate the domain by a quarter turn to preserve
    // winding, including when a GS consumes the two triangles. A patch
    // with additional vertices must keep its original coordinates.
    u32 unit_quad_coordinates(u32 coord) {
        u32 unit = 0;
        const u32 f = m_.f32(), one = m_.cf(1);
        for (auto side : {BTessLevelOuter, BTessLevelInner}) {
            const u32 n = side == BTessLevelOuter ? 4 : 2;
            const u32 type = m_.array(f, n);
            const u32 levels = builtin(side, Input, type);
            m_.decorate(levels, Patch);
            const u32 values = m_.op(OpLoad, type, {levels});
            for (u32 i = 0; i < n; ++i) {
                const u32 level = m_.op(OpCompositeExtract, f, {values, i});
                const u32 single = m_.op(OpFOrdGreaterThanEqual, m_.bool_(), {one, level});
                unit = unit ? m_.op(OpLogicalAnd, m_.bool_(), {unit, single}) : single;
            }
        }
        const u32 u = part(coord, 0, F), v = part(coord, 1, F);
        const u32 x = m_.op(OpSelect, f, {unit, v, u});
        const u32 y = m_.op(OpSelect, f, {unit, m_.op(OpFSub, f, {one, u}), v});
        return m_.op(OpCompositeConstruct, m_.f32(3), {x, y, part(coord, 2, F)});
    }

    void load_inputs() {
        if (arrayed_input()) {
            if (in_array_)
                for (auto& [i, r] : in_) {
                    if (!r.link) continue;
                    for (u32 v = 0; v < vertices_; ++v) {
                        u32 x = m_.op(OpLoad, m_.f32(4), {m_.op(OpAccessChain, m_.pointer(Input, m_.f32(4)), {r.link, m_.cu(v)})});
                        m_.put(OpStore, {m_.op(OpAccessChain, m_.pointer(Private, m_.f32(4)), {in_array_, m_.cu(v), m_.cu(i)}), x});
                    }
                }
        }
        for (auto& [i, r] : in_) {
            if (arrayed_input()) break;
            if (key_.zero_inputs & (1u << (i & 31))) m_.put(OpStore, {r.var, m_.null(m_.f32(4))});
            else if (!key_.stepped.empty()) {
                const auto e = key_.stepped.find(i);
                if (e != key_.stepped.end()) m_.put(OpStore, {r.var, stepped_attribute(i, e->second)});
            }
            if (r.link && r.var != r.link) {
                u32 v = m_.op(OpLoad, type(T(r.link_type), 4), {r.link});
                // Vulkan fetches BGRX as BGRA. The X byte need not be
                // initialized and must not leak into the vertex alpha.
                if (key_.opaque_inputs & (1u << (i & 31)))
                    v = m_.op(OpCompositeInsert, m_.f32(4), {m_.cf(1), v, 3});
                m_.put(OpStore, {r.var, as(v, T(r.link_type), F, 4)});
            }
            for (auto& s : r.system) {
                std::vector<u32> parts;  // floats, one for each component of the mask
                auto one = [&](u32 v) { parts.push_back(m_.op(OpBitcast, m_.f32(), {v})); };
                switch (s.name) {
                case N_POSITION: {
                    u32 v = m_.op(OpLoad, m_.f32(4), {builtin(BFragCoord, Input, m_.f32(4))});
                    u32 w = m_.op(OpFDiv, m_.f32(), {m_.cf(1), part(v, 3, F)});
                    v = m_.op(OpCompositeInsert, m_.f32(4), {w, v, 3});
                    m_.put(OpStore, {r.var, v});
                    continue;
                }
                case N_VERTEX_ID:
                case N_INSTANCE_ID: {
                    bool vertex = s.name == N_VERTEX_ID;
                    if (!key_.first_instance) m_.cap(4427);  // DrawParameters
                    u32 a = m_.op(OpLoad, m_.sint(), {builtin(vertex ? BVertexIndex : BInstanceIndex, Input, m_.sint())});
                    u32 b = key_.first_instance ? m_.op(OpBitcast, m_.sint(), {draw_parameter(vertex)})
                                                : m_.op(OpLoad, m_.sint(), {builtin(vertex ? BBaseVertex : BBaseInstance, Input, m_.sint())});
                    u32 id = m_.op(OpISub, m_.sint(), {a, b});
                    if (key_.list_offsets) {
                        const u32 offset = m_.op(OpBitcast, m_.sint(), {blend_argument(vertex ? 2 : 3)});
                        id = m_.op(OpIAdd, m_.sint(), {id, offset});
                    }
                    one(id);
                    break;
                }
                case N_PRIMITIVE_ID: one(builtin_uint(BPrimitiveId)); break;
                case N_SAMPLE_INDEX:
                    m_.cap(35);
                    one(builtin_uint(BSampleId));
                    break;
                case N_LAYER:
                    m_.cap(2);
                    one(builtin_uint(BLayer));
                    break;
                case N_VIEWPORT:
                    // A flat register already contains the index. With no
                    // producer Direct3D always selects viewport zero.
                    if (key_.viewport_input == 2) continue;
                    if (key_.viewport_input == 1) {
                        one(m_.cu(0));
                        break;
                    }
                    m_.cap(57);  // MultiViewport
                    one(builtin_uint(BViewportIndex));
                    break;
                case N_FRONT_FACE: {
                    u32 f = builtin(BFrontFacing, Input, m_.bool_());
                    one(m_.op(OpSelect, m_.uint(), {m_.op(OpLoad, m_.bool_(), {f}), m_.cu(~0u), m_.cu(0)}));
                    break;
                }
                case N_CLIP:
                case N_CULL: continue;  // the rasterizer has used them
                default: fail("system value " + std::to_string(s.name) + " as an input");
                }
                u32 k = 0;
                for (u32 c = 0; c < 4; ++c)
                    if (s.mask >> c & 1 && k < parts.size()) put_component(r.var, c, parts[k++]);
            }
            if (in_array_) {
                u32 q = m_.op(OpAccessChain, m_.pointer(Private, m_.f32(4)), {in_array_, m_.cu(i)});
                m_.put(OpStore, {q, m_.op(OpLoad, m_.f32(4), {r.var})});
            }
        }
        if (stage_ == Stage::Domain) {
            for (auto& [i, r] : pc_) {
                if (!r.link) continue;
                u32 v = m_.op(OpLoad, m_.f32(4), {r.link});
                m_.put(OpStore, {r.var, v});
                if (index_pc_) m_.put(OpStore, {m_.op(OpAccessChain, m_.pointer(Private, m_.f32(4)), {patch_array(), m_.cu(i)}), v});
            }
        }
        for (auto& [t, var] : special_) {
            u32 b = t == INPUT_THREAD_ID ? BGlobalInvocationId : t == INPUT_THREAD_GROUP_ID ? BWorkgroupId : t == INPUT_THREAD_ID_IN_GROUP ? BLocalInvocationId : BTessCoord;
            u32 v;
            if (b == BTessCoord) {
                v = m_.op(OpLoad, m_.f32(3), {builtin(b, Input, m_.f32(3))});
                if (key_.rotate_unit_quad && tess_domain_ == 3) v = unit_quad_coordinates(v);
            }
            else v = m_.op(OpBitcast, m_.f32(3), {m_.op(OpLoad, m_.uint(3), {builtin(b, Input, m_.uint(3))})});
            m_.put(OpStore, {var, m_.op(OpCompositeConstruct, m_.f32(4), {v, m_.cf(0)})});
        }
    }

    // Copies the output registers to where Vulkan looks for them: at the end, or for each vertex emitted.
    std::vector<u32> clip_, cull_;  // variables' sizes are known once all is declared
    u32 weighted_source(u32 source) {
        const u32 vec = m_.f32(4), zero = m_.null(vec), one = m_.splat(m_.cf(1), vec, 4);
        const auto it = out_.find(1);
        u32 second = it == out_.end() ? zero : m_.op(OpLoad, vec, {it->second.var});
        if (key_.second_unorm) {
            source = m_.glsl(NClamp, vec, {source, zero, one});
            second = m_.glsl(NClamp, vec, {second, zero, one});
        }
        const auto factor = [&](u32 f) {
            if (!f) return one;
            u32 weight = f < 16 ? source : second;
            if (f < 16 || f >= 18) weight = m_.op(OpVectorShuffle, vec, {weight, weight, 3, 3, 3, 3});
            return (f == 6 || f == 17 || f == 19) ? m_.op(OpFSub, vec, {one, weight}) : weight;
        };
        u32 scale = m_.op(OpVectorShuffle, vec, {factor(key_.second_rgb), factor(key_.second_alpha), 0, 1, 2, 7});
        return m_.op(OpFMul, vec, {source, scale});
    }

    u32 blend_with_tile(u32 source) {
        const u32 vec = m_.f32(4);
        const u32 zero = m_.null(vec);
        const u32 one = m_.splat(m_.cf(1), vec, 4);
        u32 dest;
        if (key_.tile_blend.subpass) {
            m_.cap(kInputAttachment);
            const u32 image = m_.type(OpTypeImage, {m_.f32(), kDimSubpassData, 0, 0, 0, 2, 0});
            if (!subpass_image_) {
                subpass_image_ = m_.global(UniformConstant, image);
                m_.decorate(subpass_image_, InputAttachmentIndex, {0});
                slot(Kind::InputAttachment, Tex2D, 0, kAttachment, subpass_image_);
            }
            const u32 tile = m_.op(OpLoad, image, {subpass_image_});
            dest = m_.op(OpImageRead, vec, {tile, m_.null(m_.sint(2))});
        } else {
            m_.cap(kTileImageColorReadAccessEXT);
            m_.ext("SPV_EXT_shader_tile_image");
            const u32 image = m_.type(OpTypeImage, {m_.f32(), kDimTileImageDataEXT, 0, 0, 0, 2, 0});
            const u32 tile = m_.global(TileImageEXT, image);
            m_.decorate(tile, Location, {0});
            dest = m_.op(OpColorAttachmentReadEXT, vec, {m_.op(OpLoad, image, {tile})});
        }
        const auto second_output = out_.find(1);
        const u32 weight = second_output == out_.end() ? zero : m_.op(OpLoad, vec, {second_output->second.var});

        const bool signed_target = key_.snorm8 & 1;
        if (signed_target)
            dest = m_.glsl(UnpackSnorm4x8, vec, {m_.glsl(PackUnorm4x8, m_.uint(), {dest})});
        const u32 low = signed_target ? m_.splat(m_.cf(-1.f), vec, 4) : zero;
        const auto clamp = [&](u32 v) { return m_.glsl(NClamp, vec, {v, low, one}); };
        source = clamp(source);
        const u32 second = clamp(weight);
        u32 blend_constant = 0;
        const auto constant = [&] {
            if (!blend_constant) blend_constant = clamp(blend_argument(0));
            return blend_constant;
        };
        const auto alpha = [&](u32 v) { return m_.op(OpVectorShuffle, vec, {v, v, 3, 3, 3, 3}); };
        const auto inverse = [&](u32 v) { return m_.op(OpFSub, vec, {one, v}); };
        const auto factor = [&](u32 f) -> u32 {
            switch (f) {
            case 1: return zero;
            case 2: return one;
            case 3: return source;
            case 4: return inverse(source);
            case 5: return alpha(source);
            case 6: return inverse(alpha(source));
            case 7: return alpha(dest);
            case 8: return inverse(alpha(dest));
            case 9: return dest;
            case 10: return inverse(dest);
            case 11: {
                u32 rgb = m_.glsl(NMin, vec, {alpha(source), inverse(alpha(dest))});
                return m_.op(OpVectorShuffle, vec, {rgb, one, 0, 1, 2, 7});
            }
            case 14: return constant();
            case 15: return inverse(constant());
            case 16: return second;
            case 17: return inverse(second);
            case 18: return alpha(second);
            case 19: return inverse(alpha(second));
            default: return one;
            }
        };
        const auto apply = [&](u32 sf, u32 df, u32 op) {
            if (op == 4 || op == 5) return m_.glsl(op == 4 ? NMin : NMax, vec, {source, dest});
            const u32 s = m_.op(OpFMul, vec, {source, factor(sf)});
            const u32 d = m_.op(OpFMul, vec, {dest, factor(df)});
            if (op == 2) return m_.op(OpFSub, vec, {s, d});
            if (op == 3) return m_.op(OpFSub, vec, {d, s});
            return m_.op(OpFAdd, vec, {s, d});
        };
        const auto& blend = key_.tile_blend;
        const u32 rgb = apply(blend.src, blend.dst, blend.op);
        const u32 a = apply(blend.src_alpha, blend.dst_alpha, blend.op_alpha);
        return m_.op(OpVectorShuffle, vec, {rgb, a, 0, 1, 2, 7});
    }

    // On Maleoon, clip and cull distances must be members of the
    // per-vertex interface. Keep each built-in's array length. Distances
    // emulated in the fragment shader stay in their original locations.
    u32 vertex_output_ = 0, vertex_type_ = 0;
    // A standalone PointSize may alias Position on the 916.
    bool block_point() const { return g_block_distances && key_.gs_point_size && gs_out_ == 1; }
    void vertex_block(u32 clip, u32 cull) {
        if (vertex_output_) return;
        const auto pos = m_.f32(4);
        if (block_point()) {
            const auto point = m_.f32();
            if (clip && cull) vertex_type_ = m_.own_type(OpTypeStruct, {pos, point, clip, cull});
            else if (clip || cull) vertex_type_ = m_.own_type(OpTypeStruct, {pos, point, clip ? clip : cull});
            else vertex_type_ = m_.own_type(OpTypeStruct, {pos, point});
            m_.decorate_member(vertex_type_, 1, BuiltIn, {BPointSize});
        } else if (clip && cull) vertex_type_ = m_.own_type(OpTypeStruct, {pos, clip, cull});
        else if (clip || cull) vertex_type_ = m_.own_type(OpTypeStruct, {pos, clip ? clip : cull});
        else vertex_type_ = m_.own_type(OpTypeStruct, {pos});
        m_.decorate(vertex_type_, Block);
        m_.decorate_member(vertex_type_, 0, BuiltIn, {BPosition});
        u32 member = block_point() ? 2 : 1;
        if (clip) m_.decorate_member(vertex_type_, member++, BuiltIn, {BClipDistance});
        if (cull) m_.decorate_member(vertex_type_, member, BuiltIn, {BCullDistance});
        vertex_output_ = m_.global(Output, vertex_type_);
    }
    u32 position_var() {
        if (key_.gs_xfb_block && !vertex_output_) vertex_block(0, 0);
        return vertex_output_ ? vertex_output_ : builtin(BPosition, Output, m_.f32(4));
    }
    u32 position_target() {
        const u32 v = position_var();
        if (!vertex_type_) return v;
        return m_.op(OpAccessChain, m_.pointer(Output, m_.f32(4)), {v, m_.cu(0)});
    }
    void xfb_offset(u32 v, u32 at) {
        // XfbBuffer and XfbStride apply to the block. Offset selects
        // the captured member, never the whole block and member together.
        if (v == vertex_output_) m_.decorate_member(vertex_type_, 0, Offset, {at});
        else m_.decorate(v, Offset, {at});
    }
    u32 viewport_table_ = 0, viewport_reg_ = 0, viewport_component_ = 0;

    // Transform vertices into one physical viewport. The logical clipping
    // rectangle must still be applied in the original homogeneous space.
    // In particular, a triangle overhanging one view must not draw into
    // its neighbour. Keep the original registers for stream output.
    u32 viewport_position(u32 pos, u32 clip_n) {
        const u32 vec = m_.f32(4), f = m_.f32();
        if (!viewport_table_) {
            const u32 a = m_.own_type(OpTypeArray, {vec, m_.cu(3 * 16)});
            m_.decorate(a, ArrayStride, {16});
            const u32 block = m_.own_type(OpTypeStruct, {a});
            m_.decorate(block, Block);
            m_.decorate_member(block, 0, Offset, {0});
            viewport_table_ = m_.global(Uniform, block);
            slot(Kind::Viewports, Buffer, 0, kViewports, viewport_table_);
        }
        u32 reg = out_.at(viewport_reg_).var;
        if (out_array_) reg = m_.op(OpAccessChain, m_.pointer(Private, vec), {out_array_, m_.cu(viewport_reg_)});
        const u32 index = m_.op(OpBitcast, m_.uint(), {get_component(reg, Private, viewport_component_)});
        const u32 in_range = m_.op(OpULessThan, m_.bool_(), {index, m_.cu(16)});
        const u32 safe = m_.op(OpSelect, m_.uint(), {in_range, index, m_.cu(0)});
        const u32 base = m_.op(OpIMul, m_.uint(), {safe, m_.cu(3)});
        const auto row = [&](u32 i) {
            const u32 at = i ? m_.op(OpIAdd, m_.uint(), {base, m_.cu(i)}) : base;
            const u32 p = m_.op(OpAccessChain, m_.pointer(Uniform, vec), {viewport_table_, m_.cu(0), at});
            return m_.op(OpLoad, vec, {p});
        };
        const u32 scale = row(0), bias = row(1), rect = row(2);
        const u32 x = part(pos, 0, F), y = part(pos, 1, F), z = part(pos, 2, F), w = part(pos, 3, F);
        const u32 edge = m_.op(OpVectorTimesScalar, vec, {rect, w});
        const u32 type = m_.array(f, clip_n);
        const u32 array = vertex_output_
            ? m_.op(OpAccessChain, m_.pointer(Output, type), {vertex_output_, m_.cu(1 + u32(block_point()))})
            : builtin(BClipDistance, Output, type);
        m_.cap(32); // ClipDistance
        u32 first = clip_n - (key_.viewport_depth_clip ? 6u : 4u);
        const auto clip = [&](u32 distance) {
            const u32 p = m_.op(OpAccessChain, m_.pointer(Output, f), {array, m_.cu(first++)});
            m_.put(OpStore, {p, distance});
        };
        clip(m_.op(OpFSub, f, {x, part(edge, 0, F)}));
        clip(m_.op(OpFSub, f, {part(edge, 1, F), x}));
        clip(m_.op(OpFSub, f, {y, part(edge, 2, F)}));
        clip(m_.op(OpFSub, f, {part(edge, 3, F), y}));
        if (key_.viewport_depth_clip) {
            clip(z);
            clip(m_.op(OpFSub, f, {w, z}));
        }
        const u32 scaled = m_.op(OpFMul, vec, {pos, scale});
        return m_.op(OpFAdd, vec, {scaled, m_.op(OpVectorTimesScalar, vec, {bias, w})});
    }

    u32 declaration_stream_ = 0;
    bool declared_so_ = false;
    void store_outputs() {
        if (stage_ == Stage::Hull) return;
        u32 clip_n = 0, cull_n = 0, clip = 0, cull = 0;
        for (const auto& [i, r] : out_)
            for (const auto& s : r.system) {
                if (s.name == N_CLIP) clip_n += count(s.mask);
                if (s.name == N_CULL) cull_n += count(s.mask);
            }
        if (info_.remaps_viewport) {
            clip_n += key_.viewport_depth_clip ? 6u : 4u;
            if (clip_n + cull_n > key_.viewport_planes) fail("viewport remap exceeds the clip distance limit");
        }
        if (!key_.feedback_only && g_block_distances && !vertex_output_ && ((!g_no_clip && clip_n) || (!g_no_cull && cull_n))) {
            vertex_block(!g_no_clip && clip_n ? m_.array(m_.f32(), clip_n) : 0,
                         !g_no_cull && cull_n ? m_.array(m_.f32(), cull_n) : 0);
        }
        if (key_.gs_xfb_block && !declared_so_) {
            // The DXBC output declarations identify the register carrying
            // Position. They are complete by the first emit.
            declare_stream_out();
            declared_so_ = true;
        }
        if (key_.gs_point_size && gs_out_ == 1) {
            m_.cap(24);  // GeometryPointSize
            if (block_point() && !vertex_output_) vertex_block(0, 0);
            const u32 point = block_point() ? m_.op(OpAccessChain, m_.pointer(Output, m_.f32()), {vertex_output_, m_.cu(1)})
                                            : builtin(BPointSize, Output, m_.f32());
            m_.put(OpStore, {point, m_.cf(1.f)});
        }
        for (auto& register_entry : out_) {
            const auto i = register_entry.first;
            auto& r = register_entry.second;
            u32 value = 0;
            auto whole = [&] {
                if (value) return value;
                u32 from = r.var;
                Storage st = r.storage;
                if (out_array_) {
                    from = m_.op(OpAccessChain, m_.pointer(Private, m_.f32(4)), {out_array_, m_.cu(i)});
                    st = Private;
                }
                (void)st;
                return value = m_.op(OpLoad, m_.f32(4), {from});
            };
            if (key_.single_coverage && !i && r.link && !info_.writes_coverage) {
                // Some GPUs ignore alpha-to-coverage when multisampling is
                // off. Quantize the original alpha before blending and
                // packing, including on targets which do not store alpha.
                if (!mask_) mask_ = builtin(BSampleMask, Output, m_.array(m_.sint(), 1));
                u32 keep = m_.op(OpFOrdGreaterThanEqual, m_.bool_(), {part(whole(), 3, F), m_.cf(0.5f)});
                u32 bits = m_.op(OpSelect, m_.sint(), {keep, m_.ci(1), m_.ci(0)});
                u32 at = m_.op(OpAccessChain, m_.pointer(Output, m_.sint()), {mask_, m_.cu(0)});
                m_.put(OpStore, {at, bits});
            }
            if (r.link && (r.link != r.var || out_array_)) {
                u32 value = i == 0 && key_.tile_blend.enabled() ? blend_with_tile(whole()) : whole();
                if (i == 0 && (key_.second_rgb || key_.second_alpha)) value = weighted_source(value);
                if (stage_ == Stage::Pixel && i < 8 && (key_.alpha_in_red & (1u << i)))
                    value = m_.op(OpCompositeInsert, m_.f32(4), {part(value, 3, F), value, 0});
                if (stage_ == Stage::Pixel && i < 8 && (key_.snorm8 & (1u << i)))
                    value = m_.glsl(UnpackUnorm4x8, m_.f32(4), {m_.glsl(PackSnorm4x8, m_.uint(), {value})});
                m_.put(OpStore, {r.link, as(value, F, T(r.link_type), 4)});
            }
            for (auto& s : r.system) {
                switch (s.name) {
                case N_POSITION:
                    m_.put(OpStore, {position_target(), info_.remaps_viewport ? viewport_position(whole(), clip_n) : whole()});
                    break;
                case N_LAYER:
                case N_VIEWPORT: {
                    if (s.name == N_VIEWPORT && (key_.viewport_planes || key_.link_all)) break;
                    if (stage_ != Stage::Geometry) {
                        m_.ext("SPV_EXT_shader_viewport_index_layer");
                        m_.cap(5254);
                    } else {
                        m_.cap(s.name == N_LAYER ? 2 : 57);
                    }
                    u32 v = m_.op(OpBitcast, m_.sint(), {part(whole(), u32(__builtin_ctz(s.mask)), F)});
                    m_.put(OpStore, {builtin(s.name == N_LAYER ? BLayer : BViewportIndex, Output, m_.sint()), v});
                    break;
                }
                case N_CLIP:
                case N_CULL: {
                    bool is_clip = s.name == N_CLIP;
                    if (key_.feedback_only || (is_clip ? g_no_clip : g_no_cull)) break;
                    m_.cap(is_clip ? 32 : 33);
                    const auto type = m_.array(m_.f32(), is_clip ? clip_n : cull_n);
                    const u32 member = (is_clip || g_no_clip || !clip_n ? 1 : 2) + u32(block_point());
                    u32 var = vertex_output_ ? m_.op(OpAccessChain, m_.pointer(Output, type), {vertex_output_, m_.cu(member)})
                                         : builtin(is_clip ? BClipDistance : BCullDistance, Output, type);
                    u32& at = is_clip ? clip : cull;
                    for (u32 c = 0; c < 4; ++c)
                        if (s.mask >> c & 1) m_.put(OpStore, {m_.op(OpAccessChain, m_.pointer(Output, m_.f32()), {var, m_.cu(at++)}), part(whole(), c, F)});
                    break;
                }
                case N_PRIMITIVE_ID:
                    m_.put(OpStore, {builtin(BPrimitiveId, Output, m_.sint()), m_.op(OpBitcast, m_.sint(), {part(whole(), u32(__builtin_ctz(s.mask)), F)})});
                    break;
                default: break;  // tessellation factors have their own place
                }
            }
            for (auto& [var, so] : so_) {
                if (so.reg != i) continue;
                std::vector<u32> a{whole(), whole()};
                for (u32 c = 0; c < so.count; ++c) a.push_back(so.first + c);
                m_.put(OpStore, {var, so.count == 1 ? part(whole(), so.first, F) : m_.op(OpVectorShuffle, m_.f32(so.count), a)});
            }
        }
    }

    void declare_stream_out() {
        if (key_.so.empty()) return;
        m_.cap(53);  // TransformFeedback
        m_.mode(11);  // Xfb
        // The 916 driver can overwrite Position if a component output
        // is declared after the per-vertex Xfb block. Declare the block
        // last, retaining every application-specified offset and stride.
        const StreamOut* position = nullptr;
        u32 used = 0;
        // The application can itself use high locations. For extra
        // geometry outputs, reserve every link declared in the DXBC,
        // including ones first written after an earlier EmitVertex.
        u32 at = key_.gs_xfb_block ? 1 : 16;
        for (auto& s : key_.so) {
            if (s.reg == 0xFF) continue;
            u32 v = 0;
            // Capture each complete stream-0 register in place once.
            // Repeated and partial declarations need independent offsets.
            if (key_.gs_xfb_block && !s.stream && !s.first && s.count == 4 &&
                s.reg < 32 && !(used & (1u << s.reg)) && out_.contains(s.reg)) {
                auto& r = output(s.reg);
                if (r.system.empty()) v = r.link;
                else if (r.system.size() == 1 && r.system[0].name == N_POSITION) {
                    position = &s;
                    used |= 1u << s.reg;
                    continue;
                }
                if (v) used |= 1u << s.reg;
            }
            if (!v) {
                v = m_.global(Output, m_.f32(s.count));
                if (key_.gs_xfb_block) {
                    while (out_.contains(at)) {
                        const auto& reg = out_.at(at);
                        if (!reg.link && !reg.plain && !reg.system.empty() && !key_.link_all && !g_no_clip) break;
                        ++at;
                    }
                }
                m_.decorate(v, Location, {at++});
                so_.push_back({v, s});
            }
            m_.decorate(v, XfbBuffer, {s.slot});
            m_.decorate(v, XfbStride, {key_.so_stride[s.slot]});
            xfb_offset(v, s.offset);
            if (s.stream) m_.decorate(v, Stream, {s.stream});
        }
        if (position) {
            const auto v = position_var();
            m_.decorate(v, XfbBuffer, {position->slot});
            m_.decorate(v, XfbStride, {key_.so_stride[position->slot]});
            xfb_offset(v, position->offset);
        }
    }

    // ---- the entry point ----

    // Instrument only a variant used during a statistics query. Count
    // executions before the application can discard a fragment. Helpers
    // have no side effects on the storage buffer. The host may not support
    // 64-bit shader integers, so carry into the second word on overflow.
    void count_pixel() {
        const u32 buffer = m_.global(StorageBuffer, words_block(false));
        slot(Kind::Statistics, Buffer, 0, kStatistics, buffer);
        auto increment = [&](u32 word) {
            const auto at = m_.op(OpAccessChain, m_.pointer(StorageBuffer, m_.uint()), {buffer, m_.cu(0), m_.cu(word)});
            return m_.op(OpAtomicIAdd, m_.uint(), {at, m_.cu(1), m_.cu(0), m_.cu(1)});
        };
        const auto low = increment(0);
        const auto carry = m_.op(OpIEqual, m_.bool_(), {low, m_.cu(~0u)});
        const auto high = m_.id(), done = m_.id();
        m_.put(OpSelectionMerge, {done, 0});
        m_.put(OpBranchConditional, {carry, high, done});
        m_.label(high);
        increment(1);
        m_.put(OpBranch, {done});
        m_.label(done);
    }

    std::vector<u32> entry() {
        static constexpr u32 kModels[] = {4, 0, 3, 1, 2, 5};  // Fragment, Vertex, Geometry, TessellationControl, TessellationEvaluation, GLCompute
        if (stage_ != Stage::Hull && bodies_.empty()) begin(), close_function();
        // Registers that were declared but not used still have a place in the interface.
        if (stage_ == Stage::Pixel)
            for (u32 i = 0; i < 32; ++i)
                if (key_.clip[i]) in_[i].plain = true;
        if (stage_ != Stage::Geometry || !in_array_) for (auto& [i, r] : in_) input(i);
        for (auto& [i, r] : out_) output(i);
        if (stage_ == Stage::Domain)
            for (auto& [i, r] : pc_) {
                patch(i);
                r.link = m_.global(Input, m_.f32(4));
                m_.decorate(r.link, Location, {31 - i});
                m_.decorate(r.link, Patch);
            }
        u32 fn = m_.id(), v = m_.void_();
        m_.put(OpFunction, {v, fn, 0, m_.type(OpTypeFunction, {v})});
        m_.label(m_.id());
        if (key_.count_pixels) count_pixel();
        load_inputs();
        if (stage_ == Stage::Hull) {
            hull_entry();
        } else {
            for (u32 b : bodies_) m_.op(OpFunctionCall, v, {b});
            if (stage_ == Stage::Pixel) clip_pixel();
            if (stage_ != Stage::Geometry && stage_ != Stage::Compute) store_outputs();
        }
        m_.put(OpReturn, {});
        m_.put(OpFunctionEnd, {});
        modes();
        if (stage_ == Stage::Geometry) {
            info_.gs_instances = gs_instances_;
            info_.max_vertices = gs_max_;
            info_.output_arity = gs_out_ == 1 ? 1 : gs_out_ == 3 ? 2 : 3;
        } else if (stage_ == Stage::Hull) {
            info_.output_arity = tess_out_ == 1 ? 1 : tess_out_ == 2 ? 2 : 3;
        }
        if (key_.capture_position) {
            // Capture the actual pre-clip output on GPUs without vertex
            // storage writes. No new shader output location is consumed.
            const auto position = position_var();
            m_.cap(53);  // TransformFeedback
            m_.mode(11);  // Xfb
            m_.decorate(position, XfbBuffer, {0});
            m_.decorate(position, XfbStride, {16});
            xfb_offset(position, 0);
        }
        return m_.finish(kModels[int(stage_)], fn);
    }

    // At the end, so that the pixels beside it had their neighbour. "Not >=" drops what is not a number too.
    void clip_pixel() {
        for (u32 i = 0; i < 32; ++i) {
            if (!key_.clip[i]) continue;
            u32 x = m_.op(OpLoad, m_.f32(4), {in_[i].link});
            for (u32 c = 0; c < 4; ++c) {
                if (!(key_.clip[i] >> c & 1)) continue;
                u32 in = m_.op(OpFOrdGreaterThanEqual, m_.bool_(), {part(x, c, F), m_.cf(0)}), no = m_.id(), yes = m_.id();
                m_.put(OpSelectionMerge, {yes, 0});
                m_.put(OpBranchConditional, {in, yes, no});
                m_.label(no);
                m_.put(OpKill, {});
                m_.label(yes);
            }
        }
    }

    void hull_entry() {
        u32 v = m_.void_();
        bool control = false;
        for (auto& p : phases_)
            if (p.control) {
                control = true;
                m_.op(OpFunctionCall, v, {p.fn});
            }
        if (control && g_block_distances) {
            // Commit each HS output as a full control-point vector. A
            // component store into the varying array can lose the point
            // index on Maleoon and broadcast one value across the patch.
            const u32 me = invocation();
            for (auto& [i, r] : out_) {
                if (!r.var) continue;
                const u32 dst = m_.op(OpAccessChain, m_.pointer(Output, m_.f32(4)), {r.link, me});
                m_.put(OpStore, {dst, m_.op(OpLoad, m_.f32(4), {r.var})});
            }
        }
        if (!control)  // the control points go through as they are, and the bytecode does not say which registers they have
            for (u32 i = 0; i < 32; ++i) {
                if (!(key_.pass >> i & 1)) continue;
                u32 me = invocation();
                u32 x = m_.op(OpLoad, m_.f32(4), {m_.op(OpAccessChain, m_.pointer(Input, m_.f32(4)), {input(i).link, me})});
                m_.put(OpStore, {m_.op(OpAccessChain, m_.pointer(Output, m_.f32(4)), {output(i).link, me}), x});
            }
        m_.put(OpControlBarrier, {m_.cu(2), m_.cu(4), m_.cu(0)});
        u32 first = m_.id(), end = m_.id();
        u32 c = m_.op(OpIEqual, m_.bool_(), {invocation(), m_.cu(0)});
        m_.put(OpSelectionMerge, {end, 0});
        m_.put(OpBranchConditional, {c, first, end});
        m_.label(first);
        for (auto& p : phases_) {
            if (p.control) continue;
            for (u32 i = 0; i < p.instances; ++i) {
                m_.put(OpStore, {instance(), m_.cu(i)});
                m_.op(OpFunctionCall, v, {p.fn});
            }
        }
        u32 outer = 0, inner = 0;
        for (auto& [i, r] : pc_) {
            u32 var = patch(i);
            u32 from = index_pc_ ? m_.op(OpAccessChain, m_.pointer(Private, m_.f32(4)), {patch_array(), m_.cu(i)}) : var;
            u32 x = m_.op(OpLoad, m_.f32(4), {from});
            u32 link = m_.global(Output, m_.f32(4));
            m_.decorate(link, Location, {31 - i});
            m_.decorate(link, Patch);
            m_.put(OpStore, {link, x});
            for (auto& s : r.system) {
                u32 slot, b = BTessLevelOuter;
                switch (s.name) {
                case N_QUAD_U0: case N_QUAD_V0: case N_QUAD_U1: case N_QUAD_V1: slot = s.name - N_QUAD_U0; break;
                case N_TRI_U: case N_TRI_V: case N_TRI_W: slot = s.name - N_TRI_U; break;
                case N_LINE_DENSITY: slot = 0; break;
                case N_LINE_DETAIL: slot = 1; break;
                case N_QUAD_IN_U: case N_TRI_IN: slot = 0; b = BTessLevelInner; break;
                case N_QUAD_IN_V: slot = 1; b = BTessLevelInner; break;
                default: continue;
                }
                u32& lv = b == BTessLevelOuter ? outer : inner;
                if (!lv) {
                    lv = builtin(b, Output, m_.array(m_.f32(), b == BTessLevelOuter ? 4 : 2));
                    m_.decorate(lv, Patch);
                }
                m_.put(OpStore, {m_.op(OpAccessChain, m_.pointer(Output, m_.f32()), {lv, m_.cu(slot)}), part(x, u32(__builtin_ctz(s.mask)), F)});
            }
        }
        m_.put(OpBranch, {end});
        m_.label(end);
    }

    void modes() {
        switch (stage_) {
        case Stage::Pixel:
            m_.mode(7);  // OriginUpperLeft
            if (early_z_) m_.mode(9);
            if (depth_) m_.mode(12);
            break;
        case Stage::Compute: m_.mode(17, {info_.group[0], info_.group[1], info_.group[2]}); break;
        case Stage::Geometry: {
            m_.cap(2);
            u32 in = gs_in_ == 1 ? 19 : gs_in_ == 2 ? 20 : gs_in_ == 3 ? 22 : gs_in_ == 6 ? 21 : 23;
            m_.mode(in);
            m_.mode(gs_out_ == 1 ? 27 : gs_out_ == 3 ? 28 : 29);
            m_.mode(26, {std::max(gs_max_, 1u)});
            m_.mode(0, {gs_instances_});
            break;
        }
        case Stage::Hull:
            m_.cap(3);
            m_.mode(26, {std::max(out_points_, 1u)});
            break;
        case Stage::Domain: m_.cap(3); m_.mode(tess_domain_ == 1 ? 25 : tess_domain_ == 2 ? 22 : 24); break;
        default: break;
        }
        // Partitioning, winding and output primitive belong to the hull shader in Direct3D; Vulkan takes them from either stage.
        if (stage_ == Stage::Hull) {
            // D3D encodes fractional odd before even. SPIR-V enumerates
            // SpacingFractionalEven (2) before SpacingFractionalOdd (3).
            const bool odd = tess_part_ == 3, even = tess_part_ == 4;
            m_.mode(even ? 2 : odd ? 3 : 1);
            m_.mode(tess_out_ == 3 ? 4 : 5);  // clockwise triangles: with y down it is the same winding
            if (tess_out_ == 1) m_.mode(10);
            // Fractional-even spacing never has a one-segment edge.
            info_.unit_quad_possible = tess_domain_ == 3 && !even && tess_out_ >= 3;
            info_.control_points = out_points_;
        }
    }

    // ---- declarations ----

    void slot(Kind k, Dim d, u32 i, u32 base, u32 var, u32 count = 1) {
        m_.decorate(var, DescriptorSet, {set_});
        m_.decorate(var, Binding, {base + i});
        info_.slots.push_back({k, d, u8(i), base + i, count});
    }

    u32 image_type(Dim d, T t, bool storage, u32 format) {
        static constexpr u8 kDims[] = {1, 5, 0, 1, 1, 2, 3, 0, 1, 1, 3};
        bool array = d == Tex1DArray || d == Tex2DArray || d == Tex2DMSArray || d == CubeArray, ms = d == Tex2DMS || d == Tex2DMSArray;
        if (d == Buffer) m_.cap(storage ? 47 : 46);
        if (d == Tex1D || d == Tex1DArray) m_.cap(storage ? 44 : 43);
        if (d == CubeArray) m_.cap(storage ? 34 : 45);
        return m_.type(OpTypeImage, {type(t, 1), kDims[d], 0, array, ms, storage ? 2u : 1u, format});
    }

    T return_type(u32 token) {
        u32 r = token & 0xF;
        return r == 3 ? I : r == 4 ? U : F;
    }

    u32 words_block(bool read_only) {  // struct { uint a[]; }
        u32 a = m_.own_type(OpTypeRuntimeArray, {m_.uint()});
        m_.decorate(a, ArrayStride, {4});
        u32 s = m_.own_type(OpTypeStruct, {a});
        m_.decorate(s, Block);
        m_.decorate_member(s, 0, Offset, {0});
        if (read_only) m_.decorate_member(s, 0, NonWritable);
        return s;
    }

    void declare(u32 op, u32 token) {
        switch (op) {
        case DCL_TEMPS:
            temps_n_ = code_[at_];
            if (calls_ && temps_.empty()) {
                temps_.assign(temps_n_, 0);
                for (u32& t : temps_) t = m_.global(Private, m_.f32(4));
            }
            break;
        case DCL_INDEXABLE_TEMP: {
            IndexTemp& x = x_[code_[at_]];
            x.size = std::max(1u, code_[at_ + 1]);
            if (calls_) x.var = m_.global(Private, m_.array(m_.f32(4), x.size));
            break;
        }
        case DCL_GLOBAL_FLAGS: early_z_ = token >> 13 & 1; break;
        case DCL_CONSTANT_BUFFER: {
            Operand o = operand();
            u32 i = o.idx[0].imm, n = o.idx[1].imm;
            if (!n) n = 4096;
            if (i >= std::size(info_.constants)) fail("constant buffer register out of range");
            info_.constants[i] = n;
            u32 a = m_.own_type(OpTypeArray, {m_.f32(4), m_.cu(n)});
            m_.decorate(a, ArrayStride, {16});
            u32 s = m_.own_type(OpTypeStruct, {a});
            m_.decorate(s, Block);
            m_.decorate_member(s, 0, Offset, {0});
            u32 v = m_.global(Uniform, s);
            slot(Kind::Constants, Buffer, i, kConstants, v);
            cbs_[i] = v;
            break;
        }
        case DCL_SAMPLER: {
            Operand o = operand();
            u32 i = o.idx[0].imm, v = m_.global(UniformConstant, m_.type(OpTypeSampler, {}));
            slot(Kind::Sampler, Unknown, i, kSamplers, v);
            samplers_[i] = v;
            break;
        }
        case DCL_RESOURCE: {
            Dim d = Dim(token >> 11 & 0x1F);
            Operand o = operand();
            u32 i = o.idx[0].imm;
            Resource r;
            r.dim = d;
            r.t = return_type(code_[at_]);
            r.kind = d == Buffer ? Kind::TypedBuffer : Kind::Texture;
            r.image = image_type(d, r.t, false, 0);
            if (auto it = key_.texels.find(i); d == Buffer && it != key_.texels.end()) r.parts = it->second.parts;
            r.var = m_.global(UniformConstant, r.parts > 1 ? m_.array(r.image, r.parts) : r.image);
            slot(r.kind, d, i, kResources, r.var, r.parts);
            srvs_[i] = r;
            break;
        }
        case DCL_RESOURCE_RAW:
        case DCL_RESOURCE_STRUCTURED: {
            Operand o = operand();
            u32 i = o.idx[0].imm;
            Resource r;
            r.kind = Kind::RawBuffer;
            r.t = U;
            r.stride = op == DCL_RESOURCE_STRUCTURED ? code_[at_] : 0;
            r.var = m_.global(StorageBuffer, words_block(true));
            slot(r.kind, Buffer, i, kResources, r.var);
            srvs_[i] = r;
            break;
        }
        case DCL_UAV_TYPED: {
            Dim d = Dim(token >> 11 & 0x1F);
            Operand o = operand();
            u32 i = o.idx[0].imm;
            Resource r;
            r.dim = d;
            r.t = return_type(code_[at_]);
            r.kind = d == Buffer ? Kind::ImageBuffer : Kind::Image;
            u32 format = 0;
            if (uav_use_[i]) format = r.t == F ? 3 : r.t == I ? 24 : 33;  // R32f, R32i, R32ui: only those can be read
            else m_.cap(56);                                              // StorageImageWriteWithoutFormat
            r.image = image_type(d, r.t, true, format);
            r.var = m_.global(UniformConstant, r.image);
            if (token >> 16 & 1) m_.decorate(r.var, Coherent);
            slot(r.kind, d, i, kUavs, r.var);
            uavs_[i] = r;
            break;
        }
        case DCL_UAV_RAW:
        case DCL_UAV_STRUCTURED: {
            Operand o = operand();
            u32 i = o.idx[0].imm;
            Resource r;
            r.kind = Kind::RwBuffer;
            r.t = U;
            r.stride = op == DCL_UAV_STRUCTURED ? code_[at_] : 0;
            r.var = m_.global(StorageBuffer, words_block(false));
            if (token >> 16 & 1) m_.decorate(r.var, Coherent);
            slot(r.kind, Buffer, i, kUavs, r.var);
            if (uav_use_[i] & 4) {
                r.counter = m_.global(StorageBuffer, words_block(false));
                slot(Kind::Counter, Buffer, i, kCounters, r.counter);
            }
            uavs_[i] = r;
            break;
        }
        case DCL_TGSM_RAW:
        case DCL_TGSM_STRUCTURED: {
            Operand o = operand();
            Resource r;
            r.t = U;
            r.stride = op == DCL_TGSM_STRUCTURED ? code_[at_] : 0;
            u32 bytes = r.stride ? r.stride * code_[at_ + 1] : code_[at_];
            r.var = m_.global(Workgroup, m_.array(m_.uint(), std::max(1u, bytes / 4)));
            groups_[o.idx[0].imm] = r;
            break;
        }
        case DCL_THREAD_GROUP:
            for (int i = 0; i < 3; ++i) info_.group[i] = code_[at_ + i];
            break;
        case DCL_INPUT:
        case DCL_INPUT_SGV:
        case DCL_INPUT_SIV:
        case DCL_INPUT_PS:
        case DCL_INPUT_PS_SGV:
        case DCL_INPUT_PS_SIV: declare_input(op, token); break;
        case DCL_OUTPUT:
        case DCL_OUTPUT_SGV:
        case DCL_OUTPUT_SIV:
            // Streams can alias output register numbers. Only declarations
            // from the stream being emitted describe the Vulkan interface.
            if (key_.gs_stream == 0xff || key_.gs_stream == declaration_stream_) declare_output(op);
            break;
        case DCL_GS_INPUT: {
            u32 p = token >> 11 & 0x3F;
            gs_in_ = p;
            vertices_ = p == 6 ? 4 : p == 7 ? 6 : p;
            info_.gs_input = vertices_;
            make_input_array();
            break;
        }
        case DCL_GS_OUTPUT_TOPOLOGY: gs_out_ = token >> 11 & 0x7F; break;
        case DCL_MAX_VERTICES: gs_max_ = code_[at_]; break;
        case DCL_GS_INSTANCES: gs_instances_ = std::max(1u, code_[at_]); break;
        case DCL_INPUT_CONTROL_POINTS:
            vertices_ = token >> 11 & 0x3F;
            if (stage_ == Stage::Hull && key_.patch) vertices_ = key_.patch;
            make_input_array();
            break;
        case DCL_OUTPUT_CONTROL_POINTS: out_points_ = token >> 11 & 0x3F; break;
        case DCL_TESS_DOMAIN: tess_domain_ = token >> 11 & 3; break;
        case DCL_TESS_PARTITIONING: tess_part_ = token >> 11 & 7; break;
        case DCL_TESS_OUTPUT_PRIMITIVE: tess_out_ = token >> 11 & 7; break;
        case DCL_HS_FORK_INSTANCES:
        case DCL_HS_JOIN_INSTANCES: phase_instances_ = code_[at_]; break;
        case DCL_INDEX_RANGE:
        case DCL_HS_MAX_TESSFACTOR: break;
        case DCL_STREAM: declaration_stream_ = operand().idx[0].imm; break;
        case DCL_FUNCTION_BODY:
        case DCL_FUNCTION_TABLE:
        case DCL_INTERFACE: fail("shader interfaces");
        }
    }

    void make_input_array() {
        if (index_in_ && !in_array_) in_array_ = m_.global(Private, m_.array(m_.array(m_.f32(4), 32), std::max(vertices_, 1u)));
    }

    void declare_input(u32 op, u32 token) {
        Operand o = operand();
        switch (o.type) {
        case INPUT:
        case INPUT_CONTROL_POINT: {
            u32 i = o.dims == 2 ? o.idx[1].imm : o.idx[0].imm;
            if (i >= 32) fail("an input register over 31");
            Reg& r = in_[i];
            if (op == DCL_INPUT_PS || (!r.plain && (op == DCL_INPUT_PS_SIV || op == DCL_INPUT_PS_SGV))) r.mode = token >> 11 & 0xF;
            if (op != DCL_INPUT && op != DCL_INPUT_PS) {
                u32 name = code_[at_] & 0xFFFF;
                if (!arrayed_input()) r.system.push_back({name, o.mask});
                if (stage_ == Stage::Pixel && name == N_VIEWPORT && key_.viewport_input == 2) {
                    r.plain = true;
                    r.mode = 1; // constant interpolation
                }
                if (stage_ == Stage::Vertex && name != N_VERTEX_ID && name != N_INSTANCE_ID) r.system.pop_back();
            } else if (stage_ == Stage::Pixel) r.plain = true;
            if (index_in_ && !arrayed_input() && !in_array_) in_array_ = m_.global(Private, m_.array(m_.f32(4), 32));
            break;
        }
        case INPUT_PATCH_CONSTANT: pc_[o.idx[0].imm]; break;
        case INPUT_DOMAIN_POINT:
        case INPUT_THREAD_ID:
        case INPUT_THREAD_GROUP_ID:
        case INPUT_THREAD_ID_IN_GROUP:
            if (!special_[o.type]) special_[o.type] = m_.global(Private, m_.f32(4));
            break;
        default: break;
        }
    }

    void declare_output(u32 op) {
        Operand o = operand();
        switch (o.type) {
        case OUTPUT: {
            u32 i = o.idx[0].imm;
            if (i >= 32) fail("an output register over 31");
            bool pc = stage_ == Stage::Hull && phase_ != HS_CONTROL_POINT_PHASE;
            Reg& r = (pc ? pc_ : out_)[i];
            if (op != DCL_OUTPUT) {
                const u32 name = code_[at_] & 0xFFFF;
                r.system.push_back({name, o.mask});
                if (name == N_VIEWPORT && key_.viewport_planes && !key_.feedback_only) {
                    info_.remaps_viewport = true;
                    viewport_reg_ = i;
                    viewport_component_ = u32(__builtin_ctz(o.mask));
                    r.plain = true;
                }
            } else if (stage_ != Stage::Pixel) r.plain = true;
            if (!pc && index_out_ && !out_array_ && stage_ != Stage::Hull) out_array_ = m_.global(Private, m_.array(m_.f32(4), 32));
            break;
        }
        case OUTPUT_DEPTH:
        case OUTPUT_DEPTH_GREATER_EQUAL:
        case OUTPUT_DEPTH_LESS_EQUAL:
            depth_ = builtin(BFragDepth, Output, m_.f32());
            info_.writes_depth = true;
            if (o.type != OUTPUT_DEPTH) m_.mode(o.type == OUTPUT_DEPTH_GREATER_EQUAL ? 14 : 15);
            break;
        case OUTPUT_COVERAGE_MASK:
            info_.writes_coverage = true;
            mask_ = builtin(BSampleMask, Output, m_.array(m_.sint(), 1));
            break;
        }
    }

    void custom_data() {
        u32 kind = code_[at_] >> 11, words = code_[at_ + 1];
        if (kind != 3 || words <= 2) return;  // only the immediate constant buffer matters
        std::vector<u32> rows;
        for (u32 i = 2; i + 3 < words; i += 4) {
            std::vector<u32> c;
            for (u32 k = 0; k < 4; ++k) c.push_back(float_bits(code_[at_ + i + k]));
            rows.push_back(m_.constant(m_.f32(4), c));
        }
        u32 t = m_.array(m_.f32(4), u32(rows.size()));
        icb_ = m_.global(Private, t, m_.constant(t, rows));
    }

    // ---- instructions ----

    void instruction() {
        u32 start = at_, token = code_[at_], op = opcode(token), next = at_ + length(at_);
        if (op == CUSTOMDATA) {
            custom_data();
            at_ = next;
            return;
        }
        ++at_;
        int off[3] = {0, 0, 0};
        for (u32 e = token; e >> 31;) {
            e = code_[at_++];
            if ((e & 0x3F) == 1)
                for (int i = 0; i < 3; ++i) off[i] = int32_t(e << (19 - 4 * i)) >> 28;  // three signed 4-bit offsets at bit 9
        }
        bool sat = token >> 13 & 1;
        if ((op >= DCL_RESOURCE && op <= DCL_GLOBAL_FLAGS) || (op >= DCL_STREAM && op <= DCL_RESOURCE_STRUCTURED) || op == DCL_GS_INSTANCES) {
            declare(op, token);
        } else if (op == HS_DECLS) {
        } else if (op == HS_CONTROL_POINT_PHASE || op == HS_FORK_PHASE || op == HS_JOIN_PHASE) {
            close_function();
            phase_ = op;
            phase_instances_ = 1;
            temps_n_ = 0;
            x_.clear();
        } else if (op == LABEL) {
            close_function();
            Operand o = operand();
            u32& fn = labels_[o.idx[0].imm];
            if (!fn) fn = m_.id();
            start_function(fn);
        } else {
            // These end the block before them, if it has not ended by itself.
            bool ends = op == CASE || op == DEFAULT || op == ELSE || op == ENDIF || op == ENDLOOP || op == ENDSWITCH;
            if (!ends) begin();
            if (!flow(op, token) && !texture(op, token, off) && !memory(op, token)) arithmetic(op, token, sat);
        }
        (void)start;
        at_ = next;
    }

    u32 test(u32 token) {
        Operand o = operand();
        return m_.op(token >> 18 & 1 ? OpINotEqual : OpIEqual, m_.bool_(), {scalar(o, U), m_.cu(0)});
    }
    void conditional(u32 cond, u32 target_id, void (Translator::*action)(u32)) {
        u32 yes = m_.id(), no = m_.id();
        m_.put(OpSelectionMerge, {no, 0});
        m_.put(OpBranchConditional, {cond, yes, no});
        label(yes);
        (this->*action)(target_id);
        label(no);
    }
    void leave(u32) {
        m_.put(OpReturn, {});
        open_ = false;
    }
    void jump(u32 to) { branch(to); }
    u32 break_target() {
        for (size_t i = blocks_.size(); i--;)
            if (blocks_[i].kind != Nest::If) return blocks_[i].merge;
        fail("a break outside a loop");
    }
    u32 continue_target() {
        for (size_t i = blocks_.size(); i--;)
            if (blocks_[i].kind == Nest::Loop) return blocks_[i].other;
        fail("a continue outside a loop");
    }

    bool flow(u32 op, u32 token) {
        switch (op) {
        case NOP: return true;
        case IF: {
            u32 c = test(token);
            Nest b;
            b.kind = Nest::If;
            b.merge = m_.id();
            b.other = m_.id();
            u32 then = m_.id();
            m_.put(OpSelectionMerge, {b.merge, 0});
            m_.put(OpBranchConditional, {c, then, b.other});
            label(then);
            blocks_.push_back(b);
            return true;
        }
        case ELSE:
            branch(blocks_.back().merge);
            label(blocks_.back().other);
            blocks_.back().has_else = true;
            return true;
        case ENDIF: {
            Nest b = blocks_.back();
            blocks_.pop_back();
            branch(b.merge);
            if (!b.has_else) {
                label(b.other);
                branch(b.merge);
            }
            label(b.merge);
            return true;
        }
        case LOOP: {
            Nest b;
            b.kind = Nest::Loop;
            b.header = m_.id();
            b.merge = m_.id();
            b.other = m_.id();
            branch(b.header);
            label(b.header);
            m_.put(OpLoopMerge, {b.merge, b.other, 0});
            u32 body = m_.id();
            branch(body);
            label(body);
            blocks_.push_back(b);
            return true;
        }
        case ENDLOOP: {
            Nest b = blocks_.back();
            blocks_.pop_back();
            branch(b.other);
            label(b.other);
            branch(b.header);
            label(b.merge);
            return true;
        }
        case BREAK: branch(break_target()); return true;
        case BREAKC: conditional(test(token), break_target(), &Translator::jump); return true;
        case CONTINUE: branch(continue_target()); return true;
        case CONTINUEC: conditional(test(token), continue_target(), &Translator::jump); return true;
        case SWITCH: {
            Operand o = operand();
            Nest b;
            b.kind = Nest::Switch;
            b.selector = scalar(o, U);
            b.merge = m_.id();
            b.patch = m_.code_size();
            blocks_.push_back(b);
            open_ = false;
            return true;
        }
        case CASE:
        case DEFAULT: {
            Nest& b = blocks_.back();
            u32 l;
            if (b.last_label && b.last_case == m_.code_size()) {
                l = b.last_label;
            } else {
                l = m_.id();
                branch(l);
                label(l);
            }
            b.last_label = l;
            b.last_case = m_.code_size();
            if (op == DEFAULT) b.def = l;
            else {
                Operand o = operand();
                b.cases.push_back({o.imm[0], l});
            }
            return true;
        }
        case ENDSWITCH: {
            Nest b = blocks_.back();
            blocks_.pop_back();
            branch(b.merge);
            m_.insert_switch(b.patch, b.selector, b.merge, b.def ? b.def : b.merge, b.cases);
            label(b.merge);
            return true;
        }
        case RET: leave(0); return true;
        case RETC: conditional(test(token), 0, &Translator::leave); return true;
        case CALL:
        case CALLC: {
            u32 c = op == CALLC ? test(token) : 0;
            Operand o = operand();
            u32& fn = labels_[o.idx[0].imm];
            if (!fn) fn = m_.id();
            u32 no = m_.id();
            if (c) {
                u32 yes = m_.id();
                m_.put(OpSelectionMerge, {no, 0});
                m_.put(OpBranchConditional, {c, yes, no});
                label(yes);
            }
            m_.op(OpFunctionCall, m_.void_(), {fn});
            if (c) {
                branch(no);
                label(no);
            }
            return true;
        }
        case DISCARD: {
            info_.has_discard = true;
            if (!g_kill) {
                m_.ext("SPV_EXT_demote_to_helper_invocation");
                m_.cap(5379);
            }
            u32 c = test(token), yes = m_.id(), no = m_.id();
            m_.put(OpSelectionMerge, {no, 0});
            m_.put(OpBranchConditional, {c, yes, no});
            label(yes);
            if (g_kill) {
                m_.put(OpKill, {});
            } else {
                m_.put(OpDemoteToHelperInvocation, {});
                branch(no);
            }
            label(no);
            return true;
        }
        case EMIT: store_outputs(); m_.put(OpEmitVertex, {}); return true;
        case CUT: m_.put(OpEndPrimitive, {}); return true;
        case EMITTHENCUT: store_outputs(); m_.put(OpEmitVertex, {}); m_.put(OpEndPrimitive, {}); return true;
        case EMIT_STREAM:
        case CUT_STREAM:
        case EMITTHENCUT_STREAM: {
            u32 s = operand().idx[0].imm;
            if (key_.gs_stream != 0xff) {
                if (s != key_.gs_stream) return true;
                s = 0;
            }
            if (op != CUT_STREAM) store_outputs();
            if (s) m_.cap(54);  // GeometryStreams
            if (op != CUT_STREAM) s ? m_.put(OpEmitStreamVertex, {m_.cu(s)}) : m_.put(OpEmitVertex, {});
            if (op != EMIT_STREAM) s ? m_.put(OpEndStreamPrimitive, {m_.cu(s)}) : m_.put(OpEndPrimitive, {});
            return true;
        }
        case SYNC: {
            u32 f = token >> 11 & 0xF;  // 1 threads, 2 group memory, 4 UAVs of the group, 8 UAVs
            u32 what = 8 | (f & 2 ? 0x100 : 0) | (f & 0xC ? 0x40 | 0x800 : 0), scope = f & 8 ? 1 : 2;
            if (stage_ != Stage::Compute) f &= ~1u, scope = 1;
            if (f & 1) m_.put(OpControlBarrier, {m_.cu(2), m_.cu(scope), m_.cu(what)});
            else m_.put(OpMemoryBarrier, {m_.cu(scope), m_.cu(what)});
            return true;
        }
        }
        return false;
    }

    // ---- textures ----

    static u32 coords(Dim d) {
        static constexpr u8 n[] = {0, 1, 1, 2, 2, 3, 3, 2, 3, 3, 4};
        return n[d];
    }
    static u32 spatial(Dim d) {
        static constexpr u8 n[] = {0, 1, 1, 2, 2, 3, 3, 1, 2, 2, 3};
        return n[d];
    }
    static u32 low(u32 n) { return (1u << n) - 1; }

    Resource& resource(const Operand& o) {
        auto& set = o.type == UNORDERED_ACCESS_VIEW ? uavs_ : o.type == THREAD_GROUP_SHARED_MEMORY ? groups_ : srvs_;
        auto it = set.find(o.idx[0].imm);
        if (it == set.end()) fail("a resource that was not declared");
        return it->second;
    }
    u32 prefix_of(const Operand& o, const Resource& r) {
        if (r.kind != Kind::TypedBuffer) return 0;
        auto it = key_.texels.find(o.idx[0].imm);
        return it == key_.texels.end() ? 0 : it->second.prefix;
    }
    u32 image(const Resource& r, u32 part = 0) {
        return m_.op(OpLoad, r.image, {r.parts > 1 ? m_.op(OpAccessChain, m_.pointer(UniformConstant, r.image), {r.var, m_.cu(part)}) : r.var});
    }
    // How many texels a typed buffer has, with those before its first.
    u32 texel_count(const Resource& r) {
        m_.cap(50);  // ImageQuery
        u32 n = m_.op(OpBitcast, m_.uint(), {m_.op(OpImageQuerySize, m_.sint(), {image(r, r.parts - 1)})});
        return r.parts > 1 ? m_.op(OpIAdd, m_.uint(), {n, m_.cu((r.parts - 1) << g_view_bits)}) : n;
    }
    // A texel of a buffer in several views. The views are named one by one, since not every GPU can compute which it is.
    u32 fetch_part(const Resource& r, u32 at) {
        const u32 t = type(r.t, 4), i = m_.op(OpBitcast, m_.uint(), {at});
        const u32 which = m_.op(OpShiftRightLogical, m_.uint(), {i, m_.cu(g_view_bits)});
        const u32 in = m_.op(OpBitcast, m_.sint(), {m_.op(OpBitwiseAnd, m_.uint(), {i, m_.cu((1u << g_view_bits) - 1)})});
        const u32 merge = m_.id(), beyond = m_.id();
        std::vector<u32> cases{which, beyond}, values{m_.null(t), beyond};
        for (u32 p = 0; p < r.parts; ++p) cases.push_back(p), cases.push_back(m_.id());
        m_.put(OpSelectionMerge, {merge, 0});
        m_.put(OpSwitch, cases);
        for (u32 p = 0; p < r.parts; ++p) {
            const u32 here = cases[3 + p * 2];
            m_.label(here);
            values.push_back(m_.op(OpImageFetch, t, {image(r, p), in}));
            values.push_back(here);
            m_.put(OpBranch, {merge});
        }
        m_.label(beyond);
        m_.put(OpBranch, {merge});
        m_.label(merge);
        return m_.op(OpPhi, t, values);
    }

    u32 white_image(Resource& r, u32 i) {
        const u32 sampler = m_.type(OpTypeSampler, {});
        if (!white_.count(i)) {
            // Extra samplers are allocated only for referenced custom slots.
            if (samplers_.size() + white_.size() >= key_.sampler_limit) return 0;
            white_[i] = m_.global(UniformConstant, sampler);
            slot(Kind::Sampler, Unknown, i, kBorder, white_[i]);
        }
        return m_.op(OpSampledImage, m_.type(OpTypeSampledImage, {r.image}),
                     {image(r), m_.op(OpLoad, sampler, {white_[i]})});
    }

    // D3D comparison functions take the shader's reference as their left operand.
    u32 depth_test(u32 func, u32 ref, u32 depth, int n = 1) {
        const auto t = m_.bool_(n);
        switch (func) {
        case 2: return m_.op(OpFOrdLessThan, t, {ref, depth});
        case 3: return m_.op(OpFOrdEqual, t, {ref, depth});
        case 4: return m_.op(OpFOrdGreaterThanEqual, t, {depth, ref});
        case 5: return m_.op(OpFOrdGreaterThan, t, {ref, depth});
        case 6: return m_.op(OpFUnordNotEqual, t, {ref, depth});
        case 7: return m_.op(OpFOrdGreaterThanEqual, t, {ref, depth});
        default: fail("invalid comparison function");
        }
    }

    // Return a safe texel coordinate and separately track border taps. A
    // half-texel reflection maps -1 to 0, -2 to 1, and so on.
    u32 address(u32 at, u32 size, u32 mode, u32& outside) {
        const u32 t = m_.sint(), b = m_.bool_();
        const u32 negative = m_.op(OpSLessThan, b, {at, m_.ci(0)});
        const u32 last = m_.op(OpISub, t, {size, m_.ci(1)});
        if (mode == 4) {
            u32 beyond = m_.op(OpLogicalOr, b, {negative, m_.op(OpSGreaterThan, b, {at, last})});
            outside = outside ? m_.op(OpLogicalOr, b, {outside, beyond}) : beyond;
        }
        if (mode == 3 || mode == 4)
            return m_.glsl(SMin, t, {last, m_.glsl(SMax, t, {at, m_.ci(0)})});
        const u32 folded = m_.op(OpSelect, t, {negative, m_.op(OpNot, t, {at}), at});
        if (mode == 5) return m_.glsl(SMin, t, {last, folded});
        const u32 period = mode == 2 ? m_.op(OpIAdd, t, {size, size}) : size;
        auto as_u = [&](u32 x) { return m_.op(OpBitcast, m_.uint(), {x}); };
        const u32 k = m_.op(OpBitcast, t, {m_.op(OpUMod, m_.uint(), {as_u(folded), as_u(period)})});
        const u32 flip = mode == 2 ? m_.op(OpSGreaterThanEqual, b, {k, size}) : negative;
        return m_.op(OpSelect, t, {flip, m_.op(OpISub, t, {m_.op(OpISub, t, {period, m_.ci(1)}), k}), k});
    }

    // OpImage*Dref* on a color format without the comparison feature is
    // invalid. Fetch the red component and compare each tap before filtering.
    // The image stays in its original layout and no extra descriptor is used.
    u32 color_comparison(Op op, Resource& r, const ColorComparison& s, const std::vector<u32>& a) {
        const bool gather = op == OpImageDrefGather, implicit = op == OpImageSampleDrefImplicitLod;
        const int axes = int(spatial(r.dim)), components = int(coords(r.dim));
        if (s.func == 1 || s.func == 8) return fs(s.func == 8 ? 1.f : 0.f, gather ? 4 : 1);
        m_.cap(50);  // ImageQuery
        const u32 f = m_.f32(), t = m_.sint(), img = image(r);
        const u32 zero = m_.cf(0), one = m_.cf(1);
        const u32 ref = s.unorm ? m_.glsl(NClamp, f, {a[2], zero, one}) : a[2];
        const bool min_linear = s.filter & 0x10, mag_linear = s.filter & 4, mip_linear = s.filter & 1;
        auto mix = [&](u32 x, u32 y, u32 frac) {
            return m_.op(OpFAdd, f, {x, m_.op(OpFMul, f, {frac, m_.op(OpFSub, f, {y, x})})});
        };
        u32 lod = zero, use_min = 0, levels = 0;
        if (implicit && (!s.single_level || min_linear != mag_linear)) {
            u32 uv = a[1];
            if (axes != components)
                uv = axes == 1 ? part(uv, 0, F) : m_.op(OpVectorShuffle, m_.f32(2), {uv, uv, 0, 1});
            const u32 query = m_.op(OpImageQueryLod, m_.f32(2), {a[0], uv});
            lod = part(query, 0, F);
            if (min_linear != mag_linear) use_min = m_.op(OpFOrdGreaterThan, m_.bool_(), {part(query, 1, F), zero});
        } else if (!gather) lod = m_.cf(s.min_lod);
        if (!gather && !s.single_level) {
            levels = m_.op(OpImageQueryLevels, t, {img});
            const u32 last = m_.op(OpConvertSToF, f, {m_.op(OpISub, t, {levels, m_.ci(1)})});
            if (!mip_linear && !implicit) lod = m_.glsl(RoundEven, f, {lod});
            lod = m_.glsl(NClamp, f, {lod, zero, last});
        }
        auto at_level = [&](u32 mip, bool linear) {
            const u32 extent = m_.op(OpImageQuerySizeLod, m_.sint(components), {img, mip});
            u32 size[2]{}, origin[2]{}, weight[2]{}, layer = 0;
            for (int i = 0; i < axes; ++i) {
                size[i] = components == 1 ? extent : part(extent, i, I);
                u32 x = components == 1 ? a[1] : part(a[1], i, F);
                x = m_.op(OpFMul, f, {x, m_.op(OpConvertSToF, f, {size[i]})});
                if (linear) x = m_.op(OpFSub, f, {x, m_.cf(.5f)});
                weight[i] = m_.glsl(Fract, f, {x});
                origin[i] = m_.op(OpConvertFToS, t, {m_.glsl(Floor, f, {x})});
                if (a.size() > 3 && (a[3] & (8 | 16))) {
                    const u32 offset = axes == 1 ? a.back() : part(a.back(), i, I);
                    origin[i] = m_.op(OpIAdd, t, {origin[i], offset});
                }
            }
            if (components != axes) {
                const u32 z = m_.glsl(RoundEven, f, {part(a[1], axes, F)});
                layer = m_.op(OpConvertFToS, t, {z});
                u32 unused = 0;
                layer = address(layer, part(extent, axes, I), 3, unused);
            }
            auto tap = [&](int x, int y) {
                u32 outside = 0;
                std::vector<u32> xy;
                for (int i = 0; i < axes; ++i) {
                    u32 at = origin[i];
                    if (i ? y : x) at = m_.op(OpIAdd, t, {at, m_.ci(1)});
                    xy.push_back(address(at, size[i], s.address[i], outside));
                }
                if (layer) xy.push_back(layer);
                u32 depth = part(m_.op(OpImageFetch, m_.f32(4), {img, vec(xy, I), 2, mip}), 0, F);
                if (outside) depth = m_.op(OpSelect, f, {outside, float_bits(s.border), depth});
                return m_.op(OpSelect, f, {depth_test(s.func, ref, depth), one, zero});
            };
            const u32 p00 = tap(0, 0);
            if (!linear) return p00;
            const u32 p10 = tap(1, 0);
            if (axes == 1) return mix(p00, p10, weight[0]);
            const u32 p01 = tap(0, 1), p11 = tap(1, 1);
            if (gather) return vec({p01, p11, p10, p00}, F);
            return mix(mix(p00, p10, weight[0]), mix(p01, p11, weight[0]), weight[1]);
        };
        auto filtered = [&](u32 mip) {
            if (gather) return at_level(mip, true);
            if (!use_min) return at_level(mip, s.min_lod > 0 || implicit ? min_linear : mag_linear);
            const u32 mn = at_level(mip, min_linear), mg = at_level(mip, mag_linear);
            return m_.op(OpSelect, f, {use_min, mn, mg});
        };
        if (gather || s.single_level) return filtered(m_.ci(0));
        const u32 mip = m_.op(OpConvertFToS, t, {lod});
        const u32 first = filtered(mip);
        if (!mip_linear) return first;
        const u32 next = m_.glsl(SMin, t, {m_.op(OpIAdd, t, {mip, m_.ci(1)}), m_.op(OpISub, t, {levels, m_.ci(1)})});
        return mix(first, filtered(next), m_.glsl(Fract, f, {lod}));
    }

    // The bounded fallback for more cubes than we can bind individually.
    // Convert the major axis to the D3D face number and normalized (s,t).
    // Like other 2D arrays this filters within a face, not across its seam.
    u32 cube_face(u32 at, u32 layer) {
        const auto f = m_.f32(), b = m_.bool_(), zero = m_.cf(0);
        auto ge = [&](u32 x, u32 y) { return m_.op(OpFOrdGreaterThanEqual, b, {x, y}); };
        auto pick = [&](u32 c, u32 x, u32 y) { return m_.op(OpSelect, f, {c, x, y}); };
        auto neg = [&](u32 x) { return m_.op(OpFNegate, f, {x}); };
        const auto x = part(at, 0, F), y = part(at, 1, F), z = part(at, 2, F);
        const auto ax = m_.glsl(FAbs, f, {x}), ay = m_.glsl(FAbs, f, {y}), az = m_.glsl(FAbs, f, {z});
        const auto major = m_.glsl(NMax, f, {az, m_.glsl(NMax, f, {ax, ay})});
        const auto face_z = ge(az, major), face_y = ge(ay, ax);
        const auto axis = pick(face_z, z, pick(face_y, y, x));
        const auto pos = ge(axis, zero);
        const auto face = pick(face_z, m_.cf(4), pick(face_y, m_.cf(2), zero));
        const auto slice = m_.op(OpFAdd, f, {m_.op(OpFMul, f, {layer, m_.cf(6)}),
                                              m_.op(OpFAdd, f, {face, pick(pos, zero, m_.cf(1))})});
        const auto s = pick(face_z, pick(pos, x, neg(x)), pick(face_y, x, pick(pos, neg(z), z)));
        const auto t = pick(face_z, neg(y), pick(face_y, pick(pos, z, neg(z)), neg(y)));
        auto uv = [&](u32 v) {
            return m_.op(OpFAdd, f, {m_.cf(.5f), m_.op(OpFMul, f, {m_.cf(.5f), m_.op(OpFDiv, f, {v, major})})});
        };
        return vec({uv(s), uv(t), slice}, F);
    }

    u32 compare_cube_array(Op op, u32 index, const Operand& smp, std::vector<u32>& a) {
        if (std::find(info_.cube_slots.begin(), info_.cube_slots.end(), index) == info_.cube_slots.end())
            info_.cube_slots.push_back(index);
        const bool gather = op == OpImageDrefGather;
        const u32 result = m_.f32(gather ? 4 : 1);
        auto plan = key_.shadow_cubes.find(index);
        if (plan == key_.shadow_cubes.end()) return m_.null(result);  // first translation or unbound
        const bool faces = plan->second == kCubeFaces;
        auto& r = shadow_cubes_[index];
        if (!r.var) {
            r.dim = faces ? Tex2DArray : Cube;
            r.parts = faces ? 1 : plan->second;
            r.image = image_type(r.dim, F, false, 0);
            r.var = m_.global(UniformConstant, r.parts > 1 ? m_.array(r.image, r.parts) : r.image);
            slot(Kind::Texture, r.dim, index, kShadowCubes, r.var, r.parts);
        }
        const auto sampler = m_.op(OpLoad, m_.type(OpTypeSampler, {}), {samplers_[smp.idx[0].imm]});
        auto sample = [&](u32 cube) {
            a[0] = m_.op(OpSampledImage, m_.type(OpTypeSampledImage, {r.image}), {image(r, cube), sampler});
            return m_.op(op, result, a);
        };
        // A cube-array coordinate's W is the layer. A regular cube leaves
        // W available for the reference required by the Maleoon compiler.
        const auto layer = m_.glsl(RoundEven, m_.f32(), {part(a[1], 3, F)});
        if (faces) {
            m_.cap(50);
            const u32 size = m_.op(OpImageQuerySizeLod, m_.sint(3), {image(r), m_.ci(0)});
            const u32 limit = m_.op(OpFSub, m_.f32(), {m_.op(OpFDiv, m_.f32(),
                {m_.op(OpConvertSToF, m_.f32(), {part(size, 2, I)}), m_.cf(6)}), m_.cf(1)});
            a[1] = cube_face(a[1], m_.glsl(NClamp, m_.f32(), {layer, m_.cf(0), limit}));
            return sample(0);
        }
        a[1] = gather ? m_.op(OpVectorShuffle, m_.f32(3), {a[1], a[1], 0, 1, 2})
                      : m_.op(OpCompositeInsert, m_.f32(4), {a[2], a[1], 3});
        if (r.parts == 1) return sample(0);
        const u32 clamped = m_.glsl(NClamp, m_.f32(), {layer, m_.cf(0), m_.cf(float(r.parts - 1))});
        const u32 which = m_.op(OpConvertFToU, m_.uint(), {clamped});
        if (op == OpImageSampleDrefExplicitLod) {
            // Level-zero sampling is independent of derivatives. Use a
            // switch so each lane samples only the requested shadow map.
            const auto merge = m_.id();
            std::vector<u32> cases{which, m_.id()}, values;
            for (u32 i = 1; i < r.parts; ++i) cases.push_back(i), cases.push_back(m_.id());
            m_.put(OpSelectionMerge, {merge, 0});
            m_.put(OpSwitch, cases);
            for (u32 i = 0; i < r.parts; ++i) {
                const auto here = cases[i * 2 + 1];
                m_.label(here);
                values.push_back(sample(i)), values.push_back(here);
                m_.put(OpBranch, {merge});
            }
            m_.label(merge);
            return m_.op(OpPhi, result, values);
        }
        // Implicit derivatives have to be taken in uniform control flow.
        u32 value = sample(0);
        for (u32 i = 1; i < r.parts; ++i) {
            u32 use = m_.op(OpIEqual, m_.bool_(), {which, m_.cu(i)});
            if (gather) use = m_.op(OpCompositeConstruct, m_.bool_(4), {use, use, use, use});
            value = m_.op(OpSelect, result, {use, sample(i), value});
        }
        return value;
    }

    u32 sample_depth(Op op, Resource& r, const Operand& res, const Operand& smp, std::vector<u32>& args) {
        const auto slot = res.idx[0].imm, sampler = smp.idx[0].imm;
        if (slot < 128 && sampler < 16 && (r.dim == Tex1D || r.dim == Tex1DArray || r.dim == Tex2D || r.dim == Tex2DArray)) {
            const u32 pair = (slot << 4) | sampler;
            if (std::find(info_.comparisons.begin(), info_.comparisons.end(), pair) == info_.comparisons.end())
                info_.comparisons.push_back(pair);
            if (auto i = key_.color_comparisons.find(pair); i != key_.color_comparisons.end())
                return color_comparison(op, r, i->second, args);
        }
        if (g_pack_cube_reference && r.dim == CubeArray)
            return compare_cube_array(op, slot, smp, args);
        // Maleoon 916 also reads Dref from the unused W coordinate of a
        // cube sample. Keep the explicit SPIR-V operand. For cube arrays
        // W is the layer, and gather uses a different sampling instruction.
        if (g_pack_cube_reference && r.dim == Cube && op != OpImageDrefGather)
            args[1] = m_.op(OpCompositeConstruct, m_.f32(4), {args[1], args[2]});
        const int n = op == OpImageDrefGather ? 4 : 1;
        const u32 t = m_.f32(n), base = m_.op(op, t, args);
        const auto i = smp.idx[0].imm;
        const auto it = key_.borders.find(i);
        if (it == key_.borders.end() || !it->second.compare || r.dim == Cube || r.dim == CubeArray) return base;
        const u32 white = white_image(r, i);
        if (!white) return base;
        const u32 func = it->second.compare, ref = args[2];
        const u32 pass = depth_test(func, ref, float_bits(it->second.bits[0]));
        if (func != 3 && func != 6) {
            // The comparison is monotone in depth. For any border in [0,1],
            // either the zero or the one border gives exactly the required
            // result before PCF. Leave filtering, gradients and LOD to Vulkan.
            args[0] = white;
            const u32 other = m_.op(op, t, args);
            const bool increasing = func == 2 || func == 4;
            const u32 mask = n == 1 ? pass : m_.op(OpCompositeConstruct, m_.bool_(n), {pass, pass, pass, pass});
            return m_.op(OpSelect, t, {mask, increasing ? other : base, increasing ? base : other});
        }

        // Equality and inequality need the border weight. At reference
        // one (equal) or zero (not equal), white passes and black fails.
        args[2] = m_.cf(func == 3 ? 1.f : 0.f);
        const u32 black_result = m_.op(op, t, args);
        args[0] = white;
        const u32 weight = m_.op(OpFSub, t, {m_.op(op, t, args), black_result});
        const u32 black_pass = depth_test(func, ref, m_.cf(0));
        const u32 delta = m_.op(OpFSub, m_.f32(), {m_.op(OpSelect, m_.f32(), {pass, m_.cf(1), m_.cf(0)}),
                                                  m_.op(OpSelect, m_.f32(), {black_pass, m_.cf(1), m_.cf(0)})});
        return m_.op(OpFAdd, t, {base, m_.op(n == 1 ? OpFMul : OpVectorTimesScalar, t, {weight, delta})});
    }

    // With ordinary filtering, a white-border sample minus a transparent-black
    // one is the border weight. Both reads use the original gradients, offsets,
    // mip selection and address modes, even at the corner of an array layer.
    u32 sample_color(Op op, Resource& r, const Operand& smp, std::vector<u32>& args) {
        const u32 t = type(r.t, 4);
        const u32 base = m_.op(op, t, args);
        if (key_.borders.empty() || r.t != F || r.dim == Cube || r.dim == CubeArray) return base;
        const u32 i = smp.idx[0].imm;
        const auto border = key_.borders.find(i);
        if (border == key_.borders.end()) return base;
        const u32 white = white_image(r, i);
        if (!white) return base;
        args[0] = white;
        const u32 weight = m_.op(OpFSub, t, {m_.op(op, t, args), base});
        const auto& c = border->second.bits;
        const u32 color = op == OpImageGather ? m_.splat(float_bits(c[smp.swizzle[0]]), t, 4) :
            m_.constant(t, {float_bits(c[0]), float_bits(c[1]), float_bits(c[2]), float_bits(c[3])});
        return m_.op(OpFAdd, t, {base, m_.op(OpFMul, t, {weight, color})});
    }

    u32 sampling_position(const Operand& at, Dim dim) {
        const u32 size = coords(dim), axes = spatial(dim);
        const u32 v = src(at, low(size), F);
        if (axes == size) return v;
        // Floating array indices use nearest-even rounding in Direct3D.
        // On Maleoon a half-integer passed directly can pick the next slice.
        const u32 layer = m_.glsl(RoundEven, m_.f32(), {part(v, axes, F)});
        return m_.op(OpCompositeInsert, m_.f32(size), {layer, v, axes});
    }

    bool texture(u32 op, u32 token, const int* off) {
        bool offsets = off[0] || off[1] || off[2];
        auto offset_constant = [&](Dim d) {
            int n = int(spatial(d));
            std::vector<u32> p;
            for (int i = 0; i < n; ++i) p.push_back(m_.ci(off[i]));
            return n == 1 ? p[0] : m_.constant(m_.sint(n), p);
        };
        switch (op) {
        case SAMPLE: case SAMPLE_B: case SAMPLE_L: case SAMPLE_D: case SAMPLE_C: case SAMPLE_C_LZ: {
            Operand to = operand(), at = operand(), res = operand(), smp = operand();
            Resource& r = resource(res);
            u32 si = m_.op(OpSampledImage, m_.type(OpTypeSampledImage, {r.image}), {image(r), m_.op(OpLoad, m_.type(OpTypeSampler, {}), {samplers_[smp.idx[0].imm]})});
            u32 xy = sampling_position(at, r.dim);
            std::vector<u32> a{si, xy}, more;
            u32 bits = 0;
            bool lod = false;
            if (op == SAMPLE_C || op == SAMPLE_C_LZ) a.push_back(scalar(operand(), F));
            if (op == SAMPLE_B) bits |= 1, more.push_back(scalar(operand(), F));
            if (op == SAMPLE_L) bits |= 2, lod = true, more.push_back(scalar(operand(), F));
            if (op == SAMPLE_C_LZ) bits |= 2, lod = true, more.push_back(m_.cf(0));
            if (op == SAMPLE_D) {
                bits |= 4;
                lod = true;
                more.push_back(src(operand(), low(spatial(r.dim)), F));
                more.push_back(src(operand(), low(spatial(r.dim)), F));
            }
            if (!lod && stage_ != Stage::Pixel) bits = 2, lod = true, more = {m_.cf(0)};
            if (offsets && r.dim != Cube && r.dim != CubeArray) bits |= 8, more.push_back(offset_constant(r.dim));
            if (bits) a.push_back(bits), a.insert(a.end(), more.begin(), more.end());
            if (op == SAMPLE_C || op == SAMPLE_C_LZ) {
                u32 v = sample_depth(lod ? OpImageSampleDrefExplicitLod : OpImageSampleDrefImplicitLod, r, res, smp, a);
                int n = count(to.mask);
                store(to, n == 1 ? v : m_.op(OpCompositeConstruct, m_.f32(n), std::vector<u32>(n, v)), F);
            } else {
                store4(to, res, sample_color(lod ? OpImageSampleExplicitLod : OpImageSampleImplicitLod, r, smp, a), r.t);
            }
            return true;
        }
        case GATHER4: case GATHER4_C: case GATHER4_PO: case GATHER4_PO_C: {
            Operand to = operand(), at = operand(), po;
            bool programmed = op == GATHER4_PO || op == GATHER4_PO_C;
            if (programmed) po = operand();
            Operand res = operand(), smp = operand();
            Resource& r = resource(res);
            bool compare = op == GATHER4_C || op == GATHER4_PO_C;
            u32 si = m_.op(OpSampledImage, m_.type(OpTypeSampledImage, {r.image}), {image(r), m_.op(OpLoad, m_.type(OpTypeSampler, {}), {samplers_[smp.idx[0].imm]})});
            std::vector<u32> a{si, sampling_position(at, r.dim)};
            a.push_back(compare ? scalar(operand(), F) : m_.cu(smp.swizzle[0]));
            if (programmed) {
                m_.cap(25);  // ImageGatherExtended
                a.push_back(16);
                a.push_back(src(po, 3, I));
            } else if (offsets) {
                a.push_back(8);
                a.push_back(offset_constant(r.dim));
            }
            store4(to, res, compare ? sample_depth(OpImageDrefGather, r, res, smp, a) :
                                      sample_color(OpImageGather, r, smp, a), r.t);
            return true;
        }
        case LD: case LD_MS: {
            Operand to = operand(), at = operand(), res = operand();
            Resource& r = resource(res);
            std::vector<u32> a;
            if (r.parts == 1) a.push_back(image(r));
            u32 xy = src(at, low(coords(r.dim)), I);
            if (offsets) {  // added here: a constant offset is not allowed with every image
                int n = int(coords(r.dim)), s = int(spatial(r.dim));
                std::vector<u32> p;
                for (int i = 0; i < n; ++i) p.push_back(m_.ci(i < s ? off[i] : 0));
                xy = m_.op(OpIAdd, m_.sint(n), {xy, n == 1 ? p[0] : m_.constant(m_.sint(n), p)});
            }
            // Fetch from the aligned view, but check the original index against the D3D view.
            u32 prefix = prefix_of(res, r);
            a.push_back(prefix ? m_.op(OpIAdd, m_.sint(), {xy, m_.ci(prefix)}) : xy);
            if (op == LD_MS) a.push_back(64), a.push_back(scalar(operand(), I));
            else if (r.dim != Buffer) a.push_back(2), a.push_back(src(at, 8, I));
            u32 v = r.parts > 1 ? fetch_part(r, a[0]) : m_.op(OpImageFetch, type(r.t, 4), a);
            if (r.dim == Buffer && (g_check_buffers || prefix)) {
                u32 end = texel_count(r);
                if (prefix) end = m_.op(OpISub, m_.uint(), {end, m_.cu(prefix)});
                u32 in = m_.op(OpULessThan, m_.bool_(), {m_.op(OpBitcast, m_.uint(), {xy}), end});
                v = m_.op(OpSelect, type(r.t, 4), {m_.op(OpCompositeConstruct, m_.bool_(4), {in, in, in, in}), v, m_.null(type(r.t, 4))});
            }
            store4(to, res, v, r.t);
            return true;
        }
        case LD_UAV_TYPED: {
            Operand to = operand(), at = operand(), res = operand();
            Resource& r = resource(res);
            store4(to, res, m_.op(OpImageRead, type(r.t, 4), {image(r), src(at, low(coords(r.dim)), I)}), r.t);
            return true;
        }
        case STORE_UAV_TYPED: {
            Operand res = operand(), at = operand(), v = operand();
            Resource& r = resource(res);
            m_.put(OpImageWrite, {image(r), src(at, low(coords(r.dim)), I), src(v, 0xF, r.t)});
            return true;
        }
        case RESINFO: {
            Operand to = operand(), level = operand(), res = operand();
            Resource& r = resource(res);
            m_.cap(50);  // ImageQuery
            u32 kind = token >> 11 & 3;  // 0 float, 1 reciprocal, 2 integer
            bool storage = res.type == UNORDERED_ACCESS_VIEW, ms = r.dim == Tex2DMS || r.dim == Tex2DMSArray;
            int n = int(r.dim == Cube ? 2 : r.dim == CubeArray ? 3 : coords(r.dim));
            u32 img = image(r);
            u32 lv = src(level, 1, I);
            u32 size = storage || ms ? m_.op(OpImageQuerySize, m_.sint(n), {img}) : m_.op(OpImageQuerySizeLod, m_.sint(n), {img, lv});
            u32 levels = storage || ms ? m_.ci(1) : m_.op(OpImageQueryLevels, m_.sint(), {img});
            std::vector<u32> p;
            for (int i = 0; i < 3; ++i) {
                u32 v = i < n ? (n == 1 ? size : part(size, u32(i), I)) : m_.ci(0);
                if (r.dim == CubeArray && i == 2) v = m_.op(OpBitcast, m_.sint(), {m_.op(OpUDiv, m_.uint(), {m_.op(OpBitcast, m_.uint(), {v}), m_.cu(1)})});
                bool layer = u32(i) >= spatial(r.dim == Cube || r.dim == CubeArray ? Tex2D : r.dim);
                if (kind != 2) {
                    v = m_.op(OpConvertSToF, m_.f32(), {v});
                    if (kind == 1 && !layer) v = m_.op(OpFDiv, m_.f32(), {m_.cf(1), v});
                }
                p.push_back(v);
            }
            p.push_back(kind == 2 ? levels : m_.op(OpConvertSToF, m_.f32(), {levels}));
            T t = kind == 2 ? I : F;
            store4(to, res, vec(p, t), t);
            return true;
        }
        case BUFINFO: {
            Operand to = operand(), res = operand();
            Resource& r = resource(res);
            u32 v;
            if (r.kind == Kind::TypedBuffer || r.kind == Kind::ImageBuffer) {
                v = texel_count(r);
                if (u32 prefix = prefix_of(res, r)) v = m_.op(OpISub, m_.uint(), {v, m_.cu(prefix)});
            } else {
                v = m_.op(OpArrayLength, m_.uint(), {r.var, 0});
                v = r.stride ? m_.op(OpUDiv, m_.uint(), {v, m_.cu(r.stride / 4)}) : m_.op(OpIMul, m_.uint(), {v, m_.cu(4)});
            }
            int n = count(to.mask);
            store(to, n == 1 ? v : m_.op(OpCompositeConstruct, m_.uint(n), std::vector<u32>(n, v)), U);
            return true;
        }
        case SAMPLE_INFO: {
            Operand to = operand(), res = operand();
            u32 n = sample_count(res);
            bool integer = token >> 11 & 3;
            u32 v = integer ? m_.op(OpBitcast, m_.f32(), {n}) : m_.op(OpConvertSToF, m_.f32(), {n});
            store4(to, res, vec({v, m_.cf(0), m_.cf(0), m_.cf(0)}, F), F);
            return true;
        }
        case SAMPLE_POS: {
            Operand to = operand(), res = operand(), which = operand();
            store4(to, res, sample_position(sample_count(res), scalar(which, U)), F);
            return true;
        }
        case LOD: {
            Operand to = operand(), at = operand(), res = operand(), smp = operand();
            Resource& r = resource(res);
            m_.cap(50);
            u32 si = m_.op(OpSampledImage, m_.type(OpTypeSampledImage, {r.image}), {image(r), m_.op(OpLoad, m_.type(OpTypeSampler, {}), {samplers_[smp.idx[0].imm]})});
            u32 v = m_.op(OpImageQueryLod, m_.f32(2), {si, src(at, low(spatial(r.dim)), F)});
            store4(to, res, vec({part(v, 0, F), part(v, 1, F), m_.cf(0), m_.cf(0)}, F), F);
            return true;
        }
        }
        return false;
    }

    // SAMPLE_INFO and SAMPLE_POS can query a resource or the rasterizer.
    // The latter has no image operand and follows the current render pass.
    u32 sample_count(const Operand& res) {
        if (res.type == RESOURCE) {
            m_.cap(50);
            return m_.op(OpImageQuerySamples, m_.sint(), {image(resource(res))});
        }
        info_.reads_raster_samples = true;
        return m_.ci(key_.raster_samples);
    }

    // The standard sample pattern, from a table of 1, 2, 4 and 8 samples.
    u32 pattern_ = 0;
    u32 sample_position(u32 samples, u32 which) {
        m_.cap(50);
        if (!pattern_) {
            static constexpr float k[] = {0, 0, .25f, .25f, -.25f, -.25f, -.125f, -.375f, .375f, -.125f, -.375f, .125f, .125f, .375f,
                                          .0625f, -.1875f, -.0625f, .1875f, .3125f, .0625f, -.1875f, -.3125f, -.3125f, .3125f, -.4375f, -.0625f, .1875f, .4375f, .4375f, -.4375f, 0, 0};
            std::vector<u32> rows;
            for (int i = 0; i < 16; ++i) rows.push_back(m_.constant(m_.f32(4), {m_.cf(k[2 * i]), m_.cf(k[2 * i + 1]), m_.cf(0), m_.cf(0)}));
            u32 t = m_.array(m_.f32(4), 16);
            pattern_ = m_.global(Private, t, m_.constant(t, rows));
        }
        const u32 n = m_.op(OpBitcast, m_.uint(), {samples});
        const u32 at = m_.op(OpIAdd, m_.uint(), {m_.op(OpISub, m_.uint(), {n, m_.cu(1)}), which});
        // D3D returns zero outside this pattern, not a point of the next one.
        const u32 valid = m_.op(OpLogicalAnd, m_.bool_(), {m_.op(OpULessThan, m_.bool_(), {which, n}),
                                                               m_.op(OpULessThan, m_.bool_(), {n, m_.cu(9)})});
        const u32 index = m_.op(OpSelect, m_.uint(), {valid, at, m_.cu(0)});
        return m_.op(OpLoad, m_.f32(4), {m_.op(OpAccessChain, m_.pointer(Private, m_.f32(4)), {pattern_, index})});
    }

    // ---- buffers ----

    // The address, in words, of byte `offset` of element `element`.
    u32 word(const Resource& r, u32 element, u32 offset) {
        u32 v = offset;
        if (r.stride) v = m_.op(OpIAdd, m_.uint(), {m_.op(OpIMul, m_.uint(), {element, m_.cu(r.stride)}), offset});
        return m_.op(OpShiftRightLogical, m_.uint(), {v, m_.cu(2)});
    }
    u32 word_pointer(const Operand& res, const Resource& r, u32 at) {
        if (res.type == THREAD_GROUP_SHARED_MEMORY) return m_.op(OpAccessChain, m_.pointer(Workgroup, m_.uint()), {r.var, at});
        return m_.op(OpAccessChain, m_.pointer(StorageBuffer, m_.uint()), {r.var, m_.cu(0), at});
    }
    u32 plus(u32 a, u32 k) { return k ? m_.op(OpIAdd, m_.uint(), {a, m_.cu(k)}) : a; }

    bool memory(u32 op, u32 token) {
        (void)token;
        switch (op) {
        case LD_RAW: case LD_STRUCTURED: {
            Operand to = operand(), at = operand(), off;
            if (op == LD_STRUCTURED) off = operand();
            Operand res = operand();
            Resource& r = resource(res);
            u32 w = op == LD_STRUCTURED ? word(r, scalar(at, U), scalar(off, U)) : word(r, 0, scalar(at, U));
            std::vector<u32> p;
            for (u32 i = 0; i < 4; ++i)
                if (to.mask >> i & 1) p.push_back(m_.op(OpLoad, m_.uint(), {word_pointer(res, r, plus(w, res.swizzle[i]))}));
            store(to, vec(p, U), U);
            return true;
        }
        case STORE_RAW: case STORE_STRUCTURED: {
            Operand res = operand(), at = operand(), off;
            if (op == STORE_STRUCTURED) off = operand();
            Operand v = operand();
            Resource& r = resource(res);
            u32 w = op == STORE_STRUCTURED ? word(r, scalar(at, U), scalar(off, U)) : word(r, 0, scalar(at, U));
            u32 k = 0;
            for (u32 i = 0; i < 4; ++i)
                if (res.mask >> i & 1) m_.put(OpStore, {word_pointer(res, r, plus(w, k++)), src(v, 1u << i, U)});
            return true;
        }
        case IMM_ALLOC: case IMM_CONSUME: {
            Operand to = operand(), res = operand();
            Resource& r = resource(res);
            if (!r.counter) fail("a counter that was not declared");
            u32 p = m_.op(OpAccessChain, m_.pointer(StorageBuffer, m_.uint()), {r.counter, m_.cu(0), m_.cu(0)});
            u32 v = m_.op(op == IMM_ALLOC ? OpAtomicIAdd : OpAtomicISub, m_.uint(), {p, m_.cu(1), m_.cu(0), m_.cu(1)});
            if (op == IMM_CONSUME) v = m_.op(OpISub, m_.uint(), {v, m_.cu(1)});
            store(to, v, U);
            return true;
        }
        }
        if (op < ATOMIC_AND || op > IMM_UMIN) return false;
        bool gives = op >= IMM_IADD;
        Operand to;
        if (gives) to = operand();
        Operand res = operand(), at = operand();
        Resource& r = resource(res);
        u32 p;
        bool typed = r.kind == Kind::Image || r.kind == Kind::ImageBuffer;
        if (typed && res.type == UNORDERED_ACCESS_VIEW) {
            p = m_.op(OpImageTexelPointer, m_.pointer(Storage(11), type(r.t, 1)), {r.var, src(at, low(coords(r.dim)), I), m_.cu(0)});
        } else if (r.stride) {  // the address has the element in x and the byte in y
            p = word_pointer(res, r, word(r, src(at, 1, U), src(at, 2, U)));
        } else {
            p = word_pointer(res, r, word(r, 0, scalar(at, U)));
        }
        T t = typed ? r.t : U;
        u32 ty = type(t, 1), scope = m_.cu(res.type == THREAD_GROUP_SHARED_MEMORY ? 2 : 1), none = m_.cu(0), v;
        if (op == ATOMIC_CMP_STORE || op == IMM_CMP_EXCH) {
            u32 cmp = scalar(operand(), t), x = scalar(operand(), t);
            v = m_.op(OpAtomicCompareExchange, ty, {p, scope, none, none, x, cmp});
        } else {
            u32 x = scalar(operand(), t);
            Op o;
            switch (op) {
            case ATOMIC_AND: case IMM_AND: o = OpAtomicAnd; break;
            case ATOMIC_OR: case IMM_OR: o = OpAtomicOr; break;
            case ATOMIC_XOR: case IMM_XOR: o = OpAtomicXor; break;
            case ATOMIC_IADD: case IMM_IADD: o = OpAtomicIAdd; break;
            case ATOMIC_IMAX: case IMM_IMAX: o = OpAtomicSMax; break;
            case ATOMIC_IMIN: case IMM_IMIN: o = OpAtomicSMin; break;
            case ATOMIC_UMAX: case IMM_UMAX: o = OpAtomicUMax; break;
            case ATOMIC_UMIN: case IMM_UMIN: o = OpAtomicUMin; break;
            default: o = OpAtomicExchange; break;
            }
            v = m_.op(o, ty, {p, scope, none, x});
        }
        if (gives) store(to, v, t);
        return true;
    }

    // ---- arithmetic ----

    void compare(Op o, T t) {
        Operand to = operand(), a = operand(), b = operand();
        int n = count(to.mask);
        u32 x = src(a, to.mask, t), y = src(b, to.mask, t);
        store(to, m_.op(OpSelect, m_.uint(n), {m_.op(o, m_.bool_(n), {x, y}), us(~0u, n), us(0, n)}), U);
    }
    void binary(Op o, T t, bool sat = false) {
        Operand to = operand(), a = operand(), b = operand();
        int n = count(to.mask);
        u32 x = src(a, to.mask, t), y = src(b, to.mask, t);
        store(to, m_.op(o, type(t, n), {x, y}), t, sat);
    }
    void binary(Glsl f, T t, bool sat = false) {
        Operand to = operand(), a = operand(), b = operand();
        int n = count(to.mask);
        u32 x = src(a, to.mask, t), y = src(b, to.mask, t);
        store(to, m_.glsl(f, type(t, n), {x, y}), t, sat);
    }
    void unary(Op o, T from, T t, bool sat = false) {
        Operand to = operand(), a = operand();
        int n = count(to.mask);
        store(to, m_.op(o, type(t, n), {src(a, to.mask, from)}), t, sat);
    }
    void unary(Glsl f, T from, T t, bool sat = false) {
        Operand to = operand(), a = operand();
        int n = count(to.mask);
        store(to, m_.glsl(f, type(t, n), {src(a, to.mask, from)}), t, sat);
    }
    void shift(Op o, T t) {
        Operand to = operand(), a = operand(), b = operand();
        int n = count(to.mask);
        u32 by = m_.op(OpBitwiseAnd, m_.uint(n), {src(b, to.mask, U), us(31, n)});
        store(to, m_.op(o, type(t, n), {src(a, to.mask, t), by}), t);
    }

    void arithmetic(u32 op, u32 token, bool sat) {
        switch (op) {
        case MOV: {
            Operand to = operand(), a = operand();
            u32 v = src(a, to.mask, F);
            if (g_work && stage_ == Stage::Pixel && to.type == OUTPUT && a.type == INPUT && !key_.out[to.idx[0].imm & 7]) {
                int n = count(to.mask);
                v = m_.op(OpFMul, type(F, n), {v, fs(1, n)});
            }
            store(to, v, F, sat);
            return;
        }
        case MOVC: {
            Operand to = operand(), c = operand(), a = operand(), b = operand();
            int n = count(to.mask);
            u32 cond = m_.op(OpINotEqual, m_.bool_(n), {src(c, to.mask, U), us(0, n)});
            store(to, m_.op(OpSelect, m_.f32(n), {cond, src(a, to.mask, F), src(b, to.mask, F)}), F, sat);
            return;
        }
        case SWAPC: {
            Operand to0 = operand(), to1 = operand(), c = operand(), a = operand(), b = operand();
            int n = count(to0.mask), k = count(to1.mask);
            u32 v0 = m_.op(OpSelect, m_.f32(n), {m_.op(OpINotEqual, m_.bool_(n), {src(c, to0.mask, U), us(0, n)}), src(b, to0.mask, F), src(a, to0.mask, F)});
            u32 v1 = m_.op(OpSelect, m_.f32(k), {m_.op(OpINotEqual, m_.bool_(k), {src(c, to1.mask, U), us(0, k)}), src(a, to1.mask, F), src(b, to1.mask, F)});
            store(to0, v0, F, sat);
            store(to1, v1, F, sat);
            return;
        }
        case ADD: return binary(OpFAdd, F, sat);
        case MUL: return binary(OpFMul, F, sat);
        case DIV: return binary(OpFDiv, F, sat);
        case MIN: return binary(NMin, F, sat);
        case MAX: return binary(NMax, F, sat);
        case MAD: {
            Operand to = operand(), a = operand(), b = operand(), c = operand();
            int n = count(to.mask);
            u32 p = m_.op(OpFMul, m_.f32(n), {src(a, to.mask, F), src(b, to.mask, F)});
            store(to, m_.op(OpFAdd, m_.f32(n), {p, src(c, to.mask, F)}), F, sat);
            return;
        }
        case DP2: case DP3: case DP4: {
            Operand to = operand(), a = operand(), b = operand();
            u32 m = op == DP2 ? 3 : op == DP3 ? 7 : 15;
            u32 v = m_.op(OpDot, m_.f32(), {src(a, m, F), src(b, m, F)});
            int n = count(to.mask);
            store(to, n == 1 ? v : m_.op(OpCompositeConstruct, m_.f32(n), std::vector<u32>(n, v)), F, sat);
            return;
        }
        case RCP: {
            Operand to = operand(), a = operand();
            int n = count(to.mask);
            store(to, m_.op(OpFDiv, m_.f32(n), {fs(1, n), src(a, to.mask, F)}), F, sat);
            return;
        }
        case SQRT: return unary(Sqrt, F, F, sat);
        case RSQ: return unary(InverseSqrt, F, F, sat);
        case EXP: return unary(Exp2, F, F, sat);
        case LOG: return unary(Log2, F, F, sat);
        case FRC: return unary(Fract, F, F, sat);
        case ROUND_NE: return unary(RoundEven, F, F, sat);
        case ROUND_NI: return unary(Floor, F, F, sat);
        case ROUND_PI: return unary(Ceil, F, F, sat);
        case ROUND_Z: return unary(Trunc, F, F, sat);
        case DERIV_RTX: return unary(OpDPdx, F, F, sat);
        case DERIV_RTY: return unary(OpDPdy, F, F, sat);
        case DERIV_RTX_COARSE: m_.cap(51); return unary(OpDPdxCoarse, F, F, sat);
        case DERIV_RTY_COARSE: m_.cap(51); return unary(OpDPdyCoarse, F, F, sat);
        case DERIV_RTX_FINE: m_.cap(51); return unary(OpDPdxFine, F, F, sat);
        case DERIV_RTY_FINE: m_.cap(51); return unary(OpDPdyFine, F, F, sat);
        case SINCOS: {
            Operand s = operand(), c = operand(), a = operand();
            u32 vs = s.type == NUL ? 0 : m_.glsl(Sin, m_.f32(count(s.mask)), {src(a, s.mask, F)});
            u32 vc = c.type == NUL ? 0 : m_.glsl(Cos, m_.f32(count(c.mask)), {src(a, c.mask, F)});
            if (vs) store(s, vs, F, sat);
            if (vc) store(c, vc, F, sat);
            return;
        }
        case EQ: return compare(OpFOrdEqual, F);
        case NE: return compare(OpFUnordNotEqual, F);
        case LT: return compare(OpFOrdLessThan, F);
        case GE: return compare(OpFOrdGreaterThanEqual, F);
        case IEQ: return compare(OpIEqual, U);
        case INE: return compare(OpINotEqual, U);
        case ILT: return compare(OpSLessThan, I);
        case IGE: return compare(OpSGreaterThanEqual, I);
        case ULT: return compare(OpULessThan, U);
        case UGE: return compare(OpUGreaterThanEqual, U);
        case IADD: return binary(OpIAdd, I);
        case AND: return binary(OpBitwiseAnd, U);
        case OR: return binary(OpBitwiseOr, U);
        case XOR: return binary(OpBitwiseXor, U);
        case NOT: return unary(OpNot, U, U);
        case INEG: return unary(OpSNegate, I, I);
        case IMAX: return binary(SMax, I);
        case IMIN: return binary(SMin, I);
        case UMAX: return binary(spv::UMax, U);
        case UMIN: return binary(spv::UMin, U);
        case ISHL: return shift(OpShiftLeftLogical, U);
        case USHR: return shift(OpShiftRightLogical, U);
        case ISHR: return shift(OpShiftRightArithmetic, I);
        case ITOF: return unary(OpConvertSToF, I, F);
        case UTOF: return unary(OpConvertUToF, U, F);
        case FTOI:
        case FTOU: {  // out of range goes to the nearest there is, and not a number to nought
            Operand to = operand(), a = operand();
            int n = count(to.mask);
            T t = op == FTOI ? I : U;
            u32 x = src(a, to.mask, F), z = m_.op(OpSelect, m_.f32(n), {m_.op(OpFOrdEqual, m_.bool_(n), {x, x}), x, fs(0, n)});
            u32 most = fs(t == I ? 2147483520.f : 4294967040.f, n), least = fs(t == I ? -2147483648.f : 0.f, n);
            u32 v = m_.op(t == I ? OpConvertFToS : OpConvertFToU, type(t, n), {m_.glsl(NClamp, m_.f32(n), {z, least, most})});
            u32 over = m_.op(OpFOrdGreaterThan, m_.bool_(n), {z, most});
            store(to, m_.op(OpSelect, type(t, n), {over, t == I ? is(0x7FFFFFFF, n) : us(~0u, n), v}), t);
            return;
        }
        case IMUL:
        case UMUL: {
            Operand hi = operand(), lo = operand(), a = operand(), b = operand();
            T t = op == IMUL ? I : U;
            if (hi.type != NUL)
                for (u32 i = 0; i < 1; ++i) {
                    int n = count(hi.mask);
                    u32 both = m_.own_pair(type(t, n));
                    u32 v = m_.op(op == IMUL ? OpSMulExtended : OpUMulExtended, both, {src(a, hi.mask, t), src(b, hi.mask, t)});
                    u32 h = m_.op(OpCompositeExtract, type(t, n), {v, 1});
                    if (lo.type != NUL) {
                        int k = count(lo.mask);
                        u32 l = m_.op(OpIMul, type(t, k), {src(a, lo.mask, t), src(b, lo.mask, t)});
                        store(hi, h, t);
                        store(lo, l, t);
                        return;
                    }
                    store(hi, h, t);
                    return;
                }
            int k = count(lo.mask);
            store(lo, m_.op(OpIMul, type(t, k), {src(a, lo.mask, t), src(b, lo.mask, t)}), t);
            return;
        }
        case IMAD:
        case UMAD: {
            Operand to = operand(), a = operand(), b = operand(), c = operand();
            int n = count(to.mask);
            u32 p = m_.op(OpIMul, m_.sint(n), {src(a, to.mask, I), src(b, to.mask, I)});
            store(to, m_.op(OpIAdd, m_.sint(n), {p, src(c, to.mask, I)}), I);
            return;
        }
        case UDIV: {
            Operand q = operand(), r = operand(), a = operand(), b = operand();
            u32 vq = 0, vr = 0;
            for (int k = 0; k < 2; ++k) {  // dividing by nought gives all ones
                const Operand& to = k ? r : q;
                if (to.type == NUL) continue;
                int n = count(to.mask);
                u32 x = src(a, to.mask, U), y = src(b, to.mask, U);
                u32 bad = m_.op(OpIEqual, m_.bool_(n), {y, us(0, n)});
                u32 v = m_.op(k ? OpUMod : OpUDiv, m_.uint(n), {x, m_.op(OpSelect, m_.uint(n), {bad, us(1, n), y})});
                (k ? vr : vq) = m_.op(OpSelect, m_.uint(n), {bad, us(~0u, n), v});
            }
            if (vq) store(q, vq, U);
            if (vr) store(r, vr, U);
            return;
        }
        case UADDC:
        case USUBB: {
            Operand to = operand(), carry = operand(), a = operand(), b = operand();
            const Operand& d = to.type == NUL ? carry : to;
            int n = count(d.mask);
            u32 v = m_.op(op == UADDC ? OpIAddCarry : OpISubBorrow, m_.own_pair(m_.uint(n)), {src(a, d.mask, U), src(b, d.mask, U)});
            u32 low_part = m_.op(OpCompositeExtract, m_.uint(n), {v, 0}), high = m_.op(OpCompositeExtract, m_.uint(n), {v, 1});
            store(to, low_part, U);
            store(carry, high, U);
            return;
        }
        case COUNTBITS: return unary(OpBitCount, U, U);
        case BFREV: return unary(OpBitReverse, U, U);
        case FIRSTBIT_LO: return unary(FindILsb, U, U);
        case FIRSTBIT_HI:
        case FIRSTBIT_SHI: {  // counted from the top; Vulkan counts from the bottom
            Operand to = operand(), a = operand();
            int n = count(to.mask);
            T t = op == FIRSTBIT_HI ? U : I;
            u32 v = as(m_.glsl(op == FIRSTBIT_HI ? FindUMsb : FindSMsb, type(t, n), {src(a, to.mask, t)}), t, U, n);
            u32 none = m_.op(OpIEqual, m_.bool_(n), {v, us(~0u, n)});
            store(to, m_.op(OpSelect, m_.uint(n), {none, v, m_.op(OpISub, m_.uint(n), {us(31, n), v})}), U);
            return;
        }
        case UBFE:
        case IBFE: {
            Operand to = operand(), width = operand(), offset = operand(), a = operand();
            T t = op == IBFE ? I : U;
            std::vector<u32> p;
            for (u32 i = 0; i < 4; ++i) {  // Vulkan takes one width and offset for all components, and they have to fit
                if (!(to.mask >> i & 1)) continue;
                u32 w = m_.op(OpBitwiseAnd, m_.uint(), {src(width, 1u << i, U), m_.cu(31)});
                u32 o = m_.op(OpBitwiseAnd, m_.uint(), {src(offset, 1u << i, U), m_.cu(31)});
                u32 fits = m_.glsl(spv::UMin, m_.uint(), {w, m_.op(OpISub, m_.uint(), {m_.cu(32), o})});
                p.push_back(m_.op(op == IBFE ? OpBitFieldSExtract : OpBitFieldUExtract, type(t, 1), {src(a, 1u << i, t), o, fits}));
            }
            store(to, vec(p, t), t);
            return;
        }
        case BFI: {
            Operand to = operand(), width = operand(), offset = operand(), a = operand(), b = operand();
            std::vector<u32> p;
            for (u32 i = 0; i < 4; ++i) {
                if (!(to.mask >> i & 1)) continue;
                u32 w = m_.op(OpBitwiseAnd, m_.uint(), {src(width, 1u << i, U), m_.cu(31)});
                u32 o = m_.op(OpBitwiseAnd, m_.uint(), {src(offset, 1u << i, U), m_.cu(31)});
                u32 fits = m_.glsl(spv::UMin, m_.uint(), {w, m_.op(OpISub, m_.uint(), {m_.cu(32), o})});
                p.push_back(m_.op(OpBitFieldInsert, m_.uint(), {src(b, 1u << i, U), src(a, 1u << i, U), o, fits}));
            }
            store(to, vec(p, U), U);
            return;
        }
        case F32TOF16:
        case F16TOF32: {
            Operand to = operand(), a = operand();
            std::vector<u32> p;
            for (u32 i = 0; i < 4; ++i) {
                if (!(to.mask >> i & 1)) continue;
                if (op == F32TOF16) p.push_back(m_.glsl(PackHalf2x16, m_.uint(), {m_.op(OpCompositeConstruct, m_.f32(2), {src(a, 1u << i, F), m_.cf(0)})}));
                else p.push_back(part(m_.glsl(UnpackHalf2x16, m_.f32(2), {src(a, 1u << i, U)}), 0, F));
            }
            T t = op == F32TOF16 ? U : F;
            store(to, vec(p, t), t);
            return;
        }
        case EVAL_SNAPPED:
        case EVAL_SAMPLE_INDEX:
        case EVAL_CENTROID: {
            Operand to = operand(), a = operand();
            m_.cap(52);  // InterpolationFunction
            Reg& r = input(a.idx[0].imm);
            if (r.storage != Input) fail("interpolation of an indexed input");
            u32 v;
            if (op == EVAL_CENTROID) v = m_.glsl(InterpolateAtCentroid, m_.f32(4), {r.link});
            else if (op == EVAL_SAMPLE_INDEX) v = m_.glsl(InterpolateAtSample, m_.f32(4), {r.link, scalar(operand(), I)});
            else {
                u32 o = m_.op(OpConvertSToF, m_.f32(2), {src(operand(), 3, I)});
                v = m_.glsl(InterpolateAtOffset, m_.f32(4), {r.link, m_.op(OpFMul, m_.f32(2), {o, fs(1 / 16.f, 2)})});
            }
            store4(to, a, v, F);
            return;
        }
        }
        (void)token;
        fail("instruction " + std::to_string(op));
    }
};

}  // namespace

void write_older() { g_spirv = 0x00010400; }
void check_buffers() { g_check_buffers = true; }
void pack_cube_reference() { g_pack_cube_reference = true; }
void block_distances() { g_block_distances = true; }

bool writes_distances(const u32* code, u32 words) {
    if (!g_block_distances || words < 2) return false;
    const auto end = std::min(words, code[1]);
    for (u32 at = 2; at < end;) {
        const u32 op = code[at] & 0x7ff;
        if (op == CUSTOMDATA && end - at < 2) return false;
        const u32 n = op == CUSTOMDATA ? code[at + 1] : (code[at] >> 24) & 0x7f;
        if (!n || n > end - at) return false;
        if (op == DCL_OUTPUT_SIV || op == DCL_OUTPUT_SGV) {
            const u32 name = code[at + n - 1] & 0xffff;
            if (name == N_CLIP || name == N_CULL) return true;
        }
        at += n;
    }
    return false;
}
void texels_in_view(u32 log2) { g_view_bits = log2; }
void kill_pixels() { g_kill = true; }
void clip_in_pixels(bool clip, bool cull) { g_no_clip = clip, g_no_cull = cull; }
void work_on_inputs() { g_work = true; }

bool translate(const u32* code, u32 words, const Key& key, u32 set, std::vector<u32>& out, Info& info, std::string& error) {
    if (words < 2) {
        error = "no code";
        return false;
    }
    Translator t(code, words, key, set, info);
    try {
        out = t.run();
    } catch (const Failure& f) {
        error = f.why;
        return false;
    }
    return true;
}

const u32* find_code(const void* container, size_t size, u32& words) {
    auto* p = static_cast<const u32*>(container);
    if (size < 32 || p[0] != 0x43425844) return nullptr;  // "DXBC"
    for (u32 i = 0; i < p[7]; ++i) {
        const u32* c = p + p[8 + i] / 4;
        if (c[0] == 0x58454853 || c[0] == 0x52444853) {  // "SHEX", "SHDR"
            words = c[1] / 4;
            return c + 2;
        }
    }
    return nullptr;
}

}  // namespace dxbc
