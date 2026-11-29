#include "nftguard/nftguard.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using Bytes = std::vector<std::uint8_t>;

void append_le16(Bytes& bytes, std::uint16_t value) {
    bytes.push_back(static_cast<std::uint8_t>(value & 0xffU));
    bytes.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xffU));
}

void append_le32(Bytes& bytes, std::uint32_t value) {
    bytes.push_back(static_cast<std::uint8_t>(value & 0xffU));
    bytes.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xffU));
    bytes.push_back(static_cast<std::uint8_t>((value >> 16U) & 0xffU));
    bytes.push_back(static_cast<std::uint8_t>((value >> 24U) & 0xffU));
}

void append_le64(Bytes& bytes, std::uint64_t value) {
    for (unsigned int shift = 0; shift < 64U; shift += 8U) {
        bytes.push_back(
            static_cast<std::uint8_t>((value >> shift) & 0xffU));
    }
}

Bytes concat(std::initializer_list<Bytes> pieces) {
    Bytes result;
    for (const Bytes& piece : pieces) {
        result.insert(result.end(), piece.begin(), piece.end());
    }
    return result;
}

Bytes make_attr(std::uint16_t type, const Bytes& payload, bool nested = false) {
    Bytes result;
    const std::uint16_t total =
        static_cast<std::uint16_t>(4U + payload.size());
    const std::uint16_t encoded_type =
        static_cast<std::uint16_t>(type | (nested ? nftguard::NLA_F_NESTED : 0U));
    append_le16(result, total);
    append_le16(result, encoded_type);
    result.insert(result.end(), payload.begin(), payload.end());
    while ((result.size() % 4U) != 0U) {
        result.push_back(0U);
    }
    return result;
}

Bytes attr_u32(std::uint16_t type, std::uint32_t value) {
    Bytes payload;
    append_le32(payload, value);
    return make_attr(type, payload);
}

Bytes attr_u64(std::uint16_t type, std::uint64_t value) {
    Bytes payload;
    append_le64(payload, value);
    return make_attr(type, payload);
}

Bytes attr_string(std::uint16_t type, std::string_view value) {
    Bytes payload;
    for (char character : value) {
        payload.push_back(static_cast<std::uint8_t>(character));
    }
    payload.push_back(0U);
    return make_attr(type, payload);
}

Bytes nested(std::uint16_t type, std::initializer_list<Bytes> children) {
    return make_attr(type, concat(children), true);
}

Bytes value_data(std::initializer_list<std::uint8_t> value) {
    Bytes payload(value.begin(), value.end());
    return make_attr(nftguard::NFTA_DATA_VALUE, payload);
}

Bytes verdict_data(std::int32_t code, std::string_view chain = {}) {
    const std::uint32_t encoded =
        static_cast<std::uint32_t>(static_cast<std::int64_t>(code));
    Bytes code_attr = attr_u32(nftguard::NFTA_VERDICT_CODE, encoded);
    if (chain.empty()) {
        return nested(nftguard::NFTA_DATA_VERDICT, {code_attr});
    }
    Bytes chain_attr =
        attr_string(nftguard::NFTA_VERDICT_CHAIN, chain);
    return nested(nftguard::NFTA_DATA_VERDICT, {code_attr, chain_attr});
}

Bytes expression(std::string_view name,
                 std::initializer_list<Bytes> attributes) {
    Bytes item = concat({attr_string(nftguard::NFTA_EXPR_NAME, name),
                         nested(nftguard::NFTA_EXPR_DATA, attributes)});
    return nested(nftguard::NFTA_LIST_ELEM, {item});
}

Bytes payload_expr(std::uint32_t dreg, std::uint32_t base,
                   std::uint32_t offset, std::uint32_t length) {
    return expression(
        "payload",
        {attr_u32(nftguard::NFTA_PAYLOAD_DREG, dreg),
         attr_u32(nftguard::NFTA_PAYLOAD_BASE, base),
         attr_u32(nftguard::NFTA_PAYLOAD_OFFSET, offset),
         attr_u32(nftguard::NFTA_PAYLOAD_LEN, length)});
}

Bytes meta_expr(std::uint32_t key, std::uint32_t dreg) {
    return expression("meta", {attr_u32(nftguard::NFTA_META_KEY, key),
                               attr_u32(nftguard::NFTA_META_DREG, dreg)});
}

