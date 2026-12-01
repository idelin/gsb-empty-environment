// SPDX-License-Identifier: MIT
//
// seccomp_verifier: a dependency-free C++17 static verifier for raw
// Linux classic BPF (cBPF / struct sock_filter) Seccomp filters.
//
// The library parses raw 8-byte sock_filter records, validates cBPF
// structural legality and performs symbolic path analysis over
// struct seccomp_data to find architecture / ABI bypasses and
// truncated 64-bit argument checks.

#pragma once

#include <cstddef>
#include <cstdint>
#include <array>
#include <string>
#include <vector>

namespace seccomp_verifier {

// ---------------------------------------------------------------------------
// Linux UAPI constants (linux/filter.h, linux/seccomp.h, linux/audit.h)
// ---------------------------------------------------------------------------

constexpr std::size_t kSockFilterSize = 8;
constexpr std::size_t kMaxInstructions = 4096;
constexpr int kScratchWords = 16; // BPF_MEMWORDS

// struct seccomp_data is 64 bytes: nr(i32) @0, arch(u32) @4,
// instruction_pointer(u64) @8, args[6](u64) @16..63.
constexpr std::uint32_t kSeccompDataSize = 64;
constexpr std::uint32_t kSeccompDataWordCount = 16;
constexpr std::uint32_t kNrOffset = 0;
constexpr std::uint32_t kArchOffset = 4;
constexpr std::uint32_t kInstructionPointerOffset = 8;
constexpr std::uint32_t kArgsOffset = 16;
constexpr std::uint32_t kArgCount = 6;

constexpr std::uint32_t kAuditArchX86_64 = 0xC000003Eu; // EM_X86_64 | 64BIT | LE
constexpr std::uint32_t kAuditArchI386 = 0x40000003u;   // EM_386 | LE (int $0x80)
constexpr std::uint32_t kX32SyscallBit = 0x40000000u;   // __X32_SYSCALL_BIT

// Seccomp return values (upper 16 bits carry the action).
constexpr std::uint32_t kSeccompRetKillThread = 0x00000000u; // SECCOMP_RET_KILL
constexpr std::uint32_t kSeccompRetKillProcess = 0x80000000u;
constexpr std::uint32_t kSeccompRetTrap = 0x00030000u;
constexpr std::uint32_t kSeccompRetErrno = 0x00050000u;
constexpr std::uint32_t kSeccompRetTrace = 0x7FF00000u;
constexpr std::uint32_t kSeccompRetLog = 0x7FFC0000u;
constexpr std::uint32_t kSeccompRetAllow = 0x7FFF0000u;
constexpr std::uint32_t kSeccompRetActionMask = 0xFFFF0000u;

// BPF instruction classes (code & 0x07).
constexpr std::uint16_t kBPF_LD = 0x00;
constexpr std::uint16_t kBPF_LDX = 0x01;
constexpr std::uint16_t kBPF_ST = 0x02;
constexpr std::uint16_t kBPF_STX = 0x03;
constexpr std::uint16_t kBPF_ALU = 0x04;
constexpr std::uint16_t kBPF_JMP = 0x05;
constexpr std::uint16_t kBPF_RET = 0x06;
constexpr std::uint16_t kBPF_MISC = 0x07;

// BPF size / width (code & 0x18).
constexpr std::uint16_t kBPF_W = 0x00;
constexpr std::uint16_t kBPF_H = 0x08;
constexpr std::uint16_t kBPF_B = 0x10;
constexpr std::uint16_t kBPF_DW = 0x18;

// BPF addressing mode (code & 0xe0).
constexpr std::uint16_t kBPF_IMM = 0x00;
constexpr std::uint16_t kBPF_ABS = 0x20;
constexpr std::uint16_t kBPF_IND = 0x40;
constexpr std::uint16_t kBPF_MEM = 0x60;
constexpr std::uint16_t kBPF_LEN = 0x80;
constexpr std::uint16_t kBPF_MSH = 0xa0;

// BPF ALU / JMP operation (code & 0xf0) and source (code & 0x08).
constexpr std::uint16_t kBPF_ADD = 0x00;
constexpr std::uint16_t kBPF_SUB = 0x10;
constexpr std::uint16_t kBPF_MUL = 0x20;
constexpr std::uint16_t kBPF_DIV = 0x30;
constexpr std::uint16_t kBPF_OR = 0x40;
constexpr std::uint16_t kBPF_AND = 0x50;
constexpr std::uint16_t kBPF_LSH = 0x60;
constexpr std::uint16_t kBPF_RSH = 0x70;
constexpr std::uint16_t kBPF_NEG = 0x80;
constexpr std::uint16_t kBPF_MOD = 0x90;
constexpr std::uint16_t kBPF_XOR = 0xa0;

constexpr std::uint16_t kBPF_JA = 0x00;
constexpr std::uint16_t kBPF_JEQ = 0x10;
constexpr std::uint16_t kBPF_JGT = 0x20;
constexpr std::uint16_t kBPF_JGE = 0x30;
constexpr std::uint16_t kBPF_JSET = 0x40;

constexpr std::uint16_t kBPF_K = 0x00;
constexpr std::uint16_t kBPF_X = 0x08;

// BPF RET return value source (code & 0x18).
constexpr std::uint16_t kBPF_RVAL_K = 0x00;
constexpr std::uint16_t kBPF_RVAL_A = 0x10;

// BPF MISC operations.
constexpr std::uint16_t kBPF_TAX = 0x00; // A -> X, code == 0x07
constexpr std::uint16_t kBPF_TXA = 0x80; // X -> A, code == 0x87

// ---------------------------------------------------------------------------
// Data model
// ---------------------------------------------------------------------------

// Mirrors `struct sock_filter` (u16 code; u8 jt; u8 jf; u32 k), 8 bytes.
struct SockFilter {
    std::uint16_t code = 0;
    std::uint8_t jt = 0;
    std::uint8_t jf = 0;
    std::uint32_t k = 0;
};

static_assert(sizeof(SockFilter) == kSockFilterSize,
              "SockFilter must be exactly 8 bytes like struct sock_filter");

// Logical view of `struct seccomp_data` as 16 native-endian u32 words.
// Word indices: 0 = nr, 1 = arch, 2..3 = instruction_pointer,
// 4+2*i = args[i] low 32 bits, 5+2*i = args[i] high 32 bits.
struct SeccompData {
    std::array<std::uint32_t, kSeccompDataWordCount> words{};

