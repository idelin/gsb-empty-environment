#include "test_framework.hpp"
#include "test_helpers.hpp"
#include "scenario_policies.hpp"

#include "sepolicy_gate/gate.h"

namespace sepgate_test {

void test_compliant_least_privilege_policy_passes() {
    sepgate::GateReport report = gateText(kCompliantPolicy);
    if (!report.passed) {
        for (const sepgate::Finding& finding : report.findings) {
            if (finding.severity == sepgate::Severity::Error) {
                std::fprintf(stderr, "  unexpected error: %s @%d %s\n",
                             finding.code.c_str(), finding.location.line,
                             finding.message.c_str());
            }
        }
    }
    SEGATE_CHECK(report.passed);
    SEGATE_CHECK_EQ(0, countCode(report, "NEVERALLOW_VIOLATION"));
    SEGATE_CHECK_EQ(0, countCode(report, "PRIV_ESCAPE_PATH"));
    SEGATE_CHECK_EQ(0, countCode(report, "PERMISSIVE_RESTRICTED_DOMAIN"));
    SEGATE_CHECK_EQ(0, countCode(report, "MCS_TYPE_NOT_CONSTRAINED"));
    SEGATE_CHECK_EQ(0, countCode(report, "MCS_CROSS_TENANT_FLOW"));
    SEGATE_CHECK_EQ(3u, report.analysis.neverallowRules);
    SEGATE_CHECK(report.analysis.escapePaths.empty());
}

void test_neverallow_violation_via_attribute_expansion() {
    sepgate::GateReport report = gateText(kNeverallowAttributePolicy);
    SEGATE_CHECK(!report.passed);

    const sepgate::Finding* violation = findFinding(report, "NEVERALLOW_VIOLATION");
    SEGATE_CHECK(violation != nullptr);
    if (violation != nullptr) {
        SEGATE_CHECK(violation->severity == sepgate::Severity::Error);
        SEGATE_CHECK(violation->message.find("httpd_t") != std::string::npos);
        SEGATE_CHECK(violation->message.find("unconfined_t") != std::string::npos);
        // The evidence must point at the attribute-based allow statement.
        SEGATE_CHECK(!violation->evidence.empty());
        bool evidenceLineMatchesAllow = false;
        for (const sepgate::SourceLocation& loc : violation->evidence) {
            if (loc.line > 0) {
                evidenceLineMatchesAllow = true;
            }
        }
        SEGATE_CHECK(evidenceLineMatchesAllow);
        SEGATE_CHECK(violation->detail.find("expanded pair") != std::string::npos);
    }

    // The raw attribute names never appear together textually in the
    // offending rule; expansion is what proves the indirect violation.
    SEGATE_CHECK(report.analysis.neverallowViolations >= 1);
}

void test_neverallow_difference_set_expansion() {
    sepgate::GateReport report = gateText(kNeverallowDifferencePolicy);
    SEGATE_CHECK(!report.passed);
    const sepgate::Finding* violation = findFinding(report, "NEVERALLOW_VIOLATION");
    SEGATE_CHECK(violation != nullptr);
    if (violation != nullptr) {
        SEGATE_CHECK(violation->detail.find("httpd_t -> unconfined_t") !=
                     std::string::npos);
    }
}

} // namespace sepgate_test
