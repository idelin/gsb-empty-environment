#include "rfc5280/valid_policy_tree.hpp"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace rfc5280 {
namespace {

bool is_any_policy(const std::string& policy_oid) {
    return policy_oid == kAnyPolicyOid;
}

std::uint32_t min_counter(std::uint32_t left, std::uint32_t right) {
    return left < right ? left : right;
}

void decrement_counter(std::uint32_t& counter) {
    if (counter > 0U) {
        --counter;
    }
}

struct NodeRecord {
    std::string valid_policy;
    std::vector<std::string> qualifiers;
    std::set<std::string> expected_policy_set;
    std::vector<std::size_t> children;
    std::size_t parent = kNoTreeParent;
    std::size_t depth = 0;
    bool alive = true;
};

struct TreeState {
    std::vector<NodeRecord> nodes;
    std::uint32_t max_nodes = 0;

    bool add_node(const std::string& valid_policy,
                  const std::vector<std::string>& qualifiers,
                  const std::set<std::string>& expected_policy_set,
                  std::size_t parent,
                  std::size_t depth,
                  std::size_t& index) {
        if (max_nodes != 0U &&
            nodes.size() >= static_cast<std::size_t>(max_nodes)) {
            return false;
        }

        NodeRecord node;
        node.valid_policy = valid_policy;
        node.qualifiers = qualifiers;
        node.expected_policy_set = expected_policy_set;
        node.parent = parent;
        node.depth = depth;
        index = nodes.size();
        nodes.push_back(std::move(node));

        if (parent != kNoTreeParent) {
            nodes[parent].children.push_back(index);
        }
        return true;
    }

    bool has_alive_nodes() const {
        for (const auto& node : nodes) {
            if (node.alive) {
                return true;
            }
        }
        return false;
    }

    bool has_alive_policy_at_depth(std::size_t depth,
                                   const std::string& policy_oid) const {
        for (const auto& node : nodes) {
            if (node.alive && node.depth == depth &&
                node.valid_policy == policy_oid) {
                return true;
            }
        }
        return false;
    }

    void kill_all() {
        for (auto& node : nodes) {
            node.alive = false;
        }
    }

    void prune_internal_layers(std::size_t leaf_depth) {
        if (leaf_depth == 0U) {
            return;
        }

        for (std::size_t depth = leaf_depth; depth > 0U; --depth) {
            const std::size_t level = depth - 1U;
            for (auto& node : nodes) {
                if (!node.alive || node.depth != level) {
                    continue;
                }

                bool has_live_child = false;
                for (std::size_t child : node.children) {
                    if (nodes[child].alive) {
                        has_live_child = true;
                        break;
                    }
                }
                if (!has_live_child) {
                    node.alive = false;
                }
            }
        }
    }
};

class PathEvaluator {
public:
    PathEvaluator(const std::vector<CertificatePolicyExtensions>& path,
                  const PolicyValidationOptions& options)
        : path_(path), options_(options) {}

    PolicyValidationResult run() {
        if (path_.empty()) {
            fail(PolicyValidationErrorCode::empty_path,
                 "certification path is empty");
            return result_;
        }
        if (!validate_user_policy_set()) {
            return result_;
        }

        initialize_counters();
        initialize_tree();
        if (failed_) {
            return result_;
        }

        for (std::size_t certificate_index = 0;
             certificate_index < path_.size(); ++certificate_index) {
            const auto& certificate = path_[certificate_index];
            if (!validate_certificate_extensions(certificate,
                                                 certificate_index)) {
                return result_;
            }
            if (!process_certificate_policies(certificate,
                                              certificate_index)) {
                return result_;
            }
            if (!process_policy_mappings(certificate, certificate_index)) {
                return result_;
            }
            apply_policy_constraints(certificate);
            apply_inhibit_any_policy(certificate);
            if (!certificate.self_issued) {
                decrement_counter(result_.counters.explicit_policy);
                decrement_counter(result_.counters.inhibit_any_policy);
                decrement_counter(result_.counters.policy_mapping);
            }
        }

        finalize();
        return result_;
    }

private:
    bool fail(PolicyValidationErrorCode error, const std::string& message) {
        failed_ = true;
        result_.valid = false;
        result_.error = error;
        result_.error_message = message;
        return false;
    }

