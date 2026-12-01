#include "nft_audit/model.hpp"

#include <algorithm>

namespace nft_audit {

const char* hookName(HookType hook) {
    switch (hook) {
    case HookType::Prerouting: return "prerouting";
    case HookType::Input: return "input";
    case HookType::Forward: return "forward";
    case HookType::Output: return "output";
    case HookType::Other: return "other";
    }
    return "other";
}

HookType parseHookName(std::string_view text) {
    if (text == "prerouting") return HookType::Prerouting;
    if (text == "input") return HookType::Input;
    if (text == "forward") return HookType::Forward;
    if (text == "output") return HookType::Output;
    return HookType::Other;
}

const char* policyName(ChainPolicy policy) {
    switch (policy) {
    case ChainPolicy::Accept: return "accept";
    case ChainPolicy::Drop: return "drop";
    case ChainPolicy::Unspecified: return "unspecified";
    }
    return "unspecified";
}

ChainPolicy parsePolicyName(std::string_view text) {
    if (text == "accept") return ChainPolicy::Accept;
    if (text == "drop") return ChainPolicy::Drop;
    return ChainPolicy::Unspecified;
}

const char* verdictName(VerdictKind verdict) {
    switch (verdict) {
    case VerdictKind::Continue: return "continue";
    case VerdictKind::Accept: return "accept";
    case VerdictKind::Drop: return "drop";
    case VerdictKind::Return: return "return";
    case VerdictKind::Jump: return "jump";
    case VerdictKind::Goto: return "goto";
    }
    return "continue";
}

const char* comparisonOpName(ComparisonOp op) {
    switch (op) {
    case ComparisonOp::Equal: return "==";
    case ComparisonOp::NotEqual: return "!=";
    case ComparisonOp::Less: return "<";
    case ComparisonOp::LessEqual: return "<=";
    case ComparisonOp::Greater: return ">";
    case ComparisonOp::GreaterEqual: return ">=";
    }
    return "==";
}

const char* ctStateName(CtState state) {
    switch (state) {
    case CtState::New: return "new";
    case CtState::Established: return "established";
    case CtState::Related: return "related";
    case CtState::Invalid: return "invalid";
    case CtState::Untracked: return "untracked";
    }
    return "unknown";
}

bool parseCtStateName(std::string_view text, CtState& state) {
    if (text == "new") { state = CtState::New; return true; }
    if (text == "established") { state = CtState::Established; return true; }
    if (text == "related") { state = CtState::Related; return true; }
    if (text == "invalid") { state = CtState::Invalid; return true; }
    if (text == "untracked") { state = CtState::Untracked; return true; }
    return false;
}

const char* fieldName(FieldId field) {
    switch (field) {
    case FieldId::Unknown: return "unknown";
    case FieldId::IPv4Source: return "ip.saddr";
    case FieldId::IPv4Destination: return "ip.daddr";
    case FieldId::IPv6Source: return "ip6.saddr";
    case FieldId::IPv6Destination: return "ip6.daddr";
    case FieldId::TCPSourcePort: return "tcp.sport";
    case FieldId::TCPDestinationPort: return "tcp.dport";
    case FieldId::UDPSourcePort: return "udp.sport";
    case FieldId::UDPDestinationPort: return "udp.dport";
    case FieldId::TCPFlags: return "tcp.flags";
    case FieldId::IPv4FragmentOffset: return "ip.frag-off";
    case FieldId::IPv4Protocol: return "ip.protocol";
    case FieldId::TransportProtocol: return "meta.l4proto";
    case FieldId::ConnectionState: return "ct.state";
    case FieldId::InterfaceName: return "meta.ifname";
    }
    return "unknown";
}

std::string qualifiedChainName(const std::string& table, const std::string& chain) {
    return table + "/" + chain;
}

std::string qualifiedChainName(const Chain& chain) {
    return qualifiedChainName(chain.table, chain.name);
}

const Chain* findChain(const PolicyModel& model,
                       const std::string& table,
                       const std::string& name) {
    for (const Table& table_model : model.tables) {
        if (table_model.name != table) {
            continue;
        }
        for (const Chain& chain : table_model.chains) {
            if (chain.name == name) {
                return &chain;
            }
        }
    }
    return nullptr;
}

std::vector<const Chain*> allChains(const PolicyModel& model) {
    std::vector<const Chain*> chains;
    for (const Table& table : model.tables) {
        for (const Chain& chain : table.chains) {
            chains.push_back(&chain);
        }
    }
    return chains;
}

Rule makeAcceptAllRule() {
    Rule rule;
    rule.expressions.push_back(VerdictExpression{VerdictKind::Accept});
    return rule;
}

Rule makeDropAllRule() {
    Rule rule;
    rule.expressions.push_back(VerdictExpression{VerdictKind::Drop});
    return rule;
}

Rule makeVerdictRule(VerdictKind kind, std::string target_chain,
                     std::string target_table) {
    Rule rule;
    rule.expressions.push_back(
        VerdictExpression{kind, std::move(target_chain), std::move(target_table)});
    return rule;
}

Rule makeCtInvalidDropRule() {
    Rule rule;
    rule.expressions.push_back(CtStateExpression{{CtState::Invalid}});
    rule.expressions.push_back(VerdictExpression{VerdictKind::Drop});
    return rule;
}

Rule makeFragmentGuardDropRule() {
    Rule rule;
    rule.expressions.push_back(
        PayloadExpression{FieldId::IPv4FragmentOffset, "ip", "frag-off"});
    rule.expressions.push_back(
        BitwiseExpression{FieldId::IPv4FragmentOffset, 0x1fffU, 0U});
    rule.expressions.push_back(
        CompareExpression{FieldId::IPv4FragmentOffset, ComparisonOp::NotEqual, 0U});
    rule.expressions.push_back(VerdictExpression{VerdictKind::Drop});
    return rule;
}

Rule makePortDropRule(FieldId port_field,
                      std::initializer_list<std::uint16_t> ports) {
    Rule rule;
    const bool tcp = port_field == FieldId::TCPSourcePort ||
                     port_field == FieldId::TCPDestinationPort;
    rule.expressions.push_back(
        PayloadExpression{port_field, tcp ? "tcp" : "udp",
                          port_field == FieldId::TCPSourcePort ||
                                  port_field == FieldId::UDPSourcePort
                              ? "sport"
                              : "dport"});
    LookupExpression lookup;
    lookup.field = port_field;
    for (std::uint16_t port : ports) {
        lookup.ranges.push_back(Interval{static_cast<std::uint64_t>(port),
                                         static_cast<std::uint64_t>(port)});
    }
    lookup.ranges = normalizeIntervals(std::move(lookup.ranges));
    rule.expressions.push_back(std::move(lookup));
    rule.expressions.push_back(VerdictExpression{VerdictKind::Drop});
    return rule;
}

Rule makePortAcceptRule(FieldId port_field,
                        std::initializer_list<std::uint16_t> ports) {
    Rule rule = makePortDropRule(port_field, ports);
    rule.expressions.back() = VerdictExpression{VerdictKind::Accept};
    return rule;
}

Rule makeIpv4DropRule(FieldId address_field, const std::vector<Interval>& ranges) {
    Rule rule;
    rule.expressions.push_back(PayloadExpression{
        address_field, "ip", address_field == FieldId::IPv4Source ? "saddr" : "daddr"});
    LookupExpression lookup;
    lookup.field = address_field;
    lookup.ranges = normalizeIntervals(ranges);
    rule.expressions.push_back(std::move(lookup));
    rule.expressions.push_back(VerdictExpression{VerdictKind::Drop});
    return rule;
}

Rule makeIpv4AcceptRule(FieldId address_field, const std::vector<Interval>& ranges) {
    Rule rule = makeIpv4DropRule(address_field, ranges);
    rule.expressions.back() = VerdictExpression{VerdictKind::Accept};
    return rule;
}

} // namespace nft_audit
