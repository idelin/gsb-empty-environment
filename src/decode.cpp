#include "internal.hpp"

#include <algorithm>
#include <initializer_list>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nftguard {
namespace {

std::uint16_t read_le16(const std::uint8_t* bytes) noexcept {
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(bytes[0]) |
        (static_cast<std::uint16_t>(bytes[1]) << 8U));
}

bool reject_unknown(const detail::Attrs& attributes,
                    std::initializer_list<std::uint16_t> allowed,
                    detail::Context& context) {
    bool ok = true;
    for (const detail::Attr& attr : attributes) {
        const bool known =
            std::find(allowed.begin(), allowed.end(), attr.type) != allowed.end();
        if (!known) {
            detail::report_at(context, DiagnosticCode::UNKNOWN_ATTRIBUTE,
                              "unrecognized attribute type " +
                                  std::to_string(attr.type),
                              attr.offset);
            ok = false;
        }
    }
    return ok;
}

bool required_u32(const detail::Attrs& attributes, std::uint16_t type,
                  std::string_view name, detail::Context& context,
                  std::uint32_t& value) {
    const detail::Attr* attr =
        detail::required_attr(attributes, type, name, context);
    return attr != nullptr && detail::read_u32(*attr, name, context, value);
}

bool optional_u32(const detail::Attrs& attributes, std::uint16_t type,
                  std::string_view name, detail::Context& context,
                  std::optional<std::uint32_t>& value) {
    const detail::Attr* attr =
        detail::optional_attr(attributes, type, name, context);
    if (attr == nullptr) {
        return true;
    }
    std::uint32_t decoded = 0;
    if (!detail::read_u32(*attr, name, context, decoded)) {
        return false;
    }
    value = decoded;
    return true;
}

bool optional_u64(const detail::Attrs& attributes, std::uint16_t type,
                  std::string_view name, detail::Context& context,
                  std::optional<std::uint64_t>& value) {
    const detail::Attr* attr =
        detail::optional_attr(attributes, type, name, context);
    if (attr == nullptr) {
        return true;
    }
    std::uint64_t decoded = 0;
    if (!detail::read_u64(*attr, name, context, decoded)) {
        return false;
    }
    value = decoded;
    return true;
}

bool decode_verdict_attributes(const detail::Attr& attr,
                               detail::Context& context, Verdict& verdict) {
    detail::Attrs children;
    if (!detail::read_nested(attr, "verdict data", context, children)) {
        return false;
    }
    if (!reject_unknown(children,
                        {NFTA_VERDICT_CODE, NFTA_VERDICT_CHAIN}, context)) {
        return false;
    }

    std::uint32_t raw_code = 0;
    if (!required_u32(children, NFTA_VERDICT_CODE, "NFTA_VERDICT_CODE",
                      context, raw_code)) {
        return false;
    }

    std::int64_t signed_code = static_cast<std::int64_t>(raw_code);
    if ((raw_code & 0x80000000U) != 0U) {
        signed_code -= 0x100000000LL;
    }

    switch (signed_code) {
        case NFT_DROP:
            verdict.code = VerdictCode::Drop;
            break;
        case NFT_ACCEPT:
            verdict.code = VerdictCode::Accept;
            break;
        case NFT_CONTINUE:
            verdict.code = VerdictCode::Continue;
            break;
        case NFT_JUMP:
            verdict.code = VerdictCode::Jump;
            break;
        case NFT_GOTO:
            verdict.code = VerdictCode::Goto;
            break;
        case NFT_RETURN:
            verdict.code = VerdictCode::Return;
            break;
        default:
            detail::report_at(context, DiagnosticCode::INVALID_VERDICT,
                              "unsupported verdict code " +
                                  std::to_string(signed_code),
                              attr.offset);
            return false;
    }

    const detail::Attr* chain =
        detail::optional_attr(children, NFTA_VERDICT_CHAIN,
                              "NFTA_VERDICT_CHAIN", context);
    if (chain != nullptr &&
        !detail::read_string(*chain, "NFTA_VERDICT_CHAIN", context,
                             verdict.chain)) {
        return false;
    }

    const bool requires_chain = verdict.code == VerdictCode::Jump ||
                                verdict.code == VerdictCode::Goto;
    if (requires_chain && verdict.chain.empty()) {
        detail::report_at(context, DiagnosticCode::INVALID_VERDICT,
                          "jump and goto verdicts require a target chain",
                          attr.offset);
        return false;
    }
    if (!requires_chain && !verdict.chain.empty()) {
        detail::report_at(context, DiagnosticCode::INVALID_VERDICT,
                          "terminal verdict unexpectedly carries a chain",
                          attr.offset);
        return false;
    }

    return true;
}

