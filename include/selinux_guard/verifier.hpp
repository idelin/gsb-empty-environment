#ifndef SELINUX_GUARD_VERIFIER_HPP
#define SELINUX_GUARD_VERIFIER_HPP

#include "policy.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace selinux_guard {

enum class IssueKind {
    unknown_type,
    unknown_class,
    unknown_permission,
    unknown_boolean,
    malformed_condition,
    invalid_extended_permission
};

struct AnalysisIssue {
    IssueKind kind = IssueKind::unknown_type;
    std::string message;
};

enum class BooleanMode {
    policy_default,
    explicit_values,
    worst_case
};

struct BooleanConfiguration {
    BooleanMode mode = BooleanMode::policy_default;
    std::map<std::string, bool> values;

    static BooleanConfiguration worst_case()
    {
        BooleanConfiguration configuration;
        configuration.mode = BooleanMode::worst_case;
        return configuration;
    }

    static BooleanConfiguration explicit_values(std::map<std::string, bool> assignments)
    {
        BooleanConfiguration configuration;
        configuration.mode = BooleanMode::explicit_values;
        configuration.values = std::move(assignments);
        return configuration;
    }
};

struct NeverallowAssertion {
    std::vector<std::string> source_types;
    std::vector<std::string> target_types;
    std::string target_class;
    std::vector<std::string> permissions;
};

struct NeverallowViolation {
    std::size_t assertion_index = 0U;
    std::vector<std::string> source_types;
    std::vector<std::string> target_types;
    std::string target_class;
    std::vector<std::string> permissions;
    bool extended_permissions = false;
    std::uint8_t ioctl_driver = 0U;
    bool via_attribute_expansion = false;
    bool in_conditional_branch = false;
    bool branch_value = false;
    std::size_t conditional_index = 0U;
    std::size_t rule_offset = 0U;
};

struct NeverallowReport {
    std::vector<NeverallowViolation> violations;
    std::vector<AnalysisIssue> issues;
};

struct HighRiskPermission {
    std::string class_name;
    std::string permission;
};

inline std::vector<HighRiskPermission> default_high_risk_permissions()
{
    return {
        {"security", "setenforce"},
        {"security", "load_policy"},
        {"process", "ptrace"},
    };
}

struct HighRiskGrant {
    std::string source_type;
    std::vector<std::string> target_types;
    std::string target_class;
    std::string permission;
    bool conditional = false;
    bool branch_value = false;
    std::size_t rule_offset = 0U;
};

struct HighRiskReport {
    std::vector<HighRiskGrant> grants;
    std::vector<AnalysisIssue> issues;
};

struct TransitionEdge {
    std::string source_domain;
    std::string target_domain;
    std::string entrypoint_type;
    std::string target_class;
    bool conditional = false;
    bool branch_value = false;
    std::size_t rule_offset = 0U;
};

struct EscalationPath {
    std::string start_domain;
    std::string protected_domain;
    std::vector<std::string> domains;
    std::vector<TransitionEdge> edges;
};

struct EntrypointInjection {
    std::string start_domain;
    std::string entrypoint_type;
    std::string protected_domain;
    std::vector<std::string> domains;
    std::vector<TransitionEdge> edges;
    bool conditional_write = false;
    bool write_branch_value = false;
    std::size_t write_rule_offset = 0U;
};

struct DomainReport {
    std::vector<TransitionEdge> transitions;
    std::vector<EscalationPath> escalation_paths;
    std::vector<EntrypointInjection> entrypoint_injections;
    std::vector<AnalysisIssue> issues;
};

struct SecurityVerificationReport {
    NeverallowReport neverallow;
    HighRiskReport high_risk;
    DomainReport domains;

    std::vector<AnalysisIssue> all_issues() const
    {
        std::vector<AnalysisIssue> issues = neverallow.issues;
        issues.insert(issues.end(), high_risk.issues.begin(), high_risk.issues.end());
        issues.insert(issues.end(), domains.issues.begin(), domains.issues.end());
        return issues;
    }

    bool clean() const noexcept
    {
        return neverallow.violations.empty() &&
               high_risk.grants.empty() &&
               domains.escalation_paths.empty() &&
               domains.entrypoint_injections.empty() &&
               neverallow.issues.empty() &&
               high_risk.issues.empty() &&
               domains.issues.empty();
    }
};