    std::uint32_t nr() const { return words[0]; }
    std::uint32_t arch() const { return words[1]; }

    void setNr(std::uint32_t value) { words[0] = value; }
    void setArch(std::uint32_t value) { words[1] = value; }

    std::uint64_t arg(int index) const {
        const std::size_t low = static_cast<std::size_t>(4 + 2 * index);
        const std::size_t high = static_cast<std::size_t>(5 + 2 * index);
        return static_cast<std::uint64_t>(words[low]) |
               (static_cast<std::uint64_t>(words[high]) << 32);
    }

    void setArg(int index, std::uint64_t value) {
        const std::size_t low = static_cast<std::size_t>(4 + 2 * index);
        const std::size_t high = static_cast<std::size_t>(5 + 2 * index);
        words[low] = static_cast<std::uint32_t>(value);
        words[high] = static_cast<std::uint32_t>(value >> 32);
    }
};

struct SyscallInfo {
    const char *name;
    std::uint32_t x86_64Nr;
    std::uint32_t i386Nr;
};

// High-risk syscalls called out by the admission policy. Their x86-64
// numbers are the canonical policy keys; the i386 numbers drive the
// int-0x80 architecture-confusion probes.
const std::vector<SyscallInfo> &highRiskSyscalls();

// Human-readable name for a common x86-64 syscall number (empty if unknown).
std::string x86_64SyscallName(std::uint32_t nr);

// ---------------------------------------------------------------------------
// Findings / report
// ---------------------------------------------------------------------------

enum class FindingCode {
    None = 0,
    // Parsing / structural validity.
    InputTooShort,
    TrailingBytes,
    EmptyProgram,
    TooManyInstructions,
    IllegalOpcode,
    InvalidScratchIndex,
    JumpTargetOutOfBounds,
    JumpJaInvalid,
    PathDoesNotTerminate,
    AbsLoadMisaligned,
    AbsLoadOutOfRange,
    ScratchReadUninitialized,
    // Symbolic security analysis.
    ArchCheckBypass,
    X32BitBypass,
    ForbiddenSyscallAllowed,
    ArgHigh32Unchecked,
    AnalysisIncomplete
};

enum class Severity { Error, Warning, Info };

// A concrete (arch, nr, args) input that the real cBPF interpreter proves
// reaches SECCOMP_RET_ALLOW along `path`.
struct BypassWitness {
    std::vector<std::size_t> path;
    SeccompData input;
    std::uint32_t returnValue = 0;
    std::string description;
};

struct Finding {
    FindingCode code = FindingCode::None;
    Severity severity = Severity::Info;
    std::string codeName;
    std::string message;
    // Instruction index the finding refers to; SIZE_MAX when global.
    std::size_t instructionIndex = static_cast<std::size_t>(-1);
    // seccomp_data byte offset for load-related findings.
    std::uint32_t offset = 0;
    // Structured probe context for security findings.
    std::string syscallName;
    std::uint32_t arch = 0;
    std::uint32_t nr = 0;
    int argIndex = -1;
    BypassWitness witness;
};

struct VerifyOptions {
    // Allowed instruction-count window (the spec mandates [1, 4096]).
    std::size_t minInstructions = 1;
    std::size_t maxInstructions = kMaxInstructions;

