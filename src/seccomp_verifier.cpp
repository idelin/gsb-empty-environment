#include "seccomp_verifier.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace seccomp_verifier {
namespace {

namespace bpf {

constexpr std::uint16_t kLd = 0x00U;
constexpr std::uint16_t kLdx = 0x01U;
constexpr std::uint16_t kSt = 0x02U;
constexpr std::uint16_t kStx = 0x03U;
constexpr std::uint16_t kAlu = 0x04U;
constexpr std::uint16_t kJmp = 0x05U;
constexpr std::uint16_t kRet = 0x06U;
constexpr std::uint16_t kMisc = 0x07U;

constexpr std::uint16_t kW = 0x00U;
constexpr std::uint16_t kImm = 0x00U;
constexpr std::uint16_t kAbs = 0x20U;
constexpr std::uint16_t kInd = 0x40U;
constexpr std::uint16_t kMem = 0x60U;
constexpr std::uint16_t kLen = 0x80U;

constexpr std::uint16_t kAdd = 0x00U;
constexpr std::uint16_t kSub = 0x10U;
constexpr std::uint16_t kMul = 0x20U;
constexpr std::uint16_t kDiv = 0x30U;
constexpr std::uint16_t kOr = 0x40U;
constexpr std::uint16_t kAnd = 0x50U;
constexpr std::uint16_t kLsh = 0x60U;
constexpr std::uint16_t kRsh = 0x70U;
constexpr std::uint16_t kNeg = 0x80U;
constexpr std::uint16_t kMod = 0x90U;
constexpr std::uint16_t kXor = 0xA0U;

constexpr std::uint16_t kJa = 0x00U;
constexpr std::uint16_t kJeq = 0x10U;
constexpr std::uint16_t kJgt = 0x20U;
constexpr std::uint16_t kJge = 0x30U;
constexpr std::uint16_t kJset = 0x40U;

constexpr std::uint16_t kK = 0x00U;
constexpr std::uint16_t kX = 0x08U;
constexpr std::uint16_t kA = 0x10U;

constexpr std::uint16_t kTax = 0x00U;
constexpr std::uint16_t kTxa = 0x80U;

}  // namespace bpf

std::uint16_t read_le16(const std::uint8_t* p) {
    const auto lo = static_cast<std::uint16_t>(p[0]);
    const auto hi = static_cast<std::uint16_t>(p[1]);
    return static_cast<std::uint16_t>(lo | static_cast<std::uint16_t>(hi << 8U));
}

std::uint32_t read_le32(const std::uint8_t* p) {
    const auto b0 = static_cast<std::uint32_t>(p[0]);
    const auto b1 = static_cast<std::uint32_t>(p[1]);
    const auto b2 = static_cast<std::uint32_t>(p[2]);
    const auto b3 = static_cast<std::uint32_t>(p[3]);
    return b0 | (b1 << 8U) | (b2 << 16U) | (b3 << 24U);
}

void write_le16(std::uint16_t value, std::uint8_t* p) {
    p[0] = static_cast<std::uint8_t>(value & 0x00FFU);
    p[1] = static_cast<std::uint8_t>((value >> 8U) & 0x00FFU);
}

void write_le32(std::uint32_t value, std::uint8_t* p) {
    p[0] = static_cast<std::uint8_t>(value & 0x000000FFU);
    p[1] = static_cast<std::uint8_t>((value >> 8U) & 0x000000FFU);
    p[2] = static_cast<std::uint8_t>((value >> 16U) & 0x000000FFU);
    p[3] = static_cast<std::uint8_t>((value >> 24U) & 0x000000FFU);
}

bool is_conditional_jump(std::uint16_t code) {
    return code == (bpf::kJmp | bpf::kJeq | bpf::kK) ||
           code == (bpf::kJmp | bpf::kJeq | bpf::kX) ||
           code == (bpf::kJmp | bpf::kJgt | bpf::kK) ||
           code == (bpf::kJmp | bpf::kJgt | bpf::kX) ||
           code == (bpf::kJmp | bpf::kJge | bpf::kK) ||
           code == (bpf::kJmp | bpf::kJge | bpf::kX) ||
           code == (bpf::kJmp | bpf::kJset | bpf::kK) ||
           code == (bpf::kJmp | bpf::kJset | bpf::kX);
}

bool is_unconditional_jump(std::uint16_t code) {
    return code == (bpf::kJmp | bpf::kJa);
}

bool is_return(std::uint16_t code) {
    return code == (bpf::kRet | bpf::kK) || code == (bpf::kRet | bpf::kA);
}

bool is_jump(std::uint16_t code) {
    return is_conditional_jump(code) || is_unconditional_jump(code);
}

bool is_known_instruction(std::uint16_t code) {
    switch (code) {
        case bpf::kLd | bpf::kW | bpf::kAbs:
        case bpf::kLd | bpf::kW | bpf::kLen:
        case bpf::kLdx | bpf::kW | bpf::kLen:
        case bpf::kLd | bpf::kImm:
        case bpf::kLdx | bpf::kImm:
        case bpf::kLd | bpf::kW | bpf::kMem:
        case bpf::kLdx | bpf::kW | bpf::kMem:
        case bpf::kSt:
        case bpf::kStx:
        case bpf::kAlu | bpf::kAdd | bpf::kK:
        case bpf::kAlu | bpf::kAdd | bpf::kX:
        case bpf::kAlu | bpf::kSub | bpf::kK:
        case bpf::kAlu | bpf::kSub | bpf::kX:
        case bpf::kAlu | bpf::kMul | bpf::kK:
        case bpf::kAlu | bpf::kMul | bpf::kX:
        case bpf::kAlu | bpf::kDiv | bpf::kK:
        case bpf::kAlu | bpf::kDiv | bpf::kX:
        case bpf::kAlu | bpf::kOr | bpf::kK:
        case bpf::kAlu | bpf::kOr | bpf::kX:
        case bpf::kAlu | bpf::kAnd | bpf::kK:
        case bpf::kAlu | bpf::kAnd | bpf::kX:
        case bpf::kAlu | bpf::kLsh | bpf::kK:
        case bpf::kAlu | bpf::kLsh | bpf::kX:
        case bpf::kAlu | bpf::kRsh | bpf::kK:
        case bpf::kAlu | bpf::kRsh | bpf::kX:
        case bpf::kAlu | bpf::kNeg:
        case bpf::kAlu | bpf::kMod | bpf::kK:
        case bpf::kAlu | bpf::kMod | bpf::kX:
        case bpf::kAlu | bpf::kXor | bpf::kK:
        case bpf::kAlu | bpf::kXor | bpf::kX:
        case bpf::kJmp | bpf::kJa:
        case bpf::kJmp | bpf::kJeq | bpf::kK:
        case bpf::kJmp | bpf::kJeq | bpf::kX:
        case bpf::kJmp | bpf::kJgt | bpf::kK:
        case bpf::kJmp | bpf::kJgt | bpf::kX:
        case bpf::kJmp | bpf::kJge | bpf::kK:
        case bpf::kJmp | bpf::kJge | bpf::kX:
        case bpf::kJmp | bpf::kJset | bpf::kK:
        case bpf::kJmp | bpf::kJset | bpf::kX:
        case bpf::kRet | bpf::kK:
        case bpf::kRet | bpf::kA:
        case bpf::kMisc | bpf::kTax:
        case bpf::kMisc | bpf::kTxa:
            return true;
        default:
            return false;
    }
}

bool is_indirect_load(std::uint16_t code) {
    return (code & 0x07U) == bpf::kLd && (code & 0xE0U) == bpf::kInd;
}

std::uint32_t alu_shift(std::uint32_t amount) {
    return amount & 0x1FU;
}

std::uint32_t apply_alu(std::uint16_t code, std::uint32_t a,
                        std::uint32_t rhs) {
    const std::uint16_t op = static_cast<std::uint16_t>(code & 0xF0U);
    switch (op) {
        case bpf::kAdd:
            return a + rhs;
        case bpf::kSub:
            return a - rhs;
        case bpf::kMul:
            return a * rhs;
        case bpf::kDiv:
            return rhs == 0U ? 0U : a / rhs;
        case bpf::kOr:
            return a | rhs;
        case bpf::kAnd:
            return a & rhs;
        case bpf::kLsh:
            return a << alu_shift(rhs);
        case bpf::kRsh:
            return a >> alu_shift(rhs);
        case bpf::kNeg:
            return 0U - a;
        case bpf::kMod:
            return rhs == 0U ? 0U : a % rhs;
        case bpf::kXor:
            return a ^ rhs;
        default:
            return a;
    }
}

void add_diagnostic(VerificationResult& result, DiagnosticCode code,
                    std::size_t pc, std::string message) {
    result.diagnostics.push_back(Diagnostic{code, pc, std::move(message)});
    if (code != DiagnosticCode::AnalysisIncomplete) {
        result.structurally_valid = false;
    }
}

bool has_bit(std::uint32_t value, std::uint32_t bit) {
    return (value & bit) != 0U;
}

bool check_required_bits(const FilterProgram& program, std::size_t pc,
                         std::uint32_t input, VerificationResult& result) {
    const auto code = program[pc].code;
    const auto memory_bit = [](std::uint32_t index) {
        return static_cast<std::uint32_t>(1U) << (index + 2U);
    };

    bool ok = true;
    const auto require_a = [&]() {
        if (!has_bit(input, 1U)) {
            add_diagnostic(result, DiagnosticCode::ReadUninitializedA, pc,
                           "A is read before being initialized");
            ok = false;
        }
    };
    const auto require_x = [&]() {
        if (!has_bit(input, 2U)) {
            add_diagnostic(result, DiagnosticCode::ReadUninitializedX, pc,
                           "X is read before being initialized");
            ok = false;
        }
    };
    const auto require_m = [&](std::uint32_t index) {
        if (!has_bit(input, memory_bit(index))) {
            add_diagnostic(result, DiagnosticCode::ReadUninitializedMemory, pc,
                           "M[" + std::to_string(index) +
                               "] is read before being initialized");
            ok = false;
        }
    };

    switch (code) {
        case bpf::kLd | bpf::kW | bpf::kAbs:
        case bpf::kLd | bpf::kW | bpf::kLen:
        case bpf::kLd | bpf::kImm:
        case bpf::kLdx | bpf::kImm:
        case bpf::kLdx | bpf::kW | bpf::kLen:
        case bpf::kJmp | bpf::kJa:
        case bpf::kRet | bpf::kK:
            break;
        case bpf::kLd | bpf::kW | bpf::kMem:
            require_m(program[pc].k);
            break;
        case bpf::kLdx | bpf::kW | bpf::kMem:
            require_m(program[pc].k);
            break;
        case bpf::kSt:
            require_a();
            break;
        case bpf::kStx:
            require_x();
            break;
        case bpf::kRet | bpf::kA:
            require_a();
            break;
        case bpf::kMisc | bpf::kTax:
            require_a();
            break;
        case bpf::kMisc | bpf::kTxa:
            require_x();
            break;
        default:
            if ((code & 0x07U) == bpf::kAlu) {
                const bool is_neg = (code & 0xF0U) == bpf::kNeg;
                require_a();
                if (!is_neg && (code & 0x08U) != 0U) {
                    require_x();
                }
            } else if ((code & 0x07U) == bpf::kJmp) {
                require_a();
                if ((code & 0x08U) != 0U) {
                    require_x();
                }
            } else {
                break;
            }
            break;
    }
    return ok;
}

std::uint32_t apply_initialization(const FilterProgram& program, std::size_t pc,
                                   std::uint32_t input) {
    const auto code = program[pc].code;
    const auto memory_bit = [](std::uint32_t index) {
        return static_cast<std::uint32_t>(1U) << (index + 2U);
    };
    std::uint32_t output = input;
    switch (code) {
        case bpf::kLd | bpf::kW | bpf::kAbs:
        case bpf::kLd | bpf::kW | bpf::kLen:
        case bpf::kLd | bpf::kImm:
        case bpf::kLd | bpf::kW | bpf::kMem:
            output |= 1U;
            break;
        case bpf::kLdx | bpf::kImm:
        case bpf::kLdx | bpf::kW | bpf::kLen:
        case bpf::kLdx | bpf::kW | bpf::kMem:
        case bpf::kMisc | bpf::kTax:
            output |= 2U;
            break;
        case bpf::kMisc | bpf::kTxa:
            output |= 1U;
            break;
        case bpf::kSt:
            output |= memory_bit(program[pc].k);
            break;
        case bpf::kStx:
            output |= memory_bit(program[pc].k);
            break;
        default:
            if ((code & 0x07U) == bpf::kAlu) {
                output |= 1U;
            }
            break;
    }
    return output;
}

bool is_valid_memory_index(std::uint32_t index) {
    return index < static_cast<std::uint32_t>(kMemorySlots);
}

VerificationResult verify_structure(const FilterProgram& program,
                                   const VerificationOptions& options) {
    VerificationResult result;
    if (program.empty()) {
        add_diagnostic(result, DiagnosticCode::EmptyFilter, 0U,
                       "filter must contain at least one instruction");
        return result;
    }
    if (program.size() > kMaxFilterInstructions) {
        add_diagnostic(result, DiagnosticCode::TooManyInstructions, 0U,
                       "filter exceeds the 4096-instruction limit");
        return result;
    }

    const std::size_t count = program.size();
    for (std::size_t pc = 0U; pc < count; ++pc) {
        const SockFilter& insn = program[pc];
        if (is_indirect_load(insn.code)) {
            add_diagnostic(result, DiagnosticCode::IndirectLoad, pc,
                           "BPF_LD|BPF_IND is not legal for seccomp");
        }
        if (!is_known_instruction(insn.code)) {
            add_diagnostic(result, DiagnosticCode::IllegalInstruction, pc,
                           "instruction is outside the seccomp cBPF subset");
            continue;
        }

        const bool conditional = is_conditional_jump(insn.code);
        if (!is_jump(insn.code) && (insn.jt != 0U || insn.jf != 0U)) {
            add_diagnostic(result, DiagnosticCode::InvalidField, pc,
                           "non-jump instruction has non-zero jt/jf");
        }
        if (is_unconditional_jump(insn.code) &&
            (insn.jt != 0U || insn.jf != 0U)) {
            add_diagnostic(result, DiagnosticCode::InvalidField, pc,
                           "BPF_JA has non-zero jt/jf");
        }

        switch (insn.code) {
            case bpf::kLd | bpf::kW | bpf::kAbs:
                if ((insn.k & 3U) != 0U) {
                    add_diagnostic(result, DiagnosticCode::UnalignedLoad, pc,
                                   "seccomp_data loads must be 32-bit aligned");
                }
                if (insn.k >
                    static_cast<std::uint32_t>(kSeccompDataSize - 4U)) {
                    add_diagnostic(result, DiagnosticCode::OutOfBoundsLoad, pc,
                                   "load is outside the 64-byte seccomp_data");
                }
                break;
            case bpf::kLd | bpf::kW | bpf::kMem:
            case bpf::kLdx | bpf::kW | bpf::kMem:
                if (!is_valid_memory_index(insn.k)) {
                    add_diagnostic(result, DiagnosticCode::InvalidMemorySlot,
                                   pc, "BPF_MEM slot must be in [0, 15]");
                }
                break;
            case bpf::kSt:
            case bpf::kStx:
                if (!is_valid_memory_index(insn.k)) {
                    add_diagnostic(result, DiagnosticCode::InvalidMemorySlot,
                                   pc, "BPF_MEM slot must be in [0, 15]");
                }
                break;
            case bpf::kAlu | bpf::kDiv | bpf::kK:
            case bpf::kAlu | bpf::kMod | bpf::kK:
                if (insn.k == 0U) {
                    add_diagnostic(result, DiagnosticCode::DivisionByZero, pc,
                                   "constant division or modulo by zero");
                }
                break;
            case bpf::kAlu | bpf::kLsh | bpf::kK:
            case bpf::kAlu | bpf::kRsh | bpf::kK:
                if (insn.k >= 32U) {
                    add_diagnostic(result, DiagnosticCode::InvalidShift, pc,
                                   "constant shift count must be less than 32");
                }
                break;
            case bpf::kRet | bpf::kK:
                if (options.reject_unknown_return_actions &&
                    !is_known_action(insn.k)) {
                    add_diagnostic(result, DiagnosticCode::InvalidReturnAction,
                                   pc, "unknown seccomp return action");
                }
                break;
            default:
                break;
        }

        if (conditional) {
            const std::uint64_t true_target =
                static_cast<std::uint64_t>(pc) + 1U +
                static_cast<std::uint64_t>(insn.jt);
            const std::uint64_t false_target =
                static_cast<std::uint64_t>(pc) + 1U +
                static_cast<std::uint64_t>(insn.jf);
            if (true_target <= static_cast<std::uint64_t>(pc) ||
                true_target >= static_cast<std::uint64_t>(count)) {
                add_diagnostic(result, DiagnosticCode::InvalidBranchTarget, pc,
                               "conditional true branch is outside [pc+1, N)");
            }
            if (false_target <= static_cast<std::uint64_t>(pc) ||
                false_target >= static_cast<std::uint64_t>(count)) {
                add_diagnostic(result, DiagnosticCode::InvalidBranchTarget, pc,
                               "conditional false branch is outside [pc+1, N)");
            }
        } else if (is_unconditional_jump(insn.code)) {
            const std::uint64_t target =
                static_cast<std::uint64_t>(pc) + 1U +
                static_cast<std::uint64_t>(insn.k);
            if (target <= static_cast<std::uint64_t>(pc) ||
                target >= static_cast<std::uint64_t>(count)) {
                add_diagnostic(result, DiagnosticCode::InvalidBranchTarget, pc,
                               "jump is outside [pc+1, N)");
            }
        } else if (!is_return(insn.code) && pc + 1U >= count) {
            add_diagnostic(result, DiagnosticCode::FallsOffEnd, pc,
                           "control flow falls off the end of the filter");
        }
    }

    if (!result.structurally_valid) {
        return result;
    }

    std::vector<bool> reachable(count, false);
    reachable[0] = true;
    for (std::size_t pc = 0U; pc < count; ++pc) {
        if (!reachable[pc]) {
            continue;
        }
        const SockFilter& insn = program[pc];
        std::vector<std::size_t> successors;
        if (is_conditional_jump(insn.code)) {
            successors.push_back(pc + 1U + static_cast<std::size_t>(insn.jt));
            successors.push_back(pc + 1U + static_cast<std::size_t>(insn.jf));
        } else if (is_unconditional_jump(insn.code)) {
            successors.push_back(pc + 1U + static_cast<std::size_t>(insn.k));
        } else if (!is_return(insn.code)) {
            successors.push_back(pc + 1U);
        }
        for (const std::size_t next : successors) {
            if (next >= count) {
                add_diagnostic(result, DiagnosticCode::FallsOffEnd, pc,
                               "reachable control flow falls off the end");
                continue;
            }
            reachable[next] = true;
        }
    }

    std::vector<bool> has_input(count, false);
    std::vector<std::uint32_t> input_state(count, 0U);
    input_state[0] = 0U;
    has_input[0] = true;

    for (std::size_t pc = 0U; pc < count; ++pc) {
        if (!reachable[pc] || !has_input[pc]) {
            continue;
        }
        const std::uint32_t incoming = input_state[pc];
        (void)check_required_bits(program, pc, incoming, result);
        const std::uint32_t outgoing =
            apply_initialization(program, pc, incoming);

        const SockFilter& insn = program[pc];
        std::vector<std::size_t> successors;
        if (is_conditional_jump(insn.code)) {
            successors.push_back(pc + 1U + static_cast<std::size_t>(insn.jt));
            successors.push_back(pc + 1U + static_cast<std::size_t>(insn.jf));
        } else if (is_unconditional_jump(insn.code)) {
            successors.push_back(pc + 1U + static_cast<std::size_t>(insn.k));
        } else if (!is_return(insn.code)) {
            successors.push_back(pc + 1U);
        }
        for (const std::size_t next : successors) {
            if (next >= count) {
                continue;
            }
            if (!has_input[next]) {
                input_state[next] = outgoing;
                has_input[next] = true;
            } else {
                input_state[next] &= outgoing;
            }
        }
    }

    return result;
}

}  // namespace

