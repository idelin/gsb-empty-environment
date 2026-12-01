#include "rfc5280/valid_policy_tree.hpp"

#include <iostream>
#include <string>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const std::string& test_name,
           const std::string& detail) {
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << test_name << ": " << detail << '\n';
    }
}

void check_result(const std::string& test_name,
                  const rfc5280::PolicyValidationResult& result,
                  bool expected_valid,
                  rfc5280::PolicyValidationErrorCode expected_error) {
    check(result.valid == expected_valid, test_name,
          "unexpected valid flag, error=" + result.error_message);
    check(result.error == expected_error, test_name,
          "unexpected error code, error=" + result.error_message);
}

bool contains(const std::vector<std::string>& values,
              const std::string& expected) {
    for (const auto& value : values) {
        if (value == expected) {
            return true;
        }
    }
    return false;
}

rfc5280::Certificate make_certificate(
    std::vector<rfc5280::PolicyInformation> policies) {
    rfc5280::Certificate certificate;
    certificate.certificate_policies = std::move(policies);
    return certificate;
}

const std::string kBronze = "1.3.6.1.4.1.9000.1.1";
const std::string kGold = "1.3.6.1.4.1.9000.1.2";
const std::string kEv = "1.3.6.1.4.1.9000.1.3";

void test_three_level_federation_mapping_passes() {
    const std::string test_name = "three-level federation mapping";

    auto root = make_certificate({{kBronze, {}}});

    rfc5280::Certificate intermediate;
    intermediate.certificate_policies =
        std::vector<rfc5280::PolicyInformation>{{kBronze, {}}};
    intermediate.policy_mappings =
        std::vector<rfc5280::PolicyMapping>{{kBronze, kGold}};

    auto leaf = make_certificate({{kGold, {}}});

    rfc5280::PolicyValidationOptions options;
    options.user_initial_policy_set = {kGold};
    options.initial_explicit_policy = true;

    rfc5280::ValidPolicyTreeEvaluator evaluator;
    const auto result =
        evaluator.evaluate({root, intermediate, leaf}, options);

    check_result(test_name, result, true,
                 rfc5280::PolicyValidationErrorCode::none);
    check(result.has_acceptable_policy, test_name,
          "expected an acceptable mapped policy");
    check(contains(result.valid_policies, kGold), test_name,
          "mapped Gold policy is missing from the final intersection");
    check(result.valid_policy_tree.size() >= 4U, test_name,
          "expected a four-level policy tree");
    check(result.counters.explicit_policy == 0U, test_name,
          "explicit_policy should still be zero");
}

void test_mapping_through_any_policy_node() {
    const std::string test_name = "mapping via anyPolicy node";
    auto root = make_certificate({{kBronze, {}}});

    rfc5280::Certificate wildcard_ca;
    wildcard_ca.certificate_policies =
        std::vector<rfc5280::PolicyInformation>{
            {rfc5280::kAnyPolicyOid, {}}};
    wildcard_ca.policy_mappings =
        std::vector<rfc5280::PolicyMapping>{{kBronze, kGold}};
    auto leaf = make_certificate({{kGold, {}}});

    rfc5280::PolicyValidationOptions options;
    options.user_initial_policy_set = {kGold};
    options.initial_explicit_policy = true;
    rfc5280::ValidPolicyTreeEvaluator evaluator;

    const auto result =
        evaluator.evaluate({root, wildcard_ca, leaf}, options);
    check_result(test_name, result, true,
                 rfc5280::PolicyValidationErrorCode::none);
    check(contains(result.valid_policies, kGold), test_name,
          "the mapping should create a Gold expected policy");
}