Bytes immediate_value_expr(std::uint32_t dreg,
                           std::initializer_list<std::uint8_t> value) {
    return expression(
        "immediate",
        {attr_u32(nftguard::NFTA_IMMEDIATE_DREG, dreg),
         nested(nftguard::NFTA_IMMEDIATE_DATA, {value_data(value)})});
}

Bytes immediate_verdict_expr(std::uint32_t dreg, std::int32_t code,
                             std::string_view chain = {}) {
    return expression(
        "immediate",
        {attr_u32(nftguard::NFTA_IMMEDIATE_DREG, dreg),
         nested(nftguard::NFTA_IMMEDIATE_DATA,
                {verdict_data(code, chain)})});
}

Bytes cmp_expr(std::uint32_t sreg, std::uint32_t op,
               std::initializer_list<std::uint8_t> value) {
    return expression("cmp",
                      {attr_u32(nftguard::NFTA_CMP_SREG, sreg),
                       attr_u32(nftguard::NFTA_CMP_OP, op),
                       nested(nftguard::NFTA_CMP_DATA, {value_data(value)})});
}

Bytes bitwise_expr(std::uint32_t sreg, std::uint32_t dreg,
                   std::uint32_t length,
                   std::initializer_list<std::uint8_t> mask,
                   std::initializer_list<std::uint8_t> xor_value,
                   std::uint32_t size = 0U) {
    if (size != 0U) {
        return expression(
            "bitwise",
            {attr_u32(nftguard::NFTA_BITWISE_SREG, sreg),
             attr_u32(nftguard::NFTA_BITWISE_DREG, dreg),
             attr_u32(nftguard::NFTA_BITWISE_LEN, length),
             nested(nftguard::NFTA_BITWISE_MASK, {value_data(mask)}),
             nested(nftguard::NFTA_BITWISE_XOR, {value_data(xor_value)}),
             attr_u32(nftguard::NFTA_BITWISE_SIZE, size)});
    }
    return expression(
        "bitwise",
        {attr_u32(nftguard::NFTA_BITWISE_SREG, sreg),
         attr_u32(nftguard::NFTA_BITWISE_DREG, dreg),
         attr_u32(nftguard::NFTA_BITWISE_LEN, length),
         nested(nftguard::NFTA_BITWISE_MASK, {value_data(mask)}),
         nested(nftguard::NFTA_BITWISE_XOR, {value_data(xor_value)})});
}

Bytes byteorder_expr(std::uint32_t sreg, std::uint32_t dreg, std::uint32_t op,
                     std::uint32_t length, std::uint32_t size) {
    return expression(
        "byteorder",
        {attr_u32(nftguard::NFTA_BYTEORDER_SREG, sreg),
         attr_u32(nftguard::NFTA_BYTEORDER_DREG, dreg),
         attr_u32(nftguard::NFTA_BYTEORDER_OP, op),
         attr_u32(nftguard::NFTA_BYTEORDER_LEN, length),
         attr_u32(nftguard::NFTA_BYTEORDER_SIZE, size)});
}

Bytes lookup_expr(std::string_view set_name, std::uint32_t sreg,
                  std::uint32_t dreg, std::uint32_t length = 4U) {
    return expression(
        "lookup",
        {attr_string(nftguard::NFTA_LOOKUP_SET, set_name),
         attr_u32(nftguard::NFTA_LOOKUP_SREG, sreg),
         attr_u32(nftguard::NFTA_LOOKUP_DREG, dreg),
         attr_u32(nftguard::NFTA_LOOKUP_LEN, length)});
}

Bytes lookup_verdict_expr(std::string_view set_name, std::uint32_t sreg,
                          std::int32_t code, std::string_view target) {
    return expression(
        "lookup",
        {attr_string(nftguard::NFTA_LOOKUP_SET, set_name),
         attr_u32(nftguard::NFTA_LOOKUP_SREG, sreg),
         attr_u32(nftguard::NFTA_LOOKUP_DREG, nftguard::NFT_REG_VERDICT),
         attr_u32(nftguard::NFTA_LOOKUP_LEN, 4U),
         nested(nftguard::NFTA_LOOKUP_VERDICT,
                {verdict_data(code, target)})});
}

Bytes counter_expr() {
    return expression(
        "counter",
        {attr_u64(nftguard::NFTA_COUNTER_BYTES, 0U),
         attr_u64(nftguard::NFTA_COUNTER_PACKETS, 0U)});
}

