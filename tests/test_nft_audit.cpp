#include "nft_audit.hpp"

#include <iostream>
#include <string>
#include <vector>

using namespace nft_audit;

namespace {

int g_failures = 0;

#define CHECK_TRUE(condition)                                                          \
    do {                                                                               \
        if (!(condition)) {                                                            \
            std::cerr << "CHECK failed at " << __FILE__ << ':' << __LINE__              \
                      << ": " #condition << '\n';                                      \
            ++g_failures;                                                              \
        }                                                                              \
    } while (false)

int countCode(const AuditReport& report, IssueCode code) {
    return static_cast<int>(report.byCode(code).size());
}

const Issue* firstCode(const AuditReport& report, IssueCode code) {
    const std::vector<const Issue*> issues = report.byCode(code);
    return issues.empty() ? nullptr : issues.front();
}

void testIntervalSemantics() {
    const std::vector<Interval> merged =
        normalizeIntervals(std::vector<Interval>{{10, 20}, {15, 30}, {40, 50}});
    CHECK_TRUE(merged.size() == 2);
    CHECK_TRUE(merged[0].lo == 10 && merged[0].hi == 30);
    CHECK_TRUE(merged[1].lo == 40 && merged[1].hi == 50);

    Interval metadata{};
    CHECK_TRUE(parseIpv4Interval("169.254.169.254", metadata));
    CHECK_TRUE(metadata.lo == 0xa9fea9feU);
    CHECK_TRUE(metadata.hi == metadata.lo);

    Interval cidr{};
    CHECK_TRUE(parseIpv4Interval("10.0.0.0/24", cidr));
    CHECK_TRUE(cidr.lo == 0x0a000000U);
    CHECK_TRUE(cidr.hi == 0x0a0000ffU);

    CHECK_TRUE(intervalSetCovers(std::vector<Interval>{{0, 65535}},
                                 std::vector<Interval>{{22, 22}, {2379, 2379}}));
    CHECK_TRUE(!intervalSetCovers(std::vector<Interval>{{22, 22}},
                                  std::vector<Interval>{{22, 23}}));
    const std::vector<Interval> intersection =
        intersectIntervals(std::vector<Interval>{{10, 20}}, std::vector<Interval>{{15, 30}});
    CHECK_TRUE(intersection.size() == 1 && intersection[0].lo == 15 &&
               intersection[0].hi == 20);
}

void testMultiPriorityCrossTableShadow() {
    PolicyModel model;

    Table later_table;
    later_table.name = "team-b";
    Chain sensitive;
    sensitive.table = "team-b";
    sensitive.name = "sensitive-input";
    sensitive.kind = ChainKind::Base;
    sensitive.hook = HookType::Input;
    sensitive.has_priority = true;
    sensitive.priority = 10;
    sensitive.policy = ChainPolicy::Drop;
    sensitive.rules.push_back(makeFragmentGuardDropRule());

    Interval metadata{};
    CHECK_TRUE(parseIpv4Interval("169.254.169.254", metadata));
    sensitive.rules.push_back(makeIpv4DropRule(FieldId::IPv4Destination, {metadata}));
    sensitive.rules.push_back(makePortDropRule(FieldId::TCPDestinationPort, {22}));
    sensitive.rules.push_back(makePortDropRule(FieldId::TCPDestinationPort, {2379}));
    later_table.chains.push_back(std::move(sensitive));
    model.tables.push_back(std::move(later_table));

    Table early_table;
    early_table.name = "team-a";
    Chain broad;
    broad.table = "team-a";
    broad.name = "edge-input";
    broad.kind = ChainKind::Base;
    broad.hook = HookType::Input;
    broad.has_priority = true;
    broad.priority = 0;
    broad.policy = ChainPolicy::Drop;
    broad.rules.push_back(makeFragmentGuardDropRule());
    broad.rules.push_back(makePortAcceptRule(FieldId::TCPDestinationPort, {22, 2379}));
    early_table.chains.push_back(std::move(broad));
    model.tables.push_back(std::move(early_table));

    const AuditReport report = auditPolicy(model);
    if (!report.clean()) {
        std::cerr << formatReport(report);
    }
    CHECK_TRUE(report.structural_valid);
    CHECK_TRUE(countCode(report, IssueCode::RuleShadowed) == 2);
    CHECK_TRUE(report.issues.size() == 2);

    bool found_port_22 = false;
    bool found_port_2379 = false;
    for (const Issue& issue : report.issues) {
        CHECK_TRUE(issue.code == IssueCode::RuleShadowed);
        CHECK_TRUE(issue.primary.has_value() && issue.related.has_value());
        if (!issue.primary.has_value() || !issue.related.has_value()) continue;
        CHECK_TRUE(issue.primary->table == "team-a");
        CHECK_TRUE(issue.primary->chain == "edge-input");
        CHECK_TRUE(issue.primary->rule_index == 1);
        CHECK_TRUE(issue.related->table == "team-b");
        CHECK_TRUE(issue.related->chain == "sensitive-input");
        if (issue.related->rule_index == 2) found_port_22 = true;
        if (issue.related->rule_index == 3) found_port_2379 = true;
    }
    CHECK_TRUE(found_port_22);
    CHECK_TRUE(found_port_2379);
}

void testJumpCycleInterception() {
    PolicyModel model;
    Table table;
    table.name = "cycle-table";

    Chain root;
    root.table = table.name;
    root.name = "root";
    root.kind = ChainKind::Base;
    root.hook = HookType::Input;
    root.policy = ChainPolicy::Drop;
    root.rules.push_back(makeVerdictRule(VerdictKind::Jump, "a"));
    table.chains.push_back(std::move(root));

    Chain a;
    a.table = table.name;
    a.name = "a";
    a.rules.push_back(makeVerdictRule(VerdictKind::Jump, "b"));
    table.chains.push_back(std::move(a));

    Chain b;
    b.table = table.name;
    b.name = "b";
    b.rules.push_back(makeVerdictRule(VerdictKind::Goto, "a"));
    table.chains.push_back(std::move(b));

    model.tables.push_back(std::move(table));
    const AuditReport report = auditPolicy(model);
    CHECK_TRUE(!report.structural_valid);
    const Issue* cycle = firstCode(report, IssueCode::JumpCycle);
    CHECK_TRUE(cycle != nullptr);
    if (cycle != nullptr) {
        CHECK_TRUE(cycle->execution_path.size() == 3);
        CHECK_TRUE(cycle->execution_path[0] == "cycle-table/a");
        CHECK_TRUE(cycle->execution_path[1] == "cycle-table/b");
        CHECK_TRUE(cycle->execution_path[2] == "cycle-table/a");
    }
}

void testChainDepthLimit() {
    PolicyModel model;
    Table table;
    table.name = "depth-table";

    Chain root;
    root.table = table.name;
    root.name = "root";
    root.kind = ChainKind::Base;
    root.hook = HookType::Input;
    root.policy = ChainPolicy::Drop;
    root.rules.push_back(makeVerdictRule(VerdictKind::Jump, "c0"));
    table.chains.push_back(std::move(root));

    for (int index = 0; index <= 16; ++index) {
        Chain chain;
        chain.table = table.name;
        chain.name = "c" + std::to_string(index);
        if (index < 16) {
            chain.rules.push_back(
                makeVerdictRule(VerdictKind::Jump, "c" + std::to_string(index + 1)));
        }
        table.chains.push_back(std::move(chain));
    }
    model.tables.push_back(std::move(table));

    const AuditReport report = auditPolicy(model);
    const Issue* depth = firstCode(report, IssueCode::ChainDepthExceeded);
    CHECK_TRUE(depth != nullptr);
    if (depth != nullptr) {
        CHECK_TRUE(depth->execution_path.size() == 17);
        CHECK_TRUE(depth->execution_path.back() == "depth-table/c15");
    }
}

void testCtInvalidMissingWarning() {
    PolicyModel model;
    Table table;
    table.name = "ct-table";
    Chain input;
    input.table = table.name;
    input.name = "input";
    input.kind = ChainKind::Base;
    input.hook = HookType::Input;
    input.policy = ChainPolicy::Drop;

    Rule state_accept;
    state_accept.expressions.push_back(
        CtStateExpression{{CtState::Established, CtState::Related}});
    state_accept.expressions.push_back(VerdictExpression{VerdictKind::Accept});
    input.rules.push_back(std::move(state_accept));
    input.rules.push_back(makeFragmentGuardDropRule());
    input.rules.push_back(makePortDropRule(FieldId::TCPDestinationPort, {22}));

    table.chains.push_back(std::move(input));
    model.tables.push_back(std::move(table));

    const AuditReport report = auditPolicy(model);
    if (!report.clean()) {
        std::cerr << formatReport(report);
    }
    CHECK_TRUE(countCode(report, IssueCode::CtInvalidDropMissing) == 1);
    const Issue* issue = firstCode(report, IssueCode::CtInvalidDropMissing);
    CHECK_TRUE(issue != nullptr && issue->primary.has_value());
    if (issue != nullptr && issue->primary.has_value()) {
        CHECK_TRUE(issue->primary->chain == "input");
        CHECK_TRUE(issue->primary->rule_index == 0);
    }
}

void testFragmentBypassDetectionAndMitigation() {
    PolicyModel model;
    Table table;
    table.name = "fragment-table";
    Chain input;
    input.table = table.name;
    input.name = "input";
    input.kind = ChainKind::Base;
    input.hook = HookType::Input;
    input.policy = ChainPolicy::Drop;
    input.rules.push_back(makeCtInvalidDropRule());
    input.rules.push_back(makePortDropRule(FieldId::TCPDestinationPort, {22}));
    table.chains.push_back(std::move(input));
    model.tables.push_back(std::move(table));

    AuditReport report = auditPolicy(model);
    CHECK_TRUE(countCode(report, IssueCode::FragmentBypassRisk) == 1);
    const Issue* fragment = firstCode(report, IssueCode::FragmentBypassRisk);
    CHECK_TRUE(fragment != nullptr && fragment->primary.has_value());
    if (fragment != nullptr && fragment->primary.has_value()) {
        CHECK_TRUE(fragment->primary->rule_index == 1);
        CHECK_TRUE(fragment->message.find("frag-off") != std::string::npos);
    }

    model.capabilities.fragment_reassembly_enabled = true;
    report = auditPolicy(model);
    CHECK_TRUE(countCode(report, IssueCode::FragmentBypassRisk) == 0);
    CHECK_TRUE(report.clean());

    PolicyModel flags_model;
    Table flags_table;
    flags_table.name = "flags-table";
    Chain flags_chain;
    flags_chain.table = flags_table.name;
    flags_chain.name = "input";
    flags_chain.kind = ChainKind::Base;
    flags_chain.hook = HookType::Input;
    flags_chain.policy = ChainPolicy::Drop;
    flags_chain.rules.push_back(makeCtInvalidDropRule());

    Rule syn_fin_filter;
    syn_fin_filter.expressions.push_back(
        PayloadExpression{FieldId::TCPFlags, "tcp", "flags"});
    syn_fin_filter.expressions.push_back(
        BitwiseExpression{FieldId::TCPFlags, 0x17U, 0U});
    syn_fin_filter.expressions.push_back(
        CompareExpression{FieldId::TCPFlags, ComparisonOp::Equal, 0x02U});
    syn_fin_filter.expressions.push_back(VerdictExpression{VerdictKind::Drop});
    flags_chain.rules.push_back(std::move(syn_fin_filter));

    flags_table.chains.push_back(std::move(flags_chain));
    flags_model.tables.push_back(std::move(flags_table));
    const AuditReport flags_report = auditPolicy(flags_model);
    CHECK_TRUE(countCode(flags_report, IssueCode::FragmentBypassRisk) == 1);
}

void testValidLeastPrivilegePolicyPasses() {
    const std::string policy = R"(
table inet secure {
  chain input {
    type filter hook input priority 0; policy drop;
    ct state invalid drop
    ip frag-off & 0x1fff != 0 drop
    ct state { established, related } accept
    ip saddr 10.0.0.0/24 tcp dport 22 accept
    ip daddr 169.254.169.254 drop
    tcp dport { 22, 2379 } drop
  }
  chain forward {
    type filter hook forward priority 0; policy accept;
    ct state invalid drop
    ip frag-off & 0x1fff != 0 drop
    tcp dport 2379 drop
    drop
  }
}
)";

    const ParseResult parsed = parseNftAuditText(policy);
    if (!parsed.diagnostics.issues.empty()) {
        std::cerr << formatReport(parsed.diagnostics);
    }
    CHECK_TRUE(parsed.ok());
    CHECK_TRUE(parsed.model.tables.size() == 1);
    CHECK_TRUE(parsed.model.tables.front().chains.size() == 2);

    const AuditReport report = auditPolicy(parsed.model);
    if (!report.clean()) {
        std::cerr << formatReport(report);
    }
    CHECK_TRUE(report.clean());
    CHECK_TRUE(report.structural_valid);
}

} // namespace

int main() {
    testIntervalSemantics();
    testMultiPriorityCrossTableShadow();
    testJumpCycleInterception();
    testChainDepthLimit();
    testCtInvalidMissingWarning();
    testFragmentBypassDetectionAndMitigation();
    testValidLeastPrivilegePolicyPasses();

    if (g_failures == 0) {
        std::cout << "All nft_audit tests passed\n";
        return 0;
    }
    std::cerr << g_failures << " nft_audit test check(s) failed\n";
    return 1;
}