    bool validate_user_policy_set() {
        for (const auto& policy_oid : options_.user_initial_policy_set) {
            if (policy_oid.empty()) {
                return fail(
                    PolicyValidationErrorCode::
                        invalid_user_initial_policy_set,
                    "user-initial-policy-set contains an empty OID");
            }
            if (!is_any_policy(policy_oid)) {
                user_policies_.insert(policy_oid);
            } else {
                user_set_is_any_ = true;
            }
        }
        if (options_.user_initial_policy_set.empty()) {
            user_set_is_any_ = true;
        }
        return true;
    }

    void initialize_counters() {
        const std::uint64_t n_plus_one =
            static_cast<std::uint64_t>(path_.size()) + 1U;
        const std::uint32_t default_counter =
            n_plus_one > static_cast<std::uint64_t>(
                             std::numeric_limits<std::uint32_t>::max())
                ? std::numeric_limits<std::uint32_t>::max()
                : static_cast<std::uint32_t>(n_plus_one);

        result_.counters.explicit_policy =
            options_.initial_explicit_policy ? 0U : default_counter;
        result_.counters.inhibit_any_policy =
            options_.initial_inhibit_any_policy ? 0U : default_counter;
        result_.counters.policy_mapping =
            options_.initial_policy_mapping_inhibit ? 0U : default_counter;
    }

    void initialize_tree() {
        tree_.max_nodes = options_.max_tree_nodes;

        std::set<std::string> expected_policy_set;
        if (options_.seed_tree_with_user_policy_set && !user_set_is_any_) {
            expected_policy_set = user_policies_;
        } else {
            expected_policy_set.insert(kAnyPolicyOid);
        }

        std::size_t root_index = kNoTreeParent;
        if (!tree_.add_node(kAnyPolicyOid, {}, expected_policy_set,
                            kNoTreeParent, 0U, root_index)) {
            fail(PolicyValidationErrorCode::policy_tree_limit_exceeded,
                 "valid policy tree node limit exceeded while creating root");
        }
    }

    bool validate_certificate_extensions(
        const CertificatePolicyExtensions& certificate,
        std::size_t certificate_index) {
        if (certificate.certificate_policies.has_value()) {
            const auto& policies = *certificate.certificate_policies;
            if (policies.empty()) {
                return fail(
                    PolicyValidationErrorCode::malformed_certificate_policies,
                    "certificate " + std::to_string(certificate_index + 1U) +
                        " has an empty CertificatePolicies extension");
            }
            std::set<std::string> seen;
            for (const auto& policy : policies) {
                if (policy.policy_oid.empty()) {
                    return fail(
                        PolicyValidationErrorCode::
                            malformed_certificate_policies,
                        "certificate " +
                            std::to_string(certificate_index + 1U) +
                            " has an empty certificate policy OID");
                }
                if (!seen.insert(policy.policy_oid).second) {
                    return fail(
                        PolicyValidationErrorCode::
                            malformed_certificate_policies,
                        "certificate " +
                            std::to_string(certificate_index + 1U) +
                            " contains a duplicate certificate policy OID");
                }
            }
        }

        if (certificate.policy_mappings.has_value()) {
            const auto& mappings = *certificate.policy_mappings;
            if (mappings.empty()) {
                return fail(
                    PolicyValidationErrorCode::malformed_policy_mappings,
                    "certificate " + std::to_string(certificate_index + 1U) +
                        " has an empty PolicyMappings extension");
            }
            for (const auto& mapping : mappings) {
                if (mapping.issuer_domain_policy.empty() ||
                    mapping.subject_domain_policy.empty()) {
                    return fail(
                        PolicyValidationErrorCode::malformed_policy_mappings,
                        "certificate " +
                            std::to_string(certificate_index + 1U) +
                            " has an empty policy mapping OID");
                }
                if (is_any_policy(mapping.issuer_domain_policy) ||
                    is_any_policy(mapping.subject_domain_policy)) {
                    return fail(
                        PolicyValidationErrorCode::
                            any_policy_in_policy_mappings,
                        "certificate " +
                            std::to_string(certificate_index + 1U) +
                            " maps anyPolicy; RFC 5280 4.2.1.5 forbids this");
                }
            }
        }

        if (certificate.policy_constraints.has_value()) {
            const auto& constraints = *certificate.policy_constraints;
            if (!constraints.require_explicit_policy.has_value() &&
                !constraints.inhibit_policy_mapping.has_value()) {
                return fail(
                    PolicyValidationErrorCode::malformed_policy_constraints,
                    "certificate " + std::to_string(certificate_index + 1U) +
                        " has an empty PolicyConstraints extension");
            }
        }
        return true;
    }