Bytes table_message(std::string_view table) {
    Bytes body = concat({attr_string(nftguard::NFTA_TABLE_NAME, table),
                         attr_u32(nftguard::NFTA_TABLE_FLAGS, 0U)});
    return make_attr(nftguard::NFTA_MESSAGE_TABLE, body, true);
}

Bytes chain_message(std::string_view table, std::string_view chain,
                    bool base_chain) {
    Bytes children =
        concat({attr_string(nftguard::NFTA_CHAIN_TABLE, table),
                attr_string(nftguard::NFTA_CHAIN_NAME, chain)});
    if (base_chain) {
        Bytes hook = nested(
            nftguard::NFTA_CHAIN_HOOK,
            {attr_u32(nftguard::NFTA_HOOK_HOOKNUM, 0U),
             attr_u32(nftguard::NFTA_HOOK_PRIORITY, 0U)});
        children.insert(children.end(), hook.begin(), hook.end());
    }
    return make_attr(nftguard::NFTA_MESSAGE_CHAIN, children, true);
}

Bytes rule_message(std::string_view table, std::string_view chain,
                   std::initializer_list<Bytes> expressions,
                   std::uint64_t handle = 0U) {
    Bytes expression_list =
        make_attr(nftguard::NFTA_RULE_EXPRESSIONS, concat(expressions), true);
    Bytes body = concat(
        {attr_string(nftguard::NFTA_RULE_TABLE, table),
         attr_string(nftguard::NFTA_RULE_CHAIN, chain),
         attr_u64(nftguard::NFTA_RULE_HANDLE, handle), expression_list});
    return make_attr(nftguard::NFTA_MESSAGE_RULE, body, true);
}

Bytes combine(std::initializer_list<Bytes> messages) {
    return concat(messages);
}

bool has_code(const nftguard::ValidationReport& report,
              nftguard::DiagnosticCode code) {
    return std::any_of(
        report.diagnostics.begin(), report.diagnostics.end(),
        [code](const nftguard::Diagnostic& diagnostic) {
            return diagnostic.code == code;
        });
}

bool has_code(const nftguard::DecodeResult& report,
              nftguard::DiagnosticCode code) {
    return std::any_of(
        report.diagnostics.begin(), report.diagnostics.end(),
        [code](const nftguard::Diagnostic& diagnostic) {
            return diagnostic.code == code;
        });
}

void print_diagnostics(const nftguard::ValidationReport& report) {
    for (const nftguard::Diagnostic& diagnostic : report.diagnostics) {
        std::cerr << "  " << nftguard::to_string(diagnostic.code)
                  << " at offset " << diagnostic.offset << ": "
                  << diagnostic.message;
        if (!diagnostic.chain.empty()) {
            std::cerr << " [chain=" << diagnostic.chain << "]";
        }
        std::cerr << '\n';
    }
}

int failures = 0;

void expect_valid(std::string_view name,
                  const nftguard::ValidationReport& report) {
    if (!report.ok()) {
        ++failures;
        std::cerr << "FAIL: " << name << " should be valid\n";
        print_diagnostics(report);
    } else {
        std::cout << "PASS: " << name << '\n';
    }
}

void expect_code(std::string_view name,
                 const nftguard::ValidationReport& report,
                 nftguard::DiagnosticCode code) {
    if (!has_code(report, code)) {
        ++failures;
        std::cerr << "FAIL: " << name << " expected "
                  << nftguard::to_string(code) << '\n';
        print_diagnostics(report);
    } else {
        std::cout << "PASS: " << name << '\n';
    }
}

void expect_decode_code(std::string_view name,
                        const nftguard::DecodeResult& report,
                        nftguard::DiagnosticCode code) {
    if (!has_code(report, code)) {
        ++failures;
        std::cerr << "FAIL: " << name << " expected "
                  << nftguard::to_string(code) << '\n';
        for (const nftguard::Diagnostic& diagnostic : report.diagnostics) {
            std::cerr << "  " << nftguard::to_string(diagnostic.code)
                      << ": " << diagnostic.message << '\n';
        }
    } else {
        std::cout << "PASS: " << name << '\n';
    }
}

constexpr std::int32_t kDrop = nftguard::NFT_DROP;
constexpr std::int32_t kAccept = nftguard::NFT_ACCEPT;
constexpr std::int32_t kJump = nftguard::NFT_JUMP;
constexpr std::int32_t kGoto = nftguard::NFT_GOTO;