FilterDecodeResult decode_filter(const std::uint8_t* bytes, std::size_t size) {
    FilterDecodeResult result;
    if (bytes == nullptr && size != 0U) {
        result.errors.emplace_back("null byte buffer");
        return result;
    }
    constexpr std::size_t kEncodedSize = 8U;
    if ((size % kEncodedSize) != 0U) {
        result.errors.emplace_back("encoded filter length is not a multiple of 8");
        return result;
    }
    const std::size_t count = size / kEncodedSize;
    if (count > kMaxFilterInstructions) {
        result.errors.emplace_back("encoded filter exceeds 4096 instructions");
        return result;
    }
    result.instructions.reserve(count);
    for (std::size_t i = 0U; i < count; ++i) {
        const std::uint8_t* const p = bytes + i * kEncodedSize;
        SockFilter insn;
        insn.code = read_le16(p);
        insn.jt = p[2];
        insn.jf = p[3];
        insn.k = read_le32(p + 4U);
        result.instructions.push_back(insn);
    }
    return result;
}

FilterDecodeResult decode_filter(const std::vector<std::uint8_t>& bytes) {
    return decode_filter(bytes.data(), bytes.size());
}

std::vector<std::uint8_t> encode_filter(const FilterProgram& program) {
    constexpr std::size_t kEncodedSize = 8U;
    std::vector<std::uint8_t> bytes(program.size() * kEncodedSize, 0U);
    for (std::size_t i = 0U; i < program.size(); ++i) {
        std::uint8_t* const p = bytes.data() + i * kEncodedSize;
        write_le16(program[i].code, p);
        p[2] = program[i].jt;
        p[3] = program[i].jf;
        write_le32(program[i].k, p + 4U);
    }
    return bytes;
}

