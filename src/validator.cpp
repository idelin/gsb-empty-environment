#include "nftv/nftv.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace nftv {
namespace {

constexpr std::size_t kNlmsgHeaderLen = 16U;
constexpr std::size_t kNlaHeaderLen = 4U;
constexpr std::uint16_t kNlaNested = 0x8000U;
constexpr std::uint16_t kNlaTypeMask = 0x3fffU;
constexpr std::uint8_t kNfnlSubsysNftables = 10U;
constexpr std::uint8_t kNftMsgNewRule = 6U;
constexpr std::uint8_t kAfInet = 2U;
constexpr std::uint8_t kAfInet6 = 10U;

constexpr std::uint16_t kNftaRuleTable = 1U;
constexpr std::uint16_t kNftaRuleChain = 2U;
constexpr std::uint16_t kNftaRuleExpressions = 4U;

constexpr std::uint16_t kNftaListElem = 1U;
constexpr std::uint16_t kNftaExprName = 1U;
constexpr std::uint16_t kNftaExprData = 2U;

constexpr std::uint16_t kNftaPayloadDreg = 1U;
constexpr std::uint16_t kNftaPayloadBase = 2U;
constexpr std::uint16_t kNftaPayloadOffset = 3U;
constexpr std::uint16_t kNftaPayloadLen = 4U;
constexpr std::uint16_t kNftaPayloadSreg = 5U;

constexpr std::uint16_t kNftaMetaDreg = 1U;
constexpr std::uint16_t kNftaMetaKey = 2U;
constexpr std::uint16_t kNftaMetaSreg = 3U;

constexpr std::uint16_t kNftaImmediateDreg = 1U;
constexpr std::uint16_t kNftaImmediateData = 2U;

constexpr std::uint16_t kNftaCmpSreg = 1U;
constexpr std::uint16_t kNftaCmpOp = 2U;
constexpr std::uint16_t kNftaCmpData = 3U;

constexpr std::uint16_t kNftaBitwiseSreg = 1U;
constexpr std::uint16_t kNftaBitwiseDreg = 2U;
constexpr std::uint16_t kNftaBitwiseLen = 3U;
constexpr std::uint16_t kNftaBitwiseMask = 4U;
constexpr std::uint16_t kNftaBitwiseXor = 5U;

constexpr std::uint16_t kNftaLookupSet = 1U;
constexpr std::uint16_t kNftaLookupSreg = 2U;
constexpr std::uint16_t kNftaLookupDreg = 3U;
constexpr std::uint16_t kNftaLookupSetId = 4U;

constexpr std::uint16_t kNftaDynsetSregKey = 1U;
constexpr std::uint16_t kNftaDynsetSregData = 2U;
constexpr std::uint16_t kNftaDynsetSet = 3U;
constexpr std::uint16_t kNftaDynsetSetId = 7U;

constexpr std::uint16_t kNftaVerdictCode = 1U;
constexpr std::uint16_t kNftaVerdictChain = 2U;

constexpr std::uint16_t kNftaDataValue = 1U;
constexpr std::uint16_t kNftaDataVerdict = 2U;

constexpr std::uint32_t kNftContinue = 0xffffffffU;
constexpr std::uint32_t kNftBreak = 0xfffffffeU;
constexpr std::uint32_t kNftJump = 0xfffffffdU;
constexpr std::uint32_t kNftGoto = 0xfffffffcU;
constexpr std::uint32_t kNftReturn = 0xfffffffbU;

constexpr std::size_t kDataRegisterBytes = 64U;
constexpr std::size_t kRegisterSlots = 16U;
constexpr std::size_t kSlotBytes = 4U;
constexpr std::size_t kHardMaxNesting = 16U;
constexpr std::uint32_t kNftRegVerdict = 0U;
constexpr std::uint32_t kNftReg1 = 1U;
constexpr std::uint32_t kNftReg4 = 4U;
constexpr std::uint32_t kNftReg32First = 8U;
constexpr std::uint32_t kNftReg32Last = 23U;

struct Span {
    const std::uint8_t* data{nullptr};
    std::size_t size{0};
    std::size_t offset{0};

    [[nodiscard]] Span slice(std::size_t relative, std::size_t length) const
    {
        return Span{data + relative, length, offset + relative};
    }
};

struct Attribute {
    std::uint16_t type{0};
    std::uint16_t flags{0};
    Span payload;
    std::size_t offset{0};
    std::vector<Attribute> children;
};

struct Context {
    const Policy& policy;
    ValidationResult& result;

    bool fail(ErrorCode code, std::size_t offset, const std::string& chain,
              const std::string& detail)
    {
        result.errors.push_back(Error{code, offset, chain, detail});
        return false;
    }

    bool count_attribute(std::size_t offset, const std::string& chain)
    {
        ++result.statistics.attributes;
        if (result.statistics.attributes > policy.limits.max_attributes) {
            return fail(ErrorCode::too_many_attributes, offset, chain,
                        "nlattr budget exceeded");
        }
        return true;
    }

    [[nodiscard]] std::size_t max_nesting() const
    {
        return std::min(policy.limits.max_nesting, kHardMaxNesting);
    }
};

std::uint16_t read_le16(const std::uint8_t* data)
{
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(data[0]) |
        static_cast<std::uint16_t>(static_cast<std::uint16_t>(data[1]) << 8U));
}

std::uint32_t read_le32(const std::uint8_t* data)
{
    return static_cast<std::uint32_t>(data[0]) |
           (static_cast<std::uint32_t>(data[1]) << 8U) |
           (static_cast<std::uint32_t>(data[2]) << 16U) |
           (static_cast<std::uint32_t>(data[3]) << 24U);
}

std::uint32_t read_be32(const std::uint8_t* data)
{
    return (static_cast<std::uint32_t>(data[0]) << 24U) |
           (static_cast<std::uint32_t>(data[1]) << 16U) |
           (static_cast<std::uint32_t>(data[2]) << 8U) |
           static_cast<std::uint32_t>(data[3]);
}

bool parse_attributes(Context& context, const Span& span, std::size_t depth,
                      std::vector<Attribute>& output, const std::string& chain)
{
    if (depth > context.max_nesting()) {
        return context.fail(ErrorCode::nesting_too_deep, span.offset, chain,
                            "nested nlattr depth exceeds limit");
    }

    std::size_t position = 0U;
    while (position < span.size) {
        const std::size_t remaining = span.size - position;
        if (remaining < kNlaHeaderLen) {
            return context.fail(ErrorCode::truncated_attribute,
                                span.offset + position, chain,
                                "nlattr header is truncated");
        }

        const std::uint16_t raw_length = read_le16(span.data + position);
        const std::size_t length = static_cast<std::size_t>(raw_length);
        if (length < kNlaHeaderLen) {
            return context.fail(ErrorCode::invalid_attribute_length,
                                span.offset + position, chain,
                                "nlattr length is smaller than its header");
        }
        if (length > remaining) {
            return context.fail(ErrorCode::invalid_attribute_length,
                                span.offset + position, chain,
                                "nlattr length exceeds containing buffer");
        }

        const std::size_t padding = (4U - (length % 4U)) % 4U;
        if (padding > remaining - length) {
            return context.fail(ErrorCode::attribute_length_overflow,
                                span.offset + position, chain,
                                "nlattr aligned length exceeds containing buffer");
        }

        const std::uint16_t raw_type = read_le16(span.data + position + 2U);
        Attribute attribute;
        attribute.type = static_cast<std::uint16_t>(raw_type & kNlaTypeMask);
        attribute.flags =
            static_cast<std::uint16_t>(raw_type & static_cast<std::uint16_t>(~kNlaTypeMask));
        attribute.offset = span.offset + position;
        attribute.payload =
            span.slice(position + kNlaHeaderLen, length - kNlaHeaderLen);

        if (!context.count_attribute(attribute.offset, chain)) {
            return false;
        }

        if ((attribute.flags & kNlaNested) != 0U) {
            if (depth >= context.max_nesting()) {
                return context.fail(ErrorCode::nesting_too_deep,
                                    attribute.offset, chain,
                                    "nested nlattr depth exceeds limit");
            }
            if (!parse_attributes(context, attribute.payload, depth + 1U,
                                  attribute.children, chain)) {
                return false;
            }
        }

        output.push_back(std::move(attribute));
        position += length + padding;
    }

    return true;
}