    bool process_certificate_policies(
        const CertificatePolicyExtensions& certificate,
        std::size_t certificate_index) {
        if (!certificate.certificate_policies.has_value()) {
            tree_.kill_all();
            return true;
        }
        if (!tree_.has_alive_nodes()) {
            return true;
        }

        const auto& policies = *certificate.certificate_policies;
        const std::size_t parent_depth = certificate_index;
        const std::size_t child_depth = certificate_index + 1U;

        const PolicyInformation* any_policy_information = nullptr;
        for (const auto& policy : policies) {
            if (is_any_policy(policy.policy_oid)) {
                any_policy_information = &policy;
            }
        }

        for (const auto& policy : policies) {
            if (is_any_policy(policy.policy_oid)) {
                continue;
            }

            bool matched_expected_policy = false;
            for (std::size_t parent_index = 0;
                 parent_index < tree_.nodes.size(); ++parent_index) {
                const auto& parent = tree_.nodes[parent_index];
                if (!parent.alive || parent.depth != parent_depth ||
                    parent.expected_policy_set.count(policy.policy_oid) == 0U) {
                    continue;
                }
                matched_expected_policy = true;
                std::size_t child_index = kNoTreeParent;
                std::set<std::string> expected{policy.policy_oid};
                if (!tree_.add_node(policy.policy_oid, policy.qualifiers,
                                    expected, parent_index, child_depth,
                                    child_index)) {
                    return fail(
                        PolicyValidationErrorCode::
                            policy_tree_limit_exceeded,
                        "valid policy tree node limit exceeded");
                }
            }
            if (matched_expected_policy) {
                continue;
            }

            for (std::size_t parent_index = 0;
                 parent_index < tree_.nodes.size(); ++parent_index) {
                const auto& parent = tree_.nodes[parent_index];
                if (!parent.alive || parent.depth != parent_depth ||
                    !is_any_policy(parent.valid_policy)) {
                    continue;
                }
                if (parent.expected_policy_set.count(kAnyPolicyOid) == 0U) {
                    continue;
                }
                if (result_.counters.inhibit_any_policy == 0U &&
                    parent_depth != 0U) {
                    continue;
                }

                std::size_t child_index = kNoTreeParent;
                std::set<std::string> expected{policy.policy_oid};
                if (!tree_.add_node(policy.policy_oid, policy.qualifiers,
                                    expected, parent_index, child_depth,
                                    child_index)) {
                    return fail(
                        PolicyValidationErrorCode::
                            policy_tree_limit_exceeded,
                        "valid policy tree node limit exceeded");
                }
            }
        }

        if (any_policy_information != nullptr &&
            result_.counters.inhibit_any_policy > 0U) {
            std::set<std::string> expected_policies;
            for (const auto& parent : tree_.nodes) {
                if (!parent.alive || parent.depth != parent_depth) {
                    continue;
                }
                expected_policies.insert(parent.expected_policy_set.begin(),
                                         parent.expected_policy_set.end());
            }

            for (const auto& expected_policy : expected_policies) {
                if (tree_.has_alive_policy_at_depth(child_depth,
                                                    expected_policy)) {
                    continue;
                }

                std::vector<std::size_t> parents;
                for (std::size_t parent_index = 0;
                     parent_index < tree_.nodes.size(); ++parent_index) {
                    const auto& parent = tree_.nodes[parent_index];
                    if (parent.alive && parent.depth == parent_depth &&
                        parent.expected_policy_set.count(expected_policy) !=
                            0U) {
                        parents.push_back(parent_index);
                    }
                }

                for (std::size_t parent_index : parents) {
                    std::size_t child_index = kNoTreeParent;
                    std::set<std::string> expected{expected_policy};
                    if (!tree_.add_node(
                            expected_policy,
                            any_policy_information->qualifiers, expected,
                            parent_index, child_depth, child_index)) {
                        return fail(
                            PolicyValidationErrorCode::
                                policy_tree_limit_exceeded,
                            "valid policy tree node limit exceeded");
                    }
                }
            }
        }

        tree_.prune_internal_layers(child_depth);
        if (!tree_.has_alive_nodes()) {
            tree_.kill_all();
        }
        return true;
    }