std::vector<DangerousSyscall> default_dangerous_syscalls() {
    return {
        {"ptrace", 101U, 26U},
        {"bpf", 321U, 357U},
        {"io_uring_setup", 425U, 425U},
        {"open_by_handle_at", 304U, 342U},
        {"execveat", 322U, 358U},
    };
}

std::uint32_t action_from_return(std::uint32_t return_value) {
    return return_value & kRetActionMask;
}

bool is_known_action(std::uint32_t return_value) {
    switch (action_from_return(return_value)) {
        case kRetKillProcess:
        case kRetKillThread:
        case kRetTrap:
        case kRetErrno:
        case kRetUserNotif:
        case kRetTrace:
        case kRetLog:
        case kRetAllow:
            return true;
        default:
            return false;
    }
}

int action_priority(std::uint32_t return_value) {
    switch (action_from_return(return_value)) {
        case kRetKillProcess:
            return 0;
        case kRetKillThread:
            return 1;
        case kRetTrap:
            return 2;
        case kRetErrno:
            return 3;
        case kRetUserNotif:
            return 4;
        case kRetTrace:
            return 5;
        case kRetLog:
            return 6;
        case kRetAllow:
            return 7;
        default:
            return 0;
    }
}

const char* action_name(std::uint32_t return_value) {
    switch (action_from_return(return_value)) {
        case kRetKillProcess:
            return "KILL_PROCESS";
        case kRetKillThread:
            return "KILL_THREAD";
        case kRetTrap:
            return "TRAP";
        case kRetErrno:
            return "ERRNO";
        case kRetUserNotif:
            return "USER_NOTIF";
        case kRetTrace:
            return "TRACE";
        case kRetLog:
            return "LOG";
        case kRetAllow:
            return "ALLOW";
        default:
            return "UNKNOWN";
    }
}

const char* bypass_type_name(BypassType type) {
    switch (type) {
        case BypassType::ArchitectureMismatch:
            return "architecture-mismatch";
        case BypassType::X32Abi:
            return "x32-abi";
        case BypassType::ArgumentTruncation:
            return "argument-truncation";
        case BypassType::DangerousSyscallAllowed:
            return "dangerous-syscall-allowed";
        case BypassType::UnprotectedTrace:
            return "unprotected-trace";
        case BypassType::UnprotectedUserNotification:
            return "unprotected-user-notification";
    }
    return "unknown";
}

const char* diagnostic_code_name(DiagnosticCode code) {
    switch (code) {
        case DiagnosticCode::EmptyFilter:
            return "empty-filter";
        case DiagnosticCode::TooManyInstructions:
            return "too-many-instructions";
        case DiagnosticCode::TruncatedEncoding:
            return "truncated-encoding";
        case DiagnosticCode::IllegalInstruction:
            return "illegal-instruction";
        case DiagnosticCode::IndirectLoad:
            return "indirect-load";
        case DiagnosticCode::InvalidField:
            return "invalid-field";
        case DiagnosticCode::UnalignedLoad:
            return "unaligned-load";
        case DiagnosticCode::OutOfBoundsLoad:
            return "out-of-bounds-load";
        case DiagnosticCode::InvalidMemorySlot:
            return "invalid-memory-slot";
        case DiagnosticCode::DivisionByZero:
            return "division-by-zero";
        case DiagnosticCode::InvalidShift:
            return "invalid-shift";
        case DiagnosticCode::InvalidBranchTarget:
            return "invalid-branch-target";
        case DiagnosticCode::FallsOffEnd:
            return "falls-off-end";
        case DiagnosticCode::ReadUninitializedA:
            return "read-uninitialized-a";
        case DiagnosticCode::ReadUninitializedX:
            return "read-uninitialized-x";
        case DiagnosticCode::ReadUninitializedMemory:
            return "read-uninitialized-memory";
        case DiagnosticCode::InvalidReturnAction:
            return "invalid-return-action";
        case DiagnosticCode::AnalysisIncomplete:
            return "analysis-incomplete";
    }
    return "unknown";
}

SeccompData make_seccomp_data(std::uint32_t nr, std::uint32_t arch,
                              const std::array<std::uint64_t, 6U>& args,
                              std::uint64_t instruction_pointer) {
    SeccompData data;
    data.nr = nr;
    data.arch = arch;
    data.instruction_pointer = instruction_pointer;
    data.args = args;
    return data;
}

std::array<std::uint32_t, 16U> seccomp_data_words(const SeccompData& data) {
    std::array<std::uint32_t, 16U> words{};
    words[0] = data.nr;
    words[1] = data.arch;
    words[2] = static_cast<std::uint32_t>(data.instruction_pointer &
                                          0xFFFFFFFFULL);
    words[3] =
        static_cast<std::uint32_t>((data.instruction_pointer >> 32U) &
                                   0xFFFFFFFFULL);
    for (std::size_t i = 0U; i < data.args.size(); ++i) {
        words[4U + 2U * i] =
            static_cast<std::uint32_t>(data.args[i] & 0xFFFFFFFFULL);
        words[5U + 2U * i] =
            static_cast<std::uint32_t>((data.args[i] >> 32U) & 0xFFFFFFFFULL);
    }
    return words;
}