bool get_children(Context& context, const Attribute& attribute,
                  std::size_t attribute_depth, std::vector<Attribute>& scratch,
                  const std::vector<Attribute>*& output, const std::string& chain)
{
    if ((attribute.flags & kNlaNested) != 0U) {
        output = &attribute.children;
        return true;
    }
    if (attribute_depth >= context.max_nesting()) {
        return context.fail(ErrorCode::nesting_too_deep, attribute.offset, chain,
                            "nested nlattr depth exceeds limit");
    }
    scratch.clear();
    if (!parse_attributes(context, attribute.payload, attribute_depth + 1U,
                          scratch, chain)) {
        return false;
    }
    output = &scratch;
    return true;
}

bool find_unique(Context& context, const std::vector<Attribute>& attributes,
                 std::uint16_t type, const std::string& chain, bool required,
                 const Attribute*& output)
{
    output = nullptr;
    for (const Attribute& attribute : attributes) {
        if (attribute.type != type) {
            continue;
        }
        if (output != nullptr) {
            return context.fail(ErrorCode::duplicate_attribute, attribute.offset,
                                chain, "duplicate nlattr type");
        }
        output = &attribute;
    }
    if (required && output == nullptr) {
        return context.fail(ErrorCode::missing_attribute, 0U, chain,
                            "required nlattr is missing");
    }
    return true;
}

bool parse_be32(Context& context, const Attribute& attribute,
                const std::string& chain, std::uint32_t& output)
{
    if (attribute.payload.size != 4U) {
        return context.fail(ErrorCode::invalid_attribute_value, attribute.offset,
                            chain, "big-endian u32 nlattr must contain 4 bytes");
    }
    output = read_be32(attribute.payload.data);
    return true;
}

bool parse_string(Context& context, const Attribute& attribute,
                  const std::string& chain, std::string& output)
{
    if (attribute.payload.size == 0U) {
        return context.fail(ErrorCode::invalid_string, attribute.offset, chain,
                            "string nlattr is empty");
    }

    const std::size_t length = attribute.payload.size;
    std::size_t actual = length;
    if (attribute.payload.data[length - 1U] == 0U) {
        --actual;
    }
    if (actual == 0U) {
        return context.fail(ErrorCode::invalid_string, attribute.offset, chain,
                            "string nlattr is empty");
    }

    for (std::size_t index = 0U; index < actual; ++index) {
        if (attribute.payload.data[index] == 0U) {
            return context.fail(ErrorCode::invalid_string, attribute.offset,
                                chain, "string nlattr contains embedded NUL");
        }
    }
    output.assign(reinterpret_cast<const char*>(attribute.payload.data), actual);
    return true;
}

bool parse_optional_string(Context& context, const Attribute* attribute,
                           const std::string& chain, bool& present,
                           std::string& output)
{
    present = attribute != nullptr;
    if (!present) {
        return true;
    }
    return parse_string(context, *attribute, chain, output);
}

struct RegisterRange {
    std::size_t offset{0};
    std::size_t length{0};
};

enum class ByteKind : std::uint8_t { uninitialized, data, verdict };

enum class Origin : std::uint8_t {
    none,
    immediate,
    payload_link,
    payload_network,
    payload_transport,
    payload_l4proto,
    meta_l4proto,
    meta_nfproto,
    computed
};

struct ByteState {
    ByteKind kind{ByteKind::uninitialized};
    Origin origin{Origin::none};
};

struct Registers {
    std::array<ByteState, kDataRegisterBytes> data{};
    std::array<ByteState, kRegisterSlots> verdict{};
};

bool map_data_register(Context& context, std::uint32_t register_number,
                       std::size_t length, const std::string& chain,
                       std::size_t error_offset, RegisterRange& output,
                       bool read_operation)
{
    if (register_number == kNftRegVerdict) {
        return context.fail(read_operation ? ErrorCode::verdict_as_data
                                           : ErrorCode::data_as_verdict,
                            error_offset, chain,
                            read_operation
                                ? "verdict register cannot be read as data"
                                : "verdict register cannot receive plain data");
    }

    std::size_t start = 0U;
    std::size_t maximum = 0U;
    if (register_number >= kNftReg1 && register_number <= kNftReg4) {
        start = static_cast<std::size_t>(register_number - kNftReg1) * 16U;
        maximum = 16U;
    } else if (register_number >= kNftReg32First &&
               register_number <= kNftReg32Last) {
        start = static_cast<std::size_t>(register_number - kNftReg32First) *
                kSlotBytes;
        maximum = kDataRegisterBytes - start;
    } else {
        return context.fail(ErrorCode::unsupported_register, error_offset, chain,
                            "register number is outside nftables register file");
    }

    if (length == 0U || length > maximum || start > kDataRegisterBytes ||
        length > kDataRegisterBytes - start) {
        return context.fail(ErrorCode::register_out_of_bounds, error_offset,
                            chain,
                            "register number plus access length crosses register file");
    }

    output = RegisterRange{start, length};
    return true;
}

void write_data(Registers& registers, const RegisterRange& range, Origin origin)
{
    for (std::size_t index = 0U; index < range.length; ++index) {
        ByteState& byte = registers.data[range.offset + index];
        byte.kind = ByteKind::data;
        byte.origin = origin;
    }
}

void mark_verdict(Registers& registers)
{
    for (ByteState& byte : registers.verdict) {
        byte.kind = ByteKind::verdict;
        byte.origin = Origin::none;
    }
}

bool read_data(Context& context, const Registers& registers,
               const RegisterRange& range, const std::string& chain,
               std::size_t error_offset)
{
    for (std::size_t index = 0U; index < range.length; ++index) {
        const ByteState& byte = registers.data[range.offset + index];
        if (byte.kind == ByteKind::uninitialized) {
            return context.fail(ErrorCode::uninitialized_register_read,
                                error_offset, chain,
                                "expression reads uninitialized register byte " +
                                    std::to_string(range.offset + index));
        }
        if (byte.kind != ByteKind::data) {
            return context.fail(ErrorCode::verdict_as_data, error_offset, chain,
                                "expression reads verdict state as data");
        }
    }
    return true;
}

enum class TransportProtocol : std::uint8_t {
    unknown,
    tcp,
    udp,
    icmp,
    icmpv6,
    sctp,
    other
};

struct RuleRuntime {
    std::string table;
    std::string chain;
    std::string source;
    std::size_t offset{0};
    std::uint8_t family{0};
    Registers registers;
    TransportProtocol transport{TransportProtocol::unknown};
    std::vector<std::string> jumps;
};

struct RuleRecord {
    std::string source;
    std::size_t offset{0};
    std::vector<std::string> targets;
};

std::string canonical_chain(const std::string& table, const std::string& chain)
{
    return table + ":" + chain;
}

std::pair<std::string, std::string> split_chain_reference(
    const std::string& source_table, const std::string& reference)
{
    const std::size_t separator = reference.find(':');
    if (separator == std::string::npos || separator == 0U ||
        separator + 1U >= reference.size()) {
        return std::make_pair(source_table, reference);
    }
    return std::make_pair(reference.substr(0U, separator),
                          reference.substr(separator + 1U));
}

