#include "bpf_internal.hpp"

#include <cstdio>
#include <set>

namespace seccomp_verifier::internal {

namespace {

Finding structuralFinding(FindingCode code, Severity severity,
                          std::size_t index, const std::string &message,
                          std::uint32_t offset = 0) {
    Finding finding;
    finding.code = code;
    finding.severity = severity;
    finding.codeName = findingCodeName(code);
    finding.message = message;
    finding.instructionIndex = index;
    finding.offset = offset;
    return finding;
}

std::string hex4(std::uint16_t value) {
    char buffer[8];
    std::snprintf(buffer, sizeof(buffer), "0x%04x",
                  static_cast<unsigned>(value));
    return std::string(buffer);
}

// Target index for a conditional jump at `pc` with the given offset.
std::size_t conditionalTarget(std::size_t pc, std::uint8_t offset) {
    return pc + 1u + static_cast<std::size_t>(offset);
}

// Target index for BPF_JA whose offset lives in k (32-bit).
std::uint64_t jaTarget(std::size_t pc, std::uint32_t offset) {
    return static_cast<std::uint64_t>(pc) + 1u +
           static_cast<std::uint64_t>(offset);
}

} // namespace

std::vector<std::vector<std::size_t>>
buildControlFlowGraph(const std::vector<SockFilter> &program) {
    const std::size_t n = program.size();
    std::vector<std::vector<std::size_t>> cfg(n);
    for (std::size_t i = 0; i < n; ++i) {
        const SockFilter &ins = program[i];
        const std::uint16_t code = ins.code;
        if (bpfClass(code) == kBPF_RET) {
            continue;
        }
        if (bpfClass(code) == kBPF_JMP && bpfOp(code) == kBPF_JA) {
            const std::uint64_t target = jaTarget(i, ins.k);
            if (target < n) {
                cfg[i].push_back(static_cast<std::size_t>(target));
            }
            continue;
        }
        if (bpfClass(code) == kBPF_JMP) {
            const std::size_t trueTarget = conditionalTarget(i, ins.jt);
            const std::size_t falseTarget = conditionalTarget(i, ins.jf);
            if (trueTarget < n) {
                cfg[i].push_back(trueTarget);
            }
            if (falseTarget < n) {
                cfg[i].push_back(falseTarget);
            }
            continue;
        }
        if (i + 1 < n) {
            cfg[i].push_back(i + 1);
        }
    }
    return cfg;
}

StructuralResult validateStructure(const std::vector<SockFilter> &program) {
    StructuralResult result;
    std::vector<Finding> &findings = result.findings;
    const std::size_t n = program.size();

    if (n == 0) {
        findings.push_back(structuralFinding(
            FindingCode::EmptyProgram, Severity::Error,
            static_cast<std::size_t>(-1),
            "BPF program contains zero instructions; the valid range is "
            "[1, 4096]"));
        return result;
    }
    if (n > kMaxInstructions) {
        findings.push_back(structuralFinding(
            FindingCode::TooManyInstructions, Severity::Error,
            static_cast<std::size_t>(-1),
            "BPF program has " + std::to_string(n) +
                " instructions; the maximum is 4096"));
    }

    // ---- Per-instruction opcode / operand checks --------------------------
    for (std::size_t i = 0; i < n; ++i) {
        const SockFilter &ins = program[i];
        const std::uint16_t code = ins.code;

        if (!isLegalOpcode(code)) {
            findings.push_back(structuralFinding(
                FindingCode::IllegalOpcode, Severity::Error, i,
                "illegal or unsupported cBPF opcode " + hex4(code) +
                    " at instruction " + std::to_string(i)));
            continue;
        }

        const std::uint16_t cls = bpfClass(code);

        // Scratch register M[0..15] index validity.
        const bool scratchIndexUsed =
            (cls == kBPF_ST || cls == kBPF_STX ||
             (cls == kBPF_LD && bpfMode(code) == kBPF_MEM) ||
             (cls == kBPF_LDX && bpfMode(code) == kBPF_MEM));
        if (scratchIndexUsed && ins.k >= kScratchWords) {
            findings.push_back(structuralFinding(
                FindingCode::InvalidScratchIndex, Severity::Error, i,
                "scratch memory index M[" + std::to_string(ins.k) +
                    "] out of range (M[0..15]) at instruction " +
                    std::to_string(i)));
        }

        // seccomp_data absolute loads: alignment + bounds against 64 bytes.
        if (cls == kBPF_LD && bpfMode(code) == kBPF_ABS) {
            const std::uint16_t width = bpfSize(code);
            const std::uint64_t accessSize =
                width == kBPF_W ? 4u : width == kBPF_H ? 2u : 1u;
            const std::uint32_t alignment =
                width == kBPF_W ? 4u : width == kBPF_H ? 2u : 1u;
            if ((ins.k % alignment) != 0) {
                findings.push_back(structuralFinding(
                    FindingCode::AbsLoadMisaligned, Severity::Error, i,
                    "BPF_ABS load at seccomp_data offset " +
                        std::to_string(ins.k) + " is not " +
                        std::to_string(alignment) +
                        "-byte aligned (instruction " + std::to_string(i) +
                        ")",
                    ins.k));
            }
            const std::uint64_t end =
                static_cast<std::uint64_t>(ins.k) + accessSize;
            if (end > kSeccompDataSize) {
                findings.push_back(structuralFinding(
                    FindingCode::AbsLoadOutOfRange, Severity::Error, i,
                    "BPF_ABS load at seccomp_data offset " +
                        std::to_string(ins.k) + " with width " +
                        std::to_string(accessSize) +
                        " reads past sizeof(struct seccomp_data)=" +
                        std::to_string(kSeccompDataSize) +
                        " (instruction " + std::to_string(i) + ")",
                    ins.k));
            }
        }

        // Jump structure: forward-only targets inside the array.
        if (cls == kBPF_JMP) {
            const std::uint16_t op = bpfOp(code);
            if (op == kBPF_JA) {
                if (ins.jt != 0 || ins.jf != 0) {
                    findings.push_back(structuralFinding(
                        FindingCode::JumpJaInvalid, Severity::Error, i,
                        "BPF_JA at instruction " + std::to_string(i) +
                            " must use its k offset and leave jt/jf zero"));
                }
                const std::uint64_t target = jaTarget(i, ins.k);
                if (target >= n) {
                    findings.push_back(structuralFinding(
                        FindingCode::JumpTargetOutOfBounds, Severity::Error, i,
                        "BPF_JA forward target " + std::to_string(target) +
                            " (pc=" + std::to_string(i) + ", k=" +
                            std::to_string(ins.k) +
                            ") is outside the instruction array [0," +
                            std::to_string(n - 1) + "]"));
                }
            } else {
                const std::size_t trueTarget = conditionalTarget(i, ins.jt);
                const std::size_t falseTarget = conditionalTarget(i, ins.jf);
                // jt/jf are unsigned u8 offsets, so every encoded jump is
                // inherently forward (target = pc + 1 + offset > pc).
                if (trueTarget >= n) {
                    findings.push_back(structuralFinding(
                        FindingCode::JumpTargetOutOfBounds, Severity::Error, i,
                        "conditional jump at instruction " + std::to_string(i) +
                            " has true target " + std::to_string(trueTarget) +
                            " (jt=" + std::to_string(static_cast<unsigned>(ins.jt)) +
                            ") outside array bounds [0," +
                            std::to_string(n - 1) + "]"));
                }
                if (falseTarget >= n) {
                    findings.push_back(structuralFinding(
                        FindingCode::JumpTargetOutOfBounds, Severity::Error, i,
                        "conditional jump at instruction " + std::to_string(i) +
                            " has false target " + std::to_string(falseTarget) +
                            " (jf=" + std::to_string(static_cast<unsigned>(ins.jf)) +
                            ") outside array bounds [0," +
                            std::to_string(n - 1) + "]"));
                }
            }
        }
    }

    const std::vector<std::vector<std::size_t>> cfg =
        buildControlFlowGraph(program);

    // ---- Reachability from instruction 0 ----------------------------------
    std::vector<bool> reachable(n, false);
    {
        std::vector<std::size_t> stack;
        stack.push_back(0);
        while (!stack.empty()) {
            const std::size_t pc = stack.back();
            stack.pop_back();
            if (reachable[pc]) {
                continue;
            }
            reachable[pc] = true;
            for (std::size_t succ : cfg[pc]) {
                if (!reachable[succ]) {
                    stack.push_back(succ);
                }
            }
        }
    }

    // ---- Every reachable path must end in BPF_RET -------------------------
    // Edges only go forward, so a descending backward DP is exact.
    std::vector<bool> terminatesWithRet(n, false);
    for (std::size_t i = n; i-- > 0;) {
        if (bpfClass(program[i].code) == kBPF_RET) {
            terminatesWithRet[i] = true;
            continue;
        }
        bool ok = true;
        if (cfg[i].empty()) {
            ok = false; // fall-off the end or an out-of-range edge
            if (reachable[i] &&
                bpfClass(program[i].code) != kBPF_JMP) {
                findings.push_back(structuralFinding(
                    FindingCode::PathDoesNotTerminate, Severity::Error, i,
                    "reachable instruction " + std::to_string(i) +
                        " is not BPF_RET and execution falls off the end of "
                        "the program without a terminating return"));
            }
        } else {
            for (std::size_t succ : cfg[i]) {
                if (!terminatesWithRet[succ]) {
                    ok = false;
                    break;
                }
            }
        }
        terminatesWithRet[i] = ok;
    }
    if (reachable[0] && !terminatesWithRet[0]) {
        // The per-node findings above pinpoint concrete fall-off sites; this
        // global entry-level finding guarantees the property is reported.
        bool alreadyReported = false;
        for (const Finding &f : findings) {
            if (f.code == FindingCode::PathDoesNotTerminate) {
                alreadyReported = true;
                break;
            }
        }
        if (!alreadyReported) {
            findings.push_back(structuralFinding(
                FindingCode::PathDoesNotTerminate, Severity::Error, 0,
                "not all reachable paths from instruction 0 terminate with "
                "BPF_RET"));
        }
    }

    // ---- Definite initialization of scratch M[0..15] ----------------------
    // Forward may/must dataflow over the forward-only CFG. A read of M[k]
    // is rejected unless every path reaching the read has executed a write
    // to M[k].
    std::vector<std::vector<std::size_t>> predecessors(n);
    for (std::size_t i = 0; i < n; ++i) {
        for (std::size_t succ : cfg[i]) {
            predecessors[succ].push_back(i);
        }
    }

    std::array<std::uint32_t, kScratchWords> writeBit{};
    for (std::uint32_t k = 0; k < kScratchWords; ++k) {
        writeBit[k] = static_cast<std::uint32_t>(1u << k);
    }

    std::vector<std::uint32_t> mustIn(n, 0);
    std::vector<std::uint32_t> mayIn(n, 0);
    std::vector<std::uint32_t> outMust(n, 0);
    std::vector<std::uint32_t> outMay(n, 0);

    for (std::size_t i = 0; i < n; ++i) {
        if (!reachable[i]) {
            continue;
        }
        if (i == 0 || predecessors[i].empty()) {
            mustIn[i] = 0;
            mayIn[i] = 0;
        } else {
            std::uint32_t must = 0xFFFFFFFFu;
            std::uint32_t may = 0;
            for (std::size_t pred : predecessors[i]) {
                must &= outMust[pred];
                may |= outMay[pred];
            }
            mustIn[i] = must;
            mayIn[i] = may;
        }

        const SockFilter &ins = program[i];
        const std::uint16_t cls = bpfClass(ins.code);
        const bool isMemRead =
            (cls == kBPF_LD && bpfMode(ins.code) == kBPF_MEM) ||
            (cls == kBPF_LDX && bpfMode(ins.code) == kBPF_MEM);
        if (isMemRead && ins.k < kScratchWords) {
            const std::uint32_t bit = writeBit[ins.k];
            if ((mustIn[i] & bit) == 0) {
                findings.push_back(structuralFinding(
                    FindingCode::ScratchReadUninitialized, Severity::Error, i,
                    "read of uninitialized scratch register M[" +
                        std::to_string(ins.k) + "] at instruction " +
                        std::to_string(i) +
                        ": no guaranteed preceding BPF_ST/BPF_STX write on "
                        "all reachable paths"));
            }
        }

        std::uint32_t written = 0;
        if ((cls == kBPF_ST || cls == kBPF_STX) && ins.k < kScratchWords) {
            written = writeBit[ins.k];
        }
        outMust[i] = mustIn[i] | written;
        outMay[i] = mayIn[i] | written;
    }

    return result;
}

} // namespace seccomp_verifier::internal