class PolicyVerifier {
public:
    explicit PolicyVerifier(const Policy &policy, BooleanConfiguration configuration = {})
        : policy_(policy), configuration_(std::move(configuration))
    {
    }

    NeverallowReport check_neverallows(const std::vector<NeverallowAssertion> &assertions) const;

    HighRiskReport check_high_risk() const
    {
        return check_high_risk(default_high_risk_permissions());
    }

    HighRiskReport check_high_risk(const std::vector<HighRiskPermission> &permissions) const;

    DomainReport analyze_domain_transitions(
        const std::vector<std::string> &start_domains,
        const std::vector<std::string> &protected_domains) const;

    SecurityVerificationReport verify(
        const std::vector<NeverallowAssertion> &assertions,
        const std::vector<std::string> &start_domains,
        const std::vector<std::string> &protected_domains,
        const std::vector<HighRiskPermission> &high_risk_permissions =
            default_high_risk_permissions()) const;

private:
    struct ActivatedRule {
        const AvRule *rule = nullptr;
        bool conditional = false;
        bool branch_value = false;
        std::size_t conditional_index = 0U;
    };

    struct ResolvedPermissions {
        std::uint32_t mask = 0U;
        bool any_extended = false;
        bool has_driver = false;
        std::uint8_t driver = 0U;
        bool has_bit = false;
        std::uint16_t bit = 0U;
    };

    struct InternalEdge {
        std::uint32_t source = 0U;
        std::uint32_t target = 0U;
        std::uint32_t entrypoint = 0U;
        const AvRule *rule = nullptr;
        bool conditional = false;
        bool branch_value = false;
        std::size_t conditional_index = 0U;
    };

    struct AllowMatch {
        const AvRule *rule = nullptr;
        bool conditional = false;
        bool branch_value = false;
    };

    void collect_active_rules(std::vector<ActivatedRule> &rules,
                              std::vector<AnalysisIssue> &issues) const;
    std::optional<bool> evaluate_condition(const CondExpr &expression,
                                           std::vector<AnalysisIssue> &issues) const;
    std::optional<bool> boolean_value(std::uint32_t boolean_id,
                                      std::vector<AnalysisIssue> &issues) const;

    std::vector<std::uint32_t> resolve_type_names(const std::vector<std::string> &names,
                                                  bool &used_attribute,
                                                  std::vector<AnalysisIssue> &issues) const;
    std::vector<std::uint32_t> intersect_ids(const std::vector<std::uint32_t> &left,
                                             const std::vector<std::uint32_t> &right) const;
    ResolvedPermissions resolve_permissions(const ObjectClass &object_class,
                                            const std::vector<std::string> &permissions,
                                            std::vector<AnalysisIssue> &issues) const;
    std::vector<std::string> xperm_labels(const AvRule &rule,
                                          const ResolvedPermissions &permissions) const;
    bool matches_xperm(const AvRule &rule, const ResolvedPermissions &permissions) const;
    std::string type_label(std::uint32_t value) const;

    bool has_allow(const std::vector<ActivatedRule> &active, std::uint32_t source,
                   std::uint32_t target, std::uint32_t target_class,
                   std::uint32_t required_permissions) const;
    std::optional<AllowMatch> find_allow(const std::vector<ActivatedRule> &active,
                                         std::uint32_t source, std::uint32_t target,
                                         std::uint32_t target_class,
                                         std::uint32_t required_permissions) const;

    void find_paths(std::uint32_t current, std::uint32_t target,
                    const std::map<std::uint32_t, std::vector<std::size_t>> &adjacency,
                    const std::vector<InternalEdge> &edges,
                    std::unordered_set<std::uint32_t> &visited,
                    std::vector<std::size_t> &current_path,
                    std::vector<std::vector<std::size_t>> &paths,
                    std::size_t max_depth, std::size_t max_paths) const;

    static std::optional<std::uint32_t> parse_decimal(std::string_view text);
    static void append_unique(std::vector<std::uint32_t> &values, const std::vector<std::uint32_t> &more);
    static void add_issue(std::vector<AnalysisIssue> &issues, IssueKind kind, std::string message);
    static std::string join_ids(const std::vector<std::uint32_t> &ids);

    const Policy &policy_;
    BooleanConfiguration configuration_;
};