bool set_contains_chain(const std::set<std::string>& chains,
                        const std::string& table, const std::string& chain)
{
    return chains.find(canonical_chain(table, chain)) != chains.end() ||
           chains.find(chain) != chains.end();
}

bool allowed_jump_explicitly(const Policy& policy, const RuleRuntime& runtime,
                             const std::string& target_table,
                             const std::string& target_chain)
{
    auto source_it = policy.allowed_jumps.find(runtime.source);
    if (source_it == policy.allowed_jumps.end()) {
        source_it = policy.allowed_jumps.find(runtime.chain);
    }
    return source_it != policy.allowed_jumps.end() &&
           set_contains_chain(source_it->second, target_table, target_chain);
}

bool authorize_target(Context& context, const RuleRuntime& runtime,
                      const std::string& reference, std::size_t offset,
                      std::string& target)
{
    const std::pair<std::string, std::string> split =
        split_chain_reference(runtime.table, reference);
    target = canonical_chain(split.first, split.second);

    if (!context.policy.allowed_tables.empty() &&
        context.policy.allowed_tables.find(split.first) ==
            context.policy.allowed_tables.end()) {
        return context.fail(ErrorCode::unauthorized_table, offset,
                            runtime.chain,
                            "jump target table is not authorized");
    }
    if (!context.policy.allowed_chains.empty() &&
        !set_contains_chain(context.policy.allowed_chains, split.first,
                            split.second)) {
        return context.fail(ErrorCode::unauthorized_chain, offset, runtime.chain,
                            "jump target is not authorized for this tenant");
    }

    const bool cross_table = split.first != runtime.table;
    if (cross_table && !context.policy.allow_cross_table_jumps &&
        !allowed_jump_explicitly(context.policy, runtime, split.first,
                                 split.second)) {
        return context.fail(ErrorCode::unauthorized_chain, offset, runtime.chain,
                            "cross-table chain jump is not authorized");
    }

    if (!context.policy.allowed_jumps.empty() &&
        !allowed_jump_explicitly(context.policy, runtime, split.first,
                                 split.second)) {
        return context.fail(ErrorCode::unauthorized_chain, offset, runtime.chain,
                            "jump target is absent from the jump allowlist");
    }

    return true;
}

bool authorize_set(Context& context, const RuleRuntime& runtime,
                   const std::string& set_name, std::size_t offset)
{
    if (context.policy.allowed_sets.empty()) {
        return true;
    }
    if (context.policy.allowed_sets.find(set_name) !=
        context.policy.allowed_sets.end()) {
        return true;
    }
    const std::string qualified = canonical_chain(runtime.table, set_name);
    if (context.policy.allowed_sets.find(qualified) !=
        context.policy.allowed_sets.end()) {
        return true;
    }
    return context.fail(ErrorCode::unauthorized_set, offset, runtime.chain,
                        "set is not authorized for this tenant");
}

SetPolicy set_policy_for(const Policy& policy, const std::string& table,
                         const std::string& set_name)
{
    auto iterator = policy.sets.find(set_name);
    if (iterator == policy.sets.end()) {
        iterator = policy.sets.find(canonical_chain(table, set_name));
    }
    if (iterator != policy.sets.end()) {
        return iterator->second;
    }
    return SetPolicy{};
}

bool is_chain_verdict(std::uint32_t code)
{
    return code == kNftJump || code == kNftGoto;
}

bool is_known_verdict(std::uint32_t code)
{
    return code <= 5U || code == kNftContinue || code == kNftBreak ||
           code == kNftJump || code == kNftGoto || code == kNftReturn;
}

struct VerdictSpec {
    std::uint32_t code{0};
    bool has_chain{false};
    std::string chain;
};

bool parse_verdict_attributes(Context& context,
                              const std::vector<Attribute>& attributes,
                              const std::string& chain,
                              VerdictSpec& verdict)
{
    const Attribute* code_attribute = nullptr;
    if (!find_unique(context, attributes, kNftaVerdictCode, chain, true,
                     code_attribute)) {
        return false;
    }
    if (!parse_be32(context, *code_attribute, chain, verdict.code)) {
        return false;
    }
    if (!is_known_verdict(verdict.code)) {
        return context.fail(ErrorCode::invalid_verdict, code_attribute->offset,
                            chain, "unknown nftables verdict code");
    }

    const Attribute* chain_attribute = nullptr;
    if (!find_unique(context, attributes, kNftaVerdictChain, chain, false,
                     chain_attribute)) {
        return false;
    }
    if (!parse_optional_string(context, chain_attribute, chain,
                               verdict.has_chain, verdict.chain)) {
        return false;
    }

    if (is_chain_verdict(verdict.code) && !verdict.has_chain) {
        return context.fail(ErrorCode::invalid_verdict, code_attribute->offset,
                            chain, "jump/goto verdict requires a chain");
    }
    if (!is_chain_verdict(verdict.code) && verdict.has_chain) {
        return context.fail(ErrorCode::invalid_verdict, chain_attribute->offset,
                            chain, "chain is only valid for jump/goto verdicts");
    }
    return true;
}

bool apply_verdict(Context& context, RuleRuntime& runtime,
                   const VerdictSpec& verdict, std::size_t offset)
{
    if (verdict.has_chain) {
        std::string target;
        if (!authorize_target(context, runtime, verdict.chain, offset, target)) {
            return false;
        }
        runtime.jumps.push_back(std::move(target));
        ++context.result.statistics.jump_edges;
    }
    mark_verdict(runtime.registers);
    return true;
}

struct DataSpec {
    enum class Kind : std::uint8_t { none, value, verdict };

    Kind kind{Kind::none};
    Span value;
    VerdictSpec verdict;
};

bool parse_data_attributes(Context& context,
                           const std::vector<Attribute>& attributes,
                           std::size_t attribute_depth,
                           const std::string& chain, DataSpec& data)
{
    const Attribute* value_attribute = nullptr;
    if (!find_unique(context, attributes, kNftaDataValue, chain, false,
                     value_attribute)) {
        return false;
    }
    const Attribute* verdict_attribute = nullptr;
    if (!find_unique(context, attributes, kNftaDataVerdict, chain, false,
                     verdict_attribute)) {
        return false;
    }
    if (value_attribute != nullptr && verdict_attribute != nullptr) {
        return context.fail(ErrorCode::invalid_attribute_value,
                            verdict_attribute->offset, chain,
                            "data cannot contain both value and verdict");
    }
    if (value_attribute != nullptr) {
        if (value_attribute->payload.size == 0U) {
            return context.fail(ErrorCode::invalid_attribute_value,
                                value_attribute->offset, chain,
                                "immediate/cmp data value is empty");
        }
        data.kind = DataSpec::Kind::value;
        data.value = value_attribute->payload;
        return true;
    }
    if (verdict_attribute != nullptr) {
        std::vector<Attribute> scratch;
        const std::vector<Attribute>* verdict_attributes = nullptr;
        if (!get_children(context, *verdict_attribute, attribute_depth, scratch,
                          verdict_attributes, chain)) {
            return false;
        }
        if (!parse_verdict_attributes(context, *verdict_attributes, chain,
                                      data.verdict)) {
            return false;
        }
        data.kind = DataSpec::Kind::verdict;
        return true;
    }
    return context.fail(ErrorCode::missing_attribute, 0U, chain,
                        "data nlattr has neither value nor verdict");
}

bool parse_nested_data(Context& context, const Attribute& attribute,
                       std::size_t attribute_depth, const std::string& chain,
                       DataSpec& data)
{
    std::vector<Attribute> scratch;
    const std::vector<Attribute>* attributes = nullptr;
    if (!get_children(context, attribute, attribute_depth, scratch, attributes,
                      chain)) {
        return false;
    }
    return parse_data_attributes(context, *attributes, attribute_depth + 1U,
                                 chain, data);
}