std::uint32_t execute_filter(const FilterProgram& program,
                             const SeccompData& data, bool* ok) {
    bool valid = true;
    const auto fail = [&]() {
        valid = false;
        return kRetKillProcess;
    };
    if (program.empty()) {
        if (ok != nullptr) {
            *ok = false;
        }
        return kRetKillProcess;
    }

    const std::array<std::uint32_t, 16U> words = seccomp_data_words(data);
    std::uint32_t a = 0U;
    std::uint32_t x = 0U;
    bool a_initialized = false;
    bool x_initialized = false;
    std::array<std::uint32_t, kMemorySlots> memory{};
    std::array<bool, kMemorySlots> memory_initialized{};

    std::size_t pc = 0U;
    std::size_t steps = 0U;
    std::uint32_t result = kRetKillProcess;
    while (pc < program.size()) {
        if (steps++ > program.size()) {
            if (ok != nullptr) {
                *ok = false;
            }
            return fail();
        }
        const SockFilter& insn = program[pc];
        switch (insn.code) {
            case bpf::kLd | bpf::kW | bpf::kAbs: {
                const std::size_t offset = static_cast<std::size_t>(insn.k);
                if ((insn.k & 3U) != 0U ||
                    offset + 4U > kSeccompDataSize) {
                    return fail();
                }
                a = words[offset / 4U];
                a_initialized = true;
                ++pc;
                break;
            }
            case bpf::kLd | bpf::kW | bpf::kLen:
                a = static_cast<std::uint32_t>(kSeccompDataSize);
                a_initialized = true;
                ++pc;
                break;
            case bpf::kLdx | bpf::kW | bpf::kLen:
                x = static_cast<std::uint32_t>(kSeccompDataSize);
                x_initialized = true;
                ++pc;
                break;
            case bpf::kLd | bpf::kImm:
                a = insn.k;
                a_initialized = true;
                ++pc;
                break;
            case bpf::kLdx | bpf::kImm:
                x = insn.k;
                x_initialized = true;
                ++pc;
                break;
            case bpf::kLd | bpf::kW | bpf::kMem:
                if (insn.k >= kMemorySlots ||
                    !memory_initialized[insn.k]) {
                    return fail();
                }
                a = memory[insn.k];
                a_initialized = true;
                ++pc;
                break;
            case bpf::kLdx | bpf::kW | bpf::kMem:
                if (insn.k >= kMemorySlots ||
                    !memory_initialized[insn.k]) {
                    return fail();
                }
                x = memory[insn.k];
                x_initialized = true;
                ++pc;
                break;
            case bpf::kSt:
                if (!a_initialized || insn.k >= kMemorySlots) {
                    return fail();
                }
                memory[insn.k] = a;
                memory_initialized[insn.k] = true;
                ++pc;
                break;
            case bpf::kStx:
                if (!x_initialized || insn.k >= kMemorySlots) {
                    return fail();
                }
                memory[insn.k] = x;
                memory_initialized[insn.k] = true;
                ++pc;
                break;
            case bpf::kAlu | bpf::kNeg:
                if (!a_initialized) {
                    return fail();
                }
                a = apply_alu(insn.code, a, x);
                ++pc;
                break;
            case bpf::kMisc | bpf::kTax:
                if (!a_initialized) {
                    return fail();
                }
                x = a;
                x_initialized = true;
                ++pc;
                break;
            case bpf::kMisc | bpf::kTxa:
                if (!x_initialized) {
                    return fail();
                }
                a = x;
                a_initialized = true;
                ++pc;
                break;
            case bpf::kJmp | bpf::kJa: {
                const std::uint64_t target =
                    static_cast<std::uint64_t>(pc) + 1U +
                    static_cast<std::uint64_t>(insn.k);
                if (target >= static_cast<std::uint64_t>(program.size())) {
                    return fail();
                }
                pc = static_cast<std::size_t>(target);
                break;
            }
            case bpf::kRet | bpf::kK:
                result = insn.k;
                pc = program.size();
                break;
            case bpf::kRet | bpf::kA:
                if (!a_initialized) {
                    return fail();
                }
                result = a;
                pc = program.size();
                break;
            default:
                if ((insn.code & 0x07U) == bpf::kAlu) {
                    if (!a_initialized ||
                        ((insn.code & 0x08U) != 0U && !x_initialized)) {
                        return fail();
                    }
                    const std::uint32_t rhs =
                        (insn.code & 0x08U) != 0U ? x : insn.k;
                    a = apply_alu(insn.code, a, rhs);
                    a_initialized = true;
                    ++pc;
                    break;
                }
                if ((insn.code & 0x07U) == bpf::kJmp &&
                    is_conditional_jump(insn.code)) {
                    if (!a_initialized ||
                        ((insn.code & 0x08U) != 0U && !x_initialized)) {
                        return fail();
                    }
                    const std::uint32_t rhs =
                        (insn.code & 0x08U) != 0U ? x : insn.k;
                    bool take = false;
                    switch (insn.code & 0xF0U) {
                        case bpf::kJeq:
                            take = a == rhs;
                            break;
                        case bpf::kJgt:
                            take = a > rhs;
                            break;
                        case bpf::kJge:
                            take = a >= rhs;
                            break;
                        case bpf::kJset:
                            take = (a & rhs) != 0U;
                            break;
                        default:
                            return fail();
                    }
                    const std::uint64_t target =
                        static_cast<std::uint64_t>(pc) + 1U +
                        static_cast<std::uint64_t>(take ? insn.jt : insn.jf);
                    if (target >= static_cast<std::uint64_t>(program.size())) {
                        return fail();
                    }
                    pc = static_cast<std::size_t>(target);
                    break;
                }
                return fail();
        }
    }
    if (ok != nullptr) {
        *ok = valid;
    }
    return result;
}

std::uint32_t merge_return_values(const std::vector<std::uint32_t>& results) {
    if (results.empty()) {
        return kRetAllow;
    }
    std::uint32_t merged = results.front();
    int merged_priority = action_priority(merged);
    for (std::size_t i = 1U; i < results.size(); ++i) {
        const int priority = action_priority(results[i]);
        if (priority < merged_priority) {
            merged = results[i];
            merged_priority = priority;
        }
    }
    return merged;
}

std::uint32_t execute_stack(
    const std::vector<FilterProgram>& filters, const SeccompData& data,
    bool* ok) {
    bool all_ok = true;
    std::vector<std::uint32_t> results;
    results.reserve(filters.size());
    for (const FilterProgram& filter : filters) {
        bool filter_ok = false;
        results.push_back(execute_filter(filter, data, &filter_ok));
        all_ok = all_ok && filter_ok;
    }
    if (ok != nullptr) {
        *ok = all_ok;
    }
    return merge_return_values(results);
}

namespace {

constexpr std::uint32_t kNoEvent = std::numeric_limits<std::uint32_t>::max();
constexpr std::uint32_t kAllWordsMask = 0x0000FFFFU;
constexpr std::uint32_t kArgumentHighSentinel = 0xFFFFFFFFU;

enum class ExprOp {
    Constant,
    Variable,
    Add,
    Sub,
    Mul,
    Div,
    Mod,
    Or,
    And,
    Xor,
    Shl,
    Shr,
    Neg
};

struct ExprNode {
    ExprOp op = ExprOp::Constant;
    std::uint32_t value = 0U;
    int lhs = -1;
    int rhs = -1;
};

std::uint32_t eval_binary(ExprOp op, std::uint32_t lhs, std::uint32_t rhs) {
    switch (op) {
        case ExprOp::Add:
            return lhs + rhs;
        case ExprOp::Sub:
            return lhs - rhs;
        case ExprOp::Mul:
            return lhs * rhs;
        case ExprOp::Div:
            return rhs == 0U ? 0U : lhs / rhs;
        case ExprOp::Mod:
            return rhs == 0U ? 0U : lhs % rhs;
        case ExprOp::Or:
            return lhs | rhs;
        case ExprOp::And:
            return lhs & rhs;
        case ExprOp::Xor:
            return lhs ^ rhs;
        case ExprOp::Shl:
            return lhs << alu_shift(rhs);
        case ExprOp::Shr:
            return lhs >> alu_shift(rhs);
        default:
            return lhs;
    }
}

class ExprArena {
public:
    int constant(std::uint32_t value) {
        ExprNode node;
        node.op = ExprOp::Constant;
        node.value = value;
        nodes_.push_back(node);
        return static_cast<int>(nodes_.size()) - 1;
    }

    int variable(std::uint32_t index) {
        ExprNode node;
        node.op = ExprOp::Variable;
        node.value = index;
        nodes_.push_back(node);
        return static_cast<int>(nodes_.size()) - 1;
    }

    int unary(ExprOp op, int operand) {
        if (is_constant(operand)) {
            return constant(0U - as_constant(operand));
        }
        ExprNode node;
        node.op = op;
        node.lhs = operand;
        nodes_.push_back(node);
        return static_cast<int>(nodes_.size()) - 1;
    }