inline std::optional<std::uint32_t> PolicyVerifier::parse_decimal(std::string_view text)
{
    if (text.empty()) {
        return std::nullopt;
    }
    std::uint32_t value = 0U;
    for (char character : text) {
        if (character < '0' || character > '9') {
            return std::nullopt;
        }
        const std::uint32_t digit = static_cast<std::uint32_t>(character - '0');
        const std::uint32_t max = std::numeric_limits<std::uint32_t>::max();
        if (value > (max - digit) / 10U) {
            return std::nullopt;
        }
        value = value * 10U + digit;
    }
    return value;
}

inline void PolicyVerifier::append_unique(std::vector<std::uint32_t> &values,
                                          const std::vector<std::uint32_t> &more)
{
    for (std::uint32_t value : more) {
        if (std::find(values.begin(), values.end(), value) == values.end()) {
            values.push_back(value);
        }
    }
}

inline void PolicyVerifier::add_issue(std::vector<AnalysisIssue> &issues, IssueKind kind,
                                      std::string message)
{
    issues.push_back(AnalysisIssue{kind, std::move(message)});
}

inline std::string PolicyVerifier::join_ids(const std::vector<std::uint32_t> &ids)
{
    std::string text;
    for (std::size_t i = 0U; i < ids.size(); ++i) {
        if (i != 0U) {
            text += ",";
        }
        text += std::to_string(ids[i]);
    }
    return text;
}

inline std::string PolicyVerifier::type_label(std::uint32_t value) const
{
    const std::string name = policy_.type_name(value);
    if (!name.empty()) {
        return name;
    }
    return "type#" + std::to_string(value);
}

inline std::optional<bool> PolicyVerifier::boolean_value(
    std::uint32_t boolean_id, std::vector<AnalysisIssue> &issues) const
{
    const BooleanSymbol *symbol = policy_.find_boolean(boolean_id);
    if (symbol == nullptr) {
        add_issue(issues, IssueKind::unknown_boolean,
                  "conditional references unknown boolean id " + std::to_string(boolean_id));
        return std::nullopt;
    }
    if (configuration_.mode == BooleanMode::explicit_values) {
        const auto it = configuration_.values.find(symbol->name);
        if (it != configuration_.values.end()) {
            return it->second;
        }
    }
    return symbol->state;
}

inline std::optional<bool> PolicyVerifier::evaluate_condition(
    const CondExpr &expression, std::vector<AnalysisIssue> &issues) const
{
    switch (expression.op) {
    case CondOp::boolean:
        return boolean_value(expression.boolean_id, issues);
    case CondOp::logical_not: {
        if (expression.operands.size() != 1U) {
            add_issue(issues, IssueKind::malformed_condition, "NOT condition does not have one operand");
            return std::nullopt;
        }
        const std::optional<bool> value = evaluate_condition(expression.operands[0], issues);
        if (!value) {
            return std::nullopt;
        }
        return !*value;
    }
    case CondOp::logical_and:
    case CondOp::logical_or: {
        if (expression.operands.size() != 2U) {
            add_issue(issues, IssueKind::malformed_condition,
                      "binary condition does not have two operands");
            return std::nullopt;
        }
        const std::optional<bool> left = evaluate_condition(expression.operands[0], issues);
        const std::optional<bool> right = evaluate_condition(expression.operands[1], issues);
        if (!left || !right) {
            return std::nullopt;
        }
        if (expression.op == CondOp::logical_and) {
            return *left && *right;
        }
        return *left || *right;
    }
    }
    add_issue(issues, IssueKind::malformed_condition, "unknown conditional expression operator");
    return std::nullopt;
}

inline void PolicyVerifier::collect_active_rules(std::vector<ActivatedRule> &active,
                                                 std::vector<AnalysisIssue> &issues) const
{
    active.clear();
    active.reserve(policy_.avtab_rules().size());
    for (const AvRule &rule : policy_.avtab_rules()) {
        active.push_back(ActivatedRule{&rule, false, false, 0U});
    }

    for (std::size_t index = 0U; index < policy_.conditionals().size(); ++index) {
        const Conditional &conditional = policy_.conditionals()[index];
        bool true_enabled = false;
        bool false_enabled = false;
        if (configuration_.mode == BooleanMode::worst_case) {
            true_enabled = true;
            false_enabled = true;
        } else {
            const std::optional<bool> value = evaluate_condition(conditional.expression, issues);
            if (value) {
                true_enabled = *value;
                false_enabled = !*value;
            }
        }
        if (true_enabled) {
            for (const AvRule &rule : conditional.true_rules) {
                active.push_back(ActivatedRule{&rule, true, true, index});
            }
        }
        if (false_enabled) {
            for (const AvRule &rule : conditional.false_rules) {
                active.push_back(ActivatedRule{&rule, true, false, index});
            }
        }
    }
}