bool raw_or_data_value(Context& context, const Attribute& attribute,
                       std::size_t attribute_depth, const std::string& chain,
                       Span& value)
{
    if ((attribute.flags & kNlaNested) == 0U) {
        value = attribute.payload;
        return true;
    }

    std::vector<Attribute> scratch;
    const std::vector<Attribute>* attributes = nullptr;
    if (!get_children(context, attribute, attribute_depth, scratch, attributes,
                      chain)) {
        return false;
    }
    const Attribute* value_attribute = nullptr;
    if (!find_unique(context, *attributes, kNftaDataValue, chain, true,
                     value_attribute)) {
        return false;
    }
    value = value_attribute->payload;
    return true;
}

bool set_transport_proof(RuleRuntime& runtime, const RegisterRange& source,
                         const Span& compared)
{
    if (compared.size != 1U || source.length == 0U) {
        return false;
    }
    const ByteState& first = runtime.registers.data[source.offset];
    if (first.kind != ByteKind::data ||
        (first.origin != Origin::meta_l4proto &&
         first.origin != Origin::payload_l4proto)) {
        return false;
    }

    switch (compared.data[0]) {
    case 1U:
        runtime.transport = TransportProtocol::icmp;
        return true;
    case 6U:
        runtime.transport = TransportProtocol::tcp;
        return true;
    case 17U:
        runtime.transport = TransportProtocol::udp;
        return true;
    case 58U:
        runtime.transport = TransportProtocol::icmpv6;
        return true;
    case 132U:
        runtime.transport = TransportProtocol::sctp;
        return true;
    default:
        runtime.transport = TransportProtocol::other;
        return true;
    }
}

void set_network_family_proof(RuleRuntime& runtime,
                              const RegisterRange& source,
                              const Span& compared)
{
    if (compared.size != 1U || source.length == 0U) {
        return;
    }
    const ByteState& first = runtime.registers.data[source.offset];
    if (first.kind != ByteKind::data || first.origin != Origin::meta_nfproto) {
        return;
    }
    if (compared.data[0] == kAfInet || compared.data[0] == kAfInet6) {
        runtime.family = compared.data[0];
    }
}

std::uint64_t transport_limit(const Policy& policy,
                              TransportProtocol protocol)
{
    std::uint64_t limit = policy.transport_header_limit;
    switch (protocol) {
    case TransportProtocol::tcp:
        return std::min<std::uint64_t>(limit, 60U);
    case TransportProtocol::udp:
        return std::min<std::uint64_t>(limit, 8U);
    case TransportProtocol::icmp:
    case TransportProtocol::icmpv6:
        return std::min<std::uint64_t>(limit, 8U);
    case TransportProtocol::sctp:
        return std::min<std::uint64_t>(limit, 12U);
    case TransportProtocol::unknown:
    case TransportProtocol::other:
        return limit;
    }
    return limit;
}

struct MetaInfo {
    std::size_t length{0};
    Origin origin{Origin::computed};
};

bool meta_info(std::uint32_t key, MetaInfo& info)
{
    switch (key) {
    case 0U:
    case 2U:
    case 3U:
    case 4U:
    case 5U:
    case 10U:
    case 11U:
    case 12U:
    case 13U:
    case 14U:
    case 21U:
    case 22U:
    case 28U:
        info = MetaInfo{4U, Origin::computed};
        return true;
    case 1U:
    case 8U:
    case 9U:
    case 19U:
    case 20U:
        info = MetaInfo{2U, Origin::computed};
        return true;
    case 6U:
    case 7U:
    case 17U:
    case 18U:
    case 29U:
    case 30U:
        info = MetaInfo{16U, Origin::computed};
        return true;
    case 24U:
    case 26U:
    case 27U:
        info = MetaInfo{1U, Origin::computed};
        return true;
    case 15U:
        info = MetaInfo{1U, Origin::meta_nfproto};
        return true;
    case 16U:
        info = MetaInfo{1U, Origin::meta_l4proto};
        return true;
    case 23U:
    case 25U:
        info = MetaInfo{8U, Origin::computed};
        return true;
    default:
        return false;
    }
}

bool parse_payload_expression(Context& context,
                              const std::vector<Attribute>& attributes,
                              RuleRuntime& runtime, std::size_t expression_offset)
{
    const Attribute* dreg_attribute = nullptr;
    const Attribute* sreg_attribute = nullptr;
    if (!find_unique(context, attributes, kNftaPayloadDreg, runtime.chain,
                     false, dreg_attribute) ||
        !find_unique(context, attributes, kNftaPayloadSreg, runtime.chain,
                     false, sreg_attribute)) {
        return false;
    }
    if ((dreg_attribute == nullptr) == (sreg_attribute == nullptr)) {
        return context.fail(ErrorCode::invalid_attribute_value,
                            expression_offset, runtime.chain,
                            "payload requires exactly one of dreg or sreg");
    }

    const Attribute* base_attribute = nullptr;
    const Attribute* offset_attribute = nullptr;
    const Attribute* length_attribute = nullptr;
    if (!find_unique(context, attributes, kNftaPayloadBase, runtime.chain, true,
                     base_attribute) ||
        !find_unique(context, attributes, kNftaPayloadOffset, runtime.chain,
                     true, offset_attribute) ||
        !find_unique(context, attributes, kNftaPayloadLen, runtime.chain, true,
                     length_attribute)) {
        return false;
    }

    std::uint32_t base = 0U;
    std::uint32_t offset = 0U;
    std::uint32_t length = 0U;
    if (!parse_be32(context, *base_attribute, runtime.chain, base) ||
        !parse_be32(context, *offset_attribute, runtime.chain, offset) ||
        !parse_be32(context, *length_attribute, runtime.chain, length)) {
        return false;
    }
    if (base > 2U) {
        return context.fail(ErrorCode::invalid_attribute_value,
                            base_attribute->offset, runtime.chain,
                            "payload base must be link, network, or transport");
    }
    if (length == 0U ||
        static_cast<std::size_t>(length) >
            context.policy.limits.max_payload_length) {
        return context.fail(ErrorCode::invalid_attribute_value,
                            length_attribute->offset, runtime.chain,
                            "payload length is zero or exceeds policy limit");
    }

    const std::uint64_t end =
        static_cast<std::uint64_t>(offset) + static_cast<std::uint64_t>(length);
    std::uint64_t boundary = 0U;
    Origin origin = Origin::payload_link;
    if (base == 0U) {
        boundary = context.policy.link_header_limit;
        origin = Origin::payload_link;
    } else if (base == 1U) {
        boundary = context.policy.network_header_limit;
        origin = Origin::payload_network;
    } else {
        if (runtime.transport == TransportProtocol::unknown &&
            context.policy.require_transport_protocol) {
            return context.fail(ErrorCode::unverified_transport_offset,
                                base_attribute->offset, runtime.chain,
                                "transport payload access precedes protocol validation");
        }
        boundary = transport_limit(context.policy, runtime.transport);
        origin = Origin::payload_transport;
    }
    if (end > boundary) {
        return context.fail(ErrorCode::payload_out_of_bounds,
                            offset_attribute->offset, runtime.chain,
                            "payload offset plus length exceeds protocol header boundary");
    }

    const std::size_t access_length = static_cast<std::size_t>(length);
    if (dreg_attribute != nullptr) {
        std::uint32_t dreg = 0U;
        if (!parse_be32(context, *dreg_attribute, runtime.chain, dreg)) {
            return false;
        }
        RegisterRange range;
        if (!map_data_register(context, dreg, access_length, runtime.chain,
                               dreg_attribute->offset, range, false)) {
            return false;
        }
        for (std::size_t index = 0U; index < access_length; ++index) {
            Origin byte_origin = origin;
            if (base == 1U) {
                const std::uint64_t position =
                    static_cast<std::uint64_t>(offset) +
                    static_cast<std::uint64_t>(index);
                const bool is_ipv4_protocol =
                    runtime.family == kAfInet && position == 9U;
                const bool is_ipv6_protocol =
                    runtime.family == kAfInet6 && position == 6U;
                if (is_ipv4_protocol || is_ipv6_protocol) {
                    byte_origin = Origin::payload_l4proto;
                }
            }
            ByteState& byte = runtime.registers.data[range.offset + index];
            byte.kind = ByteKind::data;
            byte.origin = byte_origin;
        }
    } else {
        std::uint32_t sreg = 0U;
        if (!parse_be32(context, *sreg_attribute, runtime.chain, sreg)) {
            return false;
        }
        RegisterRange range;
        if (!map_data_register(context, sreg, access_length, runtime.chain,
                               sreg_attribute->offset, range, true) ||
            !read_data(context, runtime.registers, range, runtime.chain,
                       sreg_attribute->offset)) {
            return false;
        }
    }
    return true;
}