bool looks_like_nested_data(ByteView payload) noexcept {
    if (payload.size() < 4U) {
        return false;
    }
    std::size_t relative = 0;
    bool saw_data_child = false;
    while (relative < payload.size()) {
        if (payload.size() - relative < 4U) {
            return false;
        }
        const std::uint8_t* header = payload.data() + relative;
        const std::uint16_t length = read_le16(header);
        const std::uint16_t type = static_cast<std::uint16_t>(
            read_le16(header + 2) & NLA_TYPE_MASK);
        if (length < 4U || type == 0U) {
            return false;
        }
        if (type != NFTA_DATA_VALUE && type != NFTA_DATA_VERDICT) {
            return false;
        }
        if (type == NFTA_DATA_VALUE && length == 4U) {
            return false;
        }
        saw_data_child = true;
        const std::uint32_t aligned =
            (static_cast<std::uint32_t>(length) + 3U) & ~3U;
        if (static_cast<std::size_t>(aligned) >
            payload.size() - relative) {
            return false;
        }
        for (std::size_t index = static_cast<std::size_t>(length);
             index < static_cast<std::size_t>(aligned); ++index) {
            if (header[index] != 0U) {
                return false;
            }
        }
        relative += static_cast<std::size_t>(aligned);
    }
    return saw_data_child;
}

bool decode_data_attribute(const detail::Attr& attr, detail::Context& context,
                           bool allow_verdict, std::vector<std::uint8_t>& value,
                           std::optional<Verdict>& verdict) {
    value.clear();
    verdict.reset();

    const bool nested = (attr.raw_type & NLA_F_NESTED) != 0U ||
                        looks_like_nested_data(attr.payload);
    if (!nested) {
        if (attr.payload.empty()) {
            detail::report_at(context, DiagnosticCode::INVALID_ATTRIBUTE_VALUE,
                              "nft data value must not be empty", attr.offset);
            return false;
        }
        value.assign(attr.payload.data(),
                     attr.payload.data() + attr.payload.size());
        return true;
    }

    detail::Attrs children;
    if (!detail::read_nested(attr, "nft data", context, children)) {
        return false;
    }
    if (!reject_unknown(children, {NFTA_DATA_VALUE, NFTA_DATA_VERDICT},
                        context)) {
        return false;
    }

    const detail::Attr* value_attr =
        detail::optional_attr(children, NFTA_DATA_VALUE, "NFTA_DATA_VALUE",
                              context);
    const detail::Attr* verdict_attr =
        detail::optional_attr(children, NFTA_DATA_VERDICT,
                              "NFTA_DATA_VERDICT", context);
    if ((value_attr == nullptr) == (verdict_attr == nullptr)) {
        detail::report_at(context, DiagnosticCode::INVALID_ATTRIBUTE_VALUE,
                          "nft data must contain exactly one value or verdict",
                          attr.offset);
        return false;
    }

    if (value_attr != nullptr) {
        if (value_attr->payload.empty()) {
            detail::report_at(context, DiagnosticCode::INVALID_ATTRIBUTE_VALUE,
                              "NFTA_DATA_VALUE must not be empty",
                              value_attr->offset);
            return false;
        }
        value.assign(value_attr->payload.data(),
                     value_attr->payload.data() + value_attr->payload.size());
        return true;
    }

    if (!allow_verdict) {
        detail::report_at(context, DiagnosticCode::INVALID_ATTRIBUTE_VALUE,
                          "verdict data is not valid for this expression",
                          verdict_attr->offset);
        return false;
    }

    Verdict decoded;
    if (!decode_verdict_attributes(*verdict_attr, context, decoded)) {
        return false;
    }
    verdict = std::move(decoded);
    return true;
}

bool decode_data_value(const detail::Attrs& attributes, std::uint16_t type,
                       std::string_view name, detail::Context& context,
                       std::vector<std::uint8_t>& value) {
    const detail::Attr* attr =
        detail::required_attr(attributes, type, name, context);
    if (attr == nullptr) {
        return false;
    }
    std::optional<Verdict> verdict;
    return decode_data_attribute(*attr, context, false, value, verdict);
}

std::optional<ExpressionType> expression_type(std::string_view name) noexcept {
    if (name == "payload") {
        return ExpressionType::Payload;
    }
    if (name == "meta") {
        return ExpressionType::Meta;
    }
    if (name == "immediate") {
        return ExpressionType::Immediate;
    }
    if (name == "cmp") {
        return ExpressionType::Cmp;
    }
    if (name == "bitwise") {
        return ExpressionType::Bitwise;
    }
    if (name == "lookup") {
        return ExpressionType::Lookup;
    }
    if (name == "byteorder") {
        return ExpressionType::Byteorder;
    }
    if (name == "counter") {
        return ExpressionType::Counter;
    }
    return std::nullopt;
}

