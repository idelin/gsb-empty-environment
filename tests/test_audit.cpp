#include "test_framework.hpp"
#include "test_helpers.hpp"
#include "scenario_policies.hpp"

#include "sepolicy_gate/gate.h"

#include <algorithm>

namespace sepgate_test {

void test_restricted_domain_permissive_blocked() {
    sepgate::GateReport report = gateText(kPermissiveHttpdPolicy);
    SEGATE_CHECK(!report.passed);

    const sepgate::Finding* finding =
        findFinding(report, "PERMISSIVE_RESTRICTED_DOMAIN");
    SEGATE_CHECK(finding != nullptr);
    if (finding != nullptr) {
        SEGATE_CHECK(finding->severity == sepgate::Severity::Error);
        SEGATE_CHECK(finding->message.find("httpd_t") != std::string::npos);
        SEGATE_CHECK(finding->location.line > 0);
    }
    SEGATE_CHECK_EQ(1u, report.analysis.permissiveCount);
}

void test_permissive_whitelist_accepts_registered_domain() {
    sepgate::GateOptions options;
    options.permissiveWhitelist = {"migration_audit_t"};
    sepgate::GateReport report = gateText(kPermissiveWhitelistOkPolicy, options);
    SEGATE_CHECK(report.passed);
    SEGATE_CHECK_EQ(0, countCode(report, "PERMISSIVE_RESTRICTED_DOMAIN"));
    SEGATE_CHECK_EQ(0, countCode(report, "PERMISSIVE_NOT_WHITELISTED"));
}

void test_permissive_whitelist_rejects_unregistered_domain() {
    sepgate::GateOptions options;
    options.permissiveWhitelist = {"allowed_migration_t"};
    sepgate::GateReport report = gateText(kPermissiveWhitelistBadPolicy, options);
    SEGATE_CHECK(!report.passed);
    const sepgate::Finding* finding =
        findFinding(report, "PERMISSIVE_NOT_WHITELISTED");
    SEGATE_CHECK(finding != nullptr);
    if (finding != nullptr) {
        SEGATE_CHECK(finding->message.find("rogue_perm_t") != std::string::npos);
    }
}

void test_mcs_cross_tenant_isolation_audit() {
    // Bad policy: c1 tenant A and c2 tenant B mutual access, no constraint.
    sepgate::GateReport bad = gateText(kMcsCrossTenantBadPolicy);
    SEGATE_CHECK(!bad.passed);
    SEGATE_CHECK(hasCode(bad, "MCS_TYPE_NOT_CONSTRAINED"));
    SEGATE_CHECK(hasCode(bad, "MCS_CROSS_TENANT_FLOW"));
    SEGATE_CHECK(countCode(bad, "MCS_TYPE_NOT_CONSTRAINED") >= 2);
    SEGATE_CHECK(countCode(bad, "MCS_CROSS_TENANT_FLOW") >= 2);

    const sepgate::Finding* flow = findFinding(bad, "MCS_CROSS_TENANT_FLOW");
    if (flow != nullptr) {
        SEGATE_CHECK(flow->message.find("c1") != std::string::npos);
        SEGATE_CHECK(flow->message.find("c2") != std::string::npos);
        SEGATE_CHECK(flow->message.find("mcs_constrained_type") !=
                     std::string::npos);
    }

    // Good policy: both tenant types carry mcs_constrained_type; the kernel
    // MCS boundary enforces isolation, so no Error-level MCS finding remains.
    sepgate::GateReport good = gateText(kMcsCrossTenantGoodPolicy);
    int mcsErrors = 0;
    for (const sepgate::Finding& finding : good.findings) {
        if (finding.severity == sepgate::Severity::Error &&
            (finding.code == "MCS_TYPE_NOT_CONSTRAINED" ||
             finding.code == "MCS_CROSS_TENANT_FLOW")) {
            ++mcsErrors;
        }
    }
    SEGATE_CHECK_EQ(0, mcsErrors);
    SEGATE_CHECK(good.passed);
    SEGATE_CHECK(hasCode(good, "MCS_CROSS_TENANT_ALLOW")); // informational

    // Single shared container type spanning c1,c2 without the attribute is
    // also caught as a cross-tenant self-access risk.
    sepgate::GateReport single = gateText(kMcsSingleContainerBadPolicy);
    SEGATE_CHECK(!single.passed);
    SEGATE_CHECK(hasCode(single, "MCS_TYPE_NOT_CONSTRAINED"));
    SEGATE_CHECK(hasCode(single, "MCS_CROSS_TENANT_FLOW"));
}

} // namespace sepgate_test