    int binary(ExprOp op, int lhs, int rhs) {
        if (is_constant(lhs) && is_constant(rhs)) {
            return constant(
                eval_binary(op, as_constant(lhs), as_constant(rhs)));
        }
        ExprNode node;
        node.op = op;
        node.lhs = lhs;
        node.rhs = rhs;
        nodes_.push_back(node);
        return static_cast<int>(nodes_.size()) - 1;
    }

    const ExprNode& node(int id) const {
        return nodes_.at(static_cast<std::size_t>(id));
    }

    bool is_constant(int id) const {
        return node(id).op == ExprOp::Constant;
    }

    std::uint32_t as_constant(int id) const { return node(id).value; }

    std::uint32_t evaluate(
        int id, const std::array<std::uint32_t, 16U>& words) const {
        const ExprNode& expr = node(id);
        switch (expr.op) {
            case ExprOp::Constant:
                return expr.value;
            case ExprOp::Variable:
                return words.at(static_cast<std::size_t>(expr.value));
            case ExprOp::Neg:
                return 0U - evaluate(expr.lhs, words);
            default:
                return eval_binary(expr.op, evaluate(expr.lhs, words),
                                   evaluate(expr.rhs, words));
        }
    }

    std::uint32_t variables(int id) const {
        const ExprNode& expr = node(id);
        switch (expr.op) {
            case ExprOp::Constant:
                return 0U;
            case ExprOp::Variable:
                return static_cast<std::uint32_t>(1U) << expr.value;
            case ExprOp::Neg:
                return variables(expr.lhs);
            default:
                return variables(expr.lhs) | variables(expr.rhs);
        }
    }

    void collect_constants(int id, std::vector<std::uint32_t>& out) const {
        const ExprNode& expr = node(id);
        if (expr.op == ExprOp::Constant) {
            out.push_back(expr.value);
            return;
        }
        if (expr.op == ExprOp::Variable) {
            return;
        }
        collect_constants(expr.lhs, out);
        if (expr.op != ExprOp::Neg) {
            collect_constants(expr.rhs, out);
        }
    }

private:
    std::vector<ExprNode> nodes_;
};

enum class ConstraintOp { Eq, Ne, Gt, Ge, Lt, Le, Jset, Jclear };

struct PathConstraint {
    int lhs = -1;
    int rhs = -1;
    ConstraintOp op = ConstraintOp::Eq;
};

bool eval_constraint(const PathConstraint& constraint,
                     const ExprArena& arena,
                     const std::array<std::uint32_t, 16U>& words) {
    const std::uint32_t lhs = arena.evaluate(constraint.lhs, words);
    const std::uint32_t rhs = arena.evaluate(constraint.rhs, words);
    switch (constraint.op) {
        case ConstraintOp::Eq:
            return lhs == rhs;
        case ConstraintOp::Ne:
            return lhs != rhs;
        case ConstraintOp::Gt:
            return lhs > rhs;
        case ConstraintOp::Ge:
            return lhs >= rhs;
        case ConstraintOp::Lt:
            return lhs < rhs;
        case ConstraintOp::Le:
            return lhs <= rhs;
        case ConstraintOp::Jset:
            return (lhs & rhs) != 0U;
        case ConstraintOp::Jclear:
            return (lhs & rhs) == 0U;
    }
    return false;
}

struct PathFacts {
    std::uint32_t event_count = 0U;
    std::uint32_t first_nr_branch = kNoEvent;
    std::uint32_t first_arch_branch = kNoEvent;
    std::array<bool, 6U> low_argument_branch{};
    std::array<bool, 6U> high_argument_branch{};
    std::array<std::size_t, 6U> low_argument_pc{};
};

struct SymbolicState {
    std::size_t pc = 0U;
    int a = -1;
    int x = -1;
    std::array<int, kMemorySlots> memory{};
    std::vector<PathConstraint> constraints;
    PathFacts facts;

    SymbolicState() { memory.fill(-1); }
};

struct TerminalPath {
    std::size_t pc = 0U;
    int return_value = -1;
    PathFacts facts;
    std::vector<PathConstraint> constraints;
};

void note_branch(SymbolicState& state, std::size_t pc, int lhs, int rhs,
                 const ExprArena& arena) {
    const std::uint32_t variables =
        (arena.variables(lhs) | arena.variables(rhs)) & kAllWordsMask;
    const std::uint32_t event = state.facts.event_count++;
    if ((variables & 1U) != 0U && state.facts.first_nr_branch == kNoEvent) {
        state.facts.first_nr_branch = event;
    }
    if ((variables & 2U) != 0U && state.facts.first_arch_branch == kNoEvent) {
        state.facts.first_arch_branch = event;
    }
    for (std::size_t i = 0U; i < 6U; ++i) {
        const std::uint32_t low_bit =
            static_cast<std::uint32_t>(1U) << (4U + 2U * i);
        const std::uint32_t high_bit =
            static_cast<std::uint32_t>(1U) << (5U + 2U * i);
        if ((variables & low_bit) != 0U) {
            state.facts.low_argument_branch[i] = true;
            if (state.facts.low_argument_pc[i] == 0U) {
                state.facts.low_argument_pc[i] = pc;
            }
        }
        if ((variables & high_bit) != 0U) {
            state.facts.high_argument_branch[i] = true;
        }
    }
}

ExprOp alu_expression_op(std::uint16_t code) {
    switch (code & 0xF0U) {
        case bpf::kAdd:
            return ExprOp::Add;
        case bpf::kSub:
            return ExprOp::Sub;
        case bpf::kMul:
            return ExprOp::Mul;
        case bpf::kDiv:
            return ExprOp::Div;
        case bpf::kMod:
            return ExprOp::Mod;
        case bpf::kOr:
            return ExprOp::Or;
        case bpf::kAnd:
            return ExprOp::And;
        case bpf::kXor:
            return ExprOp::Xor;
        case bpf::kLsh:
            return ExprOp::Shl;
        case bpf::kRsh:
            return ExprOp::Shr;
        case bpf::kNeg:
            return ExprOp::Neg;
        default:
            return ExprOp::Constant;
    }
}

class SymbolicExplorer {
public:
    SymbolicExplorer(ExprArena& arena, const FilterProgram& program,
                     std::size_t max_paths)
        : arena_(arena), program_(program), max_paths_(max_paths) {}

    std::vector<TerminalPath> run() {
        SymbolicState initial;
        initial.pc = 0U;
        worklist_.push_back(initial);

        while (!worklist_.empty()) {
            if (expanded_ >= max_paths_) {
                incomplete_ = true;
                break;
            }
            SymbolicState state = worklist_.back();
            worklist_.pop_back();
            ++expanded_;
            step(state);
        }
        return std::move(terminals_);
    }

    bool incomplete() const { return incomplete_; }

private:
    void step(SymbolicState& state) {
        if (state.pc >= program_.size()) {
            incomplete_ = true;
            return;
        }
        const SockFilter& insn = program_[state.pc];
        if (is_conditional_jump(insn.code)) {
            if (state.a < 0 ||
                ((insn.code & 0x08U) != 0U && state.x < 0)) {
                incomplete_ = true;
                return;
            }
            const int rhs =
                (insn.code & 0x08U) != 0U
                    ? state.x
                    : arena_.constant(insn.k);
            const bool known =
                arena_.is_constant(state.a) && arena_.is_constant(rhs);
            bool condition = false;
            if (known) {
                const std::uint32_t lhs_value = arena_.as_constant(state.a);
                const std::uint32_t rhs_value = arena_.as_constant(rhs);
                switch (insn.code & 0xF0U) {
                    case bpf::kJeq:
                        condition = lhs_value == rhs_value;
                        break;
                    case bpf::kJgt:
                        condition = lhs_value > rhs_value;
                        break;
                    case bpf::kJge:
                        condition = lhs_value >= rhs_value;
                        break;
                    case bpf::kJset:
                        condition = (lhs_value & rhs_value) != 0U;
                        break;
                    default:
                        incomplete_ = true;
                        return;
                }
            }

            const std::size_t true_target =
                state.pc + 1U + static_cast<std::size_t>(insn.jt);
            const std::size_t false_target =
                state.pc + 1U + static_cast<std::size_t>(insn.jf);
            if (!known || condition) {
                SymbolicState branch = state;
                note_branch(branch, state.pc, state.a, rhs, arena_);
                branch.constraints.push_back(
                    make_constraint(state.a, rhs, insn.code, true));
                branch.pc = true_target;
                worklist_.push_back(std::move(branch));
            }
            if (!known || !condition) {
                SymbolicState branch = state;
                note_branch(branch, state.pc, state.a, rhs, arena_);
                branch.constraints.push_back(
                    make_constraint(state.a, rhs, insn.code, false));
                branch.pc = false_target;
                worklist_.push_back(std::move(branch));
            }
            return;
        }

        if (is_unconditional_jump(insn.code)) {
            state.pc =
                state.pc + 1U + static_cast<std::size_t>(insn.k);
            worklist_.push_back(std::move(state));
            return;
        }

        if (is_return(insn.code)) {
            TerminalPath path;
            path.pc = state.pc;
            path.facts = state.facts;
            path.constraints = std::move(state.constraints);
            path.return_value =
                insn.code == (bpf::kRet | bpf::kA)
                    ? state.a
                    : arena_.constant(insn.k);
            if (path.return_value < 0) {
                incomplete_ = true;
                return;
            }
            terminals_.push_back(std::move(path));
            return;
        }

        bool handled = true;
        switch (insn.code) {
            case bpf::kLd | bpf::kW | bpf::kAbs:
                state.a = arena_.variable(insn.k / 4U);
                break;
            case bpf::kLd | bpf::kW | bpf::kLen:
                state.a =
                    arena_.constant(static_cast<std::uint32_t>(
                        kSeccompDataSize));
                break;
            case bpf::kLdx | bpf::kW | bpf::kLen:
                state.x =
                    arena_.constant(static_cast<std::uint32_t>(
                        kSeccompDataSize));
                break;
            case bpf::kLd | bpf::kImm:
                state.a = arena_.constant(insn.k);
                break;
            case bpf::kLdx | bpf::kImm:
                state.x = arena_.constant(insn.k);
                break;
            case bpf::kLd | bpf::kW | bpf::kMem:
                state.a = state.memory[insn.k];
                break;
            case bpf::kLdx | bpf::kW | bpf::kMem:
                state.x = state.memory[insn.k];
                break;
            case bpf::kSt:
                state.memory[insn.k] = state.a;
                break;
            case bpf::kStx:
                state.memory[insn.k] = state.x;
                break;
            case bpf::kMisc | bpf::kTax:
                state.x = state.a;
                break;
            case bpf::kMisc | bpf::kTxa:
                state.a = state.x;
                break;
            default:
                if ((insn.code & 0x07U) == bpf::kAlu) {
                    if (state.a < 0) {
                        incomplete_ = true;
                        return;
                    }
                    const ExprOp op = alu_expression_op(insn.code);
                    if (op == ExprOp::Neg) {
                        state.a = arena_.unary(op, state.a);
                    } else {
                        const int rhs =
                            (insn.code & 0x08U) != 0U
                                ? state.x
                                : arena_.constant(insn.k);
                        if (rhs < 0) {
                            incomplete_ = true;
                            return;
                        }
                        state.a = arena_.binary(op, state.a, rhs);
                    }
                } else {
                    handled = false;
                }
                break;
        }
        if (!handled) {
            incomplete_ = true;
            return;
        }
        ++state.pc;
        worklist_.push_back(std::move(state));
    }