bool decode_payload(const detail::Attrs& attributes,
                    detail::Context& context, Expression& expression) {
    if (!reject_unknown(attributes,
                        {NFTA_PAYLOAD_DREG, NFTA_PAYLOAD_BASE,
                         NFTA_PAYLOAD_OFFSET, NFTA_PAYLOAD_LEN}, context)) {
        return false;
    }
    return required_u32(attributes, NFTA_PAYLOAD_DREG, "NFTA_PAYLOAD_DREG",
                        context, expression.dreg) &&
           required_u32(attributes, NFTA_PAYLOAD_BASE, "NFTA_PAYLOAD_BASE",
                        context, expression.base) &&
           required_u32(attributes, NFTA_PAYLOAD_OFFSET,
                        "NFTA_PAYLOAD_OFFSET", context, expression.offset) &&
           required_u32(attributes, NFTA_PAYLOAD_LEN, "NFTA_PAYLOAD_LEN",
                        context, expression.len);
}

bool decode_meta(const detail::Attrs& attributes, detail::Context& context,
                 Expression& expression) {
    if (!reject_unknown(attributes, {NFTA_META_KEY, NFTA_META_DREG},
                        context)) {
        return false;
    }
    return required_u32(attributes, NFTA_META_KEY, "NFTA_META_KEY", context,
                        expression.key) &&
           required_u32(attributes, NFTA_META_DREG, "NFTA_META_DREG", context,
                        expression.dreg);
}

bool decode_immediate(const detail::Attrs& attributes,
                      detail::Context& context, Expression& expression) {
    if (!reject_unknown(attributes,
                        {NFTA_IMMEDIATE_DREG, NFTA_IMMEDIATE_DATA,
                         NFTA_IMMEDIATE_DATA_LEN, NFTA_IMMEDIATE_DATA_TYPE},
                        context)) {
        return false;
    }

    if (!required_u32(attributes, NFTA_IMMEDIATE_DREG,
                      "NFTA_IMMEDIATE_DREG", context, expression.dreg)) {
        return false;
    }

    const detail::Attr* data =
        detail::required_attr(attributes, NFTA_IMMEDIATE_DATA,
                              "NFTA_IMMEDIATE_DATA", context);
    if (data == nullptr ||
        !decode_data_attribute(*data, context, true, expression.data,
                               expression.verdict)) {
        return false;
    }

    std::optional<std::uint32_t> declared_length;
    if (!optional_u32(attributes, NFTA_IMMEDIATE_DATA_LEN,
                      "NFTA_IMMEDIATE_DATA_LEN", context,
                      declared_length)) {
        return false;
    }
    if (declared_length.has_value() &&
        *declared_length != static_cast<std::uint32_t>(expression.data.size())) {
        detail::report_at(context, DiagnosticCode::INVALID_ATTRIBUTE_VALUE,
                          "NFTA_IMMEDIATE_DATA_LEN disagrees with NFTA_DATA_VALUE",
                          data->offset);
        return false;
    }

    std::optional<std::uint32_t> data_type;
    return optional_u32(attributes, NFTA_IMMEDIATE_DATA_TYPE,
                        "NFTA_IMMEDIATE_DATA_TYPE", context, data_type);
}

bool decode_cmp(const detail::Attrs& attributes, detail::Context& context,
                Expression& expression) {
    if (!reject_unknown(attributes,
                        {NFTA_CMP_SREG, NFTA_CMP_OP, NFTA_CMP_DATA,
                         NFTA_CMP_DATA_LEN}, context)) {
        return false;
    }
    if (!required_u32(attributes, NFTA_CMP_SREG, "NFTA_CMP_SREG", context,
                      expression.sreg) ||
        !required_u32(attributes, NFTA_CMP_OP, "NFTA_CMP_OP", context,
                      expression.op) ||
        !decode_data_value(attributes, NFTA_CMP_DATA, "NFTA_CMP_DATA",
                           context, expression.data)) {
        return false;
    }
    expression.len =
        static_cast<std::uint32_t>(expression.data.size());

    std::optional<std::uint32_t> declared_length;
    if (!optional_u32(attributes, NFTA_CMP_DATA_LEN, "NFTA_CMP_DATA_LEN",
                      context, declared_length)) {
        return false;
    }
    if (declared_length.has_value() &&
        *declared_length != expression.len) {
        detail::report_at(context, DiagnosticCode::INVALID_ATTRIBUTE_VALUE,
                          "NFTA_CMP_DATA_LEN disagrees with NFTA_DATA_VALUE",
                          context.offset);
        return false;
    }
    return true;
}

