#include "test_framework.hpp"
#include "test_helpers.hpp"
#include "scenario_policies.hpp"

#include "sepolicy_gate/gate.h"
#include "sepolicy_gate/parser.h"
#include "sepolicy_gate/model.h"

namespace sepgate_test {

void test_parser_and_attribute_expansion() {
    sepgate::ParseResult parsed = sepgate::parsePolicyText(kParserCoveragePolicy,
                                                           "coverage.te");
    SEGATE_CHECK(parsed.ok);
    if (!parsed.ok) {
        for (const sepgate::Finding& f : parsed.diagnostics) {
            std::fprintf(stderr, "  parse diag: %s %s\n", f.code.c_str(),
                         f.message.c_str());
        }
    }

    const sepgate::Policy& policy = parsed.policy;
    SEGATE_CHECK_EQ(4u, policy.types.size());
    SEGATE_CHECK_EQ(2u, policy.attributes.size());
    SEGATE_CHECK_EQ(1u, policy.roles.size());
    SEGATE_CHECK_EQ(1u, policy.users.size());
    SEGATE_CHECK_EQ(2u, policy.roleTypes.size()); // roletype r_web httpd_t www_t
    SEGATE_CHECK_EQ(1u, policy.userRoles.size());
    SEGATE_CHECK_EQ(1u, policy.permissive.size());
    SEGATE_CHECK_EQ(1u, policy.mcsLabels.size()); // one label statement, two cats
    SEGATE_CHECK_EQ(5u, policy.rules.size());

    // Rule kinds are parsed in document order.
    SEGATE_CHECK(policy.rules[0].kind == sepgate::RuleKind::Allow);
    SEGATE_CHECK(policy.rules[1].kind == sepgate::RuleKind::DontAudit);
    SEGATE_CHECK(policy.rules[2].kind == sepgate::RuleKind::AuditAllow);
    SEGATE_CHECK(policy.rules[3].kind == sepgate::RuleKind::NeverAllow);
    SEGATE_CHECK(policy.rules[4].kind == sepgate::RuleKind::TypeTransition);
    SEGATE_CHECK_STR_EQ("process", policy.rules[0].clazz);
    SEGATE_CHECK_STR_EQ("www_worker_t", policy.rules[4].transitionDefault);

    // Line tracking: the first statement starts on line 1 because the raw
    // string content begins immediately after the delimiter.
    SEGATE_CHECK(policy.rules[0].loc.line >= 1);
    SEGATE_CHECK_STR_EQ("coverage.te", policy.rules[0].loc.file);

    sepgate::ResolvedPolicy resolved = sepgate::resolvePolicy(policy);
    SEGATE_CHECK(resolved.diagnostics.empty());
    if (!resolved.diagnostics.empty()) {
        for (const sepgate::Finding& f : resolved.diagnostics) {
            std::fprintf(stderr, "  resolve diag: %s %s\n", f.code.c_str(),
                         f.message.c_str());
        }
    }

    // Attribute expansion table form `attribute web_attr { httpd_t www_t };`
    // plus `typeattribute www_t web_attr;` merge into one membership set.
    auto webIt = resolved.attrMembers.find("web_attr");
    SEGATE_CHECK(webIt != resolved.attrMembers.end());
    if (webIt != resolved.attrMembers.end()) {
        SEGATE_CHECK_EQ(2u, webIt->second.size());
        SEGATE_CHECK(webIt->second.count("httpd_t") != 0);
        SEGATE_CHECK(webIt->second.count("www_t") != 0);
    }
    auto domainIt = resolved.attrMembers.find("domain");
    SEGATE_CHECK(domainIt != resolved.attrMembers.end());
    if (domainIt != resolved.attrMembers.end()) {
        SEGATE_CHECK(domainIt->second.count("httpd_t") != 0);
        SEGATE_CHECK(domainIt->second.count("www_t") == 0);
        SEGATE_CHECK(domainIt->second.count("init_t") == 0);
    }

    // Permissive brace set expands to the concrete member.
    SEGATE_CHECK_EQ(1u, resolved.permissiveTypes.size());
    SEGATE_CHECK(resolved.permissiveTypes.count("www_t") != 0);

    // MCS categories accumulate across the brace list.
    auto mcsIt = resolved.mcsCategories.find("httpd_t");
    SEGATE_CHECK(mcsIt != resolved.mcsCategories.end());
    if (mcsIt != resolved.mcsCategories.end()) {
        SEGATE_CHECK_EQ(2u, mcsIt->second.size());
        SEGATE_CHECK(mcsIt->second.count("c1") != 0);
        SEGATE_CHECK(mcsIt->second.count("c2") != 0);
    }

    // The braced allow expands into concrete source pairs.
    std::size_t transitionPairs = 0;
    for (const sepgate::ConcreteRule& rule : resolved.rules) {
        if (rule.kind == sepgate::RuleKind::Allow && rule.clazz == "process" &&
            rule.target == "init_t") {
            ++transitionPairs;
            SEGATE_CHECK(rule.source == "httpd_t" || rule.source == "www_t");
            SEGATE_CHECK(rule.perms.count("transition") != 0);
        }
    }
    SEGATE_CHECK_EQ(2u, transitionPairs);

    // Difference expression `{ domain -init_t }` expands excluding init_t.
    sepgate::SetExprPtr diff = sepgate::SetExpr::difference(
        sepgate::SetExpr::atom("domain"), sepgate::SetExpr::atom("init_t"));
    std::set<std::string> expanded = sepgate::evaluateSet(*diff, resolved);
    SEGATE_CHECK(expanded.count("httpd_t") != 0);
    SEGATE_CHECK(expanded.count("init_t") == 0);

    // Complement relative to the universe of declared types.
    sepgate::SetExprPtr complement =
        sepgate::SetExpr::complement(sepgate::SetExpr::atom("init_t"));
    std::set<std::string> complemented = sepgate::evaluateSet(*complement, resolved);
    SEGATE_CHECK(complemented.count("init_t") == 0);
    SEGATE_CHECK(complemented.count("httpd_t") != 0);
    SEGATE_CHECK_EQ(resolved.allTypes.size() - 1, complemented.size());

    // Malformed statements produce parse errors instead of crashing.
    sepgate::ParseResult bad =
        sepgate::parsePolicyText("allow httpd_t init_t:process;\n", "bad.te");
    SEGATE_CHECK(!bad.ok);

    sepgate::ParseResult unknown =
        sepgate::parsePolicyText("frobnicate a b;\n", "unknown.te");
    SEGATE_CHECK(!unknown.ok);
    bool sawParseError = false;
    for (const sepgate::Finding& f : unknown.diagnostics) {
        if (f.code == "PARSE_ERROR") {
            sawParseError = true;
        }
    }
    SEGATE_CHECK(sawParseError);

    // Missing file is an IO diagnostic, not a crash.
    sepgate::ParseResult missing = sepgate::parsePolicyFile("/nonexistent/path/policy.te");
    SEGATE_CHECK(!missing.ok);
}

#ifdef SEGATE_EXAMPLES_DIR

void test_shipped_example_files_via_file_api() {
    const std::string dir = SEGATE_EXAMPLES_DIR;

    sepgate::GateReport compliant =
        sepgate::runGateFile(dir + "/compliant_minimal.te");
    SEGATE_CHECK(compliant.passed);

    sepgate::GateReport neverallow =
        sepgate::runGateFile(dir + "/neverallow_attribute_violation.te");
    SEGATE_CHECK(!neverallow.passed);
    SEGATE_CHECK(hasCode(neverallow, "NEVERALLOW_VIOLATION"));

    sepgate::GateReport escape =
        sepgate::runGateFile(dir + "/two_hop_escape.te");
    SEGATE_CHECK(hasCode(escape, "PRIV_ESCAPE_PATH"));
    if (!escape.analysis.escapePaths.empty()) {
        const auto& nodes = escape.analysis.escapePaths.front().nodes;
        SEGATE_CHECK(nodes.size() == 3 && nodes[0] == "httpd_t" &&
                     nodes[1] == "httpd_cgi_t" && nodes[2] == "init_t");
    }

    sepgate::GateReport permissive =
        sepgate::runGateFile(dir + "/permissive_httpd.te");
    SEGATE_CHECK(hasCode(permissive, "PERMISSIVE_RESTRICTED_DOMAIN"));

    sepgate::GateReport mcsBad =
        sepgate::runGateFile(dir + "/mcs_cross_tenant.te");
    SEGATE_CHECK(hasCode(mcsBad, "MCS_CROSS_TENANT_FLOW"));
    SEGATE_CHECK(hasCode(mcsBad, "MCS_TYPE_NOT_CONSTRAINED"));

    sepgate::GateReport mcsGood =
        sepgate::runGateFile(dir + "/mcs_compliant.te");
    SEGATE_CHECK(mcsGood.passed);

    sepgate::GateReport injection =
        sepgate::runGateFile(dir + "/injection_ptrace.te");
    SEGATE_CHECK(hasCode(injection, "PRIV_ESCAPE_PATH"));

    sepgate::GateReport policyControl =
        sepgate::runGateFile(dir + "/policy_self_modification.te");
    SEGATE_CHECK(hasCode(policyControl, "PRIV_ESCAPE_PATH"));
}

#endif // SEGATE_EXAMPLES_DIR

} // namespace sepgate_test