    PathConstraint make_constraint(int lhs, int rhs, std::uint16_t code,
                                   bool true_branch) const {
        ConstraintOp op = ConstraintOp::Eq;
        switch (code & 0xF0U) {
            case bpf::kJeq:
                op = true_branch ? ConstraintOp::Eq : ConstraintOp::Ne;
                break;
            case bpf::kJgt:
                op = true_branch ? ConstraintOp::Gt : ConstraintOp::Le;
                break;
            case bpf::kJge:
                op = true_branch ? ConstraintOp::Ge : ConstraintOp::Lt;
                break;
            case bpf::kJset:
                op = true_branch ? ConstraintOp::Jset
                                 : ConstraintOp::Jclear;
                break;
            default:
                break;
        }
        return PathConstraint{lhs, rhs, op};
    }

    ExprArena& arena_;
    const FilterProgram& program_;
    std::size_t max_paths_;
    std::size_t expanded_ = 0U;
    bool incomplete_ = false;
    std::vector<SymbolicState> worklist_;
    std::vector<TerminalPath> terminals_;
};

struct SolveTargets {
    std::array<bool, 16U> fixed{};
    std::array<std::uint32_t, 16U> values{};

    void set(std::size_t index, std::uint32_t value) {
        fixed[index] = true;
        values[index] = value;
    }
};

struct SolveResult {
    bool found = false;
    bool exhausted = false;
    std::array<std::uint32_t, 16U> words{};
};

std::uint32_t unassigned_variables(
    const ExprArena& arena, int expr,
    const std::array<bool, 16U>& assigned) {
    std::uint32_t assigned_mask = 0U;
    for (std::size_t i = 0U; i < 16U; ++i) {
        if (assigned[i]) {
            assigned_mask |= static_cast<std::uint32_t>(1U) << i;
        }
    }
    return arena.variables(expr) & ~assigned_mask;
}

void add_candidate(std::set<std::uint32_t>& candidates,
                   std::uint32_t value) {
    candidates.insert(value);
}

void derive_equality_candidates(
    const ExprArena& arena, int expr, std::uint32_t target,
    std::size_t variable, const std::array<bool, 16U>& assigned,
    const std::array<std::uint32_t, 16U>& values,
    std::set<std::uint32_t>& out) {
    const ExprNode& node = arena.node(expr);
    const std::uint32_t variable_bit =
        static_cast<std::uint32_t>(1U) << variable;
    if ((arena.variables(expr) & variable_bit) == 0U ||
        node.op == ExprOp::Constant) {
        return;
    }
    if (node.op == ExprOp::Variable) {
        add_candidate(out, target);
        return;
    }
    if (node.op == ExprOp::Neg) {
        derive_equality_candidates(arena, node.lhs, 0U - target, variable,
                                   assigned, values, out);
        return;
    }

    const std::uint32_t lhs_unassigned =
        unassigned_variables(arena, node.lhs, assigned);
    const std::uint32_t rhs_unassigned =
        unassigned_variables(arena, node.rhs, assigned);
    const bool lhs_has_var = (lhs_unassigned & variable_bit) != 0U;
    const bool rhs_has_var = (rhs_unassigned & variable_bit) != 0U;
    if (lhs_unassigned == 0U && rhs_has_var) {
        const std::uint32_t c = arena.evaluate(node.lhs, values);
        switch (node.op) {
            case ExprOp::Add:
                derive_equality_candidates(arena, node.rhs, target - c,
                                           variable, assigned, values, out);
                break;
            case ExprOp::Sub:
                derive_equality_candidates(arena, node.rhs, c - target,
                                           variable, assigned, values, out);
                break;
            case ExprOp::Mul:
                if (c != 0U && (target % c) == 0U) {
                    derive_equality_candidates(
                        arena, node.rhs, target / c, variable, assigned,
                        values, out);
                }
                break;
            case ExprOp::Div:
                if (c != 0U) {
                    add_candidate(out, target * c);
                    add_candidate(out, target * c + (c - 1U));
                }
                break;
            case ExprOp::Mod:
                if (c != 0U) {
                    add_candidate(out, target);
                    add_candidate(out, target + c);
                }
                break;
            case ExprOp::Or:
                if ((target & c) == c) {
                    add_candidate(out, target);
                    add_candidate(out, target & ~c);
                }
                break;
            case ExprOp::And:
                if ((target & ~c) == 0U) {
                    add_candidate(out, target);
                    add_candidate(out, target | ~c);
                }
                break;
            case ExprOp::Xor:
                derive_equality_candidates(arena, node.rhs, target ^ c,
                                           variable, assigned, values, out);
                break;
            case ExprOp::Shl:
                if (c < 32U) {
                    const std::uint32_t mask =
                        (static_cast<std::uint32_t>(1U) << c) - 1U;
                    if ((target & mask) == 0U) {
                        derive_equality_candidates(
                            arena, node.rhs, target >> c, variable, assigned,
                            values, out);
                    }
                }
                break;
            case ExprOp::Shr:
                if (c < 32U) {
                    const std::uint32_t mask =
                        (static_cast<std::uint32_t>(1U) << c) - 1U;
                    add_candidate(out, target << c);
                    add_candidate(out, (target << c) | mask);
                }
                break;
            default:
                break;
        }
    } else if (rhs_unassigned == 0U && lhs_has_var) {
        const std::uint32_t c = arena.evaluate(node.rhs, values);
        switch (node.op) {
            case ExprOp::Add:
                derive_equality_candidates(arena, node.lhs, target - c,
                                           variable, assigned, values, out);
                break;
            case ExprOp::Sub:
                derive_equality_candidates(arena, node.lhs, target + c,
                                           variable, assigned, values, out);
                break;
            case ExprOp::Mul:
                if (c != 0U && (target % c) == 0U) {
                    derive_equality_candidates(
                        arena, node.lhs, target / c, variable, assigned,
                        values, out);
                }
                break;
            case ExprOp::Or:
                if ((target & c) == c) {
                    add_candidate(out, target);
                    add_candidate(out, target & ~c);
                }
                break;
            case ExprOp::And:
                if ((target & ~c) == 0U) {
                    add_candidate(out, target);
                    add_candidate(out, target | ~c);
                }
                break;
            case ExprOp::Xor:
                derive_equality_candidates(arena, node.lhs, target ^ c,
                                           variable, assigned, values, out);
                break;
            default:
                break;
        }
    }
}

class ConstraintSolver {
public:
    ConstraintSolver(const ExprArena& arena,
                     const std::vector<PathConstraint>& constraints,
                     const SolveTargets& targets)
        : arena_(arena), constraints_(constraints) {
        assigned_ = targets.fixed;
        values_ = targets.values;
    }