bool decode_bitwise(const detail::Attrs& attributes,
                    detail::Context& context, Expression& expression) {
    if (!reject_unknown(attributes,
                        {NFTA_BITWISE_SREG, NFTA_BITWISE_DREG,
                         NFTA_BITWISE_LEN, NFTA_BITWISE_MASK,
                         NFTA_BITWISE_XOR, NFTA_BITWISE_OP,
                         NFTA_BITWISE_SIZE}, context)) {
        return false;
    }
    if (!required_u32(attributes, NFTA_BITWISE_SREG, "NFTA_BITWISE_SREG",
                      context, expression.sreg) ||
        !required_u32(attributes, NFTA_BITWISE_DREG, "NFTA_BITWISE_DREG",
                      context, expression.dreg) ||
        !required_u32(attributes, NFTA_BITWISE_LEN, "NFTA_BITWISE_LEN",
                      context, expression.len) ||
        !decode_data_value(attributes, NFTA_BITWISE_MASK,
                           "NFTA_BITWISE_MASK", context, expression.mask) ||
        !decode_data_value(attributes, NFTA_BITWISE_XOR,
                           "NFTA_BITWISE_XOR", context,
                           expression.xor_data)) {
        return false;
    }

    std::optional<std::uint32_t> op;
    std::optional<std::uint32_t> size;
    if (!optional_u32(attributes, NFTA_BITWISE_OP, "NFTA_BITWISE_OP", context,
                      op) ||
        !optional_u32(attributes, NFTA_BITWISE_SIZE, "NFTA_BITWISE_SIZE",
                      context, size)) {
        return false;
    }
    if (op.has_value()) {
        expression.op = *op;
    }
    expression.size = size.value_or(1U);
    return true;
}

bool decode_lookup(const detail::Attrs& attributes, detail::Context& context,
                   Expression& expression) {
    if (!reject_unknown(attributes,
                        {NFTA_LOOKUP_SET, NFTA_LOOKUP_SREG,
                         NFTA_LOOKUP_DREG, NFTA_LOOKUP_FLAGS,
                         NFTA_LOOKUP_VERDICT, NFTA_LOOKUP_LEN}, context)) {
        return false;
    }

    const detail::Attr* set =
        detail::required_attr(attributes, NFTA_LOOKUP_SET, "NFTA_LOOKUP_SET",
                              context);
    if (set == nullptr ||
        !detail::read_string(*set, "NFTA_LOOKUP_SET", context,
                             expression.set) ||
        !required_u32(attributes, NFTA_LOOKUP_SREG, "NFTA_LOOKUP_SREG",
                      context, expression.sreg) ||
        !required_u32(attributes, NFTA_LOOKUP_DREG, "NFTA_LOOKUP_DREG",
                      context, expression.dreg)) {
        return false;
    }

    expression.len = 4U;
    std::optional<std::uint32_t> length;
    std::optional<std::uint32_t> flags;
    if (!optional_u32(attributes, NFTA_LOOKUP_LEN, "NFTA_LOOKUP_LEN", context,
                      length) ||
        !optional_u32(attributes, NFTA_LOOKUP_FLAGS, "NFTA_LOOKUP_FLAGS",
                      context, flags)) {
        return false;
    }
    if (length.has_value()) {
        if (*length == 0U) {
            detail::report_at(context,
                              DiagnosticCode::INVALID_ATTRIBUTE_VALUE,
                              "NFTA_LOOKUP_LEN must be greater than zero",
                              context.offset);
            return false;
        }
        expression.len = *length;
    }

    const detail::Attr* verdict_attr =
        detail::optional_attr(attributes, NFTA_LOOKUP_VERDICT,
                              "NFTA_LOOKUP_VERDICT", context);
    if (verdict_attr != nullptr) {
        std::vector<std::uint8_t> ignored_value;
        std::optional<Verdict> verdict;
        if (!decode_data_attribute(*verdict_attr, context, true, ignored_value,
                                   verdict)) {
            return false;
        }
        if (!verdict.has_value()) {
            detail::report_at(context, DiagnosticCode::INVALID_ATTRIBUTE_VALUE,
                              "NFTA_LOOKUP_VERDICT must contain a verdict",
                              verdict_attr->offset);
            return false;
        }
        expression.verdict = std::move(verdict);
    }

    return true;
}