inline std::vector<std::uint32_t> PolicyVerifier::resolve_type_names(
    const std::vector<std::string> &names, bool &used_attribute,
    std::vector<AnalysisIssue> &issues) const
{
    used_attribute = false;
    std::vector<std::uint32_t> ids;
    for (const std::string &name : names) {
        const TypeSymbol *type = policy_.find_type(name);
        if (type != nullptr) {
            append_unique(ids, policy_.expand_type(type->value));
            continue;
        }
        const TypeAttribute *attribute = policy_.find_type_attribute(name);
        if (attribute != nullptr) {
            used_attribute = true;
            append_unique(ids, policy_.expand_type(attribute->value));
            continue;
        }
        add_issue(issues, IssueKind::unknown_type, "unknown source or target type: " + name);
    }
    return ids;
}

inline std::vector<std::uint32_t> PolicyVerifier::intersect_ids(
    const std::vector<std::uint32_t> &left, const std::vector<std::uint32_t> &right) const
{
    std::vector<std::uint32_t> result;
    const std::unordered_set<std::uint32_t> right_set(right.begin(), right.end());
    for (std::uint32_t value : left) {
        if (right_set.find(value) != right_set.end()) {
            result.push_back(value);
        }
    }
    return result;
}

inline PolicyVerifier::ResolvedPermissions PolicyVerifier::resolve_permissions(
    const ObjectClass &object_class, const std::vector<std::string> &permissions,
    std::vector<AnalysisIssue> &issues) const
{
    ResolvedPermissions resolved;
    for (const std::string &permission : permissions) {
        if (permission.empty()) {
            continue;
        }
        if (permission == "*" || permission == "all") {
            resolved.mask |= policy_.all_permission_mask(object_class);
            resolved.any_extended = true;
            continue;
        }
        if (permission == "xperm" || permission == "allowxperm") {
            resolved.any_extended = true;
            continue;
        }
        if (permission == "ioctl") {
            const std::uint32_t mask = policy_.permission_mask(object_class, permission);
            if (mask != 0U) {
                resolved.mask |= mask;
                resolved.any_extended = true;
                continue;
            }
        }
        if (permission.rfind("xperm:", 0U) == 0U) {
            const std::string_view suffix(permission.data() + 6U, permission.size() - 6U);
            const std::size_t separator = suffix.find(':');
            std::optional<std::uint32_t> driver;
            std::optional<std::uint32_t> bit;
            if (separator == std::string_view::npos) {
                bit = parse_decimal(suffix);
            } else {
                driver = parse_decimal(suffix.substr(0U, separator));
                bit = parse_decimal(suffix.substr(separator + 1U));
            }
            if ((!driver && separator != std::string_view::npos) ||
                !bit || *bit > 255U || (driver && *driver > 255U)) {
                add_issue(issues, IssueKind::invalid_extended_permission,
                          "invalid extended permission selector: " + permission);
                continue;
            }
            resolved.any_extended = true;
            resolved.has_bit = true;
            resolved.bit = static_cast<std::uint16_t>(*bit);
            if (driver) {
                resolved.has_driver = true;
                resolved.driver = static_cast<std::uint8_t>(*driver);
            }
            continue;
        }
        const std::uint32_t mask = policy_.permission_mask(object_class, permission);
        if (mask == 0U) {
            add_issue(issues, IssueKind::unknown_permission,
                      "unknown permission " + permission + " for class " + object_class.name);
            continue;
        }
        resolved.mask |= mask;
    }
    return resolved;
}

inline bool PolicyVerifier::matches_xperm(const AvRule &rule,
                                          const ResolvedPermissions &permissions) const
{
    if (!permissions.any_extended || !rule.has_extended_permissions) {
        return false;
    }
    if (permissions.has_driver && rule.extended_driver != permissions.driver) {
        return false;
    }
    bool any_bit = false;
    for (std::uint64_t word : rule.extended_permissions) {
        if (word != 0U) {
            any_bit = true;
            break;
        }
    }
    if (!any_bit) {
        return false;
    }
    if (permissions.has_bit) {
        const std::size_t word = static_cast<std::size_t>(permissions.bit / 64U);
        const std::uint32_t shift = static_cast<std::uint32_t>(permissions.bit % 64U);
        return (rule.extended_permissions[word] & (std::uint64_t{1U} << shift)) != 0U;
    }
    return true;
}