    SolveResult solve() {
        SolveResult result;
        if (!propagate_fixed_equalities()) {
            return result;
        }

        std::array<bool, 16U> active{};
        for (const PathConstraint& constraint : constraints_) {
            const std::uint32_t variables =
                arena_.variables(constraint.lhs) |
                arena_.variables(constraint.rhs);
            for (std::size_t i = 0U; i < 16U; ++i) {
                const std::uint32_t bit =
                    static_cast<std::uint32_t>(1U) << i;
                if ((variables & bit) != 0U && !assigned_[i]) {
                    active[i] = true;
                }
            }
        }

        std::vector<std::size_t> order;
        std::vector<std::vector<std::uint32_t>> domains(16U);
        for (std::size_t i = 0U; i < 16U; ++i) {
            if (!active[i]) {
                continue;
            }
            domains[i] = candidates_for(i);
            if (domains[i].empty()) {
                return result;
            }
            order.push_back(i);
        }
        std::sort(order.begin(), order.end(),
                  [&domains](std::size_t lhs, std::size_t rhs) {
                      return domains[lhs].size() < domains[rhs].size();
                  });

        search_index_ = 0U;
        search_order_ = order;
        search_domains_ = domains;
        if (search()) {
            result.found = true;
            result.words = values_;
        }
        result.exhausted = exhausted_;
        return result;
    }

private:
    bool assign(std::size_t index, std::uint32_t value, bool& changed) {
        if (assigned_[index] && values_[index] != value) {
            return false;
        }
        if (!assigned_[index]) {
            changed = true;
        }
        assigned_[index] = true;
        values_[index] = value;
        return true;
    }

    bool all_assigned(const PathConstraint& constraint) const {
        return unassigned_variables(arena_, constraint.lhs, assigned_) == 0U &&
               unassigned_variables(arena_, constraint.rhs, assigned_) == 0U;
    }

    bool propagate_fixed_equalities() {
        bool changed = true;
        while (changed) {
            changed = false;
            bool assigned_this_pass = false;
            for (const PathConstraint& constraint : constraints_) {
                if (constraint.op != ConstraintOp::Eq) {
                    if (all_assigned(constraint) &&
                        !eval_constraint(constraint, arena_, values_)) {
                        return false;
                    }
                    continue;
                }
                const ExprNode& lhs = arena_.node(constraint.lhs);
                const ExprNode& rhs = arena_.node(constraint.rhs);
                if (lhs.op == ExprOp::Variable &&
                    unassigned_variables(arena_, constraint.rhs, assigned_) ==
                        0U) {
                    const std::size_t index =
                        static_cast<std::size_t>(lhs.value);
                    const std::uint32_t value =
                        arena_.evaluate(constraint.rhs, values_);
                    if (!assign(index, value, assigned_this_pass)) {
                        return false;
                    }
                }
                if (rhs.op == ExprOp::Variable &&
                    unassigned_variables(arena_, constraint.lhs, assigned_) ==
                        0U) {
                    const std::size_t index =
                        static_cast<std::size_t>(rhs.value);
                    const std::uint32_t value =
                        arena_.evaluate(constraint.lhs, values_);
                    if (!assign(index, value, assigned_this_pass)) {
                        return false;
                    }
                }
                if (all_assigned(constraint) &&
                    !eval_constraint(constraint, arena_, values_)) {
                    return false;
                }
            }
            if (assigned_this_pass) {
                changed = true;
            }
        }
        return true;
    }

    std::vector<std::uint32_t> candidates_for(std::size_t index) {
        std::set<std::uint32_t> values;
        add_candidate(values, 0U);
        add_candidate(values, 1U);
        add_candidate(values,
                      std::numeric_limits<std::uint32_t>::max());
        add_candidate(values, kX32SyscallBit);
        add_candidate(values, kX32SyscallBit | 1U);
        add_candidate(values, 0x80000000U);

        std::vector<std::uint32_t> constants;
        for (const PathConstraint& constraint : constraints_) {
            arena_.collect_constants(constraint.lhs, constants);
            arena_.collect_constants(constraint.rhs, constants);
        }
        for (const std::uint32_t c : constants) {
            add_candidate(values, c);
            add_candidate(values, c - 1U);
            add_candidate(values, c + 1U);
            add_candidate(values, ~c);
            add_candidate(values, c | kX32SyscallBit);
            add_candidate(values, c & ~kX32SyscallBit);
        }

        const std::uint32_t variable_bit =
            static_cast<std::uint32_t>(1U) << index;
        for (const PathConstraint& constraint : constraints_) {
            const std::uint32_t lhs_vars =
                arena_.variables(constraint.lhs);
            const std::uint32_t rhs_vars =
                arena_.variables(constraint.rhs);
            if (constraint.op == ConstraintOp::Eq) {
                if ((lhs_vars & variable_bit) != 0U) {
                    if (unassigned_variables(arena_, constraint.rhs,
                                             assigned_) == 0U) {
                        derive_equality_candidates(
                            arena_, constraint.lhs,
                            arena_.evaluate(constraint.rhs, values_), index,
                            assigned_, values_, values);
                    }
                }
                if ((rhs_vars & variable_bit) != 0U) {
                    if (unassigned_variables(arena_, constraint.lhs,
                                             assigned_) == 0U) {
                        derive_equality_candidates(
                            arena_, constraint.rhs,
                            arena_.evaluate(constraint.lhs, values_), index,
                            assigned_, values_, values);
                    }
                }
            } else if (constraint.op == ConstraintOp::Jset &&
                       (lhs_vars & variable_bit) != 0U &&
                       unassigned_variables(arena_, constraint.rhs,
                                            assigned_) == 0U) {
                const std::uint32_t mask =
                    arena_.evaluate(constraint.rhs, values_);
                add_candidate(values, mask);
                add_candidate(values, ~mask);
            }
        }

        std::vector<std::uint32_t> result(values.begin(), values.end());
        constexpr std::size_t kMaxCandidates = 160U;
        if (result.size() > kMaxCandidates) {
            result.resize(kMaxCandidates);
        }
        return result;
    }

    bool partial_constraints_hold() const {
        for (const PathConstraint& constraint : constraints_) {
            if (all_assigned(constraint) &&
                !eval_constraint(constraint, arena_, values_)) {
                return false;
            }
        }
        return true;
    }

    bool search() {
        if (++visited_ > 2000000U) {
            exhausted_ = true;
            return false;
        }
        if (search_index_ >= search_order_.size()) {
            return partial_constraints_hold();
        }
        const std::size_t index = search_order_[search_index_];
        for (const std::uint32_t candidate : search_domains_[index]) {
            assigned_[index] = true;
            values_[index] = candidate;
            if (partial_constraints_hold()) {
                ++search_index_;
                if (search()) {
                    return true;
                }
                --search_index_;
            }
            if (exhausted_) {
                return false;
            }
        }
        assigned_[index] = false;
        values_[index] = 0U;
        return false;
    }