bool decode_byteorder(const detail::Attrs& attributes,
                      detail::Context& context, Expression& expression) {
    if (!reject_unknown(attributes,
                        {NFTA_BYTEORDER_SREG, NFTA_BYTEORDER_DREG,
                         NFTA_BYTEORDER_OP, NFTA_BYTEORDER_LEN,
                         NFTA_BYTEORDER_SIZE}, context)) {
        return false;
    }
    return required_u32(attributes, NFTA_BYTEORDER_SREG,
                        "NFTA_BYTEORDER_SREG", context, expression.sreg) &&
           required_u32(attributes, NFTA_BYTEORDER_DREG,
                        "NFTA_BYTEORDER_DREG", context, expression.dreg) &&
           required_u32(attributes, NFTA_BYTEORDER_OP, "NFTA_BYTEORDER_OP",
                        context, expression.op) &&
           required_u32(attributes, NFTA_BYTEORDER_LEN, "NFTA_BYTEORDER_LEN",
                        context, expression.len) &&
           required_u32(attributes, NFTA_BYTEORDER_SIZE,
                        "NFTA_BYTEORDER_SIZE", context, expression.size);
}

bool decode_counter(const detail::Attrs& attributes,
                    detail::Context& context, Expression& expression) {
    if (!reject_unknown(attributes,
                        {NFTA_COUNTER_BYTES, NFTA_COUNTER_PACKETS}, context)) {
        return false;
    }
    std::optional<std::uint64_t> bytes;
    std::optional<std::uint64_t> packets;
    if (!optional_u64(attributes, NFTA_COUNTER_BYTES, "NFTA_COUNTER_BYTES",
                      context, bytes) ||
        !optional_u64(attributes, NFTA_COUNTER_PACKETS,
                      "NFTA_COUNTER_PACKETS", context, packets)) {
        return false;
    }
    expression.counter_bytes = bytes.value_or(0U);
    expression.counter_packets = packets.value_or(0U);
    return true;
}

bool decode_expression(const detail::Attr& list_element,
                       detail::Context& context, Expression& expression) {
    detail::Attrs attributes;
    if (!detail::parse_attrs(list_element.payload, list_element.offset + 4U,
                             attributes, context)) {
        return false;
    }
    if (!reject_unknown(attributes, {NFTA_EXPR_NAME, NFTA_EXPR_DATA},
                        context)) {
        return false;
    }

    const detail::Attr* name_attr =
        detail::required_attr(attributes, NFTA_EXPR_NAME, "NFTA_EXPR_NAME",
                              context);
    if (name_attr == nullptr) {
        return false;
    }
    std::string name;
    if (!detail::read_string(*name_attr, "NFTA_EXPR_NAME", context, name)) {
        return false;
    }

    const std::optional<ExpressionType> type = expression_type(name);
    if (!type.has_value()) {
        detail::report_at(context, DiagnosticCode::UNKNOWN_EXPRESSION,
                          "unsupported nft expression " + name,
                          name_attr->offset);
        return false;
    }

    const detail::Attr* data_attr =
        detail::required_attr(attributes, NFTA_EXPR_DATA, "NFTA_EXPR_DATA",
                              context);
    if (data_attr == nullptr) {
        return false;
    }
    detail::Attrs data;
    if (!detail::parse_attrs(data_attr->payload, data_attr->offset + 4U, data,
                             context)) {
        return false;
    }

    expression.type = *type;
    expression.source_offset = list_element.offset;
    switch (*type) {
        case ExpressionType::Payload:
            return decode_payload(data, context, expression);
        case ExpressionType::Meta:
            return decode_meta(data, context, expression);
        case ExpressionType::Immediate:
            return decode_immediate(data, context, expression);
        case ExpressionType::Cmp:
            return decode_cmp(data, context, expression);
        case ExpressionType::Bitwise:
            return decode_bitwise(data, context, expression);
        case ExpressionType::Lookup:
            return decode_lookup(data, context, expression);
        case ExpressionType::Byteorder:
            return decode_byteorder(data, context, expression);
        case ExpressionType::Counter:
            return decode_counter(data, context, expression);
    }
    return false;
}