void test_valid_multichain() {
    const Bytes input = combine(
        {table_message("filter"),
         chain_message("filter", "input", true),
         chain_message("filter", "inspect", false),
         rule_message(
             "filter", "input",
             {payload_expr(nftguard::NFT_REG32_00, 1U, 12U, 2U),
              bitwise_expr(nftguard::NFT_REG32_00,
                           nftguard::NFT_REG32_00, 2U, {0x0fU, 0x00U},
                           {0x00U, 0x00U}),
              cmp_expr(nftguard::NFT_REG32_00, 0U, {0x06U, 0x00U}),
              immediate_verdict_expr(nftguard::NFT_REG_VERDICT, kJump,
                                     "inspect")},
             1U),
         rule_message("filter", "inspect",
                      {immediate_verdict_expr(nftguard::NFT_REG_VERDICT,
                                              kAccept)},
                      2U)});

    expect_valid("valid payload/bitwise/cmp/jump ruleset",
                 nftguard::validate(nftguard::ByteView(input)));
}

void test_valid_core_expressions() {
    const Bytes input = combine(
        {table_message("all"),
         chain_message("all", "features", false),
         rule_message(
             "all", "features",
             {meta_expr(1U, nftguard::NFT_REG32_00),
              byteorder_expr(nftguard::NFT_REG32_00,
                             nftguard::NFT_REG32_00, 0U, 4U, 4U),
              lookup_expr("ports", nftguard::NFT_REG32_00,
                          nftguard::NFT_REG32_04),
              counter_expr()},
             7U),
         rule_message("all", "features", {expression("counter", {})}, 8U)});
    expect_valid("meta/byteorder/lookup/counter decoding",
                 nftguard::validate(nftguard::ByteView(input)));
}

void test_register_bounds() {
    Bytes input = combine(
        {table_message("regs"),
         chain_message("regs", "c", false),
         rule_message("regs", "c",
                      {payload_expr(nftguard::NFT_REG32_15, 1U, 0U, 8U)})});
    expect_code("NFT_REG32_15 eight-byte write",
                nftguard::validate(nftguard::ByteView(input)),
                nftguard::DiagnosticCode::REG_OUT_OF_BOUNDS);

    Bytes legacy = combine(
        {table_message("legacy"),
         chain_message("legacy", "c", false),
         rule_message("legacy", "c",
                      {payload_expr(nftguard::NFT_REG_4, 1U, 0U, 17U)})});
    expect_code("NFT_REG_4 seventeen-byte write",
                nftguard::validate(nftguard::ByteView(legacy)),
                nftguard::DiagnosticCode::REG_OUT_OF_BOUNDS);
}

void test_uninitialized_read() {
    Bytes input = combine(
        {table_message("uninit"),
         chain_message("uninit", "c", false),
         rule_message("uninit", "c",
                      {cmp_expr(nftguard::NFT_REG32_00, 0U, {0x01U})})});
    expect_code("cmp reads uninitialized register",
                nftguard::validate(nftguard::ByteView(input)),
                nftguard::DiagnosticCode::UNINITIALIZED_REGISTER);
}

void test_verdict_register_isolation() {
    Bytes store = combine(
        {table_message("verdict_store"),
         chain_message("verdict_store", "c", false),
         rule_message(
             "verdict_store", "c",
             {immediate_value_expr(nftguard::NFT_REG_VERDICT,
                                   {0x01U, 0x00U, 0x00U, 0x00U})})});
    expect_code("ordinary data store to NFT_REG_VERDICT",
                nftguard::validate(nftguard::ByteView(store)),
                nftguard::DiagnosticCode::VERDICT_REG_STORE);

    Bytes load = combine(
        {table_message("verdict_load"),
         chain_message("verdict_load", "c", false),
         rule_message("verdict_load", "c",
                      {cmp_expr(nftguard::NFT_REG_VERDICT, 0U, {0x01U})})});
    expect_code("cmp read from NFT_REG_VERDICT",
                nftguard::validate(nftguard::ByteView(load)),
                nftguard::DiagnosticCode::VERDICT_REG_LOAD);
}

void test_mixed_cycle() {
    Bytes input = combine(
        {table_message("cycles"),
         chain_message("cycles", "a", false),
         chain_message("cycles", "b", false),
         chain_message("cycles", "c", false),
         rule_message("cycles", "a",
                      {immediate_verdict_expr(nftguard::NFT_REG_VERDICT,
                                              kJump, "b")}),
         rule_message("cycles", "b",
                      {immediate_verdict_expr(nftguard::NFT_REG_VERDICT,
                                              kGoto, "c")}),
         rule_message("cycles", "c",
                      {immediate_verdict_expr(nftguard::NFT_REG_VERDICT,
                                              kJump, "a")})});
    expect_code("mixed jump/goto three-chain cycle",
                nftguard::validate(nftguard::ByteView(input)),
                nftguard::DiagnosticCode::JUMP_CYCLE);
}

