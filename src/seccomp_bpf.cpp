#include "seccomp_bpf/seccomp_bpf.h"

#include <cstring>
#include <vector>

namespace seccomp_bpf {

namespace {

constexpr uint32_t SECCOMP_DATA_SIZE = sizeof(SeccompData);  // 64 bytes

uint16_t bpfClass(uint16_t code) { return static_cast<uint16_t>(code & 0x07); }
uint16_t bpfSize(uint16_t code) { return static_cast<uint16_t>(code & 0x18); }
uint16_t bpfMode(uint16_t code) { return static_cast<uint16_t>(code & 0xe0); }
uint16_t bpfOp(uint16_t code) { return static_cast<uint16_t>(code & 0xf0); }
uint16_t bpfSrc(uint16_t code) { return static_cast<uint16_t>(code & 0x08); }

bool isMemCode(uint16_t code) {
    return bpfMode(code) == BPF_MEM && bpfSize(code) == BPF_W;
}

// Validate the opcode in isolation. Returns Ok or InvalidOpcode.
VerifyStatus validateOpcode(const SockFilter& insn) {
    const uint16_t code = insn.code;
    switch (bpfClass(code)) {
        case BPF_LD:
            // LD: IMM, ABS(word), MEM(word), LEN are the seccomp-legal forms.
            if (code == (BPF_LD | BPF_W | BPF_IMM) ||
                code == (BPF_LD | BPF_W | BPF_ABS) ||
                code == (BPF_LD | BPF_W | BPF_MEM) ||
                code == (BPF_LD | BPF_W | BPF_LEN)) {
                return VerifyStatus::Ok;
            }
            return VerifyStatus::InvalidOpcode;

        case BPF_LDX:
            if (code == (BPF_LDX | BPF_W | BPF_IMM) ||
                code == (BPF_LDX | BPF_W | BPF_MEM) ||
                code == (BPF_LDX | BPF_W | BPF_LEN)) {
                return VerifyStatus::Ok;
            }
            return VerifyStatus::InvalidOpcode;

        case BPF_ST:
            return code == (BPF_ST | BPF_W | BPF_MEM)
                       ? VerifyStatus::Ok
                       : VerifyStatus::InvalidOpcode;

        case BPF_STX:
            return code == (BPF_STX | BPF_W | BPF_MEM)
                       ? VerifyStatus::Ok
                       : VerifyStatus::InvalidOpcode;

        case BPF_ALU: {
            if (code == (BPF_ALU | BPF_NEG | BPF_K)) {
                return VerifyStatus::Ok;  // NEG has no source operand.
            }
            const uint16_t op = bpfOp(code);
            const bool knownOp =
                op == BPF_ADD || op == BPF_SUB || op == BPF_MUL ||
                op == BPF_DIV || op == BPF_OR || op == BPF_AND ||
                op == BPF_LSH || op == BPF_RSH || op == BPF_MOD ||
                op == BPF_XOR;
            const bool knownSrc =
                bpfSrc(code) == BPF_K || bpfSrc(code) == BPF_X;
            return (knownOp && knownSrc) ? VerifyStatus::Ok
                                         : VerifyStatus::InvalidOpcode;
        }

        case BPF_JMP: {
            if (code == (BPF_JMP | BPF_JA)) {
                return VerifyStatus::Ok;
            }
            const uint16_t op = bpfOp(code);
            const bool knownCond =
                op == BPF_JEQ || op == BPF_JGT || op == BPF_JGE ||
                op == BPF_JSET;
            const bool knownSrc =
                bpfSrc(code) == BPF_K || bpfSrc(code) == BPF_X;
            return (knownCond && knownSrc) ? VerifyStatus::Ok
                                           : VerifyStatus::InvalidOpcode;
        }

        case BPF_RET:
            return (code == (BPF_RET | BPF_K) ||
                    code == (BPF_RET | BPF_A_RET))
                       ? VerifyStatus::Ok
                       : VerifyStatus::InvalidOpcode;

        case BPF_MISC:
            return (code == (BPF_MISC | BPF_TAX) ||
                    code == (BPF_MISC | BPF_TXA))
                       ? VerifyStatus::Ok
                       : VerifyStatus::InvalidOpcode;

        default:
            return VerifyStatus::InvalidOpcode;
    }
}

// Successor instruction index for a jump/branch offset.
unsigned int jumpTarget(unsigned int pc, uint32_t offset) {
    return pc + 1u + offset;
}

// Determine whether every path starting at pc reaches a RET. The program is
// acyclic because backward jumps are rejected, so memoized descent terminates.
bool terminatesAt(const SockFilter* program, unsigned int length,
                  unsigned int pc, std::vector<signed char>* memo) {
    if (pc >= length) {
        return false;  // Fell off the end without RET.
    }
    if ((*memo)[pc] != -1) {
        return (*memo)[pc] == 1;
    }
    (*memo)[pc] = 0;  // In-progress marker (cycles are already excluded).

    const SockFilter& insn = program[pc];
    bool result;
    if (bpfClass(insn.code) == BPF_RET) {
        result = true;
    } else if (insn.code == (BPF_JMP | BPF_JA)) {
        result = terminatesAt(program, length,
                              jumpTarget(pc, insn.k), memo);
    } else if (bpfClass(insn.code) == BPF_JMP) {
        const unsigned int t = jumpTarget(pc, insn.jt);
        const unsigned int f = jumpTarget(pc, insn.jf);
        result = terminatesAt(program, length, t, memo) &&
                 terminatesAt(program, length, f, memo);
    } else {
        result = terminatesAt(program, length, pc + 1u, memo);
    }

    (*memo)[pc] = result ? 1 : 0;
    return result;
}

// Execute a program that has already passed verifyProgram().
uint32_t runChecked(const SockFilter* program, unsigned int length,
                    const SeccompData& data, EvalStatus& status) {
    uint32_t a = 0;
    uint32_t x = 0;
    uint32_t mem[BPF_MEMWORDS] = {};

    unsigned int pc = 0;
    // Backward jumps are forbidden, so pc strictly increases; the cap is
    // purely defensive against corrupted internal state.
    unsigned int steps = 0;
    while (pc < length) {
        if (++steps > length + 1u) {
            status = EvalStatus::IllegalOpcode;
            return 0;
        }
        const SockFilter insn = program[pc];
        const uint16_t code = insn.code;
        const uint16_t cls = bpfClass(code);

        switch (cls) {
            case BPF_LD:
                if (code == (BPF_LD | BPF_W | BPF_IMM)) {
                    a = insn.k;
                } else if (code == (BPF_LD | BPF_W | BPF_ABS)) {
                    uint32_t word = 0;
                    std::memcpy(&word,
                                reinterpret_cast<const char*>(&data) + insn.k,
                                sizeof(word));
                    a = word;
                } else if (code == (BPF_LD | BPF_W | BPF_MEM)) {
                    a = mem[insn.k];
                } else {  // BPF_LD | BPF_W | BPF_LEN
                    a = SECCOMP_DATA_SIZE;
                }
                ++pc;
                break;

            case BPF_LDX:
                if (code == (BPF_LDX | BPF_W | BPF_IMM)) {
                    x = insn.k;
                } else if (code == (BPF_LDX | BPF_W | BPF_MEM)) {
                    x = mem[insn.k];
                } else {  // BPF_LDX | BPF_W | BPF_LEN
                    x = SECCOMP_DATA_SIZE;
                }
                ++pc;
                break;

            case BPF_ST:
                mem[insn.k] = a;
                ++pc;
                break;

            case BPF_STX:
                mem[insn.k] = x;
                ++pc;
                break;

            case BPF_ALU: {
                const uint32_t operand =
                    (bpfSrc(code) == BPF_X) ? x : insn.k;
                switch (bpfOp(code)) {
                    case BPF_ADD: a += operand; break;
                    case BPF_SUB: a -= operand; break;
                    case BPF_MUL: a *= operand; break;
                    case BPF_DIV:
                        a = (operand == 0) ? 0 : a / operand;
                        break;
                    case BPF_OR:  a |= operand; break;
                    case BPF_AND: a &= operand; break;
                    case BPF_LSH:
                        a = (operand >= 32) ? 0 : (a << operand);
                        break;
                    case BPF_RSH:
                        a = (operand >= 32) ? 0 : (a >> operand);
                        break;
                    case BPF_MOD:
                        a = (operand == 0) ? 0 : a % operand;
                        break;
                    case BPF_XOR: a ^= operand; break;
                    case BPF_NEG: a = 0u - a; break;
                    default:
                        status = EvalStatus::IllegalOpcode;
                        return 0;
                }
                ++pc;
                break;
            }

            case BPF_JMP: {
                if (code == (BPF_JMP | BPF_JA)) {
                    pc = jumpTarget(pc, insn.k);
                    break;
                }
                const uint32_t operand =
                    (bpfSrc(code) == BPF_X) ? x : insn.k;
                bool take = false;
                switch (bpfOp(code)) {
                    case BPF_JEQ: take = (a == operand); break;
                    case BPF_JGT: take = (a > operand); break;
                    case BPF_JGE: take = (a >= operand); break;
                    case BPF_JSET: take = ((a & operand) != 0); break;
                    default:
                        status = EvalStatus::IllegalOpcode;
                        return 0;
                }
                pc = jumpTarget(pc, take ? insn.jt : insn.jf);
                break;
            }

            case BPF_RET:
                return (code == (BPF_RET | BPF_A_RET)) ? a : insn.k;

            case BPF_MISC:
                if (code == (BPF_MISC | BPF_TAX)) {
                    x = a;
                } else {
                    a = x;
                }
                ++pc;
                break;

            default:
                status = EvalStatus::IllegalOpcode;
                return 0;
        }
    }

    // No RET reached: the kernel's default filter result is zero.
    return 0;
}

}  // namespace

const char* toString(VerifyStatus status) {
    switch (status) {
        case VerifyStatus::Ok: return "ok";
        case VerifyStatus::EmptyProgram: return "empty program";
        case VerifyStatus::ProgramTooLong:
            return "program exceeds BPF_MAXINSNS";
        case VerifyStatus::InvalidOpcode: return "invalid opcode";
        case VerifyStatus::JumpOutOfBounds: return "jump target out of bounds";
        case VerifyStatus::BackwardJump: return "backward jump is forbidden";
        case VerifyStatus::DivideByZero: return "division by zero immediate";
        case VerifyStatus::BadMemoryOperand:
            return "scratch index out of range";
        case VerifyStatus::UninitializedMemoryRead:
            return "read of uninitialized scratch word";
        case VerifyStatus::BadDataOffset:
            return "seccomp_data offset unaligned or out of bounds";
        case VerifyStatus::UnreachableInstruction:
            return "unreachable instruction";
        case VerifyStatus::MissingReturn:
            return "execution path does not terminate with BPF_RET";
    }
    return "unknown verification error";
}

const char* toString(EvalStatus status) {
    switch (status) {
        case EvalStatus::Ok: return "ok";
        case EvalStatus::InvalidProgram: return "invalid program";
        case EvalStatus::InvalidArgument: return "invalid argument";
        case EvalStatus::IllegalOpcode: return "illegal opcode at runtime";
    }
    return "unknown evaluation error";
}

VerifyResult verifyProgram(const SockFilter* program, unsigned int length) {
    if (program == nullptr || length == 0) {
        return {VerifyStatus::EmptyProgram, -1};
    }
    if (length > BPF_MAXINSNS) {
        return {VerifyStatus::ProgramTooLong, -1};
    }

    // ---- Per-instruction structural checks. ----
    for (unsigned int i = 0; i < length; ++i) {
        const SockFilter& insn = program[i];

        if (validateOpcode(insn) != VerifyStatus::Ok) {
            return {VerifyStatus::InvalidOpcode, static_cast<int>(i)};
        }

        const uint16_t cls = bpfClass(insn.code);

        if (cls == BPF_LD && insn.code == (BPF_LD | BPF_W | BPF_ABS)) {
            // seccomp_data loads must be 4-byte aligned and stay in range.
            if ((insn.k % 4u) != 0u || insn.k > SECCOMP_DATA_SIZE - 4u) {
                return {VerifyStatus::BadDataOffset, static_cast<int>(i)};
            }
        }

        if ((cls == BPF_LD || cls == BPF_LDX || cls == BPF_ST ||
             cls == BPF_STX) &&
            isMemCode(insn.code)) {
            if (insn.k >= static_cast<uint32_t>(BPF_MEMWORDS)) {
                return {VerifyStatus::BadMemoryOperand,
                        static_cast<int>(i)};
            }
        }

        if (cls == BPF_ALU &&
            (bpfOp(insn.code) == BPF_DIV || bpfOp(insn.code) == BPF_MOD) &&
            bpfSrc(insn.code) == BPF_K && insn.k == 0u) {
            return {VerifyStatus::DivideByZero, static_cast<int>(i)};
        }

        if (cls == BPF_JMP) {
            if (insn.code == (BPF_JMP | BPF_JA)) {
                const unsigned int target = jumpTarget(i, insn.k);
                if (target >= length) {
                    return {VerifyStatus::JumpOutOfBounds,
                            static_cast<int>(i)};
                }
                if (target <= i) {
                    return {VerifyStatus::BackwardJump,
                            static_cast<int>(i)};
                }
            } else {
                const unsigned int t = jumpTarget(i, insn.jt);
                const unsigned int f = jumpTarget(i, insn.jf);
                if (t >= length || f >= length) {
                    return {VerifyStatus::JumpOutOfBounds,
                            static_cast<int>(i)};
                }
                if (t <= i || f <= i) {
                    return {VerifyStatus::BackwardJump,
                            static_cast<int>(i)};
                }
            }
        }
    }

    // ---- Reachability and scratch-word initialization analysis. ----
    // Because backward jumps are forbidden, instructions form a DAG and a
    // single forward (ascending index) data-flow pass is sufficient.
    std::vector<unsigned char> reachable(length, 0);
    // Must-be-initialized bit masks. At a control-flow join the incoming
    // state is the intersection of all predecessor states: a scratch word is
    // readable only when every reaching path has written it first.
    std::vector<unsigned short> inMask(length, 0);
    reachable[0] = 1;

    auto markSuccessor = [&](unsigned int target, unsigned short mask) {
        if (target < length) {
            if (!reachable[target]) {
                reachable[target] = 1;
                inMask[target] = mask;  // First reaching edge.
            } else {
                inMask[target] &= mask;  // Join: intersect.
            }
        }
    };

    for (unsigned int i = 0; i < length; ++i) {
        if (!reachable[i]) {
            return {VerifyStatus::UnreachableInstruction,
                    static_cast<int>(i)};
        }

        const SockFilter& insn = program[i];
        const uint16_t cls = bpfClass(insn.code);
        unsigned short mask = inMask[i];

        if (cls == BPF_LD || cls == BPF_LDX) {
            if (isMemCode(insn.code)) {
                const unsigned int slot = insn.k;  // Range already checked.
                if ((mask & static_cast<unsigned short>(1u << slot)) == 0) {
                    return {VerifyStatus::UninitializedMemoryRead,
                            static_cast<int>(i)};
                }
            }
        } else if (cls == BPF_ST || cls == BPF_STX) {
            const unsigned int slot = insn.k;
            mask |= static_cast<unsigned short>(1u << slot);
        }

        if (cls == BPF_RET) {
            continue;  // No fall-through successor.
        }
        if (cls == BPF_JMP) {
            if (insn.code == (BPF_JMP | BPF_JA)) {
                markSuccessor(jumpTarget(i, insn.k), mask);
            } else {
                markSuccessor(jumpTarget(i, insn.jt), mask);
                markSuccessor(jumpTarget(i, insn.jf), mask);
            }
            continue;
        }
        markSuccessor(i + 1u, mask);
    }

    // ---- Every reachable path must terminate with a legal BPF_RET. ----
    std::vector<signed char> memo(length, -1);
    if (!terminatesAt(program, length, 0, &memo)) {
        for (unsigned int i = 0; i < length; ++i) {
            if (reachable[i] &&
                bpfClass(program[i].code) != BPF_RET &&
                memo[i] == 0) {
                return {VerifyStatus::MissingReturn, static_cast<int>(i)};
            }
        }
        return {VerifyStatus::MissingReturn, 0};
    }

    return {VerifyStatus::Ok, -1};
}

EvalResult evaluateProgram(const SockFilter* program, unsigned int length,
                           const SeccompData& data) {
    if (program == nullptr) {
        return {EvalStatus::InvalidArgument, SECCOMP_RET_ALLOW, -1};
    }
    const VerifyResult verify = verifyProgram(program, length);
    if (!verify.ok()) {
        return {EvalStatus::InvalidProgram, SECCOMP_RET_ALLOW,
                verify.instruction};
    }
    EvalStatus status = EvalStatus::Ok;
    const uint32_t value = runChecked(program, length, data, status);
    return {status, value, -1};
}

uint32_t mergeSeccompReturn(uint32_t current, uint32_t candidate) {
    // The kernel orders actions by their signed 32-bit action value; the
    // smallest signed value is the most severe. KILL_PROCESS (0x80000000) is
    // therefore the most negative and wins over every other action.
    const int32_t curAction =
        static_cast<int32_t>(current & SECCOMP_RET_ACTION_FULL);
    const int32_t candAction =
        static_cast<int32_t>(candidate & SECCOMP_RET_ACTION_FULL);

    if (candAction < curAction) {
        return candidate;
    }
    if (candAction > curAction) {
        return current;
    }
    // Same severity: keep the smallest 16-bit return data.
    const uint32_t curData = current & SECCOMP_RET_DATA;
    const uint32_t candData = candidate & SECCOMP_RET_DATA;
    return (candData < curData) ? candidate : current;
}

EvalResult evaluateStack(const SockFilter* const* programs,
                         const unsigned int* lengths,
                         unsigned int filter_count,
                         const SeccompData& data) {
    if (filter_count > 0 && (programs == nullptr || lengths == nullptr)) {
        return {EvalStatus::InvalidArgument, SECCOMP_RET_ALLOW, -1};
    }

    uint32_t verdict = SECCOMP_RET_ALLOW;
    for (unsigned int f = 0; f < filter_count; ++f) {
        const VerifyResult verify = verifyProgram(programs[f], lengths[f]);
        if (!verify.ok()) {
            return {EvalStatus::InvalidProgram, SECCOMP_RET_ALLOW,
                    static_cast<int>(f)};
        }
        EvalStatus status = EvalStatus::Ok;
        const uint32_t value =
            runChecked(programs[f], lengths[f], data, status);
        if (status != EvalStatus::Ok) {
            return {status, value, static_cast<int>(f)};
        }
        verdict = mergeSeccompReturn(verdict, value);
    }
    return {EvalStatus::Ok, verdict, -1};
}

}  // namespace seccomp_bpf
