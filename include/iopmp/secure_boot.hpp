#pragma once

#include <sstream>
#include <string>
#include <vector>

#include "iopmp.hpp"
#include "policy.hpp"

namespace iopmp {

enum class VerificationIssue : std::uint8_t {
    GeometryMismatch,
    DomainCountMismatch,
    EntryCountMismatch,
    SourceCountMismatch,
    InvalidRule,
    PriorityConflict,
    UnmappedSource,
    DomainNotLocked,
    EntryNotLocked,
    SourceNotLocked,
    SrcmdNotLocked,
    UnmatchedProgramming,
};

const char* toString(VerificationIssue issue);

struct VerificationFinding {
    VerificationIssue issue;
    std::string detail;
};

struct VerifyReport {
    bool passed = false;
    std::vector<VerificationFinding> findings;

    std::string summarize() const;
};

// Secure-boot integration point. It programs a declarative policy into an
// Iopmp, locks every entry / domain / SRCMD slot, then refuses to admit any
// bus initiator until priority ordering and lock immutability are verified.
class SecureBootService {
public:
    explicit SecureBootService(Iopmp& controller) : iopmp_(controller) {}

    bool verified() const { return verified_; }

    // Program the policy and arm the lock state. Any failure aborts without
    // claiming verification; callers may inspect the returned status.
    Status programPolicy(const IopmpPolicy& policy);

    // Re-check an already programmed, locked controller against the intended
    // policy. Safe to call after reset / reboot re-initialization.
    VerifyReport verifyPolicy(const IopmpPolicy& expected) const;

    // One-shot helper: program, lock, verify. Returns the verification report;
    // on success the service enters the verified state.
    VerifyReport bootstrap(const IopmpPolicy& policy);

    // Device admission gate. Only admitted when verification passed, the RRID
    // is mapped to a locked domain, and the probe transaction is authorized.
    struct Admission {
        bool admitted = false;
        Status reason = Status::NotVerified;
        Decision decision{};
    };
    Admission admitSource(Rrid rrid, Pa probeAddress,
                          AccessType probeAccess) const;

    void resetVerification() { verified_ = false; }

private:
    VerifyReport collectFindings(const IopmpPolicy& expected) const;