void test_jump_depth_overflow() {
    Bytes input = combine({table_message("deep")});
    input = concat({input, chain_message("deep", "c0", true)});
    for (std::uint32_t index = 1U; index <= 17U; ++index) {
        input = concat(
            {input, chain_message("deep", "c" + std::to_string(index), false)});
    }

    for (std::uint32_t index = 0U; index < 17U; ++index) {
        const std::string source = "c" + std::to_string(index);
        const std::string target = "c" + std::to_string(index + 1U);
        input = concat(
            {input, rule_message(
                       "deep", source,
                       {immediate_verdict_expr(nftguard::NFT_REG_VERDICT,
                                               kJump, target)})});
    }

    expect_code("seventeen nested NFT_JUMP frames",
                nftguard::validate(nftguard::ByteView(input)),
                nftguard::DiagnosticCode::JUMP_STACK_OVERFLOW);
}

void test_jump_to_base_chain() {
    Bytes input = combine(
        {table_message("basejump"),
         chain_message("basejump", "input", true),
         chain_message("basejump", "regular", false),
         rule_message("basejump", "regular",
                      {immediate_verdict_expr(nftguard::NFT_REG_VERDICT,
                                              kJump, "input")})});
    expect_code("jump to a base hook chain",
                nftguard::validate(nftguard::ByteView(input)),
                nftguard::DiagnosticCode::JUMP_TO_BASE_CHAIN);
}

void test_lookup_verdict_cfg_and_unknown_target() {
    Bytes lookup_cycle = combine(
        {table_message("lookupcfg"),
         chain_message("lookupcfg", "a", false),
         chain_message("lookupcfg", "b", false),
         rule_message(
             "lookupcfg", "a",
             {payload_expr(nftguard::NFT_REG32_00, 1U, 0U, 4U),
              lookup_verdict_expr("verdicts", nftguard::NFT_REG32_00, kJump,
                                  "b")}),
         rule_message("lookupcfg", "b",
                      {immediate_verdict_expr(nftguard::NFT_REG_VERDICT,
                                              kGoto, "a")})});
    expect_code("lookup-mapped jump participates in cycle detection",
                nftguard::validate(nftguard::ByteView(lookup_cycle)),
                nftguard::DiagnosticCode::JUMP_CYCLE);

    Bytes unknown = combine(
        {table_message("unknown"),
         chain_message("unknown", "a", false),
         rule_message("unknown", "a",
                      {immediate_verdict_expr(nftguard::NFT_REG_VERDICT,
                                              kJump, "missing")})});
    expect_code("jump target is not in the table",
                nftguard::validate(nftguard::ByteView(unknown)),
                nftguard::DiagnosticCode::UNKNOWN_CHAIN);
}

void test_unreachable_drop() {
    Bytes input = combine(
        {table_message("short"),
         chain_message("short", "input", true),
         rule_message("short", "input",
                      {immediate_verdict_expr(nftguard::NFT_REG_VERDICT,
                                              kAccept)}),
         rule_message("short", "input",
                      {immediate_verdict_expr(nftguard::NFT_REG_VERDICT,
                                              kDrop)})});
    expect_code("unconditional accept short-circuits later drop",
                nftguard::validate(nftguard::ByteView(input)),
                nftguard::DiagnosticCode::UNREACHABLE_DROP);
}

