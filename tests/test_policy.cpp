#include "policy_fixture.hpp"

#include "selinux_guard/selinux_policy_guard.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

struct TestState {
    int checks = 0;
    int failures = 0;
};

void check(TestState &state, bool condition, const char *expression, int line)
{
    ++state.checks;
    if (!condition) {
        ++state.failures;
        std::cerr << "FAIL line " << line << ": " << expression << "\n";
    }
}

#define CHECK(state, expression) check((state), (expression), #expression, __LINE__)

bool has_permission(const selinux_guard::NeverallowViolation &violation,
                    const std::string &permission)
{
    return std::find(violation.permissions.begin(), violation.permissions.end(), permission) !=
           violation.permissions.end();
}

bool has_source(const selinux_guard::NeverallowViolation &violation,
                const std::string &source)
{
    return std::find(violation.source_types.begin(), violation.source_types.end(), source) !=
           violation.source_types.end();
}

const selinux_guard::NeverallowViolation *find_violation(
    const selinux_guard::NeverallowReport &report, const std::string &source,
    const std::string &target, const std::string &object_class, const std::string &permission)
{
    for (const selinux_guard::NeverallowViolation &violation : report.violations) {
        if (has_source(violation, source) &&
            std::find(violation.target_types.begin(), violation.target_types.end(), target) !=
                violation.target_types.end() &&
            violation.target_class == object_class && has_permission(violation, permission)) {
            return &violation;
        }
    }
    return nullptr;
}

const selinux_guard::HighRiskGrant *find_grant(const selinux_guard::HighRiskReport &report,
                                               const std::string &source,
                                               const std::string &object_class,
                                               const std::string &permission)
{
    for (const selinux_guard::HighRiskGrant &grant : report.grants) {
        if (grant.source_type == source && grant.target_class == object_class &&
            grant.permission == permission) {
            return &grant;
        }
    }
    return nullptr;
}

void test_version_and_symbol_decoding(TestState &state)
{
    for (std::uint32_t version = 30U; version <= 33U; ++version) {
        const std::vector<std::uint8_t> payload = selinux_guard_test::make_policy(version);
        const selinux_guard::Result<selinux_guard::Policy> parsed =
            selinux_guard::Policy::parse(selinux_guard::ByteView(payload));
        CHECK(state, parsed.has_value());
        if (!parsed) {
            std::cerr << parsed.error().describe() << "\n";
            continue;
        }
        CHECK(state, parsed->version() == version);
        CHECK(state, parsed->configuration_flags() == 0U);
    }

    const std::vector<std::uint8_t> payload = selinux_guard_test::make_policy(33U);
    const selinux_guard::Result<selinux_guard::Policy> parsed =
        selinux_guard::Policy::parse(selinux_guard::ByteView(payload));
    CHECK(state, parsed.has_value());
    if (!parsed) {
        return;
    }
    const selinux_guard::Policy &policy = parsed.value();
    CHECK(state, policy.object_classes().size() == 4U);
    CHECK(state, policy.common_permissions().size() == 1U);
    CHECK(state, policy.types().size() == 10U);
    CHECK(state, policy.type_attributes().size() == 3U);
    CHECK(state, policy.roles().size() == 2U);
    CHECK(state, policy.users().size() == 1U);
    CHECK(state, policy.booleans().size() == 1U);
    CHECK(state, policy.avtab_rules().size() == 12U);
    CHECK(state, policy.conditionals().size() == 1U);
    CHECK(state, policy.filename_transitions().size() == 1U);

    const selinux_guard::ObjectClass *file = policy.find_object_class("file");
    CHECK(state, file != nullptr);
    if (file != nullptr) {
        CHECK(state, file->common_name == "file_common");
        CHECK(state, policy.permission_mask(*file, "write") == (1U << 3U));
        CHECK(state, policy.permission_mask(*file, "entrypoint") == (1U << 5U));
    }
    const selinux_guard::ObjectClass *chr_file = policy.find_object_class("chr_file");
    CHECK(state, chr_file != nullptr);
    if (chr_file != nullptr) {
        CHECK(state, policy.permission_mask(*chr_file, "ioctl") == (1U << 1U));
    }

    const selinux_guard::TypeAttribute *app_domain =
        policy.find_type_attribute("app_domain");
    CHECK(state, app_domain != nullptr);
    if (app_domain != nullptr) {
        CHECK(state, app_domain->members.size() == 2U);
        const std::vector<std::uint32_t> expanded = policy.expand_type(app_domain->value);
        CHECK(state, expanded.size() == 2U);
        CHECK(state, std::find(expanded.begin(), expanded.end(), 1U) != expanded.end());
        CHECK(state, std::find(expanded.begin(), expanded.end(), 2U) != expanded.end());
    }
    const selinux_guard::BooleanSymbol *hidden = policy.find_boolean("hidden_grant");
    CHECK(state, hidden != nullptr);
    if (hidden != nullptr) {
        CHECK(state, !hidden->state);
    }
    const selinux_guard::RoleSymbol *object_role = policy.find_role("object_r");
    CHECK(state, object_role != nullptr);
    if (object_role != nullptr) {
        CHECK(state, object_role->dominates.empty());
        CHECK(state, object_role->types.size() == 10U);
        CHECK(state, std::find(object_role->types.begin(), object_role->types.end(), 10U) !=
                         object_role->types.end());
    }
    const selinux_guard::UserSymbol *system_user = policy.find_user("system_u");
    CHECK(state, system_user != nullptr);
    if (system_user != nullptr) {
        CHECK(state, system_user->roles.size() == 2U);
        CHECK(state, system_user->roles[0U] == 1U);
        CHECK(state, system_user->roles[1U] == 2U);
    }
    const selinux_guard::Conditional &conditional = policy.conditionals()[0];
    CHECK(state, conditional.true_rules.size() == 1U);
    CHECK(state, conditional.false_rules.size() == 1U);
    CHECK(state, conditional.expression.op == selinux_guard::CondOp::boolean);
    CHECK(state, policy.filename_transitions()[0].name == "helper");
    CHECK(state, policy.filename_transitions()[0].result_type == 5U);

    bool saw_audit_deny = false;
    bool saw_xperm = false;
    for (const selinux_guard::AvRule &rule : policy.avtab_rules()) {
        if (rule.specified == selinux_guard::kAvtabAuditDeny) {
            saw_audit_deny = true;
        }
        if (rule.is_xperms_allowed() && rule.has_extended_permissions) {
            saw_xperm = true;
            CHECK(state, rule.extended_driver == 1U);
            CHECK(state, rule.extended_permissions[0] == 33U);
            CHECK(state, rule.extended_permissions[3] == (std::uint64_t{1U} << 63U));
        }
    }
    CHECK(state, saw_audit_deny);
    CHECK(state, saw_xperm);
}