    // x86-64 syscall numbers treated as forbidden by the policy. Empty means
    // the built-in high-risk table (execve/ptrace/bpf/mount/
    // open_by_handle_at/io_uring_setup).
    std::vector<std::uint32_t> forbiddenX8664;

    bool enableArchCheck = true;
    bool enableX32Check = true;
    bool enableForbiddenCheck = true;
    bool enableArgTruncationCheck = true;

    // Resource bounds for the symbolic path explorer (fail closed if hit).
    std::size_t maxSymbolicStates = 2'000'000;
    std::size_t maxAllowLeaves = 200'000;
};

struct Report {
    bool parsed = false;
    bool structurallyValid = false;
    bool analysisComplete = false;
    std::size_t instructionCount = 0;
    std::size_t exploredStates = 0;
    std::size_t allowPathCount = 0;

    // Positive coverage conclusions from the symbolic analysis.
    bool archX8664Enforced = false;
    bool x32BitBlocked = false;

    std::vector<Finding> findings;

    bool hasErrors() const;
    bool hasWarning(FindingCode code) const;
    bool hasCode(FindingCode code) const;
    const Finding *first(FindingCode code) const;
    std::vector<const Finding *> all(FindingCode code) const;

    // True when the filter is structurally legal and no Error finding
    // (including a confirmed bypass or incomplete analysis) was raised.
    bool accepted() const;
    std::string summary() const;
};

// ---------------------------------------------------------------------------
// Entry points
// ---------------------------------------------------------------------------

struct ParseResult {
    std::vector<SockFilter> instructions;
    std::vector<Finding> parseFindings;
};

// Decode a raw byte array of little-endian 8-byte sock_filter records.
ParseResult parseRawFilter(const std::uint8_t *data, std::size_t size);
ParseResult parseRawFilter(const std::vector<std::uint8_t> &bytes);

// Verify a raw byte blob of sock_filter records.
Report verifyRawBytes(const std::uint8_t *data, std::size_t size,
                      const VerifyOptions &options = VerifyOptions{});
Report verifyRawBytes(const std::vector<std::uint8_t> &bytes,
                      const VerifyOptions &options = VerifyOptions{});

// Verify an already decoded instruction array.
Report verifyProgram(const std::vector<SockFilter> &program,
                     const VerifyOptions &options = VerifyOptions{});

// Faithful concrete classic-BPF interpreter over seccomp_data. It is used
// internally to validate every reported bypass witness and is exported so
// embedders / tests can cross-check analysis results. `trace`, when non-null,
// receives the executed instruction indices in order. Returns the BPF_RET
// value (the constant k for RET K, or A for RET A).
std::uint32_t runClassicBpf(const std::vector<SockFilter> &program,
                            const SeccompData &data,
                            std::vector<std::size_t> *trace = nullptr);

const char *findingCodeName(FindingCode code);
const char *severityName(Severity severity);

} // namespace seccomp_verifier