inline std::vector<std::string> PolicyVerifier::xperm_labels(
    const AvRule &rule, const ResolvedPermissions &permissions) const
{
    std::vector<std::string> labels;
    for (std::uint32_t bit = 0U; bit < 256U; ++bit) {
        if (permissions.has_bit && bit != static_cast<std::uint32_t>(permissions.bit)) {
            continue;
        }
        const std::size_t word = static_cast<std::size_t>(bit / 64U);
        const std::uint32_t shift = bit % 64U;
        if ((rule.extended_permissions[word] & (std::uint64_t{1U} << shift)) == 0U) {
            continue;
        }
        std::string label = "xperm:";
        label += std::to_string(rule.extended_driver);
        label += ":";
        label += std::to_string(bit);
        labels.push_back(std::move(label));
    }
    return labels;
}

inline NeverallowReport PolicyVerifier::check_neverallows(
    const std::vector<NeverallowAssertion> &assertions) const
{
    NeverallowReport report;
    std::vector<ActivatedRule> active;
    collect_active_rules(active, report.issues);

    for (std::size_t assertion_index = 0U; assertion_index < assertions.size(); ++assertion_index) {
        const NeverallowAssertion &assertion = assertions[assertion_index];
        bool source_uses_attribute = false;
        bool target_uses_attribute = false;
        const std::vector<std::uint32_t> source_ids =
            resolve_type_names(assertion.source_types, source_uses_attribute, report.issues);
        const std::vector<std::uint32_t> target_ids =
            resolve_type_names(assertion.target_types, target_uses_attribute, report.issues);
        const ObjectClass *object_class = policy_.find_object_class(assertion.target_class);
        if (object_class == nullptr) {
            add_issue(report.issues, IssueKind::unknown_class,
                      "unknown object class: " + assertion.target_class);
            continue;
        }
        const ResolvedPermissions permissions =
            resolve_permissions(*object_class, assertion.permissions, report.issues);
        if (source_ids.empty() || target_ids.empty() ||
            (permissions.mask == 0U && !permissions.any_extended)) {
            continue;
        }

        for (const ActivatedRule &activated : active) {
            const AvRule &rule = *activated.rule;
            if (rule.target_class != object_class->value) {
                continue;
            }
            const std::vector<std::uint32_t> rule_sources = policy_.expand_type(rule.source_type);
            const std::vector<std::uint32_t> rule_targets = policy_.expand_type(rule.target_type);
            const std::vector<std::uint32_t> matched_sources =
                intersect_ids(rule_sources, source_ids);
            const std::vector<std::uint32_t> matched_targets =
                intersect_ids(rule_targets, target_ids);
            if (matched_sources.empty() || matched_targets.empty()) {
                continue;
            }

            const bool via_attributes =
                source_uses_attribute || target_uses_attribute ||
                policy_.is_attribute(rule.source_type) ||
                policy_.is_attribute(rule.target_type);

            if (rule.is_allowed() && permissions.mask != 0U) {
                const std::uint32_t matched_permissions = rule.permissions & permissions.mask;
                if (matched_permissions != 0U) {
                    NeverallowViolation violation;
                    violation.assertion_index = assertion_index;
                    for (std::uint32_t source : matched_sources) {
                        violation.source_types.push_back(type_label(source));
                    }
                    for (std::uint32_t target : matched_targets) {
                        violation.target_types.push_back(type_label(target));
                    }
                    violation.target_class = object_class->name;
                    violation.permissions =
                        policy_.permission_names(*object_class, matched_permissions);
                    if (violation.permissions.empty()) {
                        violation.permissions.push_back("mask:0x" + std::to_string(matched_permissions));
                    }
                    violation.via_attribute_expansion = via_attributes;
                    violation.in_conditional_branch = activated.conditional;
                    violation.branch_value = activated.branch_value;
                    violation.conditional_index = activated.conditional_index;
                    violation.rule_offset = rule.offset;
                    report.violations.push_back(std::move(violation));
                }
            }

            if (rule.is_xperms_allowed() && matches_xperm(rule, permissions)) {
                NeverallowViolation violation;
                violation.assertion_index = assertion_index;
                for (std::uint32_t source : matched_sources) {
                    violation.source_types.push_back(type_label(source));
                }
                for (std::uint32_t target : matched_targets) {
                    violation.target_types.push_back(type_label(target));
                }
                violation.target_class = object_class->name;
                violation.permissions = xperm_labels(rule, permissions);
                violation.extended_permissions = true;
                violation.ioctl_driver = rule.extended_driver;
                violation.via_attribute_expansion = via_attributes;
                violation.in_conditional_branch = activated.conditional;
                violation.branch_value = activated.branch_value;
                violation.conditional_index = activated.conditional_index;
                violation.rule_offset = rule.offset;
                report.violations.push_back(std::move(violation));
            }
        }
    }
    return report;
}