void test_payload_rejection(TestState &state)
{
    const std::vector<std::uint8_t> valid = selinux_guard_test::make_policy(33U);

    std::vector<std::uint8_t> payload = valid;
    selinux_guard_test::patch_u32(payload, 0U, 0xDEADBEEFU);
    auto result = selinux_guard::Policy::parse(selinux_guard::ByteView(payload));
    CHECK(state, !result.has_value());
    CHECK(state, result.error().code == selinux_guard::ErrorCode::bad_magic);

    payload = valid;
    payload[4U] = static_cast<std::uint8_t>('X');
    result = selinux_guard::Policy::parse(selinux_guard::ByteView(payload));
    CHECK(state, !result.has_value());
    CHECK(state, result.error().code == selinux_guard::ErrorCode::bad_policy_identifier);

    payload = valid;
    selinux_guard_test::patch_u32(payload, 12U, 29U);
    result = selinux_guard::Policy::parse(selinux_guard::ByteView(payload));
    CHECK(state, !result.has_value());
    CHECK(state, result.error().code == selinux_guard::ErrorCode::unsupported_version);

    payload = valid;
    selinux_guard_test::patch_u32(payload, 12U, 34U);
    result = selinux_guard::Policy::parse(selinux_guard::ByteView(payload));
    CHECK(state, !result.has_value());
    CHECK(state, result.error().code == selinux_guard::ErrorCode::unsupported_version);

    payload = valid;
    selinux_guard_test::patch_u32(payload, 16U, 0x80000000U);
    result = selinux_guard::Policy::parse(selinux_guard::ByteView(payload));
    CHECK(state, !result.has_value());
    CHECK(state, result.error().code == selinux_guard::ErrorCode::invalid_configuration);

    payload = valid;
    selinux_guard_test::patch_u32(payload, 24U, 0xFFFFFFFFU);
    result = selinux_guard::Policy::parse(selinux_guard::ByteView(payload));
    CHECK(state, !result.has_value());
    CHECK(state, result.error().code == selinux_guard::ErrorCode::excessive_allocation);

    const std::vector<std::size_t> truncation_points = {
        0U, 1U, 3U, 4U, 7U, 8U, 11U, 12U, 15U, 16U, 19U, 20U, 24U,
        valid.size() / 2U, valid.size() - 1U};
    for (std::size_t length : truncation_points) {
        const auto truncated = selinux_guard::Policy::parse(
            selinux_guard::ByteView(valid.data(), length));
        CHECK(state, !truncated.has_value());
        CHECK(state, truncated.error().code == selinux_guard::ErrorCode::truncated_payload ||
                         truncated.error().code == selinux_guard::ErrorCode::malformed_payload);
    }

    payload = valid;
    payload.push_back(0xFFU);
    result = selinux_guard::Policy::parse(selinux_guard::ByteView(payload));
    CHECK(state, !result.has_value());
    CHECK(state, result.error().code == selinux_guard::ErrorCode::trailing_data);
}

