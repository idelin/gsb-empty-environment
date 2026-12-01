#pragma once

#include "nft_audit/model.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace nft_audit {

enum class IssueSeverity {
    Error,
    Warning,
    Info
};

enum class IssueCode {
    UnknownHook,
    DuplicateChain,
    MissingJumpTarget,
    InvalidJumpTarget,
    JumpCycle,
    ChainDepthExceeded,
    RuleShadowed,
    FragmentBypassRisk,
    CtInvalidDropMissing,
    DefaultAcceptWithoutFallback,
    ParseError,
    InvalidModel
};

struct RuleRef {
    std::string table;
    std::string chain;
    std::size_t rule_index = 0;
    std::string rule_id;

    std::string display() const;
};

struct Issue {
    IssueSeverity severity = IssueSeverity::Warning;
    IssueCode code = IssueCode::InvalidModel;
    std::string message;
    std::optional<RuleRef> primary;
    std::optional<RuleRef> related;
    std::vector<std::string> execution_path;
    std::string detail;
};

struct AuditOptions {
    int max_chain_depth = 16;
    bool detect_shadowing = true;
    bool detect_fragment_bypass = true;
    bool detect_ct_invalid = true;
    bool detect_default_policy_fallback = true;
};

struct AuditReport {
    std::vector<Issue> issues;
    bool structural_valid = true;

    bool hasErrors() const;
    bool hasWarnings() const;
    bool clean() const;
    std::vector<const Issue*> byCode(IssueCode code) const;
};

AuditReport auditPolicy(const PolicyModel& model,
                         const AuditOptions& options = AuditOptions{});

const char* issueCodeName(IssueCode code);
const char* issueSeverityName(IssueSeverity severity);

std::string formatIssue(const Issue& issue);
std::string formatReport(const AuditReport& report);

} // namespace nft_audit