bool parse_meta_expression(Context& context,
                           const std::vector<Attribute>& attributes,
                           RuleRuntime& runtime, std::size_t expression_offset)
{
    const Attribute* key_attribute = nullptr;
    const Attribute* dreg_attribute = nullptr;
    const Attribute* sreg_attribute = nullptr;
    if (!find_unique(context, attributes, kNftaMetaKey, runtime.chain, true,
                     key_attribute) ||
        !find_unique(context, attributes, kNftaMetaDreg, runtime.chain, false,
                     dreg_attribute) ||
        !find_unique(context, attributes, kNftaMetaSreg, runtime.chain, false,
                     sreg_attribute)) {
        return false;
    }
    if ((dreg_attribute == nullptr) == (sreg_attribute == nullptr)) {
        return context.fail(ErrorCode::invalid_attribute_value,
                            expression_offset, runtime.chain,
                            "meta requires exactly one of dreg or sreg");
    }

    std::uint32_t key = 0U;
    if (!parse_be32(context, *key_attribute, runtime.chain, key)) {
        return false;
    }
    MetaInfo info;
    if (!meta_info(key, info)) {
        return context.fail(ErrorCode::unsupported_meta_key, key_attribute->offset,
                            runtime.chain, "unsupported meta key");
    }

    if (dreg_attribute != nullptr) {
        std::uint32_t dreg = 0U;
        if (!parse_be32(context, *dreg_attribute, runtime.chain, dreg)) {
            return false;
        }
        RegisterRange range;
        if (!map_data_register(context, dreg, info.length, runtime.chain,
                               dreg_attribute->offset, range, false)) {
            return false;
        }
        write_data(runtime.registers, range, info.origin);
    } else {
        std::uint32_t sreg = 0U;
        if (!parse_be32(context, *sreg_attribute, runtime.chain, sreg)) {
            return false;
        }
        RegisterRange range;
        if (!map_data_register(context, sreg, info.length, runtime.chain,
                               sreg_attribute->offset, range, true) ||
            !read_data(context, runtime.registers, range, runtime.chain,
                       sreg_attribute->offset)) {
            return false;
        }
    }
    return true;
}

bool parse_immediate_expression(Context& context,
                                const std::vector<Attribute>& attributes,
                                std::size_t attribute_depth,
                                RuleRuntime& runtime)
{
    const Attribute* dreg_attribute = nullptr;
    const Attribute* data_attribute = nullptr;
    if (!find_unique(context, attributes, kNftaImmediateDreg, runtime.chain,
                     true, dreg_attribute) ||
        !find_unique(context, attributes, kNftaImmediateData, runtime.chain,
                     true, data_attribute)) {
        return false;
    }

    std::uint32_t dreg = 0U;
    if (!parse_be32(context, *dreg_attribute, runtime.chain, dreg)) {
        return false;
    }
    DataSpec data;
    if (!parse_nested_data(context, *data_attribute, attribute_depth,
                           runtime.chain, data)) {
        return false;
    }

    if (dreg == kNftRegVerdict) {
        if (data.kind != DataSpec::Kind::verdict) {
            return context.fail(ErrorCode::data_as_verdict,
                                data_attribute->offset, runtime.chain,
                                "plain data cannot be written to verdict register");
        }
        return apply_verdict(context, runtime, data.verdict,
                             data_attribute->offset);
    }

    if (data.kind != DataSpec::Kind::value) {
        return context.fail(ErrorCode::data_as_verdict,
                            data_attribute->offset, runtime.chain,
                            "verdict data cannot be written to a data register");
    }
    RegisterRange range;
    if (!map_data_register(context, dreg, data.value.size, runtime.chain,
                           dreg_attribute->offset, range, false)) {
        return false;
    }
    write_data(runtime.registers, range, Origin::immediate);
    return true;
}

bool parse_cmp_expression(Context& context,
                          const std::vector<Attribute>& attributes,
                          std::size_t attribute_depth, RuleRuntime& runtime,
                          std::size_t expression_offset)
{
    const Attribute* sreg_attribute = nullptr;
    const Attribute* operation_attribute = nullptr;
    const Attribute* data_attribute = nullptr;
    if (!find_unique(context, attributes, kNftaCmpSreg, runtime.chain, true,
                     sreg_attribute) ||
        !find_unique(context, attributes, kNftaCmpOp, runtime.chain, true,
                     operation_attribute) ||
        !find_unique(context, attributes, kNftaCmpData, runtime.chain, true,
                     data_attribute)) {
        return false;
    }

    std::uint32_t sreg = 0U;
    std::uint32_t operation = 0U;
    if (!parse_be32(context, *sreg_attribute, runtime.chain, sreg) ||
        !parse_be32(context, *operation_attribute, runtime.chain, operation)) {
        return false;
    }
    if (operation > 5U) {
        return context.fail(ErrorCode::invalid_attribute_value,
                            operation_attribute->offset, runtime.chain,
                            "unsupported comparison operation");
    }

    DataSpec data;
    if (!parse_nested_data(context, *data_attribute, attribute_depth,
                           runtime.chain, data)) {
        return false;
    }
    if (data.kind != DataSpec::Kind::value) {
        return context.fail(ErrorCode::verdict_as_data,
                            data_attribute->offset, runtime.chain,
                            "comparison cannot use a verdict as data");
    }

    RegisterRange range;
    if (!map_data_register(context, sreg, data.value.size, runtime.chain,
                           sreg_attribute->offset, range, true) ||
        !read_data(context, runtime.registers, range, runtime.chain,
                   sreg_attribute->offset)) {
        return false;
    }
    if (operation == 0U) {
        (void)set_transport_proof(runtime, range, data.value);
        set_network_family_proof(runtime, range, data.value);
    }
    (void)expression_offset;
    return true;
}