void test_neverallow_matching(TestState &state)
{
    const std::vector<std::uint8_t> payload = selinux_guard_test::make_policy(33U);
    const auto parsed = selinux_guard::Policy::parse(selinux_guard::ByteView(payload));
    CHECK(state, parsed.has_value());
    if (!parsed) {
        return;
    }
    const selinux_guard::PolicyVerifier verifier(parsed.value());

    const selinux_guard::NeverallowAssertion direct{
        {"untrusted_app"}, {"init_t"}, "process", {"ptrace"}};
    const selinux_guard::NeverallowReport direct_report =
        verifier.check_neverallows({direct});
    CHECK(state, direct_report.issues.empty());
    CHECK(state, direct_report.violations.size() == 1U);
    if (direct_report.violations.size() == 1U) {
        const selinux_guard::NeverallowViolation &violation = direct_report.violations[0];
        CHECK(state, has_source(violation, "untrusted_app"));
        CHECK(state, !violation.via_attribute_expansion);
        CHECK(state, !violation.in_conditional_branch);
        CHECK(state, !violation.extended_permissions);
    }

    const selinux_guard::NeverallowAssertion inherited{
        {"untrusted_app"}, {"init_t"}, "security", {"setenforce"}};
    const selinux_guard::NeverallowReport inherited_report =
        verifier.check_neverallows({inherited});
    CHECK(state, inherited_report.issues.empty());
    CHECK(state, inherited_report.violations.size() == 1U);
    if (inherited_report.violations.size() == 1U) {
        const selinux_guard::NeverallowViolation &violation = inherited_report.violations[0];
        CHECK(state, violation.via_attribute_expansion);
        CHECK(state, has_source(violation, "untrusted_app"));
        CHECK(state, std::find(violation.target_types.begin(), violation.target_types.end(),
                               "init_t") != violation.target_types.end());
        CHECK(state, has_permission(violation, "setenforce"));
    }

    const selinux_guard::NeverallowAssertion xperm_assertion{
        {"untrusted_app"}, {"device_t"}, "chr_file", {"ioctl"}};
    const selinux_guard::NeverallowReport xperm_report =
        verifier.check_neverallows({xperm_assertion});
    CHECK(state, xperm_report.issues.empty());
    CHECK(state, xperm_report.violations.size() == 2U);
    std::size_t extended_count = 0U;
    for (const selinux_guard::NeverallowViolation &violation : xperm_report.violations) {
        if (violation.extended_permissions) {
            ++extended_count;
            CHECK(state, violation.ioctl_driver == 1U);
            CHECK(state, has_permission(violation, "xperm:1:0"));
            CHECK(state, has_permission(violation, "xperm:1:5"));
            CHECK(state, has_permission(violation, "xperm:1:255"));
        }
    }
    CHECK(state, extended_count == 1U);

    const selinux_guard::NeverallowAssertion explicit_xperm{
        {"untrusted_app"}, {"device_t"}, "chr_file", {"xperm:1:5"}};
    const selinux_guard::NeverallowReport explicit_xperm_report =
        verifier.check_neverallows({explicit_xperm});
    CHECK(state, explicit_xperm_report.issues.empty());
    CHECK(state, explicit_xperm_report.violations.size() == 1U);
    if (explicit_xperm_report.violations.size() == 1U) {
        CHECK(state, explicit_xperm_report.violations[0].extended_permissions);
        CHECK(state, explicit_xperm_report.violations[0].permissions.size() == 1U);
        CHECK(state, has_permission(explicit_xperm_report.violations[0], "xperm:1:5"));
    }

    const selinux_guard::NeverallowAssertion high_xperm{
        {"untrusted_app"}, {"device_t"}, "chr_file", {"xperm:1:255"}};
    const selinux_guard::NeverallowReport high_xperm_report =
        verifier.check_neverallows({high_xperm});
    CHECK(state, high_xperm_report.issues.empty());
    CHECK(state, high_xperm_report.violations.size() == 1U);
    if (high_xperm_report.violations.size() == 1U) {
        CHECK(state, has_permission(high_xperm_report.violations[0], "xperm:1:255"));
    }
}