void test_any_policy_is_forbidden_in_policy_mappings() {
    const std::string test_name = "anyPolicy mapping prohibition";
    auto root = make_certificate({{kBronze, {}}});

    rfc5280::Certificate bad_issuer;
    bad_issuer.certificate_policies =
        std::vector<rfc5280::PolicyInformation>{{kBronze, {}}};
    bad_issuer.policy_mappings = std::vector<rfc5280::PolicyMapping>{
        {rfc5280::kAnyPolicyOid, kGold}};
    auto leaf = make_certificate({{kGold, {}}});

    rfc5280::PolicyValidationOptions options;
    options.user_initial_policy_set = {kGold};
    options.initial_explicit_policy = true;
    rfc5280::ValidPolicyTreeEvaluator evaluator;

    const auto issuer_result =
        evaluator.evaluate({root, bad_issuer, leaf}, options);
    check_result(test_name, issuer_result, false,
                 rfc5280::PolicyValidationErrorCode::
                     any_policy_in_policy_mappings);

    rfc5280::Certificate bad_subject = bad_issuer;
    bad_subject.policy_mappings = std::vector<rfc5280::PolicyMapping>{
        {kBronze, rfc5280::kAnyPolicyOid}};
    const auto subject_result =
        evaluator.evaluate({root, bad_subject, leaf}, options);
    check_result(test_name, subject_result, false,
                 rfc5280::PolicyValidationErrorCode::
                     any_policy_in_policy_mappings);
}

void test_inhibit_any_policy_zero_blocks_wildcard() {
    const std::string test_name = "inhibitAnyPolicy zero";
    auto wildcard_ca =
        make_certificate({{rfc5280::kAnyPolicyOid, {}}});
    wildcard_ca.inhibit_any_policy = 1U;
    auto wildcard_leaf =
        make_certificate({{rfc5280::kAnyPolicyOid, {}}});

    rfc5280::PolicyValidationOptions options;
    options.user_initial_policy_set = {kGold};
    options.initial_explicit_policy = true;
    rfc5280::ValidPolicyTreeEvaluator evaluator;

    const auto blocked =
        evaluator.evaluate({wildcard_ca, wildcard_leaf}, options);
    check_result(test_name, blocked, false,
                 rfc5280::PolicyValidationErrorCode::
                     explicit_policy_requires_nonempty_tree);
    check(blocked.valid_policy_tree.empty(), test_name,
          "the anyPolicy tree should be pruned to empty");

    auto permissive_ca =
        make_certificate({{rfc5280::kAnyPolicyOid, {}}});
    const auto permitted =
        evaluator.evaluate({permissive_ca, wildcard_leaf}, options);
    check_result(test_name, permitted, true,
                 rfc5280::PolicyValidationErrorCode::none);
    check(contains(permitted.valid_policies, kGold), test_name,
          "anyPolicy should expand to the requested Gold policy");
}

void test_inhibit_policy_mapping_zero_rejects_later_mapping() {
    const std::string test_name = "inhibitPolicyMapping zero";
    auto root = make_certificate({{kBronze, {}}});

    rfc5280::Certificate constrained_ca;
    constrained_ca.certificate_policies =
        std::vector<rfc5280::PolicyInformation>{{kBronze, {}}};
    rfc5280::PolicyConstraints constraints;
    constraints.inhibit_policy_mapping = 0U;
    constrained_ca.policy_constraints = constraints;

    rfc5280::Certificate mapped_ca;
    mapped_ca.certificate_policies =
        std::vector<rfc5280::PolicyInformation>{{kBronze, {}}};
    mapped_ca.policy_mappings =
        std::vector<rfc5280::PolicyMapping>{{kBronze, kGold}};
    auto leaf = make_certificate({{kGold, {}}});

    rfc5280::PolicyValidationOptions options;
    options.user_initial_policy_set = {kGold};
    options.initial_explicit_policy = true;
    rfc5280::ValidPolicyTreeEvaluator evaluator;

    const auto result =
        evaluator.evaluate({root, constrained_ca, mapped_ca, leaf}, options);
    check_result(test_name, result, false,
                 rfc5280::PolicyValidationErrorCode::
                     policy_mapping_inhibited);
}