bool decode_table(const detail::Attr& envelope, Ruleset& ruleset,
                  detail::Context& context) {
    context.table.clear();
    context.chain.clear();
    context.rule.reset();
    context.expression.reset();
    context.offset = envelope.offset;

    detail::Attrs attributes;
    if (!detail::parse_attrs(envelope.payload, envelope.offset + 4U,
                             attributes, context)) {
        return false;
    }
    if (!reject_unknown(attributes,
                        {NFTA_TABLE_NAME, NFTA_TABLE_FLAGS, NFTA_TABLE_USE,
                         NFTA_TABLE_HANDLE, NFTA_TABLE_PAD,
                         NFTA_TABLE_USERDATA, NFTA_TABLE_OWNER}, context)) {
        return false;
    }

    Table table;
    table.source_offset = envelope.offset;
    const detail::Attr* name =
        detail::required_attr(attributes, NFTA_TABLE_NAME, "NFTA_TABLE_NAME",
                              context);
    if (name == nullptr ||
        !detail::read_string(*name, "NFTA_TABLE_NAME", context, table.name)) {
        return false;
    }

    std::optional<std::uint32_t> flags;
    std::optional<std::uint32_t> use;
    std::optional<std::uint64_t> handle;
    if (!optional_u32(attributes, NFTA_TABLE_FLAGS, "NFTA_TABLE_FLAGS",
                      context, flags) ||
        !optional_u32(attributes, NFTA_TABLE_USE, "NFTA_TABLE_USE", context,
                      use) ||
        !optional_u64(attributes, NFTA_TABLE_HANDLE, "NFTA_TABLE_HANDLE",
                      context, handle)) {
        return false;
    }
    table.flags = flags.value_or(0U);
    table.handle = handle.value_or(0U);

    const detail::Attr* pad =
        detail::optional_attr(attributes, NFTA_TABLE_PAD, "NFTA_TABLE_PAD",
                              context);
    const detail::Attr* userdata =
        detail::optional_attr(attributes, NFTA_TABLE_USERDATA,
                              "NFTA_TABLE_USERDATA", context);
    const detail::Attr* owner =
        detail::optional_attr(attributes, NFTA_TABLE_OWNER, "NFTA_TABLE_OWNER",
                              context);
    (void)pad;
    (void)userdata;
    (void)owner;

    context.table = table.name;
    ruleset.tables.push_back(std::move(table));
    return true;
}

bool decode_chain(const detail::Attr& envelope, Ruleset& ruleset,
                  detail::Context& context) {
    context.table.clear();
    context.chain.clear();
    context.rule.reset();
    context.expression.reset();
    context.offset = envelope.offset;

    detail::Attrs attributes;
    if (!detail::parse_attrs(envelope.payload, envelope.offset + 4U,
                             attributes, context)) {
        return false;
    }
    if (!reject_unknown(attributes,
                        {NFTA_CHAIN_TABLE, NFTA_CHAIN_HANDLE,
                         NFTA_CHAIN_NAME, NFTA_CHAIN_HOOK,
                         NFTA_CHAIN_POLICY, NFTA_CHAIN_USE,
                         NFTA_CHAIN_TYPE, NFTA_CHAIN_COUNTERS,
                         NFTA_CHAIN_PAD, NFTA_CHAIN_FLAGS, NFTA_CHAIN_ID,
                         NFTA_CHAIN_USERDATA, NFTA_CHAIN_OWNER}, context)) {
        return false;
    }

    Chain chain;
    chain.source_offset = envelope.offset;
    const detail::Attr* table_attr =
        detail::required_attr(attributes, NFTA_CHAIN_TABLE, "NFTA_CHAIN_TABLE",
                              context);
    const detail::Attr* name_attr =
        detail::required_attr(attributes, NFTA_CHAIN_NAME, "NFTA_CHAIN_NAME",
                              context);
    if (table_attr == nullptr || name_attr == nullptr ||
        !detail::read_string(*table_attr, "NFTA_CHAIN_TABLE", context,
                             chain.table) ||
        !detail::read_string(*name_attr, "NFTA_CHAIN_NAME", context,
                             chain.name)) {
        return false;
    }
    context.table = chain.table;
    context.chain = chain.name;

    std::optional<std::uint64_t> handle;
    std::optional<std::uint32_t> use;
    std::optional<std::uint32_t> chain_flags;
    std::optional<std::uint32_t> id;
    if (!optional_u64(attributes, NFTA_CHAIN_HANDLE, "NFTA_CHAIN_HANDLE",
                      context, handle) ||
        !optional_u32(attributes, NFTA_CHAIN_USE, "NFTA_CHAIN_USE", context,
                      use) ||
        !optional_u32(attributes, NFTA_CHAIN_FLAGS, "NFTA_CHAIN_FLAGS",
                      context, chain_flags) ||
        !optional_u32(attributes, NFTA_CHAIN_ID, "NFTA_CHAIN_ID", context,
                      id)) {
        return false;
    }
    (void)handle;
    (void)use;
    (void)id;
    chain.flags = chain_flags.value_or(0U);

    const detail::Attr* hook =
        detail::optional_attr(attributes, NFTA_CHAIN_HOOK, "NFTA_CHAIN_HOOK",
                              context);
    if (hook != nullptr) {
        chain.is_base_chain = true;
        detail::Attrs hook_attrs;
        if (!detail::read_nested(*hook, "NFTA_CHAIN_HOOK", context,
                                 hook_attrs) ||
            !reject_unknown(hook_attrs,
                            {NFTA_HOOK_HOOKNUM, NFTA_HOOK_PRIORITY,
                             NFTA_HOOK_DEV}, context)) {
            return false;
        }
        const detail::Attr* hooknum =
            detail::required_attr(hook_attrs, NFTA_HOOK_HOOKNUM,
                                  "NFTA_HOOK_HOOKNUM", context);
        if (hooknum == nullptr ||
            !detail::read_u32(*hooknum, "NFTA_HOOK_HOOKNUM", context,
                              chain.hook_number)) {
            return false;
        }
        std::optional<std::uint32_t> priority;
        if (!optional_u32(hook_attrs, NFTA_HOOK_PRIORITY,
                          "NFTA_HOOK_PRIORITY", context, priority)) {
            return false;
        }
        chain.priority = priority.value_or(0U);

        const detail::Attr* dev =
            detail::optional_attr(hook_attrs, NFTA_HOOK_DEV, "NFTA_HOOK_DEV",
                                  context);
        if (dev != nullptr && !dev->payload.empty()) {
            std::string device;
            if (!detail::read_string(*dev, "NFTA_HOOK_DEV", context, device)) {
                return false;
            }
        }
    }

    const detail::Attr* policy =
        detail::optional_attr(attributes, NFTA_CHAIN_POLICY,
                              "NFTA_CHAIN_POLICY", context);
    if (policy != nullptr) {
        std::uint32_t raw_code = 0;
        if (!detail::read_u32(*policy, "NFTA_CHAIN_POLICY", context,
                              raw_code)) {
            return false;
        }
        if (raw_code == static_cast<std::uint32_t>(NFT_DROP)) {
            chain.policy = VerdictCode::Drop;
        } else if (raw_code == static_cast<std::uint32_t>(NFT_ACCEPT)) {
            chain.policy = VerdictCode::Accept;
        } else {
            detail::report_at(context, DiagnosticCode::INVALID_VERDICT,
                              "base-chain policy must be accept or drop",
                              policy->offset);
            return false;
        }
    }

    const detail::Attr* type =
        detail::optional_attr(attributes, NFTA_CHAIN_TYPE, "NFTA_CHAIN_TYPE",
                              context);
    if (type != nullptr) {
        std::string chain_type;
        if (!detail::read_string(*type, "NFTA_CHAIN_TYPE", context,
                                 chain_type)) {
            return false;
        }
    }

    const detail::Attr* counters =
        detail::optional_attr(attributes, NFTA_CHAIN_COUNTERS,
                              "NFTA_CHAIN_COUNTERS", context);
    const detail::Attr* pad =
        detail::optional_attr(attributes, NFTA_CHAIN_PAD, "NFTA_CHAIN_PAD",
                              context);
    const detail::Attr* userdata =
        detail::optional_attr(attributes, NFTA_CHAIN_USERDATA,
                              "NFTA_CHAIN_USERDATA", context);
    const detail::Attr* owner =
        detail::optional_attr(attributes, NFTA_CHAIN_OWNER, "NFTA_CHAIN_OWNER",
                              context);
    (void)counters;
    (void)pad;
    (void)userdata;
    (void)owner;

    ruleset.chains.push_back(std::move(chain));
    return true;
}