void test_conditional_boolean_analysis(TestState &state)
{
    const std::vector<std::uint8_t> payload = selinux_guard_test::make_policy(33U);
    const auto parsed = selinux_guard::Policy::parse(selinux_guard::ByteView(payload));
    CHECK(state, parsed.has_value());
    if (!parsed) {
        return;
    }

    const selinux_guard::NeverallowAssertion true_branch{
        {"httpd_t"}, {"kernel_t"}, "security", {"load_policy"}};
    const selinux_guard::NeverallowAssertion false_branch{
        {"untrusted_app"}, {"kernel_t"}, "security", {"load_policy"}};

    const selinux_guard::PolicyVerifier default_verifier(parsed.value());
    const selinux_guard::NeverallowReport default_true =
        default_verifier.check_neverallows({true_branch});
    const selinux_guard::NeverallowReport default_false =
        default_verifier.check_neverallows({false_branch});
    CHECK(state, default_true.violations.empty());
    CHECK(state, default_false.violations.size() == 1U);
    if (default_false.violations.size() == 1U) {
        CHECK(state, default_false.violations[0].in_conditional_branch);
        CHECK(state, !default_false.violations[0].branch_value);
    }

    selinux_guard::BooleanConfiguration hidden_true = selinux_guard::BooleanConfiguration::explicit_values(
        {{"hidden_grant", true}});
    const selinux_guard::PolicyVerifier true_verifier(parsed.value(), std::move(hidden_true));
    const selinux_guard::NeverallowReport true_report =
        true_verifier.check_neverallows({true_branch});
    const selinux_guard::NeverallowReport false_hidden =
        true_verifier.check_neverallows({false_branch});
    CHECK(state, true_report.violations.size() == 1U);
    CHECK(state, false_hidden.violations.empty());
    if (true_report.violations.size() == 1U) {
        CHECK(state, true_report.violations[0].in_conditional_branch);
        CHECK(state, true_report.violations[0].branch_value);
    }

    const selinux_guard::PolicyVerifier worst_case_verifier(
        parsed.value(), selinux_guard::BooleanConfiguration::worst_case());
    const selinux_guard::NeverallowReport both_report =
        worst_case_verifier.check_neverallows({true_branch, false_branch});
    CHECK(state, both_report.violations.size() == 2U);
    const selinux_guard::NeverallowViolation *true_violation =
        find_violation(both_report, "httpd_t", "kernel_t", "security", "load_policy");
    const selinux_guard::NeverallowViolation *false_violation =
        find_violation(both_report, "untrusted_app", "kernel_t", "security", "load_policy");
    CHECK(state, true_violation != nullptr);
    CHECK(state, false_violation != nullptr);
    if (true_violation != nullptr) {
        CHECK(state, true_violation->branch_value);
    }
    if (false_violation != nullptr) {
        CHECK(state, !false_violation->branch_value);
    }
}

void test_high_risk_permissions(TestState &state)
{
    const std::vector<std::uint8_t> payload = selinux_guard_test::make_policy(33U);
    const auto parsed = selinux_guard::Policy::parse(selinux_guard::ByteView(payload));
    CHECK(state, parsed.has_value());
    if (!parsed) {
        return;
    }
    const selinux_guard::PolicyVerifier verifier(parsed.value());
    const selinux_guard::HighRiskReport report = verifier.check_high_risk();
    CHECK(state, report.issues.empty());
    CHECK(state, find_grant(report, "untrusted_app", "security", "setenforce") != nullptr);
    CHECK(state, find_grant(report, "untrusted_app", "security", "load_policy") != nullptr);
    CHECK(state, find_grant(report, "untrusted_app", "process", "ptrace") != nullptr);

    const selinux_guard::HighRiskGrant *load_policy =
        find_grant(report, "untrusted_app", "security", "load_policy");
    if (load_policy != nullptr) {
        CHECK(state, load_policy->conditional);
        CHECK(state, !load_policy->branch_value);
    }
}