void test_policy_mapping_allowed_before_counter_reaches_zero() {
    const std::string test_name = "policy mapping before zero";
    auto root = make_certificate({{kBronze, {}}});

    rfc5280::Certificate mapped_ca;
    mapped_ca.certificate_policies =
        std::vector<rfc5280::PolicyInformation>{{kBronze, {}}};
    mapped_ca.policy_mappings =
        std::vector<rfc5280::PolicyMapping>{{kBronze, kGold}};
    rfc5280::PolicyConstraints constraints;
    constraints.inhibit_policy_mapping = 1U;
    mapped_ca.policy_constraints = constraints;
    auto leaf = make_certificate({{kGold, {}}});

    rfc5280::PolicyValidationOptions options;
    options.user_initial_policy_set = {kGold};
    options.initial_explicit_policy = true;
    rfc5280::ValidPolicyTreeEvaluator evaluator;

    const auto result = evaluator.evaluate({root, mapped_ca, leaf}, options);
    check_result(test_name, result, true,
                 rfc5280::PolicyValidationErrorCode::none);
    check(contains(result.valid_policies, kGold), test_name,
          "a mapping permitted while the counter was positive must work");
}

void test_require_explicit_policy_rejects_empty_tree() {
    const std::string test_name = "requireExplicitPolicy empty tree";
    rfc5280::Certificate constrained_ca;
    constrained_ca.certificate_policies =
        std::vector<rfc5280::PolicyInformation>{{kBronze, {}}};
    rfc5280::PolicyConstraints constraints;
    constraints.require_explicit_policy = 0U;
    constrained_ca.policy_constraints = constraints;

    rfc5280::Certificate no_policies;
    rfc5280::PolicyValidationOptions options;
    options.initial_explicit_policy = false;
    options.user_initial_policy_set = {kGold};

    rfc5280::ValidPolicyTreeEvaluator evaluator;
    const auto result = evaluator.evaluate({constrained_ca, no_policies},
                                           options);
    check_result(test_name, result, false,
                 rfc5280::PolicyValidationErrorCode::
                     explicit_policy_requires_nonempty_tree);
    check(result.valid_policy_tree.empty(), test_name,
          "tree must be null after a certificate without policies");
}

void test_final_user_policy_intersection() {
    const std::string test_name = "final user intersection";
    auto root = make_certificate({{kBronze, {}}});
    auto low_leaf = make_certificate({{kBronze, {}}});

    rfc5280::PolicyValidationOptions options;
    options.user_initial_policy_set = {kGold};
    options.initial_explicit_policy = true;
    rfc5280::ValidPolicyTreeEvaluator evaluator;

    const auto requested_high =
        evaluator.evaluate({root, low_leaf}, options);
    check_result(test_name, requested_high, false,
                 rfc5280::PolicyValidationErrorCode::
                     explicit_policy_requires_nonempty_tree);
    check(requested_high.valid_policies.empty(), test_name,
          "Bronze must not satisfy the requested Gold policy");

    options.initial_explicit_policy = false;
    const auto non_explicit = evaluator.evaluate({root, low_leaf}, options);
    check_result(test_name, non_explicit, true,
                 rfc5280::PolicyValidationErrorCode::none);
    check(!non_explicit.has_acceptable_policy, test_name,
          "RFC 5280 allows a valid path with no final user policy");

    options.require_acceptable_policy = true;
    const auto policy_required =
        evaluator.evaluate({root, low_leaf}, options);
    check_result(test_name, policy_required, false,
                 rfc5280::PolicyValidationErrorCode::
                     acceptable_policy_set_empty);
}

void test_non_escalating_mapping_guard() {
    const std::string test_name = "mapping assurance guard";
    auto root = make_certificate({{kBronze, {}}});

    rfc5280::Certificate cross_cert;
    cross_cert.certificate_policies =
        std::vector<rfc5280::PolicyInformation>{{kBronze, {}}};
    cross_cert.policy_mappings =
        std::vector<rfc5280::PolicyMapping>{{kBronze, kEv}};
    auto ev_leaf = make_certificate({{kEv, {}}});

    rfc5280::PolicyValidationOptions options;
    options.user_initial_policy_set = {kEv};
    options.initial_explicit_policy = true;
    options.policy_assurance_levels[kBronze] = 1;
    options.policy_assurance_levels[kEv] = 3;
    options.enforce_non_escalating_policy_mappings = true;

    rfc5280::ValidPolicyTreeEvaluator evaluator;
    const auto result =
        evaluator.evaluate({root, cross_cert, ev_leaf}, options);
    check_result(test_name, result, false,
                 rfc5280::PolicyValidationErrorCode::
                     policy_mapping_escalation);
}