bool decode_rule(const detail::Attr& envelope, Ruleset& ruleset,
                 detail::Context& context) {
    context.table.clear();
    context.chain.clear();
    context.rule.reset();
    context.expression.reset();
    context.offset = envelope.offset;

    detail::Attrs attributes;
    if (!detail::parse_attrs(envelope.payload, envelope.offset + 4U,
                             attributes, context)) {
        return false;
    }
    if (!reject_unknown(attributes,
                        {NFTA_RULE_TABLE, NFTA_RULE_CHAIN, NFTA_RULE_HANDLE,
                         NFTA_RULE_EXPRESSIONS, NFTA_RULE_COMPAT,
                         NFTA_RULE_POSITION, NFTA_RULE_USERDATA,
                         NFTA_RULE_ID, NFTA_RULE_POSITION_ID,
                         NFTA_RULE_CHAIN_ID}, context)) {
        return false;
    }

    Rule rule;
    rule.source_offset = envelope.offset;
    const detail::Attr* table_attr =
        detail::required_attr(attributes, NFTA_RULE_TABLE, "NFTA_RULE_TABLE",
                              context);
    const detail::Attr* chain_attr =
        detail::required_attr(attributes, NFTA_RULE_CHAIN, "NFTA_RULE_CHAIN",
                              context);
    const detail::Attr* expressions_attr =
        detail::required_attr(attributes, NFTA_RULE_EXPRESSIONS,
                              "NFTA_RULE_EXPRESSIONS", context);
    if (table_attr == nullptr || chain_attr == nullptr ||
        expressions_attr == nullptr ||
        !detail::read_string(*table_attr, "NFTA_RULE_TABLE", context,
                             rule.table) ||
        !detail::read_string(*chain_attr, "NFTA_RULE_CHAIN", context,
                             rule.chain)) {
        return false;
    }
    context.table = rule.table;
    context.chain = rule.chain;

    std::optional<std::uint64_t> handle;
    if (!optional_u64(attributes, NFTA_RULE_HANDLE, "NFTA_RULE_HANDLE",
                      context, handle)) {
        return false;
    }
    rule.handle = handle.value_or(0U);

    detail::Attrs list;
    if (!detail::parse_attrs(expressions_attr->payload,
                             expressions_attr->offset + 4U, list, context)) {
        return false;
    }

    std::size_t expression_index = 0;
    for (const detail::Attr& element : list) {
        if (element.type != NFTA_LIST_ELEM) {
            detail::report_at(context, DiagnosticCode::UNKNOWN_ATTRIBUTE,
                              "expression list contains a non-list attribute",
                              element.offset);
            return false;
        }

        context.expression = expression_index;
        context.offset = element.offset;
        Expression expression;
        if (!decode_expression(element, context, expression)) {
            return false;
        }
        rule.expressions.push_back(std::move(expression));
        ++expression_index;
    }
    context.expression.reset();

    const detail::Attr* compat =
        detail::optional_attr(attributes, NFTA_RULE_COMPAT, "NFTA_RULE_COMPAT",
                              context);
    const detail::Attr* position =
        detail::optional_attr(attributes, NFTA_RULE_POSITION,
                              "NFTA_RULE_POSITION", context);
    const detail::Attr* userdata =
        detail::optional_attr(attributes, NFTA_RULE_USERDATA,
                              "NFTA_RULE_USERDATA", context);
    const detail::Attr* id =
        detail::optional_attr(attributes, NFTA_RULE_ID, "NFTA_RULE_ID",
                              context);
    const detail::Attr* position_id =
        detail::optional_attr(attributes, NFTA_RULE_POSITION_ID,
                              "NFTA_RULE_POSITION_ID", context);
    const detail::Attr* chain_id =
        detail::optional_attr(attributes, NFTA_RULE_CHAIN_ID,
                              "NFTA_RULE_CHAIN_ID", context);
    (void)compat;
    (void)position;
    (void)userdata;
    (void)id;
    (void)position_id;
    (void)chain_id;

    ruleset.rules.push_back(std::move(rule));
    return true;
}

}  // namespace

