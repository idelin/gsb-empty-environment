#include "nftv/nftv.h"

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {

using Bytes = std::vector<std::uint8_t>;

constexpr std::uint16_t kNlaNested = 0x8000U;

constexpr std::uint16_t kNftaRuleTable = 1U;
constexpr std::uint16_t kNftaRuleChain = 2U;
constexpr std::uint16_t kNftaRuleExpressions = 4U;
constexpr std::uint16_t kNftaListElem = 1U;
constexpr std::uint16_t kNftaExprName = 1U;
constexpr std::uint16_t kNftaExprData = 2U;

constexpr std::uint16_t kNftaDataValue = 1U;
constexpr std::uint16_t kNftaDataVerdict = 2U;
constexpr std::uint16_t kNftaVerdictCode = 1U;
constexpr std::uint16_t kNftaVerdictChain = 2U;

constexpr std::uint32_t kNftAccept = 1U;
constexpr std::uint32_t kNftJump = 0xfffffffdU;
constexpr std::uint32_t kNftGoto = 0xfffffffcU;

constexpr std::uint32_t kNftRegVerdict = 0U;
constexpr std::uint32_t kNftReg1 = 1U;
constexpr std::uint32_t kNftReg32_00 = 8U;
constexpr std::uint32_t kNftReg32_01 = 9U;
constexpr std::uint32_t kNftReg32_02 = 10U;
constexpr std::uint32_t kNftReg32_05 = 13U;
constexpr std::uint32_t kNftReg32_15 = 23U;

int g_failures = 0;

void check(bool condition, const char* expression, const char* test, int line)
{
    if (!condition) {
        ++g_failures;
        std::cerr << "FAIL " << test << ':' << line << ": " << expression
                  << '\n';
    }
}

#define CHECK(condition) check((condition), #condition, __func__, __LINE__)

void append_le16(Bytes& output, std::uint16_t value)
{
    output.push_back(static_cast<std::uint8_t>(value & 0x00ffU));
    output.push_back(static_cast<std::uint8_t>((value >> 8U) & 0x00ffU));
}

void append_le32(Bytes& output, std::uint32_t value)
{
    output.push_back(static_cast<std::uint8_t>(value & 0x000000ffU));
    output.push_back(static_cast<std::uint8_t>((value >> 8U) & 0x000000ffU));
    output.push_back(static_cast<std::uint8_t>((value >> 16U) & 0x000000ffU));
    output.push_back(static_cast<std::uint8_t>((value >> 24U) & 0x000000ffU));
}

void append_be32(Bytes& output, std::uint32_t value)
{
    output.push_back(static_cast<std::uint8_t>((value >> 24U) & 0x000000ffU));
    output.push_back(static_cast<std::uint8_t>((value >> 16U) & 0x000000ffU));
    output.push_back(static_cast<std::uint8_t>((value >> 8U) & 0x000000ffU));
    output.push_back(static_cast<std::uint8_t>(value & 0x000000ffU));
}

void append(Bytes& output, const Bytes& data)
{
    output.insert(output.end(), data.begin(), data.end());
}

void pad_to_four(Bytes& output)
{
    while ((output.size() % 4U) != 0U) {
        output.push_back(0U);
    }
}

Bytes attr(std::uint16_t type, const Bytes& payload, bool nested = false)
{
    Bytes output;
    const std::uint16_t raw_type =
        static_cast<std::uint16_t>(type | (nested ? kNlaNested : 0U));
    const std::uint16_t length =
        static_cast<std::uint16_t>(4U + payload.size());
    append_le16(output, length);
    append_le16(output, raw_type);
    append(output, payload);
    pad_to_four(output);
    return output;
}

Bytes concat(std::initializer_list<Bytes> pieces)
{
    Bytes output;
    for (const Bytes& piece : pieces) {
        append(output, piece);
    }
    return output;
}

Bytes be32_attr(std::uint16_t type, std::uint32_t value)
{
    Bytes payload;
    append_be32(payload, value);
    return attr(type, payload);
}

Bytes string_attr(std::uint16_t type, const std::string& value)
{
    Bytes payload(value.begin(), value.end());
    payload.push_back(0U);
    return attr(type, payload);
}

Bytes message(std::uint8_t message_type, const Bytes& attributes,
              std::uint8_t family = 2U)
{
    Bytes payload{family, 0U, 0U, 0U};
    append(payload, attributes);

    Bytes output;
    append_le32(output,
                static_cast<std::uint32_t>(16U + payload.size()));
    append_le16(output,
                static_cast<std::uint16_t>(0x0a00U | message_type));
    append_le16(output, 0x0001U);
    append_le32(output, 1U);
    append_le32(output, 0U);
    append(output, payload);
    return output;
}

Bytes batch_control(std::uint16_t message_type)
{
    Bytes output;
    append_le32(output, 20U);
    append_le16(output, message_type);
    append_le16(output, 0U);
    append_le32(output, 1U);
    append_le32(output, 0U);
    output.insert(output.end(), {0U, 0U, 0U, 0U});
    return output;
}

Bytes data_value(const Bytes& value)
{
    return attr(kNftaDataValue, value);
}

Bytes verdict_data(std::uint32_t code, const std::string& chain)
{
    Bytes attributes = be32_attr(kNftaVerdictCode, code);
    if (!chain.empty()) {
        append(attributes, string_attr(kNftaVerdictChain, chain));
    }
    return attr(kNftaDataVerdict, attributes, true);
}

Bytes expression(const std::string& name, const Bytes& data)
{
    const Bytes body = concat(
        {string_attr(kNftaExprName, name), attr(kNftaExprData, data, true)});
    return attr(kNftaListElem, body, true);
}

Bytes immediate_value(std::uint32_t dreg, const Bytes& value)
{
    return expression("immediate",
                      concat({be32_attr(1U, dreg),
                              attr(2U, data_value(value), true)}));
}

Bytes immediate_verdict(std::uint32_t dreg, std::uint32_t code,
                        const std::string& chain)
{
    return expression("immediate",
                      concat({be32_attr(1U, dreg),
                              attr(2U, verdict_data(code, chain), true)}));
}

Bytes payload_dreg(std::uint32_t base, std::uint32_t offset,
                   std::uint32_t length, std::uint32_t dreg)
{
    return expression("payload",
                      concat({be32_attr(1U, dreg), be32_attr(2U, base),
                              be32_attr(3U, offset), be32_attr(4U, length)}));
}

Bytes payload_sreg(std::uint32_t base, std::uint32_t offset,
                   std::uint32_t length, std::uint32_t sreg)
{
    return expression("payload",
                      concat({be32_attr(2U, base), be32_attr(3U, offset),
                              be32_attr(4U, length), be32_attr(5U, sreg)}));
}

Bytes meta_dreg(std::uint32_t key, std::uint32_t dreg)
{
    return expression("meta", concat({be32_attr(1U, dreg),
                                      be32_attr(2U, key)}));
}

Bytes cmp(std::uint32_t sreg, std::uint32_t operation, const Bytes& value)
{
    return expression("cmp",
                      concat({be32_attr(1U, sreg), be32_attr(2U, operation),
                              attr(3U, data_value(value), true)}));
}

Bytes bitwise(std::uint32_t sreg, std::uint32_t dreg, std::uint32_t length,
              const Bytes& mask, const Bytes* xor_value)
{
    Bytes attributes =
        concat({be32_attr(1U, sreg), be32_attr(2U, dreg),
                be32_attr(3U, length), attr(4U, mask)});
    if (xor_value != nullptr) {
        append(attributes, attr(5U, *xor_value));
    }
    return expression("bitwise", attributes);
}

Bytes lookup(std::uint32_t sreg, std::uint32_t dreg,
             const std::string& set_name)
{
    return expression("lookup",
                      concat({string_attr(1U, set_name), be32_attr(2U, sreg),
                              be32_attr(3U, dreg)}));
}

Bytes dynset(std::uint32_t key_sreg, std::uint32_t data_sreg,
             const std::string& set_name)
{
    return expression("dynset",
                      concat({be32_attr(1U, key_sreg),
                              be32_attr(2U, data_sreg),
                              string_attr(3U, set_name)}));
}

Bytes verdict_expression(std::uint32_t code, const std::string& chain)
{
    Bytes attributes = be32_attr(kNftaVerdictCode, code);
    if (!chain.empty()) {
        append(attributes, string_attr(kNftaVerdictChain, chain));
    }
    return expression("verdict", attributes);
}

Bytes expression_list(const std::vector<Bytes>& expressions)
{
    Bytes list;
    for (const Bytes& item : expressions) {
        append(list, item);
    }
    return attr(kNftaRuleExpressions, list, true);
}

Bytes rule(const std::string& table, const std::string& chain,
           const std::vector<Bytes>& expressions,
           std::uint8_t family = 2U)
{
    return message(6U, concat({string_attr(kNftaRuleTable, table),
                               string_attr(kNftaRuleChain, chain),
                               expression_list(expressions)}),
                   family);
}

bool has_error(const nftv::ValidationResult& result, nftv::ErrorCode code)
{
    for (const nftv::Error& error : result.errors) {
        if (error.code == code) {
            return true;
        }
    }
    return false;
}

void test_legal_rule_set()
{
    nftv::Policy policy;
    policy.allowed_tables.insert("tenant-a");
    policy.allowed_chains.insert("tenant-a:input");
    policy.allowed_chains.insert("tenant-a:accept-chain");
    policy.allowed_sets.insert("ports");
    policy.sets["ports"] = nftv::SetPolicy{4U, 2U, false};

    const Bytes mask{0xffU, 0xffU};
    const Bytes zero{0x00U, 0x00U};
    const std::vector<Bytes> expressions{
        payload_dreg(1U, 9U, 1U, kNftReg32_00),
        cmp(kNftReg32_00, 0U, Bytes{6U}),
        payload_dreg(2U, 0U, 2U, kNftReg32_01),
        cmp(kNftReg32_01, 0U, Bytes{0x01U, 0xbbU}),
        bitwise(kNftReg32_01, kNftReg32_02, 2U, mask, &zero),
        immediate_value(kNftReg32_00, Bytes{0x00U, 0x00U, 0x00U, 0x04U}),
        payload_sreg(2U, 0U, 4U, kNftReg32_00),
        lookup(kNftReg32_00, kNftReg32_02, "ports"),
        dynset(kNftReg32_00, kNftReg32_02, "ports"),
        meta_dreg(3U, kNftReg32_02),
        verdict_expression(kNftAccept, ""),
    };

    Bytes batch = rule("tenant-a", "input", expressions);
    append(batch, rule("tenant-a", "input",
                       {immediate_verdict(kNftRegVerdict, kNftJump,
                                          "accept-chain")}));

    const nftv::ValidationResult result =
        nftv::validate(batch.data(), batch.size(), policy);
    CHECK(result.ok());
    CHECK(result.statistics.rules == 2U);
    CHECK(result.statistics.nft_messages == 2U);
    CHECK(result.statistics.expressions == 12U);
    CHECK(result.statistics.jump_edges == 1U);
}

void test_batch_control_messages()
{
    Bytes batch = batch_control(16U);
    append(batch, rule("tenant-a", "input",
                       {verdict_expression(kNftAccept, "")}));
    append(batch, batch_control(17U));
    const nftv::ValidationResult result =
        nftv::validate(batch, nftv::Policy{});
    CHECK(result.ok());
    CHECK(result.statistics.messages == 3U);
    CHECK(result.statistics.nft_messages == 1U);
}

void test_legacy_register_mapping()
{
    const std::vector<Bytes> expressions{
        payload_dreg(0U, 0U, 16U, kNftReg1),
        cmp(kNftReg32_00 + 3U, 0U, Bytes{0x08U, 0x00U}),
    };
    const Bytes batch = rule("tenant-a", "input", expressions);
    const nftv::ValidationResult result = nftv::validate(batch, nftv::Policy{});
    CHECK(result.ok());
}

void test_register_out_of_bounds()
{
    const Bytes batch =
        rule("tenant-a", "input",
             {immediate_value(kNftReg32_15, Bytes{1U, 2U, 3U, 4U, 5U, 6U, 7U,
                                                   8U})});
    const nftv::ValidationResult result =
        nftv::validate(batch, nftv::Policy{});
    CHECK(!result.ok());
    CHECK(has_error(result, nftv::ErrorCode::register_out_of_bounds));
}

void test_bitwise_register_out_of_bounds()
{
    const Bytes mask(12U, 0xffU);
    const Bytes batch =
        rule("tenant-a", "input",
             {immediate_value(17U, Bytes(12U, 0U)),
              bitwise(17U, 22U, 12U, mask, nullptr)});
    const nftv::ValidationResult result =
        nftv::validate(batch, nftv::Policy{});
    CHECK(!result.ok());
    CHECK(has_error(result, nftv::ErrorCode::register_out_of_bounds));
}

void test_register_read_out_of_bounds()
{
    const Bytes batch =
        rule("tenant-a", "input",
             {immediate_value(kNftReg32_15, Bytes{1U, 2U, 3U, 4U}),
              cmp(kNftReg32_15, 0U, Bytes(8U, 0U))});
    const nftv::ValidationResult result =
        nftv::validate(batch, nftv::Policy{});
    CHECK(!result.ok());
    CHECK(has_error(result, nftv::ErrorCode::register_out_of_bounds));
}

void test_unsupported_register()
{
    const Bytes batch =
        rule("tenant-a", "input",
             {immediate_value(7U, Bytes{1U, 2U, 3U, 4U})});
    const nftv::ValidationResult result =
        nftv::validate(batch, nftv::Policy{});
    CHECK(!result.ok());
    CHECK(has_error(result, nftv::ErrorCode::unsupported_register));
}

void test_uninitialized_read()
{
    const Bytes batch =
        rule("tenant-a", "input",
             {cmp(kNftReg32_05, 0U, Bytes{0U, 0U, 0U, 0U})});
    const nftv::ValidationResult result =
        nftv::validate(batch, nftv::Policy{});
    CHECK(!result.ok());
    CHECK(has_error(result, nftv::ErrorCode::uninitialized_register_read));
}

void test_partial_register_read()
{
    const Bytes batch =
        rule("tenant-a", "input",
             {immediate_value(kNftReg32_00, Bytes{1U, 2U}),
              cmp(kNftReg32_00, 0U, Bytes{1U, 2U, 3U, 4U})});
    const nftv::ValidationResult result =
        nftv::validate(batch, nftv::Policy{});
    CHECK(!result.ok());
    CHECK(has_error(result, nftv::ErrorCode::uninitialized_register_read));
}

void test_verdict_type_confusion()
{
    const nftv::ValidationResult data_to_verdict =
        nftv::validate(rule("tenant-a", "input",
                            {immediate_value(kNftRegVerdict,
                                             Bytes{0U, 0U, 0U, 0U})}),
                       nftv::Policy{});
    CHECK(!data_to_verdict.ok());
    CHECK(has_error(data_to_verdict, nftv::ErrorCode::data_as_verdict));

    const nftv::ValidationResult verdict_to_data =
        nftv::validate(rule("tenant-a", "input",
                            {immediate_verdict(kNftReg32_00, kNftAccept, "")}),
                       nftv::Policy{});
    CHECK(!verdict_to_data.ok());
    CHECK(has_error(verdict_to_data, nftv::ErrorCode::data_as_verdict));

    const nftv::ValidationResult read_verdict =
        nftv::validate(rule("tenant-a", "input",
                            {cmp(kNftRegVerdict, 0U, Bytes{0U, 0U, 0U, 0U})}),
                       nftv::Policy{});
    CHECK(!read_verdict.ok());
    CHECK(has_error(read_verdict, nftv::ErrorCode::verdict_as_data));
}

void test_payload_boundaries()
{
    const nftv::ValidationResult transport =
        nftv::validate(rule("tenant-a", "input",
                            {payload_dreg(2U, 0U, 2U, kNftReg32_00)}),
                       nftv::Policy{});
    CHECK(!transport.ok());
    CHECK(has_error(transport, nftv::ErrorCode::unverified_transport_offset));

    const nftv::ValidationResult network =
        nftv::validate(rule("tenant-a", "input",
                            {payload_dreg(1U, 58U, 4U, kNftReg32_00)}),
                       nftv::Policy{});
    CHECK(!network.ok());
    CHECK(has_error(network, nftv::ErrorCode::payload_out_of_bounds));
}

void test_protocol_family_proof()
{
    const Bytes ipv6 =
        rule("tenant-a", "input",
             {payload_dreg(1U, 6U, 1U, kNftReg32_00),
              cmp(kNftReg32_00, 0U, Bytes{17U}),
              payload_dreg(2U, 0U, 2U, kNftReg32_01)},
             10U);
    CHECK(nftv::validate(ipv6, nftv::Policy{}).ok());

    const Bytes spoofed_ipv4 =
        rule("tenant-a", "input",
             {payload_dreg(1U, 6U, 1U, kNftReg32_00),
              cmp(kNftReg32_00, 0U, Bytes{6U}),
              payload_dreg(2U, 0U, 2U, kNftReg32_01)});
    const nftv::ValidationResult spoofed_result =
        nftv::validate(spoofed_ipv4, nftv::Policy{});
    CHECK(!spoofed_result.ok());
    CHECK(has_error(spoofed_result,
                    nftv::ErrorCode::unverified_transport_offset));

    const Bytes meta_family =
        rule("tenant-a", "input",
             {meta_dreg(15U, kNftReg32_00),
              cmp(kNftReg32_00, 0U, Bytes{2U}),
              payload_dreg(1U, 9U, 1U, kNftReg32_01),
              cmp(kNftReg32_01, 0U, Bytes{6U}),
              payload_dreg(2U, 0U, 2U, kNftReg32_02)},
             0U);
    CHECK(nftv::validate(meta_family, nftv::Policy{}).ok());
}

void test_bitwise_length_mismatch()
{
    const Bytes batch =
        rule("tenant-a", "input",
             {immediate_value(kNftReg32_00, Bytes{1U, 2U, 3U, 4U}),
              bitwise(kNftReg32_00, kNftReg32_01, 4U, Bytes{0xffU, 0xffU},
                      nullptr)});
    const nftv::ValidationResult result =
        nftv::validate(batch, nftv::Policy{});
    CHECK(!result.ok());
    CHECK(has_error(result, nftv::ErrorCode::bitwise_length_mismatch));
}

void test_malformed_nested_attribute_length()
{
    Bytes malformed;
    append_le32(malformed, 24U);
    append_le16(malformed, 0x0a03U);
    append_le16(malformed, 0U);
    append_le32(malformed, 1U);
    append_le32(malformed, 0U);
    malformed.insert(malformed.end(), {2U, 0U, 0U, 0U});
    append_le16(malformed, 0xffffU);
    append_le16(malformed, 1U);

    const nftv::ValidationResult result =
        nftv::validate(malformed, nftv::Policy{});
    CHECK(!result.ok());
    CHECK(has_error(result, nftv::ErrorCode::invalid_attribute_length));
}

void test_zero_attribute_length()
{
    Bytes malformed;
    append_le32(malformed, 24U);
    append_le16(malformed, 0x0a03U);
    append_le16(malformed, 0U);
    append_le32(malformed, 0U);
    append_le32(malformed, 0U);
    malformed.insert(malformed.end(), {2U, 0U, 0U, 0U});
    append_le16(malformed, 0U);
    append_le16(malformed, 1U);

    const nftv::ValidationResult result =
        nftv::validate(malformed, nftv::Policy{});
    CHECK(!result.ok());
    CHECK(has_error(result, nftv::ErrorCode::invalid_attribute_length));
}

void test_malformed_netlink_length()
{
    Bytes malformed;
    append_le32(malformed, 0xffffffffU);
    append_le16(malformed, 0x0a06U);
    append_le16(malformed, 0U);
    append_le32(malformed, 0U);
    append_le32(malformed, 0U);
    const nftv::ValidationResult result =
        nftv::validate(malformed, nftv::Policy{});
    CHECK(!result.ok());
    CHECK(has_error(result, nftv::ErrorCode::invalid_netlink_length));
}

void test_truncated_alignment()
{
    Bytes malformed;
    append_le32(malformed, 25U);
    append_le16(malformed, 0x0a03U);
    append_le16(malformed, 0U);
    append_le32(malformed, 0U);
    append_le32(malformed, 0U);
    malformed.insert(malformed.end(), {2U, 0U, 0U, 0U});
    append_le16(malformed, 5U);
    append_le16(malformed, 1U);
    malformed.push_back(0U);
    malformed.insert(malformed.end(), {0U, 0U, 0U});

    const nftv::ValidationResult result =
        nftv::validate(malformed, nftv::Policy{});
    CHECK(!result.ok());
    CHECK(has_error(result, nftv::ErrorCode::attribute_length_overflow));
}

void test_nesting_depth_limit()
{
    Bytes nested = attr(1U, Bytes{}, true);
    for (std::size_t index = 0U; index < 17U; ++index) {
        nested = attr(1U, nested, true);
    }
    const Bytes batch = message(3U, nested);
    const nftv::ValidationResult result =
        nftv::validate(batch, nftv::Policy{});
    CHECK(!result.ok());
    CHECK(has_error(result, nftv::ErrorCode::nesting_too_deep));

    nftv::Policy permissive_policy;
    permissive_policy.limits.max_nesting = 100U;
    const nftv::ValidationResult capped =
        nftv::validate(batch, permissive_policy);
    CHECK(!capped.ok());
    CHECK(has_error(capped, nftv::ErrorCode::nesting_too_deep));
}

void test_chain_loop()
{
    Bytes batch =
        rule("tenant-a", "input",
             {verdict_expression(kNftJump, "forward")});
    append(batch,
           rule("tenant-a", "forward",
                {verdict_expression(kNftGoto, "input")}));
    const nftv::ValidationResult result =
        nftv::validate(batch, nftv::Policy{});
    CHECK(!result.ok());
    CHECK(has_error(result, nftv::ErrorCode::chain_loop));

    nftv::Policy no_loop_check;
    no_loop_check.forbid_chain_cycles = false;
    CHECK(nftv::validate(batch, no_loop_check).ok());
}

void test_self_loop()
{
    const Bytes batch =
        rule("tenant-a", "input",
             {verdict_expression(kNftJump, "input")});
    const nftv::ValidationResult result =
        nftv::validate(batch, nftv::Policy{});
    CHECK(!result.ok());
    CHECK(has_error(result, nftv::ErrorCode::chain_loop));
}

void test_cross_tenant_jump()
{
    const Bytes batch =
        rule("tenant-a", "input",
             {verdict_expression(kNftJump, "tenant-b:input")});
    const nftv::ValidationResult result =
        nftv::validate(batch, nftv::Policy{});
    CHECK(!result.ok());
    CHECK(has_error(result, nftv::ErrorCode::unauthorized_chain));
}

void test_jump_allowlist()
{
    nftv::Policy policy;
    policy.allowed_jumps["tenant-a:input"].insert("tenant-a:forward");
    const Bytes batch =
        rule("tenant-a", "input",
             {verdict_expression(kNftJump, "forward")});
    CHECK(nftv::validate(batch, policy).ok());

    policy.allowed_jumps["tenant-a:input"] = {"tenant-a:other"};
    const nftv::ValidationResult denied =
        nftv::validate(batch, policy);
    CHECK(!denied.ok());
    CHECK(has_error(denied, nftv::ErrorCode::unauthorized_chain));

    nftv::Policy cross_table;
    cross_table.allowed_jumps["tenant-a:input"] = {"tenant-b:forward"};
    const Bytes cross_batch =
        rule("tenant-a", "input",
             {verdict_expression(kNftJump, "tenant-b:forward")});
    CHECK(nftv::validate(cross_batch, cross_table).ok());
}

void test_duplicate_and_missing_attrs()
{
    const Bytes duplicate = message(
        6U, concat({string_attr(kNftaRuleTable, "tenant-a"),
                    string_attr(kNftaRuleTable, "tenant-b"),
                    string_attr(kNftaRuleChain, "input")}));
    const nftv::ValidationResult duplicate_result =
        nftv::validate(duplicate, nftv::Policy{});
    CHECK(!duplicate_result.ok());
    CHECK(has_error(duplicate_result, nftv::ErrorCode::duplicate_attribute));

    const Bytes missing =
        message(6U, string_attr(kNftaRuleChain, "input"));
    const nftv::ValidationResult missing_result =
        nftv::validate(missing, nftv::Policy{});
    CHECK(!missing_result.ok());
    CHECK(has_error(missing_result, nftv::ErrorCode::missing_attribute));
}

void test_random_inputs_do_not_crash()
{
    std::uint32_t state = 0x6d2b79f5U;
    for (std::size_t iteration = 0U; iteration < 5000U; ++iteration) {
        state ^= state << 13U;
        state ^= state >> 17U;
        state ^= state << 5U;
        const std::size_t length = static_cast<std::size_t>(state % 257U);
        Bytes input;
        input.reserve(length);
        for (std::size_t index = 0U; index < length; ++index) {
            state ^= state << 13U;
            state ^= state >> 17U;
            state ^= state << 5U;
            input.push_back(static_cast<std::uint8_t>(state & 0xffU));
        }
        (void)nftv::validate(input, nftv::Policy{});
    }
}

}

int main()
{
    test_legal_rule_set();
    test_batch_control_messages();
    test_legacy_register_mapping();
    test_register_out_of_bounds();
    test_bitwise_register_out_of_bounds();
    test_register_read_out_of_bounds();
    test_unsupported_register();
    test_uninitialized_read();
    test_partial_register_read();
    test_verdict_type_confusion();
    test_payload_boundaries();
    test_protocol_family_proof();
    test_bitwise_length_mismatch();
    test_malformed_nested_attribute_length();
    test_zero_attribute_length();
    test_malformed_netlink_length();
    test_truncated_alignment();
    test_nesting_depth_limit();
    test_chain_loop();
    test_self_loop();
    test_cross_tenant_jump();
    test_jump_allowlist();
    test_duplicate_and_missing_attrs();
    test_random_inputs_do_not_crash();

    if (g_failures != 0) {
        std::cerr << g_failures << " test assertion(s) failed\n";
        return 1;
    }
    std::cout << "all nft_preflight tests passed\n";
    return 0;
}