void test_domain_transition_graph(TestState &state)
{
    const std::vector<std::uint8_t> payload = selinux_guard_test::make_policy(33U);
    const auto parsed = selinux_guard::Policy::parse(selinux_guard::ByteView(payload));
    CHECK(state, parsed.has_value());
    if (!parsed) {
        return;
    }
    const selinux_guard::PolicyVerifier verifier(parsed.value());
    const selinux_guard::DomainReport report =
        verifier.analyze_domain_transitions({"untrusted_app"}, {"init_t"});
    CHECK(state, report.issues.empty());
    CHECK(state, report.transitions.size() == 2U);
    CHECK(state, report.escalation_paths.size() == 1U);
    if (report.escalation_paths.size() == 1U) {
        const selinux_guard::EscalationPath &path = report.escalation_paths[0];
        CHECK(state, path.start_domain == "untrusted_app");
        CHECK(state, path.protected_domain == "init_t");
        CHECK(state, path.domains.size() == 3U);
        CHECK(state, path.domains[0U] == "untrusted_app");
        CHECK(state, path.domains[1U] == "helper_t");
        CHECK(state, path.domains[2U] == "init_t");
        CHECK(state, path.edges.size() == 2U);
    }
    CHECK(state, !report.entrypoint_injections.empty());
    bool saw_privileged_entrypoint_write = false;
    for (const selinux_guard::EntrypointInjection &injection : report.entrypoint_injections) {
        CHECK(state, injection.start_domain == "untrusted_app");
        CHECK(state, injection.protected_domain == "init_t");
        if (injection.entrypoint_type == "init_exec_t") {
            saw_privileged_entrypoint_write = true;
            CHECK(state, injection.domains.size() == 3U);
            CHECK(state, !injection.conditional_write);
        }
    }
    CHECK(state, saw_privileged_entrypoint_write);

    const selinux_guard::DomainReport safe_report =
        verifier.analyze_domain_transitions({"httpd_t"}, {"init_t"});
    CHECK(state, safe_report.issues.empty());
    CHECK(state, safe_report.escalation_paths.empty());
    CHECK(state, safe_report.entrypoint_injections.empty());

    const selinux_guard::DomainReport kernel_report =
        verifier.analyze_domain_transitions({"untrusted_app"}, {"kernel_t"});
    CHECK(state, kernel_report.issues.empty());
    CHECK(state, kernel_report.escalation_paths.empty());
}

void test_combined_verification(TestState &state)
{
    const std::vector<std::uint8_t> payload = selinux_guard_test::make_policy(33U);
    const auto parsed = selinux_guard::Policy::parse(selinux_guard::ByteView(payload));
    CHECK(state, parsed.has_value());
    if (!parsed) {
        return;
    }
    const selinux_guard::PolicyVerifier verifier(parsed.value());
    const std::vector<selinux_guard::NeverallowAssertion> assertions{
        {{"untrusted_app"}, {"init_t"}, "security", {"setenforce"}},
        {{"untrusted_app"}, {"init_t"}, "process", {"ptrace"}},
    };
    const selinux_guard::SecurityVerificationReport report =
        verifier.verify(assertions, {"untrusted_app"}, {"init_t"});
    CHECK(state, report.neverallow.violations.size() == 2U);
    CHECK(state, !report.high_risk.grants.empty());
    CHECK(state, !report.domains.escalation_paths.empty());
    CHECK(state, !report.domains.entrypoint_injections.empty());
    CHECK(state, !report.clean());
    CHECK(state, report.all_issues().empty());
}

} // namespace

int main()
{
    TestState state;
    test_version_and_symbol_decoding(state);
    test_payload_rejection(state);
    test_neverallow_matching(state);
    test_conditional_boolean_analysis(state);
    test_high_risk_permissions(state);
    test_domain_transition_graph(state);
    test_combined_verification(state);

    if (state.failures != 0) {
        std::cerr << state.failures << " of " << state.checks << " checks failed\n";
        return 1;
    }
    std::cout << "all " << state.checks << " checks passed\n";
    return 0;
}
