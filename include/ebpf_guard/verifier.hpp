#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace ebpf_guard {

// eBPF instruction classes and selected encodings. Values follow the Linux
// bpf(2) instruction set; the verifier only needs the portable decoded form.
constexpr std::uint8_t BPF_CLASS_MASK = 0x07U;
constexpr std::uint8_t BPF_LD = 0x00U;
constexpr std::uint8_t BPF_LDX = 0x01U;
constexpr std::uint8_t BPF_ST = 0x02U;
constexpr std::uint8_t BPF_STX = 0x03U;
constexpr std::uint8_t BPF_ALU = 0x04U;
constexpr std::uint8_t BPF_JMP = 0x05U;
constexpr std::uint8_t BPF_JMP32 = 0x06U;
constexpr std::uint8_t BPF_ALU64 = 0x07U;

constexpr std::uint8_t BPF_SIZE_MASK = 0x18U;
constexpr std::uint8_t BPF_W = 0x00U;
constexpr std::uint8_t BPF_H = 0x08U;
constexpr std::uint8_t BPF_B = 0x10U;
constexpr std::uint8_t BPF_DW = 0x18U;
constexpr std::uint8_t BPF_MEM = 0x60U;

constexpr std::uint8_t BPF_ALU_ADD = 0x00U;
constexpr std::uint8_t BPF_ALU_SUB = 0x10U;
constexpr std::uint8_t BPF_ALU_MUL = 0x20U;
constexpr std::uint8_t BPF_ALU_DIV = 0x30U;
constexpr std::uint8_t BPF_ALU_OR = 0x40U;
constexpr std::uint8_t BPF_ALU_AND = 0x50U;
constexpr std::uint8_t BPF_ALU_LSH = 0x60U;
constexpr std::uint8_t BPF_ALU_RSH = 0x70U;
constexpr std::uint8_t BPF_ALU_NEG = 0x80U;
constexpr std::uint8_t BPF_ALU_MOD = 0x90U;
constexpr std::uint8_t BPF_ALU_XOR = 0xa0U;
constexpr std::uint8_t BPF_ALU_MOV = 0xb0U;
constexpr std::uint8_t BPF_ALU_ARSH = 0xc0U;

constexpr std::uint8_t BPF_JA = 0x05U;
constexpr std::uint8_t BPF_JEQ = 0x10U;
constexpr std::uint8_t BPF_JGT = 0x20U;
constexpr std::uint8_t BPF_JGE = 0x30U;
constexpr std::uint8_t BPF_JSET = 0x40U;
constexpr std::uint8_t BPF_JNE = 0x50U;
constexpr std::uint8_t BPF_JSGT = 0x60U;
constexpr std::uint8_t BPF_JSGE = 0x70U;
constexpr std::uint8_t BPF_JLT = 0xa0U;
constexpr std::uint8_t BPF_JLE = 0xb0U;
constexpr std::uint8_t BPF_JSLT = 0xc0U;
constexpr std::uint8_t BPF_JSLE = 0xd0U;

constexpr std::uint8_t BPF_SRC_X = 0x08U;
constexpr std::uint8_t BPF_LD_IMM64 = 0x18U;
constexpr std::uint8_t BPF_EXIT = 0x95U;
constexpr std::uint8_t BPF_CALL = 0x85U;

constexpr std::uint8_t BPF_PSEUDO_MAP_FD = 1U;
constexpr std::uint8_t BPF_PSEUDO_MAP_VALUE = 2U;

constexpr std::size_t BPF_REGISTER_COUNT = 11;
constexpr std::size_t EBPF_STACK_BYTES = 512;

// One decoded 64-bit eBPF instruction slot.  A BPF_LD_IMM64 logical instruction
// occupies two consecutive slots; the second slot carries the upper 32 bits in
// its immediate field and is never a valid branch target.
struct Instruction {
    std::uint8_t code = 0;
    std::uint8_t dst = 0;
    std::uint8_t src = 0;
    std::int16_t offset = 0;
    std::int32_t immediate = 0;
};

