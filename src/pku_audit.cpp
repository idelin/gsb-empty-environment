#include "pku_audit/pku_audit.hpp"

#include <iomanip>
#include <limits>
#include <sstream>
#include <string>

namespace pku_audit {

const char* libraryVersion() noexcept { return "1.0.0"; }

int libraryVersionNumber() noexcept { return 10000; }

std::string PkruRegister::toString() const {
    std::ostringstream stream;
    stream << "PKRU(0x" << std::hex << std::setw(8) << std::setfill('0')
           << value_ << ")";
    return stream.str();
}

bool pageRangesOverlap(const VmaRegion& left,
                       const VmaRegion& right) noexcept {
    if (left.endAddress <= left.startAddress ||
        right.endAddress <= right.startAddress) {
        return false;
    }
    return left.startAddress < right.endAddress &&
           right.startAddress < left.endAddress;
}

AuditReport auditVmaTable(const std::vector<VmaRegion>& regions,
                          const VmaAuditPolicy& policy) {
    AuditReport report;

    if (regions.empty()) {
        report.add(Severity::kViolation, codes::kVmaEmpty,
                   "VMA table contains no regions");
        return report;
    }

    for (std::size_t i = 0; i < regions.size(); ++i) {
        const VmaRegion& region = regions[i];

        if (policy.rejectAddressWrap &&
            region.endAddress <= region.startAddress) {
            report.add(Severity::kViolation, codes::kVmaWrap,
                       "empty region or 64-bit address wraparound in VMA",
                       0U, i);
            continue;
        }

        if (region.startAddress >
            std::numeric_limits<std::uint64_t>::max() -
                (region.endAddress - region.startAddress)) {
            report.add(Severity::kViolation, codes::kVmaWrap,
                       "region span exceeds the 64-bit address space",
                       0U, i);
            continue;
        }

        if (policy.rejectUnalignedRegions &&
            (!isPageAligned(region.startAddress) ||
             !isPageAligned(region.endAddress))) {
            report.add(Severity::kViolation, codes::kVmaAlign,
                       "VMA boundaries must be 4 KiB page aligned",
                       0U, i);
        }

        if (region.pkey >= 0 && !pkeyInRange(region.pkey)) {
            report.add(Severity::kViolation, codes::kVmaPkeyRange,
                       "pkey is outside the 0..15 hardware range",
                       0U, i);
        }

        if (region.isSensitive()) {
            if (region.pkey < 0) {
                report.add(Severity::kViolation,
                           codes::kVmaSensitiveNoPkey,
                           "sensitive region has no dedicated pkey",
                           0U, i);
            } else if (policy.requireSensitiveNonZeroPkey &&
                       region.pkey == 0) {
                report.add(Severity::kViolation,
                           codes::kVmaSensitivePkey0,
                           "sensitive region is bound to default pkey 0",
                           0U, i);
            }
        }
    }

    for (std::size_t i = 0; i < regions.size(); ++i) {
        const VmaRegion& region = regions[i];
        if (region.endAddress <= region.startAddress) {
            continue;
        }

        if (region.isSensitive()) {
            for (std::size_t j = 0; j < regions.size(); ++j) {
                if (i == j) {
                    continue;
                }
                const VmaRegion& other = regions[j];
                if (other.endAddress <= other.startAddress) {
                    continue;
                }

                if (policy.rejectSharedPages &&
                    other.isUntrusted() &&
                    pageRangesOverlap(region, other)) {
                    report.add(Severity::kViolation, codes::kVmaPageShare,
                               "sensitive page shares a 4 KiB page with an "
                               "untrusted code/stack VMA",
                               0U, i);
                }

                if (policy.rejectSharedPkey &&
                    other.isUntrusted() && region.pkey > 0 &&
                    region.pkey == other.pkey) {
                    report.add(Severity::kViolation, codes::kVmaPkeyShare,
                               "sensitive region and untrusted region use "
                               "the same dedicated pkey",
                               0U, i);
                }
            }
        }

        if (!region.isSensitive() && region.pkey == 0) {
            report.add(Severity::kInfo, "VMA-DEFAULT-KEY",
                       "non-sensitive region uses default pkey 0",
                       0U, i);
        }
    }

    return report;
}

AuditReport auditExecutableSegment(const ExecutableSegment& segment) {
    AuditReport report;
    if (segment.data == nullptr || segment.size == 0U) {
        report.add(Severity::kViolation, "SCAN-EMPTY",
                   "executable segment is empty");
        return report;
    }

    const std::vector<CodeMatch> matches =
        scanExecutableBytes(segment.data, segment.size);

    for (const CodeMatch& match : matches) {
        switch (match.kind) {
            case CodeMatchKind::kWrPkru:
                if (segment.trust == SegmentTrust::kUntrusted) {
                    report.add(Severity::kViolation, codes::kScanWrPkru,
                               "WRPKRU byte sequence present in untrusted "
                               "executable segment",
                               match.offset);
                } else {
                    report.add(Severity::kInfo, codes::kScanWrPkru,
                               "WRPKRU located in trusted trampoline",
                               match.offset);
                }
                break;

            case CodeMatchKind::kRdPkru:
                if (segment.trust == SegmentTrust::kUntrusted) {
                    report.add(Severity::kViolation, codes::kScanRdPkru,
                               "RDPKRU byte sequence present in untrusted "
                               "executable segment",
                               match.offset);
                } else {
                    report.add(Severity::kInfo, codes::kScanRdPkru,
                               "RDPKRU located in trusted trampoline",
                               match.offset);
                }
                break;

            case CodeMatchKind::kXrstor:
                report.add(Severity::kViolation, codes::kScanXrstor,
                           match.registerForm
                               ? "0F AE /5 register-form byte sequence "
                                 "(invalid XRSTOR) flagged fail-closed"
                               : "XRSTOR may implicitly reload PKRU from "
                                 "the xsave state component",
                           match.offset);
                break;

            case CodeMatchKind::kXrstors:
                report.add(Severity::kViolation, codes::kScanXrstors,
                           match.registerForm
                               ? "0F 01 /3 register-form byte sequence "
                                 "(invalid XRSTORS) flagged fail-closed"
                               : "XRSTORS may implicitly reload PKRU from "
                                 "the xsave state component",
                           match.offset);
                break;
        }
    }

    return report;
}

AuditReport auditTransition(const DomainTransition& transition,
                            const StateMachinePolicy& policy) {
    AuditReport report;

    for (std::size_t i = 0; i < policy.protectedPkeyCount; ++i) {
        const int pkey = policy.protectedPkeys[i];
        if (pkey == 0) {
            report.add(Severity::kViolation, codes::kSmProtectedPkey0,
                       "pkey 0 cannot be a dedicated protected key",
                       0U, i);
            continue;
        }
        if (!pkeyInRange(pkey)) {
            report.add(Severity::kViolation, codes::kSmProtectedPkey0,
                       "protected pkey is outside 0..15",
                       0U, i);
            continue;
        }

        if (transition.to != Domain::kUntrusted) {
            continue;
        }

        const unsigned key = static_cast<unsigned>(pkey);
        if (!transition.pkruAfter.accessDisabled(key)) {
            report.add(Severity::kViolation, codes::kSmAdMiss,
                       "entry into untrusted domain leaves AD=0, "
                       "exposing key material reads",
                       0U, transition.sequenceIndex);
        }
        if (!transition.pkruAfter.writeDisabled(key)) {
            report.add(Severity::kViolation, codes::kSmWdMiss,
                       "entry into untrusted domain leaves WD=0, "
                       "exposing key material writes",
                       0U, transition.sequenceIndex);
        }
    }

    return report;
}

AuditReport auditThreadStart(const ThreadStartInfo& info,
                             const StateMachinePolicy& policy) {
    AuditReport report;

    for (std::size_t i = 0; i < policy.protectedPkeyCount; ++i) {
        const int pkey = policy.protectedPkeys[i];
        if (pkey <= 0 || !pkeyInRange(pkey)) {
            report.add(Severity::kViolation, codes::kSmProtectedPkey0,
                       "invalid dedicated protected pkey",
                       0U, i);
            continue;
        }

        const unsigned key = static_cast<unsigned>(pkey);
        if (!info.childInitialPkru.accessDisabled(key)) {
            report.add(Severity::kViolation, codes::kSmChildAdMiss,
                       "new thread starts with AD=0 on a protected pkey",
                       0U, info.threadIndex);
        }
        if (info.parentPkru.writable(key) &&
            info.childInitialPkru.writable(key)) {
            report.add(Severity::kViolation, codes::kSmChildWriteLeak,
                       "new thread inherits parent-domain write permission "
                       "on a protected pkey",
                       0U, info.threadIndex);
        } else if (!info.childInitialPkru.writeDisabled(key)) {
            report.add(Severity::kViolation, codes::kSmChildWriteLeak,
                       "new thread starts with WD=0 on a protected pkey",
                       0U, info.threadIndex);
        }
    }

    return report;
}

AuditReport auditSignalAltStack(const SignalAltStackInfo& info,
                                const StateMachinePolicy& policy) {
    AuditReport report;

    if (info.altStackEnd <= info.altStackStart) {
        report.add(Severity::kWarning, "SM-SIG-STACK-RANGE",
                   "sigaltstack range is empty or wraps around",
                   0U, info.handlerIndex);
    }

    for (std::size_t i = 0; i < policy.protectedPkeyCount; ++i) {
        const int pkey = policy.protectedPkeys[i];
        if (pkey <= 0 || !pkeyInRange(pkey)) {
            report.add(Severity::kViolation, codes::kSmProtectedPkey0,
                       "invalid dedicated protected pkey",
                       0U, i);
            continue;
        }

        const unsigned key = static_cast<unsigned>(pkey);
        if (!info.signalPkru.accessDisabled(key)) {
            report.add(Severity::kViolation, codes::kSmSigAdMiss,
                       "signal handler runs with AD=0 on a protected pkey",
                       0U, info.handlerIndex);
        }
        if (!info.signalPkru.writeDisabled(key)) {
            report.add(Severity::kViolation, codes::kSmSigWriteLeak,
                       "sigaltstack PKRU leaks write permission on a "
                       "protected pkey",
                       0U, info.handlerIndex);
        }
    }

    return report;
}

AuditReport auditStateMachine(const StateMachineInput& input,
                              const StateMachinePolicy& policy) {
    AuditReport report;

    for (const DomainTransition& transition : input.transitions) {
        report.append(auditTransition(transition, policy));
    }
    if (policy.enforceThreadStart) {
        for (const ThreadStartInfo& thread : input.threads) {
            report.append(auditThreadStart(thread, policy));
        }
    }
    if (policy.enforceSignalStack) {
        for (const SignalAltStackInfo& handler : input.signalHandlers) {
            report.append(auditSignalAltStack(handler, policy));
        }
    }

    return report;
}

}  // namespace pku_audit
