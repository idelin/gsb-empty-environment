// Unit tests for the seccomp_verifier static library.
//
// No third-party test framework: a small CHECK macro harness with an explicit
// case registry. Covers the five scenarios mandated by the task plus
// structural edge cases and witness reproducibility.

#include "seccomp_verifier/seccomp_bpf.hpp"

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

using namespace seccomp_verifier;

namespace {

int g_checkCount = 0;
int g_failureCount = 0;

#define CHECK(condition)                                                        \
    do {                                                                        \
        ++g_checkCount;                                                         \
        if (!(condition)) {                                                     \
            ++g_failureCount;                                                   \
            std::printf("    CHECK failed %s:%d: %s\n", __FILE__, __LINE__,   \
                        #condition);                                            \
        }                                                                       \
    } while (0)

#define CHECK_EQ(actual, expected)                                              \
    do {                                                                        \
        ++g_checkCount;                                                         \
        const auto &checkActual = (actual);                                     \
        const auto &checkExpected = (expected);                                 \
        if (!(checkActual == checkExpected)) {                                 \
            ++g_failureCount;                                                   \
            std::printf("    CHECK_EQ failed %s:%d: %s != %s\n", __FILE__,      \
                        __LINE__, #actual, #expected);                         \
        }                                                                       \
    } while (0)

// ---------------------------------------------------------------------------
// Filter construction helpers (small assembler for the cBPF subset used in
// seccomp filters). Jump offsets are computed from explicit target indices.
// ---------------------------------------------------------------------------

SockFilter ins(std::uint16_t code, std::uint8_t jt = 0,
               std::uint8_t jf = 0, std::uint32_t k = 0) {
    return SockFilter{code, jt, jf, k};
}

SockFilter ldAbs(std::uint32_t byteOffset) {
    return ins(static_cast<std::uint16_t>(kBPF_LD | kBPF_W | kBPF_ABS), 0, 0,
               byteOffset);
}

SockFilter ldImm(std::uint32_t value) {
    return ins(static_cast<std::uint16_t>(kBPF_LD | kBPF_W | kBPF_IMM), 0, 0,
               value);
}

SockFilter retK(std::uint32_t action) {
    return ins(static_cast<std::uint16_t>(kBPF_RET | kBPF_RVAL_K), 0, 0,
               action);
}

// Conditional jump `pc`: target index for the taken/non-taken branch.
SockFilter jmpTo(std::uint16_t op, std::uint32_t k, std::size_t pc,
                 std::size_t trueTarget, std::size_t falseTarget) {
    SockFilter jump = ins(static_cast<std::uint16_t>(kBPF_JMP | op | kBPF_K),
                          0, 0, k);
    jump.jt = static_cast<std::uint8_t>(trueTarget - pc - 1);
    jump.jf = static_cast<std::uint8_t>(falseTarget - pc - 1);
    return jump;
}

std::vector<std::uint8_t> serializeRaw(const std::vector<SockFilter> &program) {
    std::vector<std::uint8_t> bytes(program.size() * kSockFilterSize, 0);
    for (std::size_t i = 0; i < program.size(); ++i) {
        const SockFilter &f = program[i];
        const std::size_t base = i * kSockFilterSize;
        bytes[base + 0] = static_cast<std::uint8_t>(f.code & 0xFFu);
        bytes[base + 1] = static_cast<std::uint8_t>((f.code >> 8) & 0xFFu);
        bytes[base + 2] = f.jt;
        bytes[base + 3] = f.jf;
        for (std::size_t byte = 0; byte < 4; ++byte) {
            bytes[base + 4 + byte] =
                static_cast<std::uint8_t>((f.k >> (8u * byte)) & 0xFFu);
        }
    }
    return bytes;
}

// Rigorous whitelist: arch == X86_64, nr < 0x40000000, then an explicit
// allow-list of read(0)/write(1)/close(3)/exit(60); everything else kills.
std::vector<SockFilter> buildGoodWhitelist() {
    return {
        ldAbs(kArchOffset),                                   // 0: A = arch
        jmpTo(kBPF_JEQ, kAuditArchX86_64, 1, 2, 9),          // 1: arch?
        ldAbs(kNrOffset),                                     // 2: A = nr
        jmpTo(kBPF_JGE, kX32SyscallBit, 3, 9, 4),            // 3: x32 bit?
        jmpTo(kBPF_JEQ, 0, 4, 8, 5),                         // 4: read
        jmpTo(kBPF_JEQ, 1, 5, 8, 6),                         // 5: write
        jmpTo(kBPF_JEQ, 3, 6, 8, 7),                         // 6: close
        jmpTo(kBPF_JEQ, 60, 7, 8, 9),                        // 7: exit
        retK(kSeccompRetAllow),                               // 8: ALLOW
        retK(kSeccompRetKillThread),                          // 9: KILL
    };
}

// Blacklist-style filter with no arch check at all: the six high-risk
// x86-64 numbers are killed, everything else is allowed by default.
std::vector<SockFilter> buildArchMissingBlacklist() {
    return {
        ldAbs(kNrOffset),                            // 0: A = nr
        jmpTo(kBPF_JEQ, 59, 1, 8, 2),                // 1: execve
        jmpTo(kBPF_JEQ, 101, 2, 8, 3),               // 2: ptrace
        jmpTo(kBPF_JEQ, 165, 3, 8, 4),               // 3: mount
        jmpTo(kBPF_JEQ, 304, 4, 8, 5),               // 4: open_by_handle_at
        jmpTo(kBPF_JEQ, 321, 5, 8, 6),               // 5: bpf
        jmpTo(kBPF_JEQ, 425, 6, 8, 7),               // 6: io_uring_setup
        retK(kSeccompRetAllow),                      // 7: default ALLOW
        retK(kSeccompRetKillThread),                 // 8: KILL
    };
}

// Arch check present, but the nr >= 0x40000000 x32 guard is missing.
std::vector<SockFilter> buildX32Missing() {
    return {
        ldAbs(kArchOffset),                             // 0
        jmpTo(kBPF_JEQ, kAuditArchX86_64, 1, 2, 10),    // 1: arch?
        ldAbs(kNrOffset),                               // 2
        jmpTo(kBPF_JEQ, 59, 3, 10, 4),                  // 3: execve
        jmpTo(kBPF_JEQ, 101, 4, 10, 5),                 // 4: ptrace
        jmpTo(kBPF_JEQ, 165, 5, 10, 6),                 // 5: mount
        jmpTo(kBPF_JEQ, 304, 6, 10, 7),                 // 6: open_by_handle_at
        jmpTo(kBPF_JEQ, 321, 7, 10, 8),                 // 7: bpf
        jmpTo(kBPF_JEQ, 425, 8, 10, 9),                 // 8: io_uring_setup
        retK(kSeccompRetAllow),                         // 9: default ALLOW
        retK(kSeccompRetKillThread),                    // 10: KILL
    };
}

// Structurally invalid: instruction 1 jumps forward past the array end.
std::vector<SockFilter> buildJumpOutOfBounds() {
    return {
        ldAbs(kNrOffset),                      // 0
        ins(static_cast<std::uint16_t>(kBPF_JMP | kBPF_JEQ | kBPF_K),
            20, 0, 0),                         // 1: target = 1+1+20 = 22
        retK(kSeccompRetAllow),                // 2
    };
}

// clone(56) policy that inspects only args[0] low 32 bits (offset 16) and
// never loads the high 32-bit word (offset 20).
std::vector<SockFilter> buildArgTruncationClone() {
    return {
        ldAbs(kArchOffset),                             // 0
        jmpTo(kBPF_JEQ, kAuditArchX86_64, 1, 2, 9),    // 1: arch?
        ldAbs(kNrOffset),                               // 2
        jmpTo(kBPF_JGE, kX32SyscallBit, 3, 9, 4),       // 3: x32 guard
        jmpTo(kBPF_JEQ, 56 /* clone */, 4, 5, 7),       // 4: clone?
        ldAbs(kArgsOffset),                             // 5: args[0] low32
        jmpTo(kBPF_JEQ, 0x00000011u /* SIGCHLD */, 6, 8, 9), // 6
        jmpTo(kBPF_JEQ, 0 /* read */, 7, 8, 9),         // 7: read
        retK(kSeccompRetAllow),                         // 8
        retK(kSeccompRetKillThread),                    // 9
    };
}

// Blacklist covering only execve/ptrace; bpf and friends fall through to ALLOW.
std::vector<SockFilter> buildPartialBlacklist() {
    return {
        ldAbs(kNrOffset),                     // 0
        jmpTo(kBPF_JEQ, 59, 1, 4, 2),         // 1: execve -> kill
        jmpTo(kBPF_JEQ, 101, 2, 4, 3),        // 2: ptrace -> kill
        retK(kSeccompRetAllow),               // 3: default ALLOW
        retK(kSeccompRetKillThread),          // 4
    };
}

// M[0] is written before it is read, so scratch initialization is satisfied.
std::vector<SockFilter> buildInitializedMemoryFilter() {
    return {
        ldImm(0x42u),                                                  // 0
        ins(kBPF_ST, 0, 0, 0),                                        // 1: M[0]=A
        ins(static_cast<std::uint16_t>(kBPF_LD | kBPF_W | kBPF_MEM),  // 2: A=M[0]
            0, 0, 0),
        jmpTo(kBPF_JEQ, 0x42u, 3, 4, 5),                              // 3
        retK(kSeccompRetAllow),                                       // 4
        retK(kSeccompRetKillThread),                                  // 5
    };
}

// Realistic mprotect(10) argument rule: mask args[2] (prot, offset 32) with
// 0x7 and require PROT_READ|WRITE|EXEC, then require the high 32-bit word
// (offset 36) to be zero. read(0) is also allowed. Both halves of the
// 64-bit argument register are examined, so no truncation warning is due.
std::vector<SockFilter> buildMaskedMprotectFilter() {
    return {
        ldAbs(kArchOffset),                                  // 0
        jmpTo(kBPF_JEQ, kAuditArchX86_64, 1, 2, 12),        // 1: arch?
        ldAbs(kNrOffset),                                    // 2
        jmpTo(kBPF_JGE, kX32SyscallBit, 3, 12, 4),          // 3: x32 guard
        jmpTo(kBPF_JEQ, 10 /* mprotect */, 4, 5, 10),       // 4: mprotect?
        ldAbs(kArgsOffset + 2u * 8u),                        // 5: args[2] low
        ins(static_cast<std::uint16_t>(kBPF_ALU | kBPF_AND | kBPF_K),
            0, 0, 0x00000007u),                              // 6: A &= 7
        jmpTo(kBPF_JEQ, 0x7u, 7, 8, 12),                    // 7: prot bits?
        ldAbs(kArgsOffset + 2u * 8u + 4u),                  // 8: args[2] high
        jmpTo(kBPF_JEQ, 0, 9, 11, 12),                      // 9: high == 0?
        jmpTo(kBPF_JEQ, 0 /* read */, 10, 11, 12),          // 10: read
        retK(kSeccompRetAllow),                             // 11: ALLOW
        retK(kSeccompRetKillThread),                        // 12: KILL
    };
}

// ---------------------------------------------------------------------------
// Test cases
// ---------------------------------------------------------------------------

void testRigorousWhitelistPasses() {
    const std::vector<SockFilter> program = buildGoodWhitelist();
    const Report report = verifyProgram(program);

    CHECK(report.parsed);
    CHECK_EQ(report.instructionCount, program.size());
    CHECK(report.structurallyValid);
    CHECK(report.analysisComplete);
    CHECK(!report.hasErrors());
    CHECK(report.accepted());
    CHECK(report.archX8664Enforced);
    CHECK(report.x32BitBlocked);
    CHECK(report.allowPathCount >= 4);
    CHECK(!report.hasCode(FindingCode::ArchCheckBypass));
    CHECK(!report.hasCode(FindingCode::X32BitBypass));
    CHECK(!report.hasCode(FindingCode::ForbiddenSyscallAllowed));
    CHECK(!report.hasCode(FindingCode::ArgHigh32Unchecked));

    // The same filter must verify when fed as raw little-endian bytes.
    const Report rawReport = verifyRawBytes(serializeRaw(program));
    CHECK(rawReport.accepted());
    CHECK(!rawReport.hasErrors());

    SeccompData allowed;
    allowed.setArch(kAuditArchX86_64);
    allowed.setNr(0); // read
    CHECK_EQ(runClassicBpf(program, allowed), kSeccompRetAllow);

    SeccompData wrongArch;
    wrongArch.setArch(kAuditArchI386);
    wrongArch.setNr(11); // i386 execve
    CHECK_EQ(runClassicBpf(program, wrongArch), kSeccompRetKillThread);

    SeccompData x32Execve;
    x32Execve.setArch(kAuditArchX86_64);
    x32Execve.setNr(kX32SyscallBit | 59u);
    CHECK_EQ(runClassicBpf(program, x32Execve), kSeccompRetKillThread);

    SeccompData execve;
    execve.setArch(kAuditArchX86_64);
    execve.setNr(59);
    CHECK_EQ(runClassicBpf(program, execve), kSeccompRetKillThread);
}

void testMissingArchInt80BypassDetected() {
    const std::vector<SockFilter> program = buildArchMissingBlacklist();
    const Report report = verifyProgram(program);

    // The filter is structurally legal; the defect is the missing arch guard.
    CHECK(report.structurallyValid);
    CHECK(report.analysisComplete);
    CHECK(!report.accepted());

    const Finding *archFinding = report.first(FindingCode::ArchCheckBypass);
    CHECK(archFinding != nullptr);
    if (archFinding != nullptr) {
        CHECK_EQ(archFinding->severity, Severity::Error);
        CHECK_EQ(archFinding->arch, kAuditArchI386);
        CHECK_EQ((archFinding->witness.returnValue &
                  kSeccompRetActionMask),
                 kSeccompRetAllow);
        CHECK_EQ(archFinding->witness.input.arch(), kAuditArchI386);
        CHECK(!archFinding->witness.path.empty());

        // The reported witness must reproduce ALLOW under the real interpreter.
        std::vector<std::size_t> trace;
        const std::uint32_t ret =
            runClassicBpf(program, archFinding->witness.input, &trace);
        CHECK_EQ(ret, kSeccompRetAllow);
        CHECK(!trace.empty());
    }

    // Canonical int $0x80 attack: AUDIT_ARCH_I386 + i386 execve (nr=11).
    SeccompData int80;
    int80.setArch(kAuditArchI386);
    int80.setNr(11);
    CHECK_EQ(runClassicBpf(program, int80), kSeccompRetAllow);

    // The x86-64 execve blacklist entry still works on the native ABI.
    SeccompData nativeExecve;
    nativeExecve.setArch(kAuditArchX86_64);
    nativeExecve.setNr(59);
    CHECK_EQ(runClassicBpf(program, nativeExecve),
             kSeccompRetKillThread);

    // Requirement (3) cross-check: the i386 execve probe is also reported as
    // a forbidden-syscall ALLOW path.
    bool sawI386Execve = false;
    for (const Finding *f : report.all(FindingCode::ForbiddenSyscallAllowed)) {
        if (f->syscallName == "execve" && f->arch == kAuditArchI386 &&
            f->nr == 11) {
            sawI386Execve = true;
        }
    }
    CHECK(sawI386Execve);
}

void testMissingX32BitDetected() {
    const std::vector<SockFilter> program = buildX32Missing();
    const Report report = verifyProgram(program);

    CHECK(report.structurallyValid);
    CHECK(!report.accepted());
    CHECK(!report.hasCode(FindingCode::ArchCheckBypass)); // arch guard ok

    const Finding *x32 = report.first(FindingCode::X32BitBypass);
    CHECK(x32 != nullptr);
    if (x32 != nullptr) {
        CHECK((x32->nr & kX32SyscallBit) != 0);
        CHECK_EQ((x32->witness.returnValue & kSeccompRetActionMask),
                 kSeccompRetAllow);
        std::vector<std::size_t> trace;
        CHECK_EQ(runClassicBpf(program, x32->witness.input, &trace),
                 kSeccompRetAllow);
    }

    // Concrete x32 execve (0x40000000 | 59) sails through the blacklist.
    SeccompData x32Execve;
    x32Execve.setArch(kAuditArchX86_64);
    x32Execve.setNr(kX32SyscallBit | 59u);
    CHECK_EQ(runClassicBpf(program, x32Execve), kSeccompRetAllow);

    // A native execve is still blocked.
    SeccompData nativeExecve;
    nativeExecve.setArch(kAuditArchX86_64);
    nativeExecve.setNr(59);
    CHECK_EQ(runClassicBpf(program, nativeExecve),
             kSeccompRetKillThread);
}

void testForwardJumpOutOfBoundsRejected() {
    const std::vector<SockFilter> program = buildJumpOutOfBounds();
    const Report report = verifyProgram(program);

    CHECK(!report.structurallyValid);
    CHECK(!report.accepted());
    const Finding *oob = report.first(FindingCode::JumpTargetOutOfBounds);
    CHECK(oob != nullptr);
    if (oob != nullptr) {
        CHECK_EQ(oob->instructionIndex, 1u);
        CHECK_EQ(oob->severity, Severity::Error);
    }

    // The same defect is detected when parsing raw 8-byte records.
    const Report rawReport = verifyRawBytes(serializeRaw(program));
    CHECK(!rawReport.structurallyValid);
    CHECK(rawReport.hasCode(FindingCode::JumpTargetOutOfBounds));

    // A blob whose length is not a multiple of 8 is a parse error.
    std::vector<std::uint8_t> truncated = serializeRaw({retK(kSeccompRetAllow)});
    truncated.push_back(0xABu);
    const Report truncReport = verifyRawBytes(truncated);
    CHECK(truncReport.hasCode(FindingCode::TrailingBytes));
    CHECK(!truncReport.accepted());

    // Empty input is rejected.
    const Report emptyReport = verifyRawBytes(nullptr, 0);
    CHECK(!emptyReport.accepted());
}

void testArgHigh32TruncationWarning() {
    const std::vector<SockFilter> program = buildArgTruncationClone();
    const Report report = verifyProgram(program);

    CHECK(report.structurallyValid);
    CHECK(report.analysisComplete);

    const Finding *warning = report.first(FindingCode::ArgHigh32Unchecked);
    CHECK(warning != nullptr);
    if (warning != nullptr) {
        CHECK_EQ(warning->severity, Severity::Warning);
        CHECK_EQ(warning->argIndex, 0);
        CHECK_EQ(warning->offset, kArgsOffset);
        CHECK_EQ((warning->witness.returnValue & kSeccompRetActionMask),
                 kSeccompRetAllow);
        // The witness explicitly sets the high 32 bits of args[0].
        CHECK_EQ(warning->witness.input.words[5], 1u);
        CHECK(warning->witness.input.arg(0) != 0x11u);
    }

    // Filter-level truncation: low word matches but high word is nonzero.
    SeccompData highSet;
    highSet.setArch(kAuditArchX86_64);
    highSet.setNr(56); // clone
    highSet.setArg(0, (std::uint64_t{1} << 32) | 0x11u);
    CHECK_EQ(runClassicBpf(program, highSet), kSeccompRetAllow);

    // A different low word is rejected as expected.
    SeccompData lowMismatch;
    lowMismatch.setArch(kAuditArchX86_64);
    lowMismatch.setNr(56);
    lowMismatch.setArg(0, 0x12u);
    CHECK_EQ(runClassicBpf(program, lowMismatch),
             kSeccompRetKillThread);

    // The rigorous filter never inspects args, so it must not warn.
    const Report good = verifyProgram(buildGoodWhitelist());
    CHECK(!good.hasCode(FindingCode::ArgHigh32Unchecked));
    CHECK(!good.hasWarning(FindingCode::ArgHigh32Unchecked));
}

void testMaskedArgumentCheckWithBothHalves() {
    const std::vector<SockFilter> program = buildMaskedMprotectFilter();
    const Report report = verifyProgram(program);

    CHECK(report.structurallyValid);
    CHECK(report.analysisComplete);
    CHECK(report.accepted());
    CHECK(!report.hasCode(FindingCode::ArgHigh32Unchecked));
    CHECK(!report.hasWarning(FindingCode::ArgHigh32Unchecked));
    CHECK(!report.hasErrors());

    SeccompData okProt;
    okProt.setArch(kAuditArchX86_64);
    okProt.setNr(10); // mprotect
    okProt.setArg(2, 0x7u); // prot = RWX, high half zero
    CHECK_EQ(runClassicBpf(program, okProt), kSeccompRetAllow);

    // Masked comparison accepts extra low bits that the mask removes.
    SeccompData maskedExtra;
    maskedExtra.setArch(kAuditArchX86_64);
    maskedExtra.setNr(10);
    maskedExtra.setArg(2, 0x00000107u); // low word & 0x7 == 7
    CHECK_EQ(runClassicBpf(program, maskedExtra), kSeccompRetAllow);

    // Non-matching protection bits are killed.
    SeccompData badProt;
    badProt.setArch(kAuditArchX86_64);
    badProt.setNr(10);
    badProt.setArg(2, 0x6u); // & 0x7 == 6
    CHECK_EQ(runClassicBpf(program, badProt), kSeccompRetKillThread);

    // The high 32 bits are actually checked: nonzero high half kills.
    SeccompData highSet;
    highSet.setArch(kAuditArchX86_64);
    highSet.setNr(10);
    highSet.setArg(2, (std::uint64_t{1} << 32) | 0x7u);
    CHECK_EQ(runClassicBpf(program, highSet), kSeccompRetKillThread);

    // The read rule still works.
    SeccompData read;
    read.setArch(kAuditArchX86_64);
    read.setNr(0);
    CHECK_EQ(runClassicBpf(program, read), kSeccompRetAllow);
}

void testAllHighRiskSyscallsReachableInPermissiveFilter() {
    const std::vector<SockFilter> permissive = {retK(kSeccompRetAllow)};
    const Report report = verifyProgram(permissive);

    CHECK(report.structurallyValid);
    CHECK(report.analysisComplete);
    CHECK(report.hasCode(FindingCode::ArchCheckBypass));
    CHECK(report.hasCode(FindingCode::X32BitBypass));

    int x8664ForbiddenFindings = 0;
    for (const Finding *f : report.all(FindingCode::ForbiddenSyscallAllowed)) {
        if (f->arch == kAuditArchX86_64) {
            ++x8664ForbiddenFindings;
            CHECK_EQ((f->witness.returnValue & kSeccompRetActionMask),
                     kSeccompRetAllow);
        }
    }
    CHECK(x8664ForbiddenFindings >=
          static_cast<int>(highRiskSyscalls().size()));

    for (const SyscallInfo &info : highRiskSyscalls()) {
        const Finding *match = nullptr;
        for (const Finding *f :
             report.all(FindingCode::ForbiddenSyscallAllowed)) {
            if (f->syscallName == info.name &&
                f->arch == kAuditArchX86_64 &&
                f->nr == info.x86_64Nr) {
                match = f;
                break;
            }
        }
        CHECK(match != nullptr);
    }
}

void testPartialBlacklistFlagsMissingBpf() {
    const std::vector<SockFilter> program = buildPartialBlacklist();
    const Report report = verifyProgram(program);
    CHECK(report.structurallyValid);

    bool bpfX8664Allowed = false;
    bool execveX8664Allowed = false;
    for (const Finding *f : report.all(FindingCode::ForbiddenSyscallAllowed)) {
        if (f->syscallName == "bpf" && f->arch == kAuditArchX86_64 &&
            f->nr == 321) {
            bpfX8664Allowed = true;
        }
        if (f->syscallName == "execve" && f->arch == kAuditArchX86_64 &&
            f->nr == 59) {
            execveX8664Allowed = true;
        }
    }
    CHECK(bpfX8664Allowed);
    CHECK(!execveX8664Allowed);

    SeccompData bpfCall;
    bpfCall.setArch(kAuditArchX86_64);
    bpfCall.setNr(321);
    CHECK_EQ(runClassicBpf(program, bpfCall), kSeccompRetAllow);

    SeccompData execveCall;
    execveCall.setArch(kAuditArchX86_64);
    execveCall.setNr(59);
    CHECK_EQ(runClassicBpf(program, execveCall),
             kSeccompRetKillThread);
}

void testStructuralEdgeCases() {
    // Illegal opcode class / RET return source.
    CHECK(verifyProgram({ins(0xFFFFu), retK(kSeccompRetAllow)})
              .hasCode(FindingCode::IllegalOpcode));
    CHECK(verifyProgram({ins(0x0Eu), retK(kSeccompRetAllow)})
              .hasCode(FindingCode::IllegalOpcode));

    // Unknown ALU operation nibble.
    CHECK(verifyProgram({ins(static_cast<std::uint16_t>(kBPF_ALU | 0xF0u)),
                         retK(kSeccompRetAllow)})
              .hasCode(FindingCode::IllegalOpcode));

    // Uninitialized M[0] read.
    const Report uninit =
        verifyProgram({ins(static_cast<std::uint16_t>(kBPF_LDX | kBPF_W |
                                                      kBPF_MEM),
                           0, 0, 0),
                       retK(kSeccompRetAllow)});
    CHECK(uninit.hasCode(FindingCode::ScratchReadUninitialized));
    CHECK(!uninit.structurallyValid);

    // M[0] written first: no scratch finding and concrete execution works.
    const std::vector<SockFilter> memoryOk = buildInitializedMemoryFilter();
    const Report memoryReport = verifyProgram(memoryOk);
    CHECK(memoryReport.structurallyValid);
    CHECK(!memoryReport.hasCode(FindingCode::ScratchReadUninitialized));
    SeccompData any;
    CHECK_EQ(runClassicBpf(memoryOk, any), kSeccompRetAllow);

    // ABS alignment / range rules.
    CHECK(verifyProgram({ldAbs(2), retK(kSeccompRetAllow)})
              .hasCode(FindingCode::AbsLoadMisaligned));
    CHECK(verifyProgram({ldAbs(64), retK(kSeccompRetAllow)})
              .hasCode(FindingCode::AbsLoadOutOfRange));
    const Report boundary =
        verifyProgram({ldAbs(kSeccompDataSize - 4), retK(kSeccompRetAllow)});
    CHECK(boundary.structurallyValid);
    CHECK(!boundary.hasCode(FindingCode::AbsLoadMisaligned));
    CHECK(!boundary.hasCode(FindingCode::AbsLoadOutOfRange));

    // A program that never reaches BPF_RET (falls off the end).
    const Report noRet = verifyProgram({ldImm(1)});
    CHECK(noRet.hasCode(FindingCode::PathDoesNotTerminate));
    CHECK(!noRet.structurallyValid);

    // Instruction count window.
    std::vector<SockFilter> tooMany;
    for (std::size_t i = 0; i < kMaxInstructions + 1; ++i) {
        tooMany.push_back(retK(kSeccompRetKillThread));
    }
    CHECK(verifyProgram(tooMany).hasCode(FindingCode::TooManyInstructions));
}

void testRawParseRoundTrip() {
    const std::vector<SockFilter> program = buildGoodWhitelist();
    const std::vector<std::uint8_t> bytes = serializeRaw(program);
    CHECK_EQ(bytes.size(), program.size() * kSockFilterSize);

    const ParseResult parsed = parseRawFilter(bytes);
    CHECK(parsed.parseFindings.empty());
    CHECK_EQ(parsed.instructions.size(), program.size());
    for (std::size_t i = 0; i < program.size(); ++i) {
        CHECK_EQ(parsed.instructions[i].code, program[i].code);
        CHECK_EQ(parsed.instructions[i].jt, program[i].jt);
        CHECK_EQ(parsed.instructions[i].jf, program[i].jf);
        CHECK_EQ(parsed.instructions[i].k, program[i].k);
    }

    // parseRawFilter(vector) convenience overload agrees.
    CHECK_EQ(parseRawFilter(bytes).instructions.size(), program.size());
}

struct TestCase {
    const char *name;
    void (*function)();
};

} // namespace

int main() {
    const TestCase cases[] = {
        {"rigorous whitelist filter is accepted", testRigorousWhitelistPasses},
        {"missing arch check: int0x80 i386 bypass is blocked by verifier",
         testMissingArchInt80BypassDetected},
        {"missing 0x40000000 x32 guard is detected", testMissingX32BitDetected},
        {"forward jump out of bounds is rejected (raw + structured)",
         testForwardJumpOutOfBoundsRejected},
        {"64-bit argument high-32 unchecked emits warning + witness",
         testArgHigh32TruncationWarning},
        {"masked mprotect arg check examining both halves is clean",
         testMaskedArgumentCheckWithBothHalves},
        {"all six high-risk syscalls reachable in permissive filter",
         testAllHighRiskSyscallsReachableInPermissiveFilter},
        {"partial blacklist: unlisted bpf is flagged",
         testPartialBlacklistFlagsMissingBpf},
        {"structural edge cases (opcodes, M[], ABS, RET, count)",
         testStructuralEdgeCases},
        {"raw 8-byte parse round-trip", testRawParseRoundTrip},
    };

    int failedCases = 0;
    for (const TestCase &tc : cases) {
        const int before = g_failureCount;
        std::printf("[ RUN  ] %s\n", tc.name);
        tc.function();
        if (g_failureCount > before) {
            std::printf("[ FAIL ] %s\n", tc.name);
            ++failedCases;
        } else {
            std::printf("[ PASS ] %s\n", tc.name);
        }
    }

    std::printf("\n%d checks, %d test case(s) failed\n", g_checkCount,
                failedCases);
    return failedCases == 0 ? 0 : 1;
}
