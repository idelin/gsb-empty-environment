#include "internal.hpp"

#include <algorithm>
#include <limits>
#include <utility>

namespace nftguard {

std::string_view to_string(ExpressionType type) noexcept {
    switch (type) {
        case ExpressionType::Payload:
            return "payload";
        case ExpressionType::Meta:
            return "meta";
        case ExpressionType::Immediate:
            return "immediate";
        case ExpressionType::Cmp:
            return "cmp";
        case ExpressionType::Bitwise:
            return "bitwise";
        case ExpressionType::Lookup:
            return "lookup";
        case ExpressionType::Byteorder:
            return "byteorder";
        case ExpressionType::Counter:
            return "counter";
    }
    return "unknown";
}

std::string_view to_string(VerdictCode code) noexcept {
    switch (code) {
        case VerdictCode::Drop:
            return "drop";
        case VerdictCode::Accept:
            return "accept";
        case VerdictCode::Continue:
            return "continue";
        case VerdictCode::Jump:
            return "jump";
        case VerdictCode::Goto:
            return "goto";
        case VerdictCode::Return:
            return "return";
    }
    return "unknown";
}

std::string_view to_string(DiagnosticCode code) noexcept {
    switch (code) {
        case DiagnosticCode::INVALID_NLATTR:
            return "INVALID_NLATTR";
        case DiagnosticCode::NLATTR_OVERFLOW:
            return "NLATTR_OVERFLOW";
        case DiagnosticCode::NLATTR_OUT_OF_BOUNDS:
            return "NLATTR_OUT_OF_BOUNDS";
        case DiagnosticCode::NLATTR_PADDING_NONZERO:
            return "NLATTR_PADDING_NONZERO";
        case DiagnosticCode::MISSING_ATTRIBUTE:
            return "MISSING_ATTRIBUTE";
        case DiagnosticCode::DUPLICATE_ATTRIBUTE:
            return "DUPLICATE_ATTRIBUTE";
        case DiagnosticCode::UNKNOWN_ATTRIBUTE:
            return "UNKNOWN_ATTRIBUTE";
        case DiagnosticCode::INVALID_ATTRIBUTE_LENGTH:
            return "INVALID_ATTRIBUTE_LENGTH";
        case DiagnosticCode::INVALID_ATTRIBUTE_VALUE:
            return "INVALID_ATTRIBUTE_VALUE";
        case DiagnosticCode::UNKNOWN_EXPRESSION:
            return "UNKNOWN_EXPRESSION";
        case DiagnosticCode::PAYLOAD_OUT_OF_BOUNDS:
            return "PAYLOAD_OUT_OF_BOUNDS";
        case DiagnosticCode::REG_OUT_OF_BOUNDS:
            return "REG_OUT_OF_BOUNDS";
        case DiagnosticCode::VERDICT_REG_STORE:
            return "VERDICT_REG_STORE";
        case DiagnosticCode::VERDICT_REG_LOAD:
            return "VERDICT_REG_LOAD";
        case DiagnosticCode::REG_TYPE_MISMATCH:
            return "REG_TYPE_MISMATCH";
        case DiagnosticCode::UNINITIALIZED_REGISTER:
            return "UNINITIALIZED_REGISTER";
        case DiagnosticCode::LENGTH_ALIGNMENT:
            return "LENGTH_ALIGNMENT";
        case DiagnosticCode::INVALID_VERDICT:
            return "INVALID_VERDICT";
        case DiagnosticCode::UNKNOWN_CHAIN:
            return "UNKNOWN_CHAIN";
        case DiagnosticCode::JUMP_TO_BASE_CHAIN:
            return "JUMP_TO_BASE_CHAIN";
        case DiagnosticCode::JUMP_CYCLE:
            return "JUMP_CYCLE";
        case DiagnosticCode::JUMP_STACK_OVERFLOW:
            return "JUMP_STACK_OVERFLOW";
        case DiagnosticCode::UNREACHABLE_DROP:
            return "UNREACHABLE_DROP";
        case DiagnosticCode::DUPLICATE_TABLE:
            return "DUPLICATE_TABLE";
        case DiagnosticCode::DUPLICATE_CHAIN:
            return "DUPLICATE_CHAIN";
    }
    return "UNKNOWN";
}

namespace detail {

void report_at(Context& context, DiagnosticCode code, std::string message,
               std::size_t offset) {
    if (context.diagnostics == nullptr) {
        return;
    }

    Diagnostic diagnostic;
    diagnostic.code = code;
    diagnostic.message = std::move(message);
    diagnostic.table = context.table;
    diagnostic.chain = context.chain;
    diagnostic.offset = offset;
    diagnostic.rule_index = context.rule;
    diagnostic.expression_index = context.expression;
    context.diagnostics->push_back(std::move(diagnostic));
}

void report(Context& context, DiagnosticCode code, std::string message) {
    report_at(context, code, std::move(message), context.offset);
}

bool parse_attrs(ByteView parent, std::size_t parent_offset, Attrs& result,
                 Context& context) {
    std::size_t relative = 0;
    bool ok = true;

    while (relative < parent.size()) {
        if (parent_offset > std::numeric_limits<std::size_t>::max() -
                                relative) {
            report_at(context, DiagnosticCode::NLATTR_OVERFLOW,
                      "absolute nlattr offset overflows size_t",
                      parent_offset);
            return false;
        }
        const std::size_t remaining = parent.size() - relative;
        if (remaining < 4) {
            report_at(context, DiagnosticCode::INVALID_NLATTR,
                      "truncated nlattr header", parent_offset + relative);
            return false;
        }

        const std::uint8_t* header = parent.data() + relative;
        const std::uint16_t length = static_cast<std::uint16_t>(
            static_cast<std::uint16_t>(header[0]) |
            (static_cast<std::uint16_t>(header[1]) << 8U));
        const std::uint16_t raw_type = static_cast<std::uint16_t>(
            static_cast<std::uint16_t>(header[2]) |
            (static_cast<std::uint16_t>(header[3]) << 8U));

        if (length < 4) {
            report_at(context, DiagnosticCode::INVALID_NLATTR,
                      "nla_len is smaller than the nlattr header",
                      parent_offset + relative);
            return false;
        }

        const std::uint32_t length32 = static_cast<std::uint32_t>(length);
        std::uint32_t aligned32 = 0;
        if (length32 > std::numeric_limits<std::uint32_t>::max() - 3U) {
            report_at(context, DiagnosticCode::NLATTR_OVERFLOW,
                      "nlattr aligned length overflows 32 bits",
                      parent_offset + relative);
            return false;
        }
        aligned32 = (length32 + 3U) & ~3U;

        const std::size_t aligned = static_cast<std::size_t>(aligned32);
        if (aligned > remaining) {
            report_at(context, DiagnosticCode::NLATTR_OUT_OF_BOUNDS,
                      "nlattr and its alignment padding exceed the parent",
                      parent_offset + relative);
            return false;
        }

        for (std::size_t index = static_cast<std::size_t>(length);
             index < aligned; ++index) {
            if (header[index] != 0U) {
                report_at(context, DiagnosticCode::NLATTR_PADDING_NONZERO,
                          "nlattr alignment padding is not zero",
                          parent_offset + relative + index);
                ok = false;
                break;
            }
        }
        if (!ok) {
            return false;
        }

        Attr attr;
        attr.type = static_cast<std::uint16_t>(raw_type & NLA_TYPE_MASK);
        attr.raw_type = raw_type;
        attr.offset = parent_offset + relative;
        attr.payload =
            ByteView(header + 4, static_cast<std::size_t>(length) - 4U);
        result.push_back(attr);
        relative += aligned;
    }

    return true;
}

const Attr* required_attr(const Attrs& attributes, std::uint16_t type,
                          std::string_view name, Context& context) {
    const Attr* found = nullptr;
    for (const Attr& attr : attributes) {
        if (attr.type != type) {
            continue;
        }
        if (found != nullptr) {
            report_at(context, DiagnosticCode::DUPLICATE_ATTRIBUTE,
                      "duplicate attribute " + std::string(name), attr.offset);
            continue;
        }
        found = &attr;
    }
    if (found == nullptr) {
        report(context, DiagnosticCode::MISSING_ATTRIBUTE,
               "missing required attribute " + std::string(name));
    }
    return found;
}

const Attr* optional_attr(const Attrs& attributes, std::uint16_t type,
                          std::string_view name, Context& context) {
    const Attr* found = nullptr;
    for (const Attr& attr : attributes) {
        if (attr.type != type) {
            continue;
        }
        if (found != nullptr) {
            report_at(context, DiagnosticCode::DUPLICATE_ATTRIBUTE,
                      "duplicate attribute " + std::string(name), attr.offset);
            continue;
        }
        found = &attr;
    }
    return found;
}

bool read_u32(const Attr& attr, std::string_view name, Context& context,
              std::uint32_t& value) {
    if (attr.payload.size() != 4U) {
        report_at(context, DiagnosticCode::INVALID_ATTRIBUTE_LENGTH,
                  std::string(name) + " must contain exactly 4 bytes",
                  attr.offset);
        return false;
    }

    const std::uint8_t* bytes = attr.payload.data();
    std::uint32_t decoded = static_cast<std::uint32_t>(bytes[0]);
    decoded |= static_cast<std::uint32_t>(bytes[1]) << 8U;
    decoded |= static_cast<std::uint32_t>(bytes[2]) << 16U;
    decoded |= static_cast<std::uint32_t>(bytes[3]) << 24U;
    value = decoded;
    return true;
}

bool read_u64(const Attr& attr, std::string_view name, Context& context,
              std::uint64_t& value) {
    if (attr.payload.size() != 8U) {
        report_at(context, DiagnosticCode::INVALID_ATTRIBUTE_LENGTH,
                  std::string(name) + " must contain exactly 8 bytes",
                  attr.offset);
        return false;
    }

    const std::uint8_t* bytes = attr.payload.data();
    std::uint64_t decoded = 0;
    for (std::size_t index = 0; index < 8U; ++index) {
        decoded |= static_cast<std::uint64_t>(bytes[index])
                   << static_cast<unsigned int>(index * 8U);
    }
    value = decoded;
    return true;
}

bool read_string(const Attr& attr, std::string_view name, Context& context,
                 std::string& value) {
    if (attr.payload.empty()) {
        report_at(context, DiagnosticCode::INVALID_ATTRIBUTE_LENGTH,
                  std::string(name) + " must not be empty", attr.offset);
        return false;
    }

    std::size_t length = attr.payload.size();
    if (attr.payload.data()[length - 1U] == 0U) {
        --length;
    }
    if (length == 0U) {
        report_at(context, DiagnosticCode::INVALID_ATTRIBUTE_VALUE,
                  std::string(name) + " is empty", attr.offset);
        return false;
    }

    for (std::size_t index = 0; index < length; ++index) {
        if (attr.payload.data()[index] == 0U) {
            report_at(context, DiagnosticCode::INVALID_ATTRIBUTE_VALUE,
                      std::string(name) + " contains an embedded NUL",
                      attr.offset);
            return false;
        }
    }

    value.assign(reinterpret_cast<const char*>(attr.payload.data()), length);
    return true;
}

bool read_nested(const Attr& attr, std::string_view name, Context& context,
                 Attrs& children) {
    const std::size_t nested_offset = attr.offset + 4U;
    if (!parse_attrs(attr.payload, nested_offset, children, context)) {
        return false;
    }
    if (children.empty()) {
        report_at(context, DiagnosticCode::INVALID_ATTRIBUTE_LENGTH,
                  std::string(name) + " must contain at least one attribute",
                  attr.offset);
        return false;
    }
    return true;
}

}  // namespace detail
}  // namespace nftguard