void test_any_policy_final_expansion_and_initial_inhibit() {
    const std::string test_name = "anyPolicy expansion";
    auto wildcard_leaf =
        make_certificate({{rfc5280::kAnyPolicyOid, {}}});

    rfc5280::PolicyValidationOptions options;
    options.user_initial_policy_set = {kBronze, kGold};
    options.initial_explicit_policy = true;
    rfc5280::ValidPolicyTreeEvaluator evaluator;
    const auto expanded = evaluator.evaluate({wildcard_leaf}, options);
    check_result(test_name, expanded, true,
                 rfc5280::PolicyValidationErrorCode::none);
    check(contains(expanded.valid_policies, kBronze) &&
              contains(expanded.valid_policies, kGold),
          test_name, "anyPolicy should expand to both requested policies");

    options.initial_inhibit_any_policy = true;
    const auto initial_inhibited =
        evaluator.evaluate({wildcard_leaf}, options);
    check_result(test_name, initial_inhibited, false,
                 rfc5280::PolicyValidationErrorCode::
                     explicit_policy_requires_nonempty_tree);
}

void test_seeded_user_initial_set_blocks_cross_domain_upgrade() {
    const std::string test_name = "seeded user policy set";
    auto root = make_certificate({{kBronze, {}}});

    rfc5280::Certificate cross_cert;
    cross_cert.certificate_policies =
        std::vector<rfc5280::PolicyInformation>{{kBronze, {}}};
    cross_cert.policy_mappings =
        std::vector<rfc5280::PolicyMapping>{{kBronze, kEv}};
    auto ev_leaf = make_certificate({{kEv, {}}});

    rfc5280::PolicyValidationOptions options;
    options.user_initial_policy_set = {kEv};
    options.initial_explicit_policy = true;
    options.seed_tree_with_user_policy_set = true;

    rfc5280::ValidPolicyTreeEvaluator evaluator;
    const auto result =
        evaluator.evaluate({root, cross_cert, ev_leaf}, options);
    check_result(test_name, result, false,
                 rfc5280::PolicyValidationErrorCode::
                     explicit_policy_requires_nonempty_tree);
    check(result.valid_policy_tree.empty(), test_name,
          "the low-trust root policy must not enter the tree");
}

void test_policy_tree_node_limit() {
    const std::string test_name = "policy tree node limit";
    auto wildcard_leaf =
        make_certificate({{rfc5280::kAnyPolicyOid, {}}});

    rfc5280::PolicyValidationOptions options;
    options.user_initial_policy_set = {kBronze};
    options.initial_explicit_policy = true;
    options.max_tree_nodes = 1U;
    rfc5280::ValidPolicyTreeEvaluator evaluator;

    const auto result = evaluator.evaluate({wildcard_leaf}, options);
    check_result(test_name, result, false,
                 rfc5280::PolicyValidationErrorCode::
                     policy_tree_limit_exceeded);
}

}  // namespace

int main() {
    test_three_level_federation_mapping_passes();
    test_mapping_through_any_policy_node();
    test_any_policy_is_forbidden_in_policy_mappings();
    test_inhibit_any_policy_zero_blocks_wildcard();
    test_inhibit_policy_mapping_zero_rejects_later_mapping();
    test_policy_mapping_allowed_before_counter_reaches_zero();
    test_require_explicit_policy_rejects_empty_tree();
    test_final_user_policy_intersection();
    test_non_escalating_mapping_guard();
    test_any_policy_final_expansion_and_initial_inhibit();
    test_seeded_user_initial_set_blocks_cross_domain_upgrade();
    test_policy_tree_node_limit();

    if (failures != 0) {
        std::cerr << failures << " test assertion(s) failed\n";
        return 1;
    }
    std::cout << "all valid policy tree tests passed\n";
    return 0;
}