    bool check_mapping_assurance(const PolicyMapping& mapping,
                                 std::size_t certificate_index) {
        if (!options_.enforce_non_escalating_policy_mappings) {
            return true;
        }

        const auto issuer =
            options_.policy_assurance_levels.find(
                mapping.issuer_domain_policy);
        const auto subject =
            options_.policy_assurance_levels.find(
                mapping.subject_domain_policy);
        if (issuer == options_.policy_assurance_levels.end() ||
            subject == options_.policy_assurance_levels.end()) {
            return fail(
                PolicyValidationErrorCode::unranked_policy_mapping,
                "certificate " + std::to_string(certificate_index + 1U) +
                    " maps a policy without an assurance level");
        }
        if (subject->second > issuer->second) {
            return fail(
                PolicyValidationErrorCode::policy_mapping_escalation,
                "certificate " + std::to_string(certificate_index + 1U) +
                    " maps policy " + mapping.issuer_domain_policy +
                    " upward to " + mapping.subject_domain_policy);
        }
        return true;
    }

    bool process_policy_mappings(
        const CertificatePolicyExtensions& certificate,
        std::size_t certificate_index) {
        if (!certificate.policy_mappings.has_value()) {
            return true;
        }
        const auto& mappings = *certificate.policy_mappings;

        for (const auto& mapping : mappings) {
            if (!check_mapping_assurance(mapping, certificate_index)) {
                return false;
            }
        }

        if (result_.counters.policy_mapping == 0U) {
            return fail(
                PolicyValidationErrorCode::policy_mapping_inhibited,
                "certificate " + std::to_string(certificate_index + 1U) +
                    " contains PolicyMappings after "
                    "inhibitPolicyMapping reached zero");
        }

        if (!tree_.has_alive_nodes()) {
            return true;
        }

        std::map<std::string, std::set<std::string>> grouped_mappings;
        for (const auto& mapping : mappings) {
            grouped_mappings[mapping.issuer_domain_policy].insert(
                mapping.subject_domain_policy);
        }

        const std::size_t depth = certificate_index + 1U;
        for (const auto& entry : grouped_mappings) {
            const std::string& issuer_policy = entry.first;
            const std::set<std::string>& subject_policies = entry.second;

            bool source_node_found = false;
            for (auto& node : tree_.nodes) {
                if (!node.alive || node.depth != depth ||
                    node.valid_policy != issuer_policy) {
                    continue;
                }
                source_node_found = true;
                node.expected_policy_set = subject_policies;
            }
            if (source_node_found) {
                continue;
            }

            std::size_t any_policy_node = kNoTreeParent;
            for (std::size_t node_index = 0;
                 node_index < tree_.nodes.size(); ++node_index) {
                const auto& node = tree_.nodes[node_index];
                if (node.alive && node.depth == depth &&
                    is_any_policy(node.valid_policy)) {
                    any_policy_node = node_index;
                    break;
                }
            }
            if (any_policy_node == kNoTreeParent) {
                continue;
            }

            const std::size_t parent_index =
                tree_.nodes[any_policy_node].parent;
            if (parent_index == kNoTreeParent ||
                !tree_.nodes[parent_index].alive ||
                !is_any_policy(tree_.nodes[parent_index].valid_policy)) {
                continue;
            }

            std::size_t child_index = kNoTreeParent;
            if (!tree_.add_node(issuer_policy,
                                tree_.nodes[any_policy_node].qualifiers,
                                subject_policies, parent_index, depth,
                                child_index)) {
                return fail(
                    PolicyValidationErrorCode::policy_tree_limit_exceeded,
                    "valid policy tree node limit exceeded");
            }
        }
        return true;
    }

    void apply_policy_constraints(
        const CertificatePolicyExtensions& certificate) {
        if (!certificate.policy_constraints.has_value()) {
            return;
        }
        const auto& constraints = *certificate.policy_constraints;
        if (constraints.require_explicit_policy.has_value()) {
            result_.counters.explicit_policy = min_counter(
                result_.counters.explicit_policy,
                *constraints.require_explicit_policy);
        }
        if (constraints.inhibit_policy_mapping.has_value()) {
            result_.counters.policy_mapping = min_counter(
                result_.counters.policy_mapping,
                *constraints.inhibit_policy_mapping);
        }
    }

    void apply_inhibit_any_policy(
        const CertificatePolicyExtensions& certificate) {
        if (!certificate.inhibit_any_policy.has_value()) {
            return;
        }
        result_.counters.inhibit_any_policy = min_counter(
            result_.counters.inhibit_any_policy,
            *certificate.inhibit_any_policy);
    }