bool parse_bitwise_expression(Context& context,
                              const std::vector<Attribute>& attributes,
                              std::size_t attribute_depth,
                              RuleRuntime& runtime,
                              std::size_t expression_offset)
{
    const Attribute* sreg_attribute = nullptr;
    const Attribute* dreg_attribute = nullptr;
    const Attribute* length_attribute = nullptr;
    const Attribute* mask_attribute = nullptr;
    const Attribute* xor_attribute = nullptr;
    if (!find_unique(context, attributes, kNftaBitwiseSreg, runtime.chain, true,
                     sreg_attribute) ||
        !find_unique(context, attributes, kNftaBitwiseDreg, runtime.chain, true,
                     dreg_attribute) ||
        !find_unique(context, attributes, kNftaBitwiseLen, runtime.chain, true,
                     length_attribute) ||
        !find_unique(context, attributes, kNftaBitwiseMask, runtime.chain, true,
                     mask_attribute) ||
        !find_unique(context, attributes, kNftaBitwiseXor, runtime.chain, false,
                     xor_attribute)) {
        return false;
    }

    std::uint32_t sreg = 0U;
    std::uint32_t dreg = 0U;
    std::uint32_t length = 0U;
    if (!parse_be32(context, *sreg_attribute, runtime.chain, sreg) ||
        !parse_be32(context, *dreg_attribute, runtime.chain, dreg) ||
        !parse_be32(context, *length_attribute, runtime.chain, length)) {
        return false;
    }
    if (length == 0U) {
        return context.fail(ErrorCode::invalid_attribute_value,
                            length_attribute->offset, runtime.chain,
                            "bitwise length must be non-zero");
    }

    const std::size_t access_length = static_cast<std::size_t>(length);
    RegisterRange source_range;
    RegisterRange destination_range;
    if (!map_data_register(context, sreg, access_length, runtime.chain,
                           sreg_attribute->offset, source_range, true) ||
        !map_data_register(context, dreg, access_length, runtime.chain,
                           dreg_attribute->offset, destination_range, false)) {
        return false;
    }

    Span mask;
    if (!raw_or_data_value(context, *mask_attribute, attribute_depth,
                           runtime.chain, mask)) {
        return false;
    }
    if (mask.size != access_length) {
        return context.fail(ErrorCode::bitwise_length_mismatch,
                            mask_attribute->offset, runtime.chain,
                            "bitwise mask length does not match register access");
    }

    if (xor_attribute != nullptr) {
        Span xor_value;
        if (!raw_or_data_value(context, *xor_attribute, attribute_depth,
                               runtime.chain, xor_value)) {
            return false;
        }
        if (xor_value.size != access_length) {
            return context.fail(ErrorCode::bitwise_length_mismatch,
                                xor_attribute->offset, runtime.chain,
                                "bitwise xor length does not match register access");
        }
    }

    if (!read_data(context, runtime.registers, source_range, runtime.chain,
                   sreg_attribute->offset)) {
        return false;
    }
    write_data(runtime.registers, destination_range, Origin::computed);
    (void)expression_offset;
    return true;
}

bool parse_lookup_expression(Context& context,
                             const std::vector<Attribute>& attributes,
                             RuleRuntime& runtime,
                             std::size_t expression_offset)
{
    const Attribute* set_attribute = nullptr;
    const Attribute* sreg_attribute = nullptr;
    const Attribute* dreg_attribute = nullptr;
    const Attribute* set_id_attribute = nullptr;
    if (!find_unique(context, attributes, kNftaLookupSet, runtime.chain, false,
                     set_attribute) ||
        !find_unique(context, attributes, kNftaLookupSreg, runtime.chain, true,
                     sreg_attribute) ||
        !find_unique(context, attributes, kNftaLookupDreg, runtime.chain, false,
                     dreg_attribute) ||
        !find_unique(context, attributes, kNftaLookupSetId, runtime.chain,
                     false, set_id_attribute)) {
        return false;
    }
    if (set_attribute == nullptr && set_id_attribute == nullptr) {
        return context.fail(ErrorCode::missing_attribute, expression_offset,
                            runtime.chain,
                            "lookup requires a set name or set id");
    }

    std::string set_name;
    bool has_set_name = false;
    if (!parse_optional_string(context, set_attribute, runtime.chain,
                               has_set_name, set_name)) {
        return false;
    }
    std::uint32_t set_id = 0U;
    if (set_id_attribute != nullptr &&
        !parse_be32(context, *set_id_attribute, runtime.chain, set_id)) {
        return false;
    }
    if (has_set_name &&
        !authorize_set(context, runtime, set_name, set_attribute->offset)) {
        return false;
    }
    if (!has_set_name && !context.policy.allowed_sets.empty()) {
        return context.fail(ErrorCode::unauthorized_set, expression_offset,
                            runtime.chain,
                            "set id cannot be authorized by name allowlist");
    }

    const SetPolicy set_policy =
        has_set_name ? set_policy_for(context.policy, runtime.table, set_name)
                     : SetPolicy{};
    if (set_policy.key_len == 0U || set_policy.data_len == 0U) {
        return context.fail(ErrorCode::invalid_attribute_value,
                            expression_offset, runtime.chain,
                            "set key/data length must be non-zero");
    }

    std::uint32_t sreg = 0U;
    if (!parse_be32(context, *sreg_attribute, runtime.chain, sreg)) {
        return false;
    }
    RegisterRange key_range;
    if (!map_data_register(context, sreg, set_policy.key_len, runtime.chain,
                           sreg_attribute->offset, key_range, true) ||
        !read_data(context, runtime.registers, key_range, runtime.chain,
                   sreg_attribute->offset)) {
        return false;
    }

    std::uint32_t dreg = kNftRegVerdict;
    if (dreg_attribute != nullptr &&
        !parse_be32(context, *dreg_attribute, runtime.chain, dreg)) {
        return false;
    }
    if (dreg == kNftRegVerdict) {
        mark_verdict(runtime.registers);
        return true;
    }
    if (set_policy.verdict_result) {
        return context.fail(ErrorCode::data_as_verdict,
                            dreg_attribute->offset, runtime.chain,
                            "verdict-producing set cannot write a data register");
    }

    RegisterRange result_range;
    if (!map_data_register(context, dreg, set_policy.data_len, runtime.chain,
                           dreg_attribute->offset, result_range, false)) {
        return false;
    }
    write_data(runtime.registers, result_range, Origin::computed);
    (void)set_id;
    return true;
}

bool parse_dynset_expression(Context& context,
                             const std::vector<Attribute>& attributes,
                             RuleRuntime& runtime,
                             std::size_t expression_offset)
{
    const Attribute* key_attribute = nullptr;
    const Attribute* data_attribute = nullptr;
    const Attribute* set_attribute = nullptr;
    const Attribute* set_id_attribute = nullptr;
    if (!find_unique(context, attributes, kNftaDynsetSregKey, runtime.chain,
                     true, key_attribute) ||
        !find_unique(context, attributes, kNftaDynsetSregData, runtime.chain,
                     false, data_attribute) ||
        !find_unique(context, attributes, kNftaDynsetSet, runtime.chain, false,
                     set_attribute) ||
        !find_unique(context, attributes, kNftaDynsetSetId, runtime.chain,
                     false, set_id_attribute)) {
        return false;
    }
    if (set_attribute == nullptr && set_id_attribute == nullptr) {
        return context.fail(ErrorCode::missing_attribute, expression_offset,
                            runtime.chain,
                            "dynset requires a set name or set id");
    }

    std::string set_name;
    bool has_set_name = false;
    if (!parse_optional_string(context, set_attribute, runtime.chain,
                               has_set_name, set_name)) {
        return false;
    }
    std::uint32_t set_id = 0U;
    if (set_id_attribute != nullptr &&
        !parse_be32(context, *set_id_attribute, runtime.chain, set_id)) {
        return false;
    }
    if (has_set_name &&
        !authorize_set(context, runtime, set_name, set_attribute->offset)) {
        return false;
    }
    if (!has_set_name && !context.policy.allowed_sets.empty()) {
        return context.fail(ErrorCode::unauthorized_set, expression_offset,
                            runtime.chain,
                            "set id cannot be authorized by name allowlist");
    }

    const SetPolicy set_policy =
        has_set_name ? set_policy_for(context.policy, runtime.table, set_name)
                     : SetPolicy{};
    if (set_policy.key_len == 0U ||
        (data_attribute != nullptr && set_policy.data_len == 0U)) {
        return context.fail(ErrorCode::invalid_attribute_value,
                            expression_offset, runtime.chain,
                            "set key/data length must be non-zero");
    }

    std::uint32_t key_register = 0U;
    if (!parse_be32(context, *key_attribute, runtime.chain, key_register)) {
        return false;
    }
    RegisterRange key_range;
    if (!map_data_register(context, key_register, set_policy.key_len,
                           runtime.chain, key_attribute->offset, key_range,
                           true) ||
        !read_data(context, runtime.registers, key_range, runtime.chain,
                   key_attribute->offset)) {
        return false;
    }

    if (data_attribute != nullptr) {
        std::uint32_t data_register = 0U;
        if (!parse_be32(context, *data_attribute, runtime.chain,
                        data_register)) {
            return false;
        }
        RegisterRange data_range;
        if (!map_data_register(context, data_register, set_policy.data_len,
                               runtime.chain, data_attribute->offset, data_range,
                               true) ||
            !read_data(context, runtime.registers, data_range, runtime.chain,
                       data_attribute->offset)) {
            return false;
        }
    }
    (void)set_id;
    return true;
}