inline HighRiskReport PolicyVerifier::check_high_risk(
    const std::vector<HighRiskPermission> &permissions) const
{
    HighRiskReport report;
    std::vector<ActivatedRule> active;
    collect_active_rules(active, report.issues);

    struct ResolvedRisk {
        std::uint32_t class_id = 0U;
        std::string class_name;
        std::string permission;
        std::uint32_t mask = 0U;
    };
    std::vector<ResolvedRisk> risks;
    for (const HighRiskPermission &permission : permissions) {
        const ObjectClass *object_class = policy_.find_object_class(permission.class_name);
        if (object_class == nullptr) {
            add_issue(report.issues, IssueKind::unknown_class,
                      "unknown high-risk object class: " + permission.class_name);
            continue;
        }
        const std::uint32_t mask = policy_.permission_mask(*object_class, permission.permission);
        if (mask == 0U) {
            add_issue(report.issues, IssueKind::unknown_permission,
                      "unknown high-risk permission " + permission.permission +
                          " for class " + permission.class_name);
            continue;
        }
        risks.push_back(ResolvedRisk{object_class->value, object_class->name,
                                     permission.permission, mask});
    }

    std::set<std::string> seen;
    for (const ActivatedRule &activated : active) {
        const AvRule &rule = *activated.rule;
        if (!rule.is_allowed()) {
            continue;
        }
        for (const ResolvedRisk &risk : risks) {
            if (rule.target_class != risk.class_id || (rule.permissions & risk.mask) == 0U) {
                continue;
            }
            const std::vector<std::uint32_t> sources = policy_.expand_type(rule.source_type);
            const std::vector<std::uint32_t> targets = policy_.expand_type(rule.target_type);
            for (std::uint32_t source : sources) {
                std::string key = std::to_string(rule.offset);
                key += "|";
                key += std::to_string(source);
                key += "|";
                key += risk.permission;
                key += "|";
                key += activated.conditional ? "1" : "0";
                key += activated.branch_value ? "T" : "F";
                if (!seen.insert(key).second) {
                    continue;
                }
                HighRiskGrant grant;
                grant.source_type = type_label(source);
                for (std::uint32_t target : targets) {
                    grant.target_types.push_back(type_label(target));
                }
                grant.target_class = risk.class_name;
                grant.permission = risk.permission;
                grant.conditional = activated.conditional;
                grant.branch_value = activated.branch_value;
                grant.rule_offset = rule.offset;
                report.grants.push_back(std::move(grant));
            }
        }
    }
    return report;
}

inline bool PolicyVerifier::has_allow(
    const std::vector<ActivatedRule> &active, std::uint32_t source, std::uint32_t target,
    std::uint32_t target_class, std::uint32_t required_permissions) const
{
    return find_allow(active, source, target, target_class, required_permissions).has_value();
}

inline std::optional<PolicyVerifier::AllowMatch> PolicyVerifier::find_allow(
    const std::vector<ActivatedRule> &active, std::uint32_t source, std::uint32_t target,
    std::uint32_t target_class, std::uint32_t required_permissions) const
{
    if (required_permissions == 0U) {
        return std::nullopt;
    }
    for (const ActivatedRule &activated : active) {
        const AvRule &rule = *activated.rule;
        if (!rule.is_allowed() || rule.target_class != target_class ||
            (rule.permissions & required_permissions) != required_permissions) {
            continue;
        }
        const std::vector<std::uint32_t> sources = policy_.expand_type(rule.source_type);
        const std::vector<std::uint32_t> targets = policy_.expand_type(rule.target_type);
        if (std::find(sources.begin(), sources.end(), source) == sources.end()) {
            continue;
        }
        if (std::find(targets.begin(), targets.end(), target) == targets.end()) {
            continue;
        }
        return AllowMatch{&rule, activated.conditional, activated.branch_value};
    }
    return std::nullopt;
}