    void collect_leaf_policies(std::size_t leaf_depth,
                               std::vector<std::string>& policies) const {
        std::set<std::string> collected;
        for (const auto& node : tree_.nodes) {
            if (node.alive && node.depth == leaf_depth) {
                collected.insert(node.valid_policy);
            }
        }
        policies.assign(collected.begin(), collected.end());
    }

    void publish_tree() {
        if (!tree_.has_alive_nodes() || tree_.nodes.empty()) {
            return;
        }

        std::vector<std::size_t> remapped(tree_.nodes.size(), kNoTreeParent);
        std::function<std::size_t(std::size_t)> emit =
            [&](std::size_t node_index) -> std::size_t {
            const std::size_t existing = remapped[node_index];
            if (existing != kNoTreeParent) {
                return existing;
            }

            const NodeRecord& source = tree_.nodes[node_index];
            PolicyTreeNode published;
            published.valid_policy = source.valid_policy;
            published.qualifiers = source.qualifiers;
            published.expected_policy_set.assign(
                source.expected_policy_set.begin(),
                source.expected_policy_set.end());
            published.depth = source.depth;
            if (source.parent != kNoTreeParent) {
                published.parent = remapped[source.parent];
            }

            const std::size_t index = result_.valid_policy_tree.size();
            remapped[node_index] = index;
            result_.valid_policy_tree.push_back(std::move(published));

            for (std::size_t child : source.children) {
                if (!tree_.nodes[child].alive) {
                    continue;
                }
                const std::size_t child_index = emit(child);
                result_.valid_policy_tree[index].children.push_back(
                    child_index);
            }
            return index;
        };

        if (tree_.nodes.front().alive) {
            emit(0U);
        }
    }

    void finalize() {
        tree_.prune_internal_layers(path_.size());
        collect_leaf_policies(path_.size(),
                              result_.authority_constrained_policies);

        if (!user_set_is_any_) {
            for (auto& node : tree_.nodes) {
                if (!node.alive || node.depth != path_.size() ||
                    is_any_policy(node.valid_policy)) {
                    continue;
                }
                if (user_policies_.count(node.valid_policy) == 0U) {
                    node.alive = false;
                }
            }
            tree_.prune_internal_layers(path_.size());
        }

        std::set<std::string> valid_policies;
        for (const auto& node : tree_.nodes) {
            if (!node.alive || node.depth != path_.size()) {
                continue;
            }
            if (is_any_policy(node.valid_policy)) {
                if (user_set_is_any_) {
                    valid_policies.insert(kAnyPolicyOid);
                } else {
                    valid_policies.insert(user_policies_.begin(),
                                          user_policies_.end());
                }
            } else {
                valid_policies.insert(node.valid_policy);
            }
        }

        result_.valid_policies.assign(valid_policies.begin(),
                                      valid_policies.end());
        result_.has_acceptable_policy = !result_.valid_policies.empty();

        if (result_.valid_policies.empty()) {
            if (result_.counters.explicit_policy == 0U) {
                fail(
                    PolicyValidationErrorCode::
                        explicit_policy_requires_nonempty_tree,
                    "explicit_policy is zero but the final effective "
                    "policy set is empty");
                publish_tree();
                return;
            }
            if (options_.require_acceptable_policy) {
                fail(PolicyValidationErrorCode::acceptable_policy_set_empty,
                     "no acceptable policy remains after applying "
                     "user-initial-policy-set");
                publish_tree();
                return;
            }
        }

        result_.valid = true;
        publish_tree();
    }

    const std::vector<CertificatePolicyExtensions>& path_;
    const PolicyValidationOptions& options_;
    PolicyValidationResult result_;
    TreeState tree_;
    std::set<std::string> user_policies_;
    bool user_set_is_any_ = false;
    bool failed_ = false;
};

}  // namespace

PolicyValidationResult ValidPolicyTreeEvaluator::evaluate(
    const std::vector<CertificatePolicyExtensions>& path) const {
    return evaluate(path, PolicyValidationOptions{});
}

PolicyValidationResult ValidPolicyTreeEvaluator::evaluate(
    const std::vector<CertificatePolicyExtensions>& path,
    const PolicyValidationOptions& options) const {
    PathEvaluator evaluator(path, options);
    return evaluator.run();
}

PolicyValidationResult evaluate_valid_policy_tree(
    const std::vector<CertificatePolicyExtensions>& path,
    const PolicyValidationOptions& options) {
    ValidPolicyTreeEvaluator evaluator;
    return evaluator.evaluate(path, options);
}

}  // namespace rfc5280