    const ExprArena& arena_;
    const std::vector<PathConstraint>& constraints_;
    std::array<bool, 16U> assigned_{};
    std::array<std::uint32_t, 16U> values_{};
    std::size_t search_index_ = 0U;
    std::vector<std::size_t> search_order_;
    std::vector<std::vector<std::uint32_t>> search_domains_;
    std::size_t visited_ = 0U;
    bool exhausted_ = false;
};

SolveResult solve_with_action(ExprArena& arena,
                              const TerminalPath& path,
                              const SolveTargets& targets,
                              std::uint32_t action) {
    std::vector<PathConstraint> constraints = path.constraints;
    const int masked_return = arena.binary(
        ExprOp::And, path.return_value, arena.constant(kRetActionMask));
    constraints.push_back(PathConstraint{
        masked_return, arena.constant(action & kRetActionMask),
        ConstraintOp::Eq});
    ConstraintSolver solver(arena, constraints, targets);
    return solver.solve();
}

SeccompData data_from_words(const std::array<std::uint32_t, 16U>& words) {
    SeccompData data;
    data.nr = words[0];
    data.arch = words[1];
    data.instruction_pointer =
        static_cast<std::uint64_t>(words[2]) |
        (static_cast<std::uint64_t>(words[3]) << 32U);
    for (std::size_t i = 0U; i < 6U; ++i) {
        data.args[i] =
            static_cast<std::uint64_t>(words[4U + 2U * i]) |
            (static_cast<std::uint64_t>(words[5U + 2U * i]) << 32U);
    }
    return data;
}

bool counterexample_from_solution(
    const FilterProgram& program, const std::array<std::uint32_t, 16U>& words,
    std::uint32_t expected_action, Counterexample& counterexample) {
    const SeccompData data = data_from_words(words);
    bool ok = false;
    const std::uint32_t result = execute_filter(program, data, &ok);
    if (!ok || action_from_return(result) !=
                   (expected_action & kRetActionMask)) {
        return false;
    }
    counterexample.arch = data.arch;
    counterexample.nr = data.nr;
    counterexample.instruction_pointer = data.instruction_pointer;
    counterexample.args = data.args;
    counterexample.result = result;
    return true;
}

bool is_action_possible(const ExprArena& arena, const TerminalPath& path,
                        std::uint32_t action) {
    if (arena.is_constant(path.return_value)) {
        return action_from_return(arena.as_constant(path.return_value)) ==
               (action & kRetActionMask);
    }
    return true;
}

std::string syscall_label(const DangerousSyscall& syscall) {
    return syscall.name;
}

void add_unique_bypass(VerificationResult& result, const std::string& key,
                       Bypass bypass, std::set<std::string>& seen) {
    if (seen.insert(key).second) {
        result.bypasses.push_back(std::move(bypass));
    }
}

void analyze_policy(const FilterProgram& program,
                    const VerificationOptions& options,
                    VerificationResult& result) {
    ExprArena arena;
    SymbolicExplorer explorer(arena, program, options.max_symbolic_paths);
    const std::vector<TerminalPath> paths = explorer.run();
    if (explorer.incomplete()) {
        result.analysis_complete = false;
        add_diagnostic(result, DiagnosticCode::AnalysisIncomplete, 0U,
                       "symbolic path limit reached");
    }

    std::set<std::string> seen;
    for (const TerminalPath& path : paths) {
        if (options.check_trace_notify) {
            const std::array<std::pair<std::uint32_t, BypassType>, 2U>
                risky_actions{{
                    {kRetTrace, BypassType::UnprotectedTrace},
                    {kRetUserNotif,
                     BypassType::UnprotectedUserNotification},
                }};
            for (const auto& risky : risky_actions) {
                if (!is_action_possible(arena, path, risky.first)) {
                    continue;
                }
                const SolveResult solved =
                    solve_with_action(arena, path, SolveTargets{},
                                      risky.first);
                if (solved.exhausted) {
                    result.analysis_complete = false;
                    continue;
                }
                Counterexample counterexample;
                if (!solved.found ||
                    !counterexample_from_solution(program, solved.words,
                                                  risky.first,
                                                  counterexample)) {
                    continue;
                }
                Bypass bypass;
                bypass.type = risky.second;
                bypass.pc = path.pc;
                bypass.detail =
                    std::string("reachable ") +
                    action_name(risky.first) +
                    " result can delegate enforcement";
                bypass.input = counterexample;
                add_unique_bypass(
                    result,
                    std::string(bypass_type_name(bypass.type)) + ":global",
                    std::move(bypass), seen);
            }
        }

        if (!is_action_possible(arena, path, kRetAllow)) {
            continue;
        }
        const SolveResult allow_solution =
            solve_with_action(arena, path, SolveTargets{}, kRetAllow);
        if (allow_solution.exhausted) {
            result.analysis_complete = false;
            continue;
        }
        if (!allow_solution.found) {
            continue;
        }

        if (options.check_dangerous_syscalls) {
            for (const DangerousSyscall& syscall : options.dangerous_syscalls) {
                SolveTargets native_targets;
                native_targets.set(0U, syscall.x86_64_nr);
                native_targets.set(1U, kAuditArchX86_64);
                const SolveResult native = solve_with_action(
                    arena, path, native_targets, kRetAllow);
                if (native.exhausted) {
                    result.analysis_complete = false;
                } else if (native.found) {
                    Counterexample counterexample;
                    if (counterexample_from_solution(
                            program, native.words, kRetAllow,
                            counterexample)) {
                        Bypass bypass;
                        bypass.type =
                            BypassType::DangerousSyscallAllowed;
                        bypass.pc = path.pc;
                        bypass.syscall_name = syscall_label(syscall);
                        bypass.detail =
                            "prohibited syscall has a reachable ALLOW path";
                        bypass.input = counterexample;
                        add_unique_bypass(
                            result,
                            "dangerous:" + syscall.name, std::move(bypass),
                            seen);
                    }
                }

                if (options.check_architecture) {
                    SolveTargets compat_targets;
                    compat_targets.set(0U, syscall.i386_nr);
                    compat_targets.set(1U, kAuditArchI386);
                    const SolveResult compat = solve_with_action(
                        arena, path, compat_targets, kRetAllow);
                    if (compat.exhausted) {
                        result.analysis_complete = false;
                    } else if (compat.found) {
                        Counterexample counterexample;
                        if (counterexample_from_solution(
                                program, compat.words, kRetAllow,
                                counterexample)) {
                            Bypass bypass;
                            bypass.type =
                                BypassType::ArchitectureMismatch;
                            bypass.pc = path.pc;
                            bypass.syscall_name = syscall_label(syscall);
                            bypass.detail =
                                "AUDIT_ARCH_I386 input reaches ALLOW; the "
                                "architecture is not constrained before the "
                                "syscall decision";
                            bypass.input = counterexample;
                            add_unique_bypass(
                                result,
                                "arch:" + syscall.name, std::move(bypass),
                                seen);
                        }
                    }
                }

                if (options.check_x32_abi) {
                    SolveTargets x32_targets;
                    x32_targets.set(
                        0U, syscall.x86_64_nr | kX32SyscallBit);
                    x32_targets.set(1U, kAuditArchX86_64);
                    const SolveResult x32 = solve_with_action(
                        arena, path, x32_targets, kRetAllow);
                    if (x32.exhausted) {
                        result.analysis_complete = false;
                    } else if (x32.found) {
                        Counterexample counterexample;
                        if (counterexample_from_solution(
                                program, x32.words, kRetAllow,
                                counterexample)) {
                            Bypass bypass;
                            bypass.type = BypassType::X32Abi;
                            bypass.pc = path.pc;
                            bypass.syscall_name = syscall_label(syscall);
                            bypass.detail =
                                "x32 syscall bit 0x40000000 reaches ALLOW; "
                                "the ABI bit is not rejected before the "
                                "syscall decision";
                            bypass.input = counterexample;
                            add_unique_bypass(
                                result,
                                "x32:" + syscall.name, std::move(bypass),
                                seen);
                        }
                    }
                }
            }
        }

        if (options.check_argument_truncation) {
            const std::uint32_t return_variables =
                arena.variables(path.return_value);
            for (std::size_t i = 0U; i < 6U; ++i) {
                const std::uint32_t high_bit =
                    static_cast<std::uint32_t>(1U) << (5U + 2U * i);
                if (!path.facts.low_argument_branch[i] ||
                    path.facts.high_argument_branch[i] ||
                    (return_variables & high_bit) != 0U) {
                    continue;
                }
                SolveTargets targets;
                targets.set(5U + 2U * i, kArgumentHighSentinel);
                const SolveResult solved = solve_with_action(
                    arena, path, targets, kRetAllow);
                if (solved.exhausted) {
                    result.analysis_complete = false;
                    continue;
                }
                Counterexample counterexample;
                if (!solved.found ||
                    !counterexample_from_solution(
                        program, solved.words, kRetAllow,
                        counterexample)) {
                    continue;
                }
                Bypass bypass;
                bypass.type = BypassType::ArgumentTruncation;
                bypass.pc = path.facts.low_argument_pc[i];
                bypass.detail =
                    "args[" + std::to_string(i) +
                    "] is checked only through its low 32 bits before an "
                    "ALLOW path";
                bypass.input = counterexample;
                add_unique_bypass(
                    result, "truncation:" + std::to_string(i),
                    std::move(bypass), seen);
            }
        }
    }

    if (!result.analysis_complete) {
        bool has_incomplete = false;
        for (const Diagnostic& diagnostic : result.diagnostics) {
            if (diagnostic.code == DiagnosticCode::AnalysisIncomplete) {
                has_incomplete = true;
                break;
            }
        }
        if (!has_incomplete) {
            add_diagnostic(result, DiagnosticCode::AnalysisIncomplete, 0U,
                           "symbolic constraint search was exhausted");
        }
    }
}

}  // namespace

VerificationResult verify(const FilterProgram& program,
                          const VerificationOptions& options) {
    VerificationResult result = verify_structure(program, options);
    if (!result.structurally_valid) {
        return result;
    }
    analyze_policy(program, options, result);
    if (!result.analysis_complete) {
        result.structurally_valid = true;
    }
    return result;
}

VerificationResult verify(const std::uint8_t* bytes, std::size_t size,
                          const VerificationOptions& options) {
    const FilterDecodeResult decoded = decode_filter(bytes, size);
    VerificationResult result;
    if (!decoded.ok()) {
        result.structurally_valid = false;
        const bool malformed_length = (size % 8U) != 0U ||
                                      (bytes == nullptr && size != 0U);
        const bool too_many = size / 8U > kMaxFilterInstructions;
        const DiagnosticCode code =
            too_many ? DiagnosticCode::TooManyInstructions
                     : (malformed_length
                            ? DiagnosticCode::TruncatedEncoding
                            : DiagnosticCode::IllegalInstruction);
        for (const std::string& error : decoded.errors) {
            result.diagnostics.push_back(Diagnostic{code, 0U, error});
        }
        return result;
    }
    return verify(decoded.instructions, options);
}

VerificationResult verify(const std::vector<std::uint8_t>& bytes,
                          const VerificationOptions& options) {
    return verify(bytes.data(), bytes.size(), options);
}

}  // namespace seccomp_verifier
