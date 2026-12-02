#ifndef SECCOMP_BPF_SECCOMP_BPF_H
#define SECCOMP_BPF_SECCOMP_BPF_H

#include <cstdint>

// Embeddable, zero-dependency classic-BPF (sock_filter) verifier and
// evaluator implementing the static checks and the runtime semantics used by
// Linux seccomp(2) filters.
//
// The ABI mirrors <linux/filter.h> / <linux/seccomp.h> but is fully
// self-contained so the library needs no kernel or libseccomp headers.

namespace seccomp_bpf {

// ---------------------------------------------------------------------------
// cBPF instruction word, binary-compatible with struct sock_filter.
// ---------------------------------------------------------------------------
//
//   | code(8) | jt(8) | jf(8) | k(32) |
struct SockFilter {
    uint16_t code;
    uint8_t jt;
    uint8_t jf;
    uint32_t k;
};

static_assert(sizeof(SockFilter) == 8, "SockFilter must be 8 bytes");

// ---------------------------------------------------------------------------
// seccomp_data (64 bytes), binary-compatible with the kernel structure.
// ---------------------------------------------------------------------------
struct SeccompData {
    int nr;                        // 0  : system call number
    uint32_t arch;                 // 4  : AUDIT_ARCH_* value
    uint64_t instruction_pointer;  // 8
    uint64_t args[6];              // 16 : the six syscall arguments
};

static_assert(sizeof(SeccompData) == 64, "SeccompData must be 64 bytes");
static_assert(sizeof(SeccompData{}.args) == 48, "seccomp_data args layout");

// ---------------------------------------------------------------------------
// Instruction classes (BPF_CLASS).
// ---------------------------------------------------------------------------
constexpr uint16_t BPF_LD = 0x00;
constexpr uint16_t BPF_LDX = 0x01;
constexpr uint16_t BPF_ST = 0x02;
constexpr uint16_t BPF_STX = 0x03;
constexpr uint16_t BPF_ALU = 0x04;
constexpr uint16_t BPF_JMP = 0x05;
constexpr uint16_t BPF_RET = 0x06;
constexpr uint16_t BPF_MISC = 0x07;

// Size modifiers (BPF_SIZE).
constexpr uint16_t BPF_W = 0x00;
constexpr uint16_t BPF_H = 0x08;
constexpr uint16_t BPF_B = 0x10;

// Addressing modes (BPF_MODE).
constexpr uint16_t BPF_IMM = 0x00;
constexpr uint16_t BPF_ABS = 0x20;
constexpr uint16_t BPF_IND = 0x40;
constexpr uint16_t BPF_MEM = 0x60;
constexpr uint16_t BPF_LEN = 0x80;
constexpr uint16_t BPF_MSH = 0xa0;

// Source (BPF_SRC).
constexpr uint16_t BPF_K = 0x00;
constexpr uint16_t BPF_X = 0x08;

// ALU operations (BPF_OP).
constexpr uint16_t BPF_ADD = 0x00;
constexpr uint16_t BPF_SUB = 0x10;
constexpr uint16_t BPF_MUL = 0x20;
constexpr uint16_t BPF_DIV = 0x30;
constexpr uint16_t BPF_OR = 0x40;
constexpr uint16_t BPF_AND = 0x50;
constexpr uint16_t BPF_LSH = 0x60;
constexpr uint16_t BPF_RSH = 0x70;
constexpr uint16_t BPF_NEG = 0x80;
constexpr uint16_t BPF_MOD = 0x90;
constexpr uint16_t BPF_XOR = 0xa0;

// Jump operations (BPF_OP).
constexpr uint16_t BPF_JA = 0x00;
constexpr uint16_t BPF_JEQ = 0x10;
constexpr uint16_t BPF_JGT = 0x20;
constexpr uint16_t BPF_JGE = 0x30;
constexpr uint16_t BPF_JSET = 0x40;

// MISC operations.
constexpr uint16_t BPF_TAX = 0x00;
constexpr uint16_t BPF_TXA = 0x80;

// Return value modes.
constexpr uint16_t BPF_K_RET = 0x00;
constexpr uint16_t BPF_A_RET = 0x08;

// Scratch register bank size exposed by cBPF.
constexpr int BPF_MEMWORDS = 16;

// Maximum number of instructions accepted for one filter.
constexpr unsigned int BPF_MAXINSNS = 4096;

// ---------------------------------------------------------------------------
// Seccomp return values (see <linux/seccomp.h>).
// ---------------------------------------------------------------------------
constexpr uint32_t SECCOMP_RET_ACTION_FULL = 0xffff0000u;
constexpr uint32_t SECCOMP_RET_DATA = 0x0000ffffu;

constexpr uint32_t SECCOMP_RET_KILL_PROCESS = 0x80000000u;
constexpr uint32_t SECCOMP_RET_KILL_THREAD = 0x00000000u;
constexpr uint32_t SECCOMP_RET_TRAP = 0x00030000u;
constexpr uint32_t SECCOMP_RET_ERRNO = 0x00050000u;
constexpr uint32_t SECCOMP_RET_USER_NOTIF = 0x7fc00000u;
constexpr uint32_t SECCOMP_RET_TRACE = 0x7ff00000u;
constexpr uint32_t SECCOMP_RET_LOG = 0x7ffc0000u;
constexpr uint32_t SECCOMP_RET_ALLOW = 0x7fff0000u;

// Kernel audit architecture token for x86_64 (AUDIT_ARCH_X86_64).
constexpr uint32_t AUDIT_ARCH_X86_64 = 0xc000003eu;

// ---------------------------------------------------------------------------
// Diagnostic codes.
// ---------------------------------------------------------------------------
enum class VerifyStatus {
    Ok = 0,
    EmptyProgram,
    ProgramTooLong,
    InvalidOpcode,
    JumpOutOfBounds,
    BackwardJump,
    DivideByZero,
    BadMemoryOperand,
    UninitializedMemoryRead,
    BadDataOffset,
    UnreachableInstruction,
    MissingReturn,
};

struct VerifyResult {
    VerifyStatus status = VerifyStatus::Ok;
    int instruction = -1;  // Index of the offending instruction, when known.