bool parse_verdict_expression(Context& context,
                              const std::vector<Attribute>& attributes,
                              RuleRuntime& runtime,
                              std::size_t expression_offset)
{
    VerdictSpec verdict;
    if (!parse_verdict_attributes(context, attributes, runtime.chain,
                                  verdict)) {
        return false;
    }
    return apply_verdict(context, runtime, verdict, expression_offset);
}

bool parse_expression(Context& context, const Attribute& element,
                      std::size_t element_depth, RuleRuntime& runtime)
{
    std::vector<Attribute> element_scratch;
    const std::vector<Attribute>* element_attributes = nullptr;
    if (!get_children(context, element, element_depth, element_scratch,
                      element_attributes, runtime.chain)) {
        return false;
    }

    const Attribute* name_attribute = nullptr;
    const Attribute* data_attribute = nullptr;
    if (!find_unique(context, *element_attributes, kNftaExprName,
                     runtime.chain, true, name_attribute) ||
        !find_unique(context, *element_attributes, kNftaExprData,
                     runtime.chain, true, data_attribute)) {
        return false;
    }

    std::string name;
    if (!parse_string(context, *name_attribute, runtime.chain, name)) {
        return false;
    }

    ++context.result.statistics.expressions;
    if (context.result.statistics.expressions >
        context.policy.limits.max_expressions) {
        return context.fail(ErrorCode::too_many_expressions,
                            name_attribute->offset, runtime.chain,
                            "expression budget exceeded");
    }

    std::vector<Attribute> data_scratch;
    const std::vector<Attribute>* data_attributes = nullptr;
    const std::size_t data_depth = element_depth + 1U;
    if (!get_children(context, *data_attribute, data_depth, data_scratch,
                      data_attributes, runtime.chain)) {
        return false;
    }

    if (name == "payload") {
        return parse_payload_expression(context, *data_attributes, runtime,
                                        element.offset);
    }
    if (name == "meta") {
        return parse_meta_expression(context, *data_attributes, runtime,
                                     element.offset);
    }
    if (name == "immediate") {
        return parse_immediate_expression(context, *data_attributes, data_depth,
                                          runtime);
    }
    if (name == "cmp") {
        return parse_cmp_expression(context, *data_attributes, data_depth,
                                    runtime, element.offset);
    }
    if (name == "bitwise") {
        return parse_bitwise_expression(context, *data_attributes, data_depth,
                                        runtime, element.offset);
    }
    if (name == "lookup") {
        return parse_lookup_expression(context, *data_attributes, runtime,
                                       element.offset);
    }
    if (name == "dynset") {
        return parse_dynset_expression(context, *data_attributes, runtime,
                                       element.offset);
    }
    if (name == "verdict") {
        return parse_verdict_expression(context, *data_attributes, runtime,
                                        element.offset);
    }

    return context.fail(ErrorCode::unsupported_expression,
                        name_attribute->offset, runtime.chain,
                        "expression is outside the supported core set");
}

bool parse_expression_list(Context& context, const Attribute& expressions,
                           std::size_t attribute_depth, RuleRuntime& runtime)
{
    std::vector<Attribute> list_scratch;
    const std::vector<Attribute>* list = nullptr;
    if (!get_children(context, expressions, attribute_depth, list_scratch, list,
                      runtime.chain)) {
        return false;
    }

    for (const Attribute& element : *list) {
        if (element.type != kNftaListElem) {
            return context.fail(ErrorCode::invalid_attribute_value,
                                element.offset, runtime.chain,
                                "rule expression list contains a non-element attr");
        }
        if (!parse_expression(context, element, attribute_depth + 1U,
                              runtime)) {
            return false;
        }
    }
    return true;
}

bool parse_rule(Context& context, const std::vector<Attribute>& attributes,
                std::size_t attribute_depth, std::uint8_t family,
                RuleRecord& record)
{
    const Attribute* table_attribute = nullptr;
    const Attribute* chain_attribute = nullptr;
    if (!find_unique(context, attributes, kNftaRuleTable, "", true,
                     table_attribute) ||
        !find_unique(context, attributes, kNftaRuleChain, "", true,
                     chain_attribute)) {
        return false;
    }

    std::string table;
    std::string chain;
    if (!parse_string(context, *table_attribute, "", table) ||
        !parse_string(context, *chain_attribute, "", chain)) {
        return false;
    }

    ++context.result.statistics.rules;
    if (context.result.statistics.rules > context.policy.limits.max_rules) {
        return context.fail(ErrorCode::budget_exceeded, table_attribute->offset,
                            chain, "rule budget exceeded");
    }

    if (!context.policy.allowed_tables.empty() &&
        context.policy.allowed_tables.find(table) ==
            context.policy.allowed_tables.end()) {
        return context.fail(ErrorCode::unauthorized_table,
                            table_attribute->offset, chain,
                            "rule table is not authorized for this tenant");
    }

    RuleRuntime runtime;
    runtime.table = table;
    runtime.chain = chain;
    runtime.source = canonical_chain(table, chain);
    runtime.offset = table_attribute->offset;
    runtime.family = family;

    if (!context.policy.allowed_chains.empty() &&
        !set_contains_chain(context.policy.allowed_chains, table, chain)) {
        return context.fail(ErrorCode::unauthorized_chain,
                            chain_attribute->offset, chain,
                            "rule chain is not authorized for this tenant");
    }

    const Attribute* expressions = nullptr;
    if (!find_unique(context, attributes, kNftaRuleExpressions, chain, false,
                     expressions)) {
        return false;
    }
    if (expressions != nullptr &&
        !parse_expression_list(context, *expressions, attribute_depth,
                               runtime)) {
        return false;
    }

    record.source = runtime.source;
    record.offset = runtime.offset;
    record.targets = std::move(runtime.jumps);
    return true;
}

bool parse_nft_message(Context& context, const Span& payload,
                       std::uint8_t message_type, RuleRecord& record,
                       bool& has_rule)
{
    has_rule = false;
    if (payload.size < 4U) {
        return context.fail(ErrorCode::missing_nfgenmsg, payload.offset, "",
                            "nftables message is missing nfgenmsg");
    }
    const std::uint8_t family = payload.data[0];

    std::vector<Attribute> attributes;
    const Span attributes_span =
        payload.slice(4U, payload.size - 4U);
    if (!parse_attributes(context, attributes_span, 1U, attributes, "")) {
        return false;
    }

    if (message_type != kNftMsgNewRule) {
        return true;
    }

    if (!parse_rule(context, attributes, 1U, family, record)) {
        return false;
    }
    has_rule = true;
    return true;
}