DecodeResult decode(ByteView input) {
    DecodeResult result;
    detail::Context context;
    context.diagnostics = &result.diagnostics;

    if (!input.empty() && input.data() == nullptr) {
        context.offset = 0;
        detail::report(context, DiagnosticCode::INVALID_NLATTR,
                       "non-empty input has a null data pointer");
        return result;
    }

    if (input.size() > std::numeric_limits<std::uint32_t>::max()) {
        context.offset = 0;
        detail::report(context, DiagnosticCode::NLATTR_OVERFLOW,
                       "input exceeds the 32-bit Netlink length domain");
        return result;
    }

    detail::Attrs messages;
    if (!detail::parse_attrs(input, 0, messages, context)) {
        return result;
    }

    for (const detail::Attr& envelope : messages) {
        context.offset = envelope.offset;
        switch (envelope.type) {
            case NFTA_MESSAGE_TABLE:
                (void)decode_table(envelope, result.ruleset, context);
                break;
            case NFTA_MESSAGE_CHAIN:
                (void)decode_chain(envelope, result.ruleset, context);
                break;
            case NFTA_MESSAGE_RULE:
                (void)decode_rule(envelope, result.ruleset, context);
                break;
            default:
                detail::report_at(context, DiagnosticCode::UNKNOWN_ATTRIBUTE,
                                  "unknown nf_tables message envelope",
                                  envelope.offset);
                break;
        }
    }

    for (std::size_t index = 0; index < result.ruleset.tables.size();
         ++index) {
        for (std::size_t other = index + 1U;
             other < result.ruleset.tables.size(); ++other) {
            if (result.ruleset.tables[index].name ==
                result.ruleset.tables[other].name) {
                context.table = result.ruleset.tables[other].name;
                detail::report_at(
                    context, DiagnosticCode::DUPLICATE_TABLE,
                    "duplicate table " + result.ruleset.tables[other].name,
                    result.ruleset.tables[other].source_offset);
            }
        }
    }

    for (std::size_t index = 0; index < result.ruleset.chains.size();
         ++index) {
        for (std::size_t other = index + 1U;
             other < result.ruleset.chains.size(); ++other) {
            const Chain& left = result.ruleset.chains[index];
            const Chain& right = result.ruleset.chains[other];
            if (left.table == right.table && left.name == right.name) {
                context.table = right.table;
                context.chain = right.name;
                detail::report_at(
                    context, DiagnosticCode::DUPLICATE_CHAIN,
                    "duplicate chain " + right.table + "/" + right.name,
                    right.source_offset);
            }
        }
    }

    return result;
}

}  // namespace nftguard