void test_alignment_and_payload_boundaries() {
    Bytes alignment = combine(
        {table_message("align"),
         chain_message("align", "c", false),
         rule_message(
             "align", "c",
             {meta_expr(1U, nftguard::NFT_REG32_00),
              byteorder_expr(nftguard::NFT_REG32_00,
                             nftguard::NFT_REG32_00, 0U, 3U, 2U)})});
    expect_code("byteorder len % size mismatch",
                nftguard::validate(nftguard::ByteView(alignment)),
                nftguard::DiagnosticCode::LENGTH_ALIGNMENT);

    Bytes bitwise_alignment = combine(
        {table_message("bitalign"),
         chain_message("bitalign", "c", false),
         rule_message(
             "bitalign", "c",
             {meta_expr(1U, nftguard::NFT_REG32_00),
              bitwise_expr(nftguard::NFT_REG32_00,
                           nftguard::NFT_REG32_00, 3U,
                           {0xffU, 0xffU, 0xffU},
                           {0U, 0U, 0U}, 4U)})});
    expect_code("bitwise len % size mismatch",
                nftguard::validate(nftguard::ByteView(bitwise_alignment)),
                nftguard::DiagnosticCode::LENGTH_ALIGNMENT);

    Bytes payload = combine(
        {table_message("payload"),
         chain_message("payload", "c", false),
         rule_message(
             "payload", "c",
             {payload_expr(nftguard::NFT_REG32_00, 1U, 600U, 16U)})});
    expect_code("payload read beyond header policy",
                nftguard::validate(nftguard::ByteView(payload)),
                nftguard::DiagnosticCode::PAYLOAD_OUT_OF_BOUNDS);
}

void test_malformed_tlv() {
    expect_decode_code(
        "non-empty ByteView with null pointer",
        nftguard::decode(nftguard::ByteView(nullptr, 8U)),
        nftguard::DiagnosticCode::INVALID_NLATTR);

    Bytes short_length;
    append_le16(short_length, 3U);
    append_le16(short_length, nftguard::NFTA_MESSAGE_TABLE);
    expect_decode_code("nla_len below header size",
                       nftguard::decode(nftguard::ByteView(short_length)),
                       nftguard::DiagnosticCode::INVALID_NLATTR);

    Bytes nonzero_pad;
    append_le16(nonzero_pad, 5U);
    append_le16(nonzero_pad, nftguard::NFTA_MESSAGE_TABLE);
    nonzero_pad.push_back(0x41U);
    nonzero_pad.push_back(0x7fU);
    nonzero_pad.push_back(0U);
    nonzero_pad.push_back(0U);
    expect_decode_code("nonzero alignment padding",
                       nftguard::decode(nftguard::ByteView(nonzero_pad)),
                       nftguard::DiagnosticCode::NLATTR_PADDING_NONZERO);

    Bytes outside;
    append_le16(outside, 8U);
    append_le16(outside, nftguard::NFTA_MESSAGE_TABLE);
    expect_decode_code("nlattr exceeds parent",
                       nftguard::decode(nftguard::ByteView(outside)),
                       nftguard::DiagnosticCode::NLATTR_OUT_OF_BOUNDS);
}

void test_legacy_register_mapping() {
    const Bytes input = combine(
        {table_message("mapping"),
         chain_message("mapping", "c", false),
         rule_message(
             "mapping", "c",
             {immediate_value_expr(
                  nftguard::NFT_REG_1,
                  {0U, 1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U, 9U, 10U, 11U, 12U,
                   13U, 14U, 15U}),
              cmp_expr(nftguard::NFT_REG_1, 0U,
                       {0U, 1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U, 9U, 10U, 11U,
                        12U, 13U, 14U, 15U})})});
    expect_valid("legacy 16-byte register read after full write",
                 nftguard::validate(nftguard::ByteView(input)));
}

void test_random_tlv_smoke() {
    std::uint32_t state = 0x12345678U;
    for (std::uint32_t iteration = 0U; iteration < 4000U; ++iteration) {
        state = state * 1664525U + 1013904223U;
        const std::size_t length = static_cast<std::size_t>(state % 128U);
        Bytes input(length, 0U);
        for (std::size_t index = 0; index < length; ++index) {
            state = state * 1664525U + 1013904223U;
            input[index] = static_cast<std::uint8_t>(state & 0xffU);
        }
        (void)nftguard::validate(nftguard::ByteView(input));
    }
    std::cout << "PASS: deterministic malformed-TLV smoke test\n";
}

}  // namespace

int main() {
    test_valid_multichain();
    test_valid_core_expressions();
    test_register_bounds();
    test_uninitialized_read();
    test_verdict_register_isolation();
    test_mixed_cycle();
    test_jump_depth_overflow();
    test_jump_to_base_chain();
    test_lookup_verdict_cfg_and_unknown_target();
    test_unreachable_drop();
    test_alignment_and_payload_boundaries();
    test_malformed_tlv();
    test_legacy_register_mapping();
    test_random_tlv_smoke();

    if (failures != 0) {
        std::cerr << failures << " test(s) failed\n";
        return 1;
    }
    std::cout << "All tests passed\n";
    return 0;
}
