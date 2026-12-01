#include "bpf_internal.hpp"

#include <cstdio>
#include <set>
#include <utility>

namespace seccomp_verifier {

using namespace seccomp_verifier::internal;

namespace {

Finding makeFinding(FindingCode code, Severity severity, std::string message) {
    Finding finding;
    finding.code = code;
    finding.severity = severity;
    finding.codeName = findingCodeName(code);
    finding.message = std::move(message);
    return finding;
}

// Solve the leaf constraints extended with attack pins and then execute the
// real interpreter on the resulting concrete seccomp_data. Only a filter
// run that actually returns SECCOMP_RET_ALLOW produces a witness, so every
// reported bypass is empirically verified (no solver false positives).
bool buildVerifiedWitness(const std::vector<SockFilter> &program,
                          ExprArena &arena,
                          const std::vector<Constraint> &baseConstraints,
                          const std::vector<std::pair<std::uint32_t,
                                                      std::uint32_t>> &pins,
                          BypassWitness &witness) {
    std::vector<Constraint> query = baseConstraints;
    query.reserve(baseConstraints.size() + pins.size());
    for (const auto &[wordIndex, value] : pins) {
        const std::uint32_t wordId = arena.word(wordIndex);
        const std::uint32_t constId = arena.constant(value);
        query.push_back({wordId, RelOp::Eq, constId});
    }

    WordModel model{};
    if (!solveModel(arena, query, pins, model)) {
        return false;
    }

    SeccompData data;
    for (std::size_t i = 0; i < kSeccompDataWordCount; ++i) {
        data.words[i] = model[i];
    }

    std::vector<std::size_t> trace;
    const std::uint32_t ret = runClassicBpf(program, data, &trace);
    if ((ret & kSeccompRetActionMask) != kSeccompRetAllow) {
        return false;
    }

    witness.input = data;
    witness.returnValue = ret;
    witness.path = std::move(trace);
    return true;
}

struct ForbiddenProbe {
    std::string name;
    std::uint32_t x86_64Nr;
    std::uint32_t i386Nr;
};

std::vector<ForbiddenProbe> resolveForbidden(const VerifyOptions &options) {
    std::vector<ForbiddenProbe> probes;
    if (!options.forbiddenX8664.empty()) {
        for (std::uint32_t nr : options.forbiddenX8664) {
            std::string name = x86_64SyscallName(nr);
            std::uint32_t i386Nr = nr;
            for (const SyscallInfo &info : highRiskSyscalls()) {
                if (info.x86_64Nr == nr) {
                    name = info.name;
                    i386Nr = info.i386Nr;
                    break;
                }
            }
            if (name.empty()) {
                name = "syscall_" + std::to_string(nr);
            }
            probes.push_back({name, nr, i386Nr});
        }
    } else {
        for (const SyscallInfo &info : highRiskSyscalls()) {
            probes.push_back({info.name, info.x86_64Nr, info.i386Nr});
        }
    }
    return probes;
}

// Find a direct `seccomp_data word == constant` constraint on a leaf, used
// to correlate an argument defect with the syscall number guarded on path.
std::uint32_t leafNrConstraint(const ExprArena &arena,
                                const AllowLeaf &leaf) {
    for (const Constraint &c : leaf.constraints) {
        const ExprNode &lhs = arena.get(c.lhs);
        const ExprNode &rhs = arena.get(c.rhs);
        if (c.rel == RelOp::Eq && lhs.kind == ExprKind::Word &&
            lhs.lhs == kNrOffset / 4u && rhs.kind == ExprKind::Const) {
            return rhs.lhs;
        }
        if (c.rel == RelOp::Eq && rhs.kind == ExprKind::Word &&
            rhs.lhs == kNrOffset / 4u && lhs.kind == ExprKind::Const) {
            return lhs.lhs;
        }
    }
    return static_cast<std::uint32_t>(-1);
}

// Whether any BPF_ABS load touches the 4-byte half-word at `offset`.
bool halfWordTouched(const std::vector<SockFilter> &program,
                     std::uint32_t offset) {
    for (const SockFilter &ins : program) {
        if (bpfClass(ins.code) != kBPF_LD || bpfMode(ins.code) != kBPF_ABS) {
            continue;
        }
        const std::uint16_t width = bpfSize(ins.code);
        const std::uint32_t size =
            width == kBPF_W ? 4u : width == kBPF_H ? 2u : 1u;
        const std::uint64_t begin = ins.k;
        const std::uint64_t end = static_cast<std::uint64_t>(ins.k) + size;
        if (begin < static_cast<std::uint64_t>(offset + 4u) &&
            end > static_cast<std::uint64_t>(offset)) {
            return true;
        }
    }
    return false;
}

void runArchCheck(const std::vector<SockFilter> &program,
                  SymbolicResult &symbolic, Report &report) {
    for (const AllowLeaf &leaf : symbolic.leaves) {
        BypassWitness witness;
        if (!buildVerifiedWitness(program, symbolic.arena, leaf.constraints,
                                  {{kArchOffset / 4u, kAuditArchI386}},
                                  witness)) {
            continue;
        }
        Finding finding = makeFinding(
            FindingCode::ArchCheckBypass, Severity::Error,
            "a reachable path returns SECCOMP_RET_ALLOW with "
            "seccomp_data.arch == AUDIT_ARCH_I386 (0x40000003); the filter "
            "does not enforce arch == AUDIT_ARCH_X86_64 (0xc000003e) on "
            "every ALLOW path, so a 64-bit kernel process can switch to the "
            "32-bit int $0x80 ABI and use different syscall numbers");
        finding.arch = kAuditArchI386;
        finding.nr = witness.input.nr();
        finding.witness = std::move(witness);
        report.findings.push_back(std::move(finding));
        return; // one verified proof is sufficient for the gate decision
    }
}

void runX32Check(const std::vector<SockFilter> &program,
                 SymbolicResult &symbolic, const VerifyOptions &options,
                 Report &report) {
    const std::vector<ForbiddenProbe> probes = resolveForbidden(options);
    std::set<std::uint32_t> reportedNr;
    for (const ForbiddenProbe &probe : probes) {
        const std::uint32_t candidateNr = kX32SyscallBit | probe.x86_64Nr;
        if (reportedNr.insert(candidateNr).second == false) {
            continue;
        }
        for (const AllowLeaf &leaf : symbolic.leaves) {
            BypassWitness witness;
            if (!buildVerifiedWitness(
                    program, symbolic.arena, leaf.constraints,
                    {{kArchOffset / 4u, kAuditArchX86_64},
                     {kNrOffset / 4u, candidateNr}},
                    witness)) {
                continue;
            }
            Finding finding = makeFinding(
                FindingCode::X32BitBypass, Severity::Error,
                "a reachable ALLOW path accepts nr with __X32_SYSCALL_BIT "
                "set (nr >= 0x40000000): nr=0x" +
                    [&] { char buf[16]; std::snprintf(buf, sizeof(buf),
                                                      "%08x", candidateNr);
                          return std::string(buf); }() +
                    " (x32 variant of " + probe.name +
                    "); the filter neither rejects nr >= 0x40000000 nor "
                    "clears the bit before number comparison");
            finding.arch = kAuditArchX86_64;
            finding.nr = candidateNr;
            finding.syscallName = probe.name + " (x32)";
            finding.witness = std::move(witness);
            report.findings.push_back(std::move(finding));
            break;
        }
    }
    // The bare x32 bit itself (not aliasing a named syscall) is also a
    // valid probe for a missing range guard.
    const std::uint32_t bare = kX32SyscallBit;
    if (reportedNr.insert(bare).second) {
        for (const AllowLeaf &leaf : symbolic.leaves) {
            BypassWitness witness;
            if (!buildVerifiedWitness(
                    program, symbolic.arena, leaf.constraints,
                    {{kArchOffset / 4u, kAuditArchX86_64},
                     {kNrOffset / 4u, bare}},
                    witness)) {
                continue;
            }
            Finding finding = makeFinding(
                FindingCode::X32BitBypass, Severity::Error,
                "a reachable ALLOW path accepts nr=0x40000000 "
                "(__X32_SYSCALL_BIT); the nr >= 0x40000000 range guard is "
                "missing");
            finding.arch = kAuditArchX86_64;
            finding.nr = bare;
            finding.witness = std::move(witness);
            report.findings.push_back(std::move(finding));
            break;
        }
    }
}

void runForbiddenCheck(const std::vector<SockFilter> &program,
                       SymbolicResult &symbolic,
                       const VerifyOptions &options, Report &report) {
    const std::vector<ForbiddenProbe> probes = resolveForbidden(options);
    for (const ForbiddenProbe &probe : probes) {
        struct Probe {
            std::uint32_t arch;
            std::uint32_t nr;
            const char *abi;
        };
        const Probe attempts[] = {
            {kAuditArchX86_64, probe.x86_64Nr, "x86-64"},
            {kAuditArchI386, probe.i386Nr, "i386 int0x80"},
        };
        for (const Probe &attempt : attempts) {
            for (const AllowLeaf &leaf : symbolic.leaves) {
                BypassWitness witness;
                if (!buildVerifiedWitness(
                        program, symbolic.arena, leaf.constraints,
                        {{kArchOffset / 4u, attempt.arch},
                         {kNrOffset / 4u, attempt.nr}},
                        witness)) {
                    continue;
                }
                Finding finding = makeFinding(
                    FindingCode::ForbiddenSyscallAllowed, Severity::Error,
                    "policy-forbidden high-risk syscall '" + probe.name +
                        "' (ABI=" + attempt.abi + ", arch=0x" +
                        [&] { char buf[16]; std::snprintf(buf, sizeof(buf),
                                                          "%08x", attempt.arch);
                              return std::string(buf); }() + ", nr=" +
                        std::to_string(attempt.nr) +
                        ") has a reachable path to SECCOMP_RET_ALLOW under "
                        "some (arch, nr, args) combination");
                finding.syscallName = probe.name;
                finding.arch = attempt.arch;
                finding.nr = attempt.nr;
                finding.witness = std::move(witness);
                report.findings.push_back(std::move(finding));
                break;
            }
        }
    }
}

void runArgTruncationCheck(const std::vector<SockFilter> &program,
                           SymbolicResult &symbolic, Report &report) {
    for (int arg = 0; arg < static_cast<int>(kArgCount); ++arg) {
        const std::uint32_t lowOffset =
            kArgsOffset + static_cast<std::uint32_t>(2 * arg) * 4u;
        const std::uint32_t highOffset = lowOffset + 4u;
        const std::uint32_t lowWord = lowOffset / 4u;
        const std::uint32_t highWord = highOffset / 4u;

        const bool lowTouched = halfWordTouched(program, lowOffset);
        const bool highTouched = halfWordTouched(program, highOffset);
        if (!lowTouched || highTouched) {
            continue;
        }

        const AllowLeaf *matchingLeaf = nullptr;
        std::uint32_t correlatedNr = static_cast<std::uint32_t>(-1);
        for (const AllowLeaf &leaf : symbolic.leaves) {
            std::array<bool, kSeccompDataWordCount> used{};
            for (const Constraint &c : leaf.constraints) {
                collectReferencedWords(symbolic.arena, c.lhs, used);
                collectReferencedWords(symbolic.arena, c.rhs, used);
            }
            if (used[lowWord]) {
                matchingLeaf = &leaf;
                correlatedNr = leafNrConstraint(symbolic.arena, leaf);
                break;
            }
        }
        if (matchingLeaf == nullptr) {
            continue;
        }

        std::string context;
        const std::string syscall = x86_64SyscallName(correlatedNr);
        if (!syscall.empty()) {
            context = " on the path guarding syscall '" + syscall +
                      "' (x86-64 nr=" + std::to_string(correlatedNr) + ")";
        }

        Finding finding = makeFinding(
            FindingCode::ArgHigh32Unchecked, Severity::Warning,
            "64-bit argument args[" + std::to_string(arg) +
                "] at seccomp_data offset " + std::to_string(lowOffset) +
                " is validated only through its low 32-bit word; the high "
                "32-bit word at offset " + std::to_string(highOffset) +
                " is never loaded or constrained, so setting high bits can "
                "truncate/bypass the argument check" + context);
        finding.argIndex = arg;
        finding.offset = lowOffset;

        BypassWitness witness;
        if (buildVerifiedWitness(program, symbolic.arena,
                                 matchingLeaf->constraints,
                                 {{highWord, 0x00000001u}}, witness)) {
            finding.witness = std::move(witness);
        }
        report.findings.push_back(std::move(finding));
    }
}

} // namespace

Report verifyProgram(const std::vector<SockFilter> &program,
                     const VerifyOptions &options) {
    Report report;
    report.parsed = true;
    report.instructionCount = program.size();

    StructuralResult structure = validateStructure(program);
    report.findings.insert(report.findings.end(),
                            structure.findings.begin(),
                            structure.findings.end());

    bool structuralError = false;
    for (const Finding &f : structure.findings) {
        if (f.severity == Severity::Error) {
            structuralError = true;
            break;
        }
    }
    report.structurallyValid = !structuralError;
    if (structuralError) {
        report.analysisComplete = false;
        return report;
    }

    SymbolicResult symbolic = analyzeSymbolic(program, options);
    report.exploredStates = symbolic.exploredStates;
    report.allowPathCount = symbolic.leaves.size();
    report.analysisComplete = symbolic.complete;
    if (!symbolic.complete) {
        report.findings.push_back(makeFinding(
            FindingCode::AnalysisIncomplete, Severity::Error,
            "symbolic path analysis did not finish: " +
                symbolic.incompleteReason +
                "; the filter must be manually reviewed before admission"));
        return report;
    }

    if (options.enableArchCheck) {
        runArchCheck(program, symbolic, report);
    }
    if (options.enableX32Check) {
        runX32Check(program, symbolic, options, report);
    }
    if (options.enableForbiddenCheck) {
        runForbiddenCheck(program, symbolic, options, report);
    }
    if (options.enableArgTruncationCheck) {
        runArgTruncationCheck(program, symbolic, report);
    }

    report.archX8664Enforced = !report.hasCode(FindingCode::ArchCheckBypass);
    report.x32BitBlocked = !report.hasCode(FindingCode::X32BitBypass);
    return report;
}

Report verifyRawBytes(const std::uint8_t *data, std::size_t size,
                      const VerifyOptions &options) {
    ParseResult parsed = parseRawFilter(data, size);
    Report report = verifyProgram(parsed.instructions, options);
    report.findings.insert(report.findings.begin(),
                           parsed.parseFindings.begin(),
                           parsed.parseFindings.end());
    for (const Finding &f : parsed.parseFindings) {
        if (f.severity == Severity::Error) {
            report.structurallyValid = false;
            break;
        }
    }
    report.parsed = true;
    return report;
}

Report verifyRawBytes(const std::vector<std::uint8_t> &bytes,
                      const VerifyOptions &options) {
    return verifyRawBytes(bytes.empty() ? nullptr : bytes.data(), bytes.size(),
                           options);
}

} // namespace seccomp_verifier
