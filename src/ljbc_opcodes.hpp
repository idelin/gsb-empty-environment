// Canonical LuaJIT 2.x (BCVERSION 2) opcode table and operand modes.
//
// Opcode numbers follow the BCDEF order in LuaJIT's src/lj_bc.h (the generated
// jit/vmdef.lua bcnames order). The order is also corroborated by the stock
// opcode byte of JMP == 88 and the static asserts in lj_bc.h
// (BC_ISLT ^ 3 == BC_ISGT, BC_CALLMT + 1 == BC_CALLT, BC_RETM + 1 == BC_RET).

#pragma once

#include <cstdint>
#include <string_view>

namespace ljbcscan::detail {

// Operand semantic classes used by the validator. The packing mirrors
// lj_bc.h: mode A occupies bits 0..2 of lj_bc_mode, mode B bits 3..6 and the
// C/D mode bits 7..10. When the B mode is BCMnone the third descriptor is the
// 16-bit D field (ins >> 16); otherwise it is the 8-bit C field.
enum class OpMode : uint8_t {
  None = 0,
  Dst,      // destination register (A)
  Base,     // base register of a frame/range
  Var,      // plain register slot
  RBase,    // range base register
  Uv,       // upvalue index
  Lit,      // unsigned byte literal / count
  Lits,     // signed 16-bit literal (KSHORT D)
  Pri,      // primitive tag (nil/false/true)
  Num,      // numeric constant index (sizekn)
  Str,      // string constant index (sizekgc)
  Tab,      // template table constant index (sizekgc)
  Func,     // child prototype KGC index (sizekgc)
  Jump,     // biased signed 16-bit jump offset D - 0x8000
  CData,    // cdata constant index (sizekgc)
  FrameSize // FUNCF* A: the prototype frame size, not a register slot
};

struct OpDesc {
  const char* name;
  OpMode a;
  OpMode b;
  OpMode c; // C field when b != None, otherwise D field
};

inline constexpr uint32_t kJumpBias = 0x8000;

// Index == raw opcode byte.
inline constexpr OpDesc kOpcodes[] = {
    // Comparison ops (A = register, D = register/constant).
    {"ISLT",   OpMode::Var,  OpMode::None, OpMode::Var},
    {"ISGE",   OpMode::Var,  OpMode::None, OpMode::Var},
    {"ISLE",   OpMode::Var,  OpMode::None, OpMode::Var},
    {"ISGT",   OpMode::Var,  OpMode::None, OpMode::Var},
    {"ISEQV",  OpMode::Var,  OpMode::None, OpMode::Var},
    {"ISNEV",  OpMode::Var,  OpMode::None, OpMode::Var},
    {"ISEQS",  OpMode::Var,  OpMode::None, OpMode::Str},
    {"ISNES",  OpMode::Var,  OpMode::None, OpMode::Str},
    {"ISEQN",  OpMode::Var,  OpMode::None, OpMode::Num},
    {"ISNEN",  OpMode::Var,  OpMode::None, OpMode::Num},
    {"ISEQP",  OpMode::Var,  OpMode::None, OpMode::Pri},
    {"ISNEP",  OpMode::Var,  OpMode::None, OpMode::Pri},
    // Unary test and copy ops.
    {"ISTC",   OpMode::Dst,  OpMode::None, OpMode::Var},
    {"ISFC",   OpMode::Dst,  OpMode::None, OpMode::Var},
    {"IST",    OpMode::None, OpMode::None, OpMode::Var},
    {"ISF",    OpMode::None, OpMode::None, OpMode::Var},
    // Undocumented type-test opcodes used by the built-in library bytecode.
    {"ISTYPE", OpMode::Var,  OpMode::None, OpMode::Lit},
    {"ISNUM",  OpMode::Var,  OpMode::None, OpMode::Lit},
    // Unary / move ops.
    {"MOV",    OpMode::Dst,  OpMode::None, OpMode::Var},
    {"NOT",    OpMode::Dst,  OpMode::None, OpMode::Var},
    {"UNM",    OpMode::Dst,  OpMode::None, OpMode::Var},
    {"LEN",    OpMode::Dst,  OpMode::None, OpMode::Var},
    // Arithmetic: register B + numeric constant C (8-bit index).
    {"ADDVN",  OpMode::Dst,  OpMode::Var,  OpMode::Num},
    {"SUBVN",  OpMode::Dst,  OpMode::Var,  OpMode::Num},
    {"MULVN",  OpMode::Dst,  OpMode::Var,  OpMode::Num},
    {"DIVVN",  OpMode::Dst,  OpMode::Var,  OpMode::Num},
    {"MODVN",  OpMode::Dst,  OpMode::Var,  OpMode::Num},
    {"ADDNV",  OpMode::Dst,  OpMode::Var,  OpMode::Num},
    {"SUBNV",  OpMode::Dst,  OpMode::Var,  OpMode::Num},
    {"MULNV",  OpMode::Dst,  OpMode::Var,  OpMode::Num},
    {"DIVNV",  OpMode::Dst,  OpMode::Var,  OpMode::Num},
    {"MODNV",  OpMode::Dst,  OpMode::Var,  OpMode::Num},
    // Arithmetic register/register.
    {"ADDVV",  OpMode::Dst,  OpMode::Var,  OpMode::Var},
    {"SUBVV",  OpMode::Dst,  OpMode::Var,  OpMode::Var},
    {"MULVV",  OpMode::Dst,  OpMode::Var,  OpMode::Var},
    {"DIVVV",  OpMode::Dst,  OpMode::Var,  OpMode::Var},
    {"MODVV",  OpMode::Dst,  OpMode::Var,  OpMode::Var},
    {"POWVV",  OpMode::Dst,  OpMode::Var,  OpMode::Var},
    {"CAT",    OpMode::Dst,  OpMode::RBase, OpMode::RBase},
    // Constant ops (D is a 16-bit constant index).
    {"KSTR",   OpMode::Dst,  OpMode::None, OpMode::Str},
    {"KCDATA", OpMode::Dst,  OpMode::None, OpMode::CData},
    {"KSHORT", OpMode::Dst,  OpMode::None, OpMode::Lits},
    {"KNUM",   OpMode::Dst,  OpMode::None, OpMode::Num},
    {"KPRI",   OpMode::Dst,  OpMode::None, OpMode::Pri},
    {"KNIL",   OpMode::Base, OpMode::None, OpMode::Base}, // set R(A)..R(D) nil
    // Upvalue / function ops.
    {"UGET",   OpMode::Dst,  OpMode::None, OpMode::Uv},
    {"USETV",  OpMode::Uv,   OpMode::None, OpMode::Var},
    {"USETS",  OpMode::Uv,   OpMode::None, OpMode::Str},
    {"USETN",  OpMode::Uv,   OpMode::None, OpMode::Num},
    {"USETP",  OpMode::Uv,   OpMode::None, OpMode::Pri},
    {"UCLO",   OpMode::RBase, OpMode::None, OpMode::Jump},
    {"FNEW",   OpMode::Dst,  OpMode::None, OpMode::Func},
    {"TNEW",   OpMode::Dst,  OpMode::None, OpMode::Lit},
    {"TDUP",   OpMode::Dst,  OpMode::None, OpMode::Tab},
    {"GGET",   OpMode::Dst,  OpMode::None, OpMode::Str},
    {"GSET",   OpMode::Var,  OpMode::None, OpMode::Str},
    // Table get/set.
    {"TGETV",  OpMode::Dst,  OpMode::Var,  OpMode::Var},
    {"TGETS",  OpMode::Dst,  OpMode::Var,  OpMode::Str},
    {"TGETB",  OpMode::Dst,  OpMode::Var,  OpMode::Lit},
    {"TGETR",  OpMode::Dst,  OpMode::Var,  OpMode::Var},
    {"TSETV",  OpMode::Var,  OpMode::Var,  OpMode::Var},
    {"TSETS",  OpMode::Var,  OpMode::Var,  OpMode::Str},
    {"TSETB",  OpMode::Var,  OpMode::Var,  OpMode::Lit},
    {"TSETM",  OpMode::Base, OpMode::None, OpMode::Num},
    {"TSETR",  OpMode::Var,  OpMode::Var,  OpMode::Var},
    // Calls and vararg handling (A = base, B/C = counts).
    {"CALLM",  OpMode::Base, OpMode::Lit,  OpMode::Lit},
    {"CALL",   OpMode::Base, OpMode::Lit,  OpMode::Lit},
    {"CALLMT", OpMode::Base, OpMode::Lit,  OpMode::Lit},
    {"CALLT",  OpMode::Base, OpMode::Lit,  OpMode::Lit},
    {"ITERC",  OpMode::Base, OpMode::Lit,  OpMode::Lit},
    {"ITERN",  OpMode::Base, OpMode::Lit,  OpMode::Lit},
    {"VARG",   OpMode::Base, OpMode::Lit,  OpMode::Lit},
    {"ISNEXT", OpMode::Base, OpMode::None, OpMode::Jump},
    // Returns.
    {"RETM",   OpMode::Base, OpMode::Lit,  OpMode::Lit},
    {"RET",    OpMode::RBase, OpMode::Lit, OpMode::Lit},
    {"RET0",   OpMode::RBase, OpMode::None, OpMode::Lit},
    {"RET1",   OpMode::RBase, OpMode::None, OpMode::Pri},
    // Numeric / generic loop headers and back edges.
    {"FORI",   OpMode::Base, OpMode::None, OpMode::Jump},
    {"JFORI",  OpMode::Base, OpMode::None, OpMode::Lit},
    {"FORL",   OpMode::Base, OpMode::None, OpMode::Jump},
    {"IFORL",  OpMode::Base, OpMode::None, OpMode::Jump},
    {"JFORL",  OpMode::Base, OpMode::None, OpMode::Lit},
    {"ITERL",  OpMode::Base, OpMode::None, OpMode::Jump},
    {"IITERL", OpMode::Base, OpMode::None, OpMode::Jump},
    {"JITERL", OpMode::Base, OpMode::None, OpMode::Lit},
    {"LOOP",   OpMode::RBase, OpMode::None, OpMode::Jump},
    {"ILOOP",  OpMode::RBase, OpMode::None, OpMode::Jump},
    {"JLOOP",  OpMode::RBase, OpMode::None, OpMode::Lit},
    // Unconditional jump (A = first unused slot / frame hint).
    {"JMP",    OpMode::RBase, OpMode::None, OpMode::Jump},
    // Function headers. A holds the frame size, not a register reference.
    {"FUNCF",  OpMode::FrameSize, OpMode::None, OpMode::None},
    {"IFUNCF", OpMode::FrameSize, OpMode::None, OpMode::None},
    {"JFUNCF", OpMode::FrameSize, OpMode::None, OpMode::Lit},
    {"FUNCV",  OpMode::FrameSize, OpMode::None, OpMode::None},
    {"IFUNCV", OpMode::FrameSize, OpMode::None, OpMode::None},
    {"JFUNCV", OpMode::FrameSize, OpMode::None, OpMode::Lit},
    {"FUNCC",  OpMode::FrameSize, OpMode::None, OpMode::None},
    {"FUNCCW", OpMode::FrameSize, OpMode::None, OpMode::None},
};

inline constexpr uint32_t kOpcodeCount =
    static_cast<uint32_t>(sizeof(kOpcodes) / sizeof(kOpcodes[0]));

inline const OpDesc* opcode_desc(uint32_t op) {
  if (op >= kOpcodeCount) return nullptr;
  return &kOpcodes[op];
}

inline const char* opcode_name(uint32_t op) {
  const OpDesc* desc = opcode_desc(op);
  return desc ? desc->name : "UNKNOWN";
}

// Resolve an opcode name to its canonical byte (test builder convenience).
inline uint32_t opcode_index(std::string_view name) {
  for (uint32_t i = 0; i < kOpcodeCount; ++i) {
    if (name == kOpcodes[i].name) return i;
  }
  return UINT32_MAX;
}

// Instruction field extraction (32-bit word, little-endian logical order).
inline uint32_t ins_op(uint32_t ins) { return ins & 0xFFu; }
inline uint32_t ins_a(uint32_t ins) { return (ins >> 8) & 0xFFu; }
inline uint32_t ins_c(uint32_t ins) { return (ins >> 16) & 0xFFu; }
inline uint32_t ins_b(uint32_t ins) { return (ins >> 24) & 0xFFu; }
inline uint32_t ins_d(uint32_t ins) { return (ins >> 16) & 0xFFFFu; }

// Pack an ABC instruction (op, A in bits 8..15, C in 16..23, B in 24..31).
inline uint32_t pack_abc(uint32_t op, uint32_t a, uint32_t b, uint32_t c) {
  return (op & 0xFFu) | ((a & 0xFFu) << 8) | ((c & 0xFFu) << 16) |
         ((b & 0xFFu) << 24);
}

// Pack an AD instruction (op, A in 8..15, D in 16..31).
inline uint32_t pack_ad(uint32_t op, uint32_t a, uint32_t d) {
  return (op & 0xFFu) | ((a & 0xFFu) << 8) | ((d & 0xFFFFu) << 16);
}

// Bias a signed jump delta into the stored D field: D = delta + 0x8000.
inline uint32_t pack_jump_d(int64_t delta) {
  return static_cast<uint32_t>(delta + static_cast<int64_t>(kJumpBias)) &
         0xFFFFu;
}

} // namespace ljbcscan::detail
