#pragma once

#include "nft_audit/intervals.hpp"

#include <cstdint>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>
#include <variant>

namespace nft_audit {

enum class HookType {
    Prerouting,
    Input,
    Forward,
    Output,
    Other
};

enum class ChainKind {
    Base,
    Regular
};

enum class ChainPolicy {
    Accept,
    Drop,
    Unspecified
};

enum class VerdictKind {
    Continue,
    Accept,
    Drop,
    Return,
    Jump,
    Goto
};

enum class FieldId {
    Unknown,
    IPv4Source,
    IPv4Destination,
    IPv6Source,
    IPv6Destination,
    TCPSourcePort,
    TCPDestinationPort,
    UDPSourcePort,
    UDPDestinationPort,
    TCPFlags,
    IPv4FragmentOffset,
    IPv4Protocol,
    TransportProtocol,
    ConnectionState,
    InterfaceName
};

enum class ComparisonOp {
    Equal,
    NotEqual,
    Less,
    LessEqual,
    Greater,
    GreaterEqual
};

enum class CtState {
    New,
    Established,
    Related,
    Invalid,
    Untracked
};

struct PayloadExpression {
    FieldId field = FieldId::Unknown;
    std::string protocol;
    std::string field_name;
};

struct MetaExpression {
    FieldId field = FieldId::Unknown;
    std::string field_name;
};

struct BitwiseExpression {
    FieldId source = FieldId::Unknown;
    std::uint64_t mask = 0;
    std::uint64_t xor_value = 0;
};

struct CompareExpression {
    FieldId field = FieldId::Unknown;
    ComparisonOp op = ComparisonOp::Equal;
    std::uint64_t value = 0;
};

struct LookupExpression {
    FieldId field = FieldId::Unknown;
    std::vector<Interval> ranges;
};

struct OpaqueMatchExpression {
    FieldId field = FieldId::Unknown;
    std::vector<std::string> values;
};

struct CtStateExpression {
    std::vector<CtState> states;
};

struct VerdictExpression {
    VerdictKind kind = VerdictKind::Continue;
    std::string target_chain{};
    std::string target_table{};
};

using Expression = std::variant<PayloadExpression,
                                MetaExpression,
                                BitwiseExpression,
                                CompareExpression,
                                LookupExpression,
                                OpaqueMatchExpression,
                                CtStateExpression,
                                VerdictExpression>;

struct Rule {
    std::string id;
    std::vector<Expression> expressions;
    std::size_t source_line = 0;
};

struct Chain {
    std::string table;
    std::string name;
    ChainKind kind = ChainKind::Regular;
    HookType hook = HookType::Other;
    bool has_priority = false;
    int priority = 0;
    ChainPolicy policy = ChainPolicy::Unspecified;
    std::vector<Rule> rules;
    std::size_t source_line = 0;
};

struct Table {
    std::string name;
    std::vector<Chain> chains;
};

struct PolicyCapabilities {
    bool conntrack_enabled = false;
    bool fragment_reassembly_enabled = false;
};

struct PolicyModel {
    std::vector<Table> tables;
    PolicyCapabilities capabilities;
    std::string source_name;
};

const char* hookName(HookType hook);
HookType parseHookName(std::string_view text);
const char* policyName(ChainPolicy policy);
ChainPolicy parsePolicyName(std::string_view text);
const char* verdictName(VerdictKind verdict);
const char* comparisonOpName(ComparisonOp op);
const char* ctStateName(CtState state);
bool parseCtStateName(std::string_view text, CtState& state);
const char* fieldName(FieldId field);
std::string qualifiedChainName(const std::string& table, const std::string& chain);
std::string qualifiedChainName(const Chain& chain);

const Chain* findChain(const PolicyModel& model,
                       const std::string& table,
                       const std::string& name);

std::vector<const Chain*> allChains(const PolicyModel& model);

Rule makeAcceptAllRule();
Rule makeDropAllRule();
Rule makeVerdictRule(VerdictKind kind, std::string target_chain = {},
                     std::string target_table = {});
Rule makeCtInvalidDropRule();
Rule makeFragmentGuardDropRule();
Rule makePortDropRule(FieldId port_field, std::initializer_list<std::uint16_t> ports);
Rule makePortAcceptRule(FieldId port_field, std::initializer_list<std::uint16_t> ports);
Rule makeIpv4DropRule(FieldId address_field, const std::vector<Interval>& ranges);
Rule makeIpv4AcceptRule(FieldId address_field, const std::vector<Interval>& ranges);

} // namespace nft_audit