enum class RegisterKind : std::uint8_t {
    NotInitialized,
    Scalar,
    ContextPointer,
    StackPointer,
    MapValuePointer,
    Mixed
};

enum class ErrorCode {
    Ok,
    EmptyProgram,
    TruncatedWideInstruction,
    InvalidRegister,
    UnknownOpcode,
    UnsupportedPseudoInstruction,
    InvalidJumpTarget,
    JumpIntoWideInstruction,
    ControlFlowLoop,
    UnreachableInstruction,
    MissingExit,
    InvalidStackAccess,
    InvalidAlignment,
    UninitializedStackRead,
    MapNotFound,
    InvalidMapAccess,
    ContextAccessOutOfBounds,
    InvalidPointerArithmetic,
    PointerLeak,
    ReadOnlyFramePointer,
    RegisterNotInitialized,
    RegisterTypeMismatch,
    InvalidShiftAmount,
    DivisionByZero,
    InvalidReturnRegister,
    AnalysisPathLimit,
    InvalidConfiguration
};

struct Issue {
    ErrorCode code = ErrorCode::Ok;
    std::size_t instruction = 0;
    std::string message;
};

struct Options {
    // Unprivileged loader policy: kernel pointers must not reach R0 or a map
    // value that can be copied back to userspace.
    bool unprivileged = true;

    // Every decoded instruction start must be reachable from slot zero.
    bool reject_unreachable = true;

    // Context accesses are checked against this configurable object size.  Set
    // to zero to disable context range checking (alignment remains enforced).
    std::uint64_t context_size = 4096;

    // Map key is the immediate field of a pseudo BPF_LD_IMM64 map load.
    std::map<std::int32_t, std::uint64_t> map_value_sizes;

    // Path-sensitive abstract interpretation can explore exponentially many
    // straight CFG paths in a deliberately branchy input.  A conservative
    // limit keeps the loader verifier bounded.
    std::size_t max_analysis_paths = 200000;
};

enum class EdgeKind : std::uint8_t {
    Fallthrough,
    TakenBranch,
    NotTakenBranch,
    Unconditional
};

struct CfgEdge {
    std::size_t from_slot = 0;
    std::size_t to_slot = 0;
    EdgeKind kind = EdgeKind::Fallthrough;
};

struct CfgNode {
    std::size_t slot = 0;
    std::size_t length = 1;
    bool is_exit = false;
    std::vector<std::size_t> successors;
    std::vector<EdgeKind> edge_kinds;
};

struct ControlFlowGraph {
    std::vector<CfgNode> nodes;
    std::vector<std::size_t> node_index_at_slot;
    std::vector<std::size_t> wide_continuation_slots;
    std::vector<CfgEdge> edges;
    static constexpr std::size_t kNoNode = static_cast<std::size_t>(-1);
    static constexpr std::size_t kWideContinuation = static_cast<std::size_t>(-2);
};

struct Report {
    bool valid = false;
    std::vector<Issue> issues;
    ControlFlowGraph cfg;
};

// Decode packed little-endian 8-byte instruction words.
std::vector<Instruction> decode_words(const std::vector<std::uint64_t>& words);

// Decode a byte array whose length is a multiple of eight.
std::vector<Instruction> decode_bytes(const std::uint8_t* data, std::size_t size);
std::vector<Instruction> decode_bytes(const std::vector<std::uint8_t>& bytes);

// Build and color the CFG.  Structural/control-flow issues are appended to
// issues; the returned graph still contains the nodes that could be built.
ControlFlowGraph build_control_flow_graph(const std::vector<Instruction>& program,
                                          std::vector<Issue>& issues,
                                          bool reject_unreachable = true);

// Run decoding-independent structural, CFG and abstract-interpretation checks.
Report verify_program(const std::vector<Instruction>& program,
                      const Options& options = Options{});

const char* error_code_name(ErrorCode code);

