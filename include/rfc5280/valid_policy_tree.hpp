#ifndef RFC5280_VALID_POLICY_TREE_HPP
#define RFC5280_VALID_POLICY_TREE_HPP

#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace rfc5280 {

inline constexpr char kAnyPolicyOid[] = "2.5.29.32.0";
inline constexpr std::size_t kNoTreeParent =
    std::numeric_limits<std::size_t>::max();

struct PolicyInformation {
    std::string policy_oid;
    std::vector<std::string> qualifiers;
};

struct PolicyMapping {
    std::string issuer_domain_policy;
    std::string subject_domain_policy;
};

struct PolicyConstraints {
    std::optional<std::uint32_t> require_explicit_policy;
    std::optional<std::uint32_t> inhibit_policy_mapping;
};

struct CertificatePolicyExtensions {
    std::optional<std::vector<PolicyInformation>> certificate_policies;
    std::optional<std::vector<PolicyMapping>> policy_mappings;
    std::optional<PolicyConstraints> policy_constraints;
    std::optional<std::uint32_t> inhibit_any_policy;
    bool self_issued = false;
};

using Certificate = CertificatePolicyExtensions;

struct PolicyValidationOptions {
    std::vector<std::string> user_initial_policy_set;
    bool initial_explicit_policy = false;
    bool initial_policy_mapping_inhibit = false;
    bool initial_inhibit_any_policy = false;

    bool seed_tree_with_user_policy_set = false;
    bool require_acceptable_policy = false;

    std::map<std::string, std::int32_t> policy_assurance_levels;
    bool enforce_non_escalating_policy_mappings = false;

    std::uint32_t max_tree_nodes = 100000U;
};

enum class PolicyValidationErrorCode {
    none,
    empty_path,
    invalid_user_initial_policy_set,
    malformed_certificate_policies,
    malformed_policy_mappings,
    malformed_policy_constraints,
    any_policy_in_policy_mappings,
    policy_mapping_inhibited,
    policy_mapping_escalation,
    unranked_policy_mapping,
    explicit_policy_requires_nonempty_tree,
    acceptable_policy_set_empty,
    policy_tree_limit_exceeded,
};

struct PolicyValidationCounters {
    std::uint32_t explicit_policy = 0;
    std::uint32_t inhibit_any_policy = 0;
    std::uint32_t policy_mapping = 0;
};

struct PolicyTreeNode {
    std::string valid_policy;
    std::vector<std::string> qualifiers;
    std::vector<std::string> expected_policy_set;
    std::size_t depth = 0;
    std::size_t parent = kNoTreeParent;
    std::vector<std::size_t> children;
};

struct PolicyValidationResult {
    bool valid = false;
    bool has_acceptable_policy = false;
    std::vector<std::string> valid_policies;
    std::vector<std::string> authority_constrained_policies;
    std::vector<PolicyTreeNode> valid_policy_tree;
    PolicyValidationCounters counters;
    PolicyValidationErrorCode error = PolicyValidationErrorCode::none;
    std::string error_message;
};

class ValidPolicyTreeEvaluator {
public:
    PolicyValidationResult evaluate(
        const std::vector<CertificatePolicyExtensions>& path) const;
    PolicyValidationResult evaluate(
        const std::vector<CertificatePolicyExtensions>& path,
        const PolicyValidationOptions& options) const;
};

PolicyValidationResult evaluate_valid_policy_tree(
    const std::vector<CertificatePolicyExtensions>& path,
    const PolicyValidationOptions& options);

}  // namespace rfc5280

#endif