inline void PolicyVerifier::find_paths(
    std::uint32_t current, std::uint32_t target,
    const std::map<std::uint32_t, std::vector<std::size_t>> &adjacency,
    const std::vector<InternalEdge> &edges, std::unordered_set<std::uint32_t> &visited,
    std::vector<std::size_t> &current_path,
    std::vector<std::vector<std::size_t>> &paths, std::size_t max_depth,
    std::size_t max_paths) const
{
    if (current_path.size() >= max_depth || paths.size() >= max_paths) {
        return;
    }
    const auto it = adjacency.find(current);
    if (it == adjacency.end()) {
        return;
    }
    for (std::size_t edge_index : it->second) {
        if (paths.size() >= max_paths) {
            return;
        }
        const InternalEdge &edge = edges[edge_index];
        if (visited.find(edge.target) != visited.end()) {
            continue;
        }
        current_path.push_back(edge_index);
        if (edge.target == target) {
            paths.push_back(current_path);
            current_path.pop_back();
            continue;
        }
        visited.insert(edge.target);
        find_paths(edge.target, target, adjacency, edges, visited, current_path, paths,
                   max_depth, max_paths);
        visited.erase(edge.target);
        current_path.pop_back();
    }
}

inline DomainReport PolicyVerifier::analyze_domain_transitions(
    const std::vector<std::string> &start_domains,
    const std::vector<std::string> &protected_domains) const
{
    DomainReport report;
    std::vector<ActivatedRule> active;
    collect_active_rules(active, report.issues);

    const ObjectClass *process_class = policy_.find_object_class("process");
    const ObjectClass *file_class = policy_.find_object_class("file");
    if (process_class == nullptr) {
        add_issue(report.issues, IssueKind::unknown_class, "policy has no process object class");
        return report;
    }
    if (file_class == nullptr) {
        add_issue(report.issues, IssueKind::unknown_class, "policy has no file object class");
        return report;
    }
    const std::uint32_t transition_mask =
        policy_.permission_mask(*process_class, "transition");
    const std::uint32_t entrypoint_mask =
        policy_.permission_mask(*file_class, "entrypoint");
    const std::uint32_t execute_mask =
        policy_.permission_mask(*file_class, "execute");
    const std::uint32_t write_mask =
        policy_.permission_mask(*file_class, "write");
    if (transition_mask == 0U || entrypoint_mask == 0U || execute_mask == 0U || write_mask == 0U) {
        add_issue(report.issues, IssueKind::unknown_permission,
                  "process:transition, file:entrypoint, file:execute, and file:write are required");
        return report;
    }

    std::vector<InternalEdge> edges;
    std::set<std::string> edge_keys;
    for (const ActivatedRule &activated : active) {
        const AvRule &rule = *activated.rule;
        if (!rule.is_type_transition() || !rule.has_transition_type ||
            policy_.class_name(rule.target_class) != "process") {
            continue;
        }
        const std::vector<std::uint32_t> sources = policy_.expand_type(rule.source_type);
        const std::vector<std::uint32_t> entrypoints = policy_.expand_type(rule.target_type);
        const std::vector<std::uint32_t> results = policy_.expand_type(rule.transition_type);
        for (std::uint32_t source : sources) {
            for (std::uint32_t entrypoint : entrypoints) {
                for (std::uint32_t result : results) {
                    if (!has_allow(active, source, result, process_class->value, transition_mask) ||
                        !has_allow(active, source, entrypoint, file_class->value, entrypoint_mask) ||
                        !has_allow(active, source, entrypoint, file_class->value, execute_mask)) {
                        continue;
                    }
                    std::string key = std::to_string(source);
                    key += "|";
                    key += std::to_string(result);
                    key += "|";
                    key += std::to_string(entrypoint);
                    if (!edge_keys.insert(key).second) {
                        continue;
                    }
                    edges.push_back(InternalEdge{source, result, entrypoint, &rule,
                                                 activated.conditional,
                                                 activated.branch_value,
                                                 activated.conditional_index});
                }
            }
        }
    }

    std::map<std::uint32_t, std::vector<std::size_t>> adjacency;
    for (std::size_t i = 0U; i < edges.size(); ++i) {
        adjacency[edges[i].source].push_back(i);
    }
    for (const InternalEdge &edge : edges) {
        TransitionEdge transition;
        transition.source_domain = type_label(edge.source);
        transition.target_domain = type_label(edge.target);
        transition.entrypoint_type = type_label(edge.entrypoint);
        transition.target_class = "process";
        transition.conditional = edge.conditional;
        transition.branch_value = edge.branch_value;
        transition.rule_offset = edge.rule->offset;
        report.transitions.push_back(std::move(transition));
    }

    bool start_used_attribute = false;
    bool protected_used_attribute = false;
    const std::vector<std::uint32_t> start_ids =
        resolve_type_names(start_domains, start_used_attribute, report.issues);
    const std::vector<std::uint32_t> protected_ids =
        resolve_type_names(protected_domains, protected_used_attribute, report.issues);
    static_cast<void>(start_used_attribute);
    static_cast<void>(protected_used_attribute);

    std::set<std::string> seen_paths;
    for (std::uint32_t start : start_ids) {
        for (std::uint32_t protected_domain : protected_ids) {
            if (start == protected_domain) {
                continue;
            }
            std::unordered_set<std::uint32_t> visited;
            visited.insert(start);
            std::vector<std::size_t> current_path;
            std::vector<std::vector<std::size_t>> paths;
            find_paths(start, protected_domain, adjacency, edges, visited, current_path, paths,
                       32U, 128U);
            for (const std::vector<std::size_t> &path : paths) {
                std::string key = std::to_string(start);
                for (std::size_t edge_index : path) {
                    key += ">";
                    key += std::to_string(edges[edge_index].target);
                    key += ":";
                    key += std::to_string(edges[edge_index].entrypoint);
                }
                if (!seen_paths.insert(key).second) {
                    continue;
                }
                EscalationPath escalation;
                escalation.start_domain = type_label(start);
                escalation.protected_domain = type_label(protected_domain);
                escalation.domains.push_back(escalation.start_domain);
                for (std::size_t edge_index : path) {
                    const InternalEdge &edge = edges[edge_index];
                    escalation.domains.push_back(type_label(edge.target));
                    TransitionEdge transition;
                    transition.source_domain = type_label(edge.source);
                    transition.target_domain = type_label(edge.target);
                    transition.entrypoint_type = type_label(edge.entrypoint);
                    transition.target_class = "process";
                    transition.conditional = edge.conditional;
                    transition.branch_value = edge.branch_value;
                    transition.rule_offset = edge.rule->offset;
                    escalation.edges.push_back(std::move(transition));
                }
                report.escalation_paths.push_back(escalation);

                for (std::size_t edge_index : path) {
                    const InternalEdge &edge = edges[edge_index];
                    const std::optional<AllowMatch> write =
                        find_allow(active, start, edge.entrypoint, file_class->value, write_mask);
                    if (!write) {
                        continue;
                    }
                    EntrypointInjection injection;
                    injection.start_domain = type_label(start);
                    injection.entrypoint_type = type_label(edge.entrypoint);
                    injection.protected_domain = type_label(protected_domain);
                    injection.domains = escalation.domains;
                    injection.edges = escalation.edges;
                    injection.conditional_write = write->conditional;
                    injection.write_branch_value = write->branch_value;
                    injection.write_rule_offset = write->rule->offset;
                    report.entrypoint_injections.push_back(std::move(injection));
                }
            }
        }
    }
    return report;
}

inline SecurityVerificationReport PolicyVerifier::verify(
    const std::vector<NeverallowAssertion> &assertions,
    const std::vector<std::string> &start_domains,
    const std::vector<std::string> &protected_domains,
    const std::vector<HighRiskPermission> &high_risk_permissions) const
{
    SecurityVerificationReport report;
    report.neverallow = check_neverallows(assertions);
    report.high_risk = check_high_risk(high_risk_permissions);
    report.domains = analyze_domain_transitions(start_domains, protected_domains);
    return report;
}

} // namespace selinux_guard

#endif // SELINUX_GUARD_VERIFIER_HPP