// Small builders used by tests and loader integrations.
inline Instruction make_instruction(std::uint8_t code, std::uint8_t dst,
                                    std::uint8_t src, std::int16_t offset,
                                    std::int32_t immediate) {
    return Instruction{code, dst, src, offset, immediate};
}

inline std::vector<Instruction> make_ld_imm64(std::uint8_t dst, std::uint64_t value,
                                             std::uint8_t pseudo_source = BPF_PSEUDO_MAP_FD) {
    const auto low = static_cast<std::int32_t>(static_cast<std::uint32_t>(value));
    const auto high = static_cast<std::int32_t>(static_cast<std::uint32_t>(value >> 32));
    return std::vector<Instruction>{
        Instruction{BPF_LD_IMM64, dst, pseudo_source, 0, low},
        Instruction{0, 0, 0, 0, high}
    };
}

inline Instruction alu64_k(std::uint8_t operation, std::uint8_t dst, std::int32_t immediate) {
    return Instruction{static_cast<std::uint8_t>(BPF_ALU64 | operation), dst, 0, 0, immediate};
}

inline Instruction alu64_x(std::uint8_t operation, std::uint8_t dst, std::uint8_t src) {
    return Instruction{static_cast<std::uint8_t>(BPF_ALU64 | operation | BPF_SRC_X),
                       dst, src, 0, 0};
}

inline Instruction alu32_k(std::uint8_t operation, std::uint8_t dst, std::int32_t immediate) {
    return Instruction{static_cast<std::uint8_t>(BPF_ALU | operation), dst, 0, 0, immediate};
}

inline Instruction alu32_x(std::uint8_t operation, std::uint8_t dst, std::uint8_t src) {
    return Instruction{static_cast<std::uint8_t>(BPF_ALU | operation | BPF_SRC_X),
                       dst, src, 0, 0};
}

inline Instruction mov64_reg(std::uint8_t dst, std::uint8_t src) {
    return alu64_x(BPF_ALU_MOV, dst, src);
}

inline Instruction mov32_reg(std::uint8_t dst, std::uint8_t src) {
    return alu32_x(BPF_ALU_MOV, dst, src);
}

inline Instruction jump_k(std::uint8_t operation, std::uint8_t dst,
                         std::int16_t offset, std::int32_t immediate) {
    return Instruction{static_cast<std::uint8_t>(BPF_JMP | operation), dst, 0, offset, immediate};
}

inline Instruction jump_x(std::uint8_t operation, std::uint8_t dst,
                           std::uint8_t src, std::int16_t offset) {
    return Instruction{static_cast<std::uint8_t>(BPF_JMP | operation | BPF_SRC_X),
                        dst, src, offset, 0};
}

inline Instruction jump32_k(std::uint8_t operation, std::uint8_t dst,
                            std::int16_t offset, std::int32_t immediate) {
    return Instruction{static_cast<std::uint8_t>(BPF_JMP32 | operation), dst, 0, offset, immediate};
}

inline Instruction ja(std::int16_t offset) {
    return Instruction{BPF_JA, 0, 0, offset, 0};
}

inline Instruction exit_insn() {
    return Instruction{BPF_EXIT, 0, 0, 0, 0};
}

inline Instruction load_mem(std::uint8_t size, std::uint8_t dst, std::uint8_t base,
                           std::int16_t offset) {
    return Instruction{static_cast<std::uint8_t>(BPF_LDX | BPF_MEM | size),
                      dst, base, offset, 0};
}

inline Instruction store_mem_reg(std::uint8_t size, std::uint8_t base,
                                std::uint8_t source, std::int16_t offset) {
    return Instruction{static_cast<std::uint8_t>(BPF_STX | BPF_MEM | size),
                       base, source, offset, 0};
}

inline Instruction store_mem_imm(std::uint8_t size, std::uint8_t base,
                                 std::int16_t offset, std::int32_t immediate) {
    return Instruction{static_cast<std::uint8_t>(BPF_ST | BPF_MEM | size),
                        base, 0, offset, immediate};
}

} // namespace ebpf_guard