bool detect_chain_cycles(Context& context,
                         const std::vector<RuleRecord>& records)
{
    std::map<std::string, std::set<std::string>> adjacency;
    std::map<std::string, std::size_t> indegree;
    std::map<std::string, std::size_t> first_offset;

    for (const RuleRecord& record : records) {
        adjacency[record.source];
        indegree[record.source];
        if (first_offset.find(record.source) == first_offset.end()) {
            first_offset[record.source] = record.offset;
        }
        for (const std::string& target : record.targets) {
            adjacency[record.source].insert(target);
            adjacency[target];
            indegree[target];
            if (first_offset.find(target) == first_offset.end()) {
                first_offset[target] = record.offset;
            }
        }
    }

    for (const auto& entry : adjacency) {
        for (const std::string& target : entry.second) {
            ++indegree[target];
        }
    }

    std::vector<std::string> ready;
    for (const auto& entry : indegree) {
        if (entry.second == 0U) {
            ready.push_back(entry.first);
        }
    }

    std::size_t processed = 0U;
    while (!ready.empty()) {
        const std::string current = ready.back();
        ready.pop_back();
        ++processed;
        const auto adjacency_iterator = adjacency.find(current);
        if (adjacency_iterator == adjacency.end()) {
            continue;
        }
        for (const std::string& target : adjacency_iterator->second) {
            std::size_t& degree = indegree[target];
            if (degree > 0U) {
                --degree;
            }
            if (degree == 0U) {
                ready.push_back(target);
            }
        }
    }

    if (processed == indegree.size()) {
        return true;
    }

    std::string cycle_node;
    for (const auto& entry : indegree) {
        if (entry.second > 0U) {
            cycle_node = entry.first;
            break;
        }
    }
    const std::size_t offset =
        first_offset.find(cycle_node) == first_offset.end()
            ? 0U
            : first_offset[cycle_node];
    return context.fail(ErrorCode::chain_loop, offset, cycle_node,
                        "chain jump dependency graph contains a cycle");
}

}

const char* error_code_name(ErrorCode code) noexcept
{
    switch (code) {
    case ErrorCode::none:
        return "none";
    case ErrorCode::truncated_netlink_header:
        return "truncated_netlink_header";
    case ErrorCode::invalid_netlink_length:
        return "invalid_netlink_length";
    case ErrorCode::netlink_length_overflow:
        return "netlink_length_overflow";
    case ErrorCode::missing_nfgenmsg:
        return "missing_nfgenmsg";
    case ErrorCode::truncated_attribute:
        return "truncated_attribute";
    case ErrorCode::invalid_attribute_length:
        return "invalid_attribute_length";
    case ErrorCode::attribute_length_overflow:
        return "attribute_length_overflow";
    case ErrorCode::nesting_too_deep:
        return "nesting_too_deep";
    case ErrorCode::too_many_messages:
        return "too_many_messages";
    case ErrorCode::too_many_attributes:
        return "too_many_attributes";
    case ErrorCode::too_many_expressions:
        return "too_many_expressions";
    case ErrorCode::missing_attribute:
        return "missing_attribute";
    case ErrorCode::duplicate_attribute:
        return "duplicate_attribute";
    case ErrorCode::invalid_attribute_value:
        return "invalid_attribute_value";
    case ErrorCode::invalid_string:
        return "invalid_string";
    case ErrorCode::unsupported_expression:
        return "unsupported_expression";
    case ErrorCode::unsupported_meta_key:
        return "unsupported_meta_key";
    case ErrorCode::unsupported_register:
        return "unsupported_register";
    case ErrorCode::register_out_of_bounds:
        return "register_out_of_bounds";
    case ErrorCode::uninitialized_register_read:
        return "uninitialized_register_read";
    case ErrorCode::verdict_as_data:
        return "verdict_as_data";
    case ErrorCode::data_as_verdict:
        return "data_as_verdict";
    case ErrorCode::payload_out_of_bounds:
        return "payload_out_of_bounds";
    case ErrorCode::unverified_transport_offset:
        return "unverified_transport_offset";
    case ErrorCode::bitwise_length_mismatch:
        return "bitwise_length_mismatch";
    case ErrorCode::invalid_verdict:
        return "invalid_verdict";
    case ErrorCode::unauthorized_table:
        return "unauthorized_table";
    case ErrorCode::unauthorized_chain:
        return "unauthorized_chain";
    case ErrorCode::unauthorized_set:
        return "unauthorized_set";
    case ErrorCode::chain_loop:
        return "chain_loop";
    case ErrorCode::missing_rule_context:
        return "missing_rule_context";
    case ErrorCode::budget_exceeded:
        return "budget_exceeded";
    case ErrorCode::internal_error:
        return "internal_error";
    }
    return "unknown";
}

ValidationResult validate(const std::uint8_t* data, std::size_t size,
                          const Policy& policy)
{
    ValidationResult result;
    if (data == nullptr && size != 0U) {
        result.errors.push_back(
            Error{ErrorCode::internal_error, 0U, "",
                  "non-empty input has a null data pointer"});
        return result;
    }

    Context context{policy, result};
    std::vector<RuleRecord> records;
    std::size_t position = 0U;

    while (position < size) {
        const std::size_t remaining = size - position;
        if (remaining < kNlmsgHeaderLen) {
            (void)context.fail(ErrorCode::truncated_netlink_header, position, "",
                               "truncated nlmsghdr");
            return result;
        }

        ++result.statistics.messages;
        if (result.statistics.messages > policy.limits.max_messages) {
            (void)context.fail(ErrorCode::too_many_messages, position, "",
                               "netlink message budget exceeded");
            return result;
        }

        const std::uint32_t raw_length = read_le32(data + position);
        const std::size_t length = static_cast<std::size_t>(raw_length);
        if (length < kNlmsgHeaderLen) {
            (void)context.fail(ErrorCode::invalid_netlink_length, position, "",
                               "nlmsg_len is smaller than nlmsghdr");
            return result;
        }
        if (length > remaining) {
            (void)context.fail(ErrorCode::invalid_netlink_length, position, "",
                               "nlmsg_len exceeds remaining input");
            return result;
        }

        const std::size_t padding = (4U - (length % 4U)) % 4U;
        if (padding > remaining - length) {
            (void)context.fail(ErrorCode::netlink_length_overflow, position, "",
                               "aligned nlmsg_len exceeds remaining input");
            return result;
        }

        const std::uint16_t message_type =
            read_le16(data + position + 4U);
        const std::uint8_t subsystem =
            static_cast<std::uint8_t>(message_type >> 8U);
        if (subsystem == kNfnlSubsysNftables) {
            ++result.statistics.nft_messages;
            const Span message_payload{
                data + position + kNlmsgHeaderLen,
                length - kNlmsgHeaderLen,
                position + kNlmsgHeaderLen};
            const std::uint8_t nft_message_type =
                static_cast<std::uint8_t>(message_type & 0x00ffU);
            RuleRecord record;
            bool has_rule = false;
            if (!parse_nft_message(context, message_payload,
                                   nft_message_type, record, has_rule)) {
                return result;
            }
            if (has_rule) {
                records.push_back(std::move(record));
            }
        }

        position += length + padding;
    }

    if (policy.require_declared_jump_targets) {
        std::set<std::string> declared;
        for (const RuleRecord& record : records) {
            declared.insert(record.source);
        }
        for (const RuleRecord& record : records) {
            for (const std::string& target : record.targets) {
                if (declared.find(target) == declared.end()) {
                    (void)context.fail(ErrorCode::unauthorized_chain,
                                       record.offset, record.source,
                                       "jump target is not declared in this batch");
                    return result;
                }
            }
        }
    }

    if (policy.forbid_chain_cycles &&
        !detect_chain_cycles(context, records)) {
        return result;
    }
    return result;
}

ValidationResult validate(const std::vector<std::uint8_t>& data,
                          const Policy& policy)
{
    return validate(data.data(), data.size(), policy);
}

}