    bool ok() const { return status == VerifyStatus::Ok; }
    explicit operator bool() const { return ok(); }
};

enum class EvalStatus {
    Ok = 0,
    InvalidProgram,   // A stacked filter failed static verification.
    InvalidArgument,  // A required pointer argument was null.
    IllegalOpcode,    // Defensive: opcode not executable (should never happen
                      // for a verified program).
};

struct EvalResult {
    EvalStatus status = EvalStatus::Ok;
    uint32_t value = SECCOMP_RET_ALLOW;  // Final seccomp return value.
    int filter_index = -1;               // Filter reporting a structural error.

    bool ok() const { return status == EvalStatus::Ok; }
    explicit operator bool() const { return ok(); }
};

// Human-readable diagnostic strings (never null).
const char* toString(VerifyStatus status);
const char* toString(EvalStatus status);

// ---------------------------------------------------------------------------
// Core API.
// ---------------------------------------------------------------------------

// Statically validate one filter. The checks mirror the kernel seccomp
// checker and, in addition, reject reads of uninitialized scratch words.
VerifyResult verifyProgram(const SockFilter* program, unsigned int length);

// Evaluate one filter against the supplied seccomp_data. The program is
// verified first; a verification failure yields EvalStatus::InvalidProgram.
EvalResult evaluateProgram(const SockFilter* program,
                           unsigned int length,
                           const SeccompData& data);

// Merge a new seccomp return value into an accumulator using kernel
// precedence. Lower severity rank wins; on equal severity the smaller
// 16-bit return data wins. Returns the winning value.
uint32_t mergeSeccompReturn(uint32_t current, uint32_t candidate);

// Run a stack of filters in order and combine their verdicts. Every filter
// is verified before execution; the first verification failure is reported
// with its filter index in EvalResult::filter_index.
EvalResult evaluateStack(const SockFilter* const* programs,
                         const unsigned int* lengths,
                         unsigned int filter_count,
                         const SeccompData& data);

}  // namespace seccomp_bpf

#endif  // SECCOMP_BPF_SECCOMP_BPF_H