    Iopmp& iopmp_;
    bool verified_ = false;
};

inline const char* toString(VerificationIssue issue) {
    switch (issue) {
        case VerificationIssue::GeometryMismatch: return "GeometryMismatch";
        case VerificationIssue::DomainCountMismatch: return "DomainCountMismatch";
        case VerificationIssue::EntryCountMismatch: return "EntryCountMismatch";
        case VerificationIssue::SourceCountMismatch: return "SourceCountMismatch";
        case VerificationIssue::InvalidRule: return "InvalidRule";
        case VerificationIssue::PriorityConflict: return "PriorityConflict";
        case VerificationIssue::UnmappedSource: return "UnmappedSource";
        case VerificationIssue::DomainNotLocked: return "DomainNotLocked";
        case VerificationIssue::EntryNotLocked: return "EntryNotLocked";
        case VerificationIssue::SourceNotLocked: return "SourceNotLocked";
        case VerificationIssue::SrcmdNotLocked: return "SrcmdNotLocked";
        case VerificationIssue::UnmatchedProgramming:
            return "UnmatchedProgramming";
    }
    return "Unknown";
}

inline std::string VerifyReport::summarize() const {
    std::ostringstream out;
    out << (passed ? "PASS" : "FAIL") << " (" << findings.size()
        << " finding(s))";
    for (const VerificationFinding& finding : findings) {
        out << "\n  - " << toString(finding.issue) << ": " << finding.detail;
    }
    return out.str();
}

inline Status SecureBootService::programPolicy(const IopmpPolicy& policy) {
    verified_ = false;
    iopmp_.reset();

    const AddressGeometry& liveGeom = iopmp_.geometry();
    if (liveGeom.addrBits != policy.geometry.addrBits ||
        liveGeom.granuleShift != policy.geometry.granuleShift ||
        iopmp_.domainCount() != policy.domains.size() ||
        iopmp_.sourceCount() != policy.sources.size() ||
        policy.domains.empty() ||
        policy.domains[0].rules.size() != iopmp_.entriesPerDomain()) {
        return Status::UnsupportedGeometry;
    }

    for (DomainId dom = 0; dom < policy.domains.size(); ++dom) {
        const DomainPolicy& domainPolicy = policy.domains[dom];
        if (domainPolicy.rules.size() != iopmp_.entriesPerDomain()) {
            return Status::InvalidArgument;
        }
        Pa previousTorBase = 0;
        for (EntryIndex index = 0; index < domainPolicy.rules.size();
             ++index) {
            const EntryRule& rule = domainPolicy.rules[index];
            auto config =
                encodeRule(rule, iopmp_.geometry(), previousTorBase);
            if (!config) {
                return config.status();
            }
            if (rule.mode == AddressMode::Tor) {
                previousTorBase = rule.top;
            }
            Status status = iopmp_.programEntry(dom, index, config.value());
            if (status != Status::Ok) {
                return status;
            }
            status = iopmp_.lockEntry(dom, index);
            if (status != Status::Ok) {
                return status;
            }
        }
        Status status = iopmp_.lockDomain(dom);
        if (status != Status::Ok) {
            return status;
        }
    }

    for (const SourceMapping& mapping : policy.sources) {
        Status status = iopmp_.mapSource(mapping.rrid, mapping.domain);
        if (status != Status::Ok) {
            return status;
        }
        status = iopmp_.lockSource(mapping.rrid);
        if (status != Status::Ok) {
            return status;
        }
    }
    iopmp_.srcmd().lockAll();
    return Status::Ok;
}

inline VerifyReport SecureBootService::collectFindings(
    const IopmpPolicy& expected) const {
    VerifyReport report;

    const auto fail = [&report](VerificationIssue issue,
                                const std::string& detail) {
        report.findings.push_back(VerificationFinding{issue, detail});
    };

    const AddressGeometry& geom = iopmp_.geometry();
    if (geom.addrBits != expected.geometry.addrBits ||
        geom.granuleShift != expected.geometry.granuleShift) {
        fail(VerificationIssue::GeometryMismatch, "address geometry differs");
    }
    if (iopmp_.domainCount() != expected.domains.size()) {
        fail(VerificationIssue::DomainCountMismatch, "domain table size");
        report.passed = false;
        return report;
    }

    for (DomainId dom = 0; dom < expected.domains.size(); ++dom) {
        const MemoryDomain& domain = iopmp_.domain(dom);
        const DomainPolicy& wanted = expected.domains[dom];

        if (domain.entryCount() != wanted.rules.size()) {
            fail(VerificationIssue::EntryCountMismatch,
                 "domain " + std::to_string(dom));
            continue;
        }
        if (!domain.locked()) {
            fail(VerificationIssue::DomainNotLocked,
                 "domain " + std::to_string(dom));
        }

        Pa previousTorBase = 0;
        for (EntryIndex index = 0; index < wanted.rules.size(); ++index) {
            const IopmpEntry& live = domain.entry(index);
            const EntryRule& rule = wanted.rules[index];
            auto wantedConfig = encodeRule(rule, geom, previousTorBase);
            if (!wantedConfig) {
                fail(VerificationIssue::InvalidRule,
                     "domain " + std::to_string(dom) + " entry " +
                         std::to_string(index) + " -> " +
                         toString(wantedConfig.status()));
                continue;
            }
            if (rule.mode == AddressMode::Tor) {
                previousTorBase = rule.top;
            }
            const EntryConfig& goal = wantedConfig.value();
            if (!live.locked()) {
                fail(VerificationIssue::EntryNotLocked,
                     "domain " + std::to_string(dom) + " entry " +
                         std::to_string(index));
            }
            if (live.mode() != goal.mode ||
                live.addressReg() != goal.addressReg ||
                live.readable() != goal.readable ||
                live.writable() != goal.writable) {
                fail(VerificationIssue::UnmatchedProgramming,
                     "domain " + std::to_string(dom) + " entry " +
                         std::to_string(index));
            }
        }
    }

    if (iopmp_.sourceCount() != expected.sources.size()) {
        fail(VerificationIssue::SourceCountMismatch, "SRCMD table size");
    }
    for (const SourceMapping& mapping : expected.sources) {
        auto resolved = iopmp_.srcmd().resolve(mapping.rrid);
        if (!resolved) {
            fail(VerificationIssue::UnmappedSource,
                 "RRID " + std::to_string(mapping.rrid));
            continue;
        }
        if (resolved.value() != mapping.domain) {
            fail(VerificationIssue::UnmatchedProgramming,
                 "RRID " + std::to_string(mapping.rrid) + " domain binding");
        }
        if (!iopmp_.srcmd().entry(mapping.rrid).locked) {
            fail(VerificationIssue::SourceNotLocked,
                 "RRID " + std::to_string(mapping.rrid));
        }
    }
    if (!iopmp_.srcmd().globalLocked()) {
        fail(VerificationIssue::SrcmdNotLocked, "global SRCMD lock");
    }

    PriorityReport priority = analyzePolicyPriority(expected);
    if (!priority.wellOrdered) {
        for (const PriorityIssue& issue : priority.issues) {
            fail(VerificationIssue::PriorityConflict,
                 "entry " + std::to_string(issue.lower) +
                     " shadowed by entry " + std::to_string(issue.higher));
        }
    }

    report.passed = report.findings.empty();
    return report;
}

inline VerifyReport SecureBootService::verifyPolicy(
    const IopmpPolicy& expected) const {
    return collectFindings(expected);
}

inline VerifyReport SecureBootService::bootstrap(const IopmpPolicy& policy) {
    Status status = programPolicy(policy);
    if (status != Status::Ok) {
        VerifyReport report;
        report.passed = false;
        report.findings.push_back(
            VerificationFinding{VerificationIssue::InvalidRule,
                                std::string("programming aborted: ") +
                                    toString(status)});
        return report;
    }
    VerifyReport report = collectFindings(policy);
    verified_ = report.passed;
    return report;
}

inline SecureBootService::Admission SecureBootService::admitSource(
    Rrid rrid, Pa probeAddress, AccessType probeAccess) const {
    Admission admission;
    if (!verified_) {
        admission.reason = Status::NotVerified;
        return admission;
    }
    auto mapped = iopmp_.srcmd().resolve(rrid);
    if (!mapped) {
        admission.reason = mapped.status();
        return admission;
    }
    const DomainId dom = mapped.value();
    if (!iopmp_.domain(dom).locked() ||
        !iopmp_.srcmd().entry(rrid).locked) {
        admission.reason = Status::NotLocked;
        return admission;
    }

    Decision decision = iopmp_.enforce(rrid, probeAddress, probeAccess);
    admission.decision = decision;
    if (!decision.allowed) {
        admission.reason = Status::Denied;
        return admission;
    }
    admission.admitted = true;
    admission.reason = Status::Ok;
    return admission;
}

}  // namespace iopmp
