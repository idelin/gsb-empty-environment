#include "pfcp_verify/pfcp_verify.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <iomanip>
#include <sstream>
#include <set>
#include <utility>

namespace pfcp_verify {

const char* diagnostic_code_name(DiagnosticCode code) {
    switch (code) {
        case DiagnosticCode::Ok: return "OK";
        case DiagnosticCode::PacketTooShort: return "PACKET_TOO_SHORT";
        case DiagnosticCode::MessageLengthMismatch: return "MESSAGE_LENGTH_MISMATCH";
        case DiagnosticCode::LengthOverflow: return "LENGTH_OVERFLOW";
        case DiagnosticCode::InvalidVersion: return "INVALID_VERSION";
        case DiagnosticCode::InvalidReservedBits: return "INVALID_RESERVED_BITS";
        case DiagnosticCode::InvalidHeaderFlags: return "INVALID_HEADER_FLAGS";
        case DiagnosticCode::HeaderFieldTruncated: return "HEADER_FIELD_TRUNCATED";
        case DiagnosticCode::SFlagMismatch: return "S_FLAG_MISMATCH";
        case DiagnosticCode::UnknownMessageType: return "UNKNOWN_MESSAGE_TYPE";
        case DiagnosticCode::IeHeaderTruncated: return "IE_HEADER_TRUNCATED";
        case DiagnosticCode::IeLengthOutOfBounds: return "IE_LENGTH_OUT_OF_BOUNDS";
        case DiagnosticCode::IeDepthExceeded: return "IE_DEPTH_EXCEEDED";
        case DiagnosticCode::VendorIeTruncated: return "VENDOR_IE_TRUNCATED";
        case DiagnosticCode::MalformedIeValue: return "MALFORMED_IE_VALUE";
        case DiagnosticCode::MissingNodeId: return "MISSING_NODE_ID";
        case DiagnosticCode::MissingRecoveryTimeStamp: return "MISSING_RECOVERY_TIME_STAMP";
        case DiagnosticCode::NodeIdentityMismatch: return "NODE_IDENTITY_MISMATCH";
        case DiagnosticCode::UnsupportedNodeId: return "UNSUPPORTED_NODE_ID";
        case DiagnosticCode::AssociationNotFound: return "ASSOCIATION_NOT_FOUND";
        case DiagnosticCode::RecoveryTimeStampRollback: return "RECOVERY_TIME_STAMP_ROLLBACK";
        case DiagnosticCode::SequenceReplay: return "SEQUENCE_REPLAY";
        case DiagnosticCode::SequenceRegression: return "SEQUENCE_REGRESSION";
        case DiagnosticCode::InvalidSeid: return "INVALID_SEID";
        case DiagnosticCode::SessionNotFound: return "SESSION_NOT_FOUND";
        case DiagnosticCode::SessionAlreadyExists: return "SESSION_ALREADY_EXISTS";
        case DiagnosticCode::CrossTenantSeidAccess: return "CROSS_TENANT_SEID_ACCESS";
        case DiagnosticCode::DuplicatePdrId: return "DUPLICATE_PDR_ID";
        case DiagnosticCode::DuplicateFarId: return "DUPLICATE_FAR_ID";
        case DiagnosticCode::MissingPdrId: return "MISSING_PDR_ID";
        case DiagnosticCode::MissingFarId: return "MISSING_FAR_ID";
        case DiagnosticCode::MissingFarReference: return "MISSING_FAR_REFERENCE";
        case DiagnosticCode::InvalidDestinationInterface: return "INVALID_DESTINATION_INTERFACE";
        case DiagnosticCode::DestinationNetworkDenied: return "DESTINATION_NETWORK_DENIED";
        case DiagnosticCode::InvalidOuterHeaderEncoding: return "INVALID_OUTER_HEADER_ENCODING";
        case DiagnosticCode::InvalidPolicy: return "INVALID_POLICY";
        case DiagnosticCode::InternalError: return "INTERNAL_ERROR";
    }
    return "UNKNOWN_DIAGNOSTIC";
}

namespace {

uint16_t read_be16(const uint8_t* pointer) {
    const unsigned value = (static_cast<unsigned>(pointer[0]) << 8) |
                           static_cast<unsigned>(pointer[1]);
    return static_cast<uint16_t>(value);
}

uint32_t read_be24(const uint8_t* pointer) {
    return (static_cast<uint32_t>(pointer[0]) << 16) |
           (static_cast<uint32_t>(pointer[1]) << 8) |
           static_cast<uint32_t>(pointer[2]);
}

uint32_t read_be32(const uint8_t* pointer) {
    return (static_cast<uint32_t>(pointer[0]) << 24) |
           (static_cast<uint32_t>(pointer[1]) << 16) |
           (static_cast<uint32_t>(pointer[2]) << 8) |
           static_cast<uint32_t>(pointer[3]);
}

uint64_t read_be64(const uint8_t* pointer) {
    uint64_t value = 0;
    for (size_t index = 0; index < 8; ++index) {
        value = (value << 8) | static_cast<uint64_t>(pointer[index]);
    }
    return value;
}

Diagnostic make_diagnostic(DiagnosticCode code,
                            std::string message,
                            size_t offset = 0,
                            uint16_t ie_type = 0,
                            uint32_t depth = 0) {
    Diagnostic diagnostic;
    diagnostic.code = code;
    diagnostic.code_name = diagnostic_code_name(code);
    diagnostic.message = std::move(message);
    diagnostic.offset = offset;
    diagnostic.ie_type = ie_type;
    diagnostic.depth = depth;
    return diagnostic;
}

void report_error(ValidationReport& report, Diagnostic diagnostic) {
    if (diagnostic.seid == 0) {
        diagnostic.seid = report.seid;
    }
    if (diagnostic.node_id.empty()) {
        diagnostic.node_id = report.node_id;
    }
    report.diagnostics.push_back(std::move(diagnostic));
}

void append_json_escaped(std::string& output, const std::string& value) {
    for (char raw_character : value) {
        const unsigned char character = static_cast<unsigned char>(raw_character);
        switch (character) {
            case '"': output += "\\\""; break;
            case '\\': output += "\\\\"; break;
            case '\b': output += "\\b"; break;
            case '\f': output += "\\f"; break;
            case '\n': output += "\\n"; break;
            case '\r': output += "\\r"; break;
            case '\t': output += "\\t"; break;
            default:
                if (character < 0x20U) {
                    char buffer[7] = {};
                    std::snprintf(buffer, sizeof(buffer), "\\u%04x", character);
                    output += buffer;
                } else {
                    output.push_back(static_cast<char>(character));
                }
                break;
        }
    }
}

bool parse_decimal_prefix(const std::string& text, unsigned& value) {
    if (text.empty() || text.size() > 3U) {
        return false;
    }
    value = 0;
    for (char character : text) {
        if (character < '0' || character > '9') {
            return false;
        }
        value = value * 10U + static_cast<unsigned>(character - '0');
        if (value > 128U) {
            return false;
        }
    }
    return true;
}

std::vector<std::string> split_colon(const std::string& text) {
    std::vector<std::string> parts;
    size_t start = 0;
    while (start <= text.size()) {
        const size_t separator = text.find(':', start);
        if (separator == std::string::npos) {
            parts.push_back(text.substr(start));
            break;
        }
        parts.push_back(text.substr(start, separator - start));
        start = separator + 1;
    }
    return parts;
}

bool parse_hex_group(const std::string& group, uint16_t& value) {
    if (group.empty() || group.size() > 4U) {
        return false;
    }
    unsigned parsed = 0;
    for (char character : group) {
        unsigned digit = 0;
        if (character >= '0' && character <= '9') {
            digit = static_cast<unsigned>(character - '0');
        } else if (character >= 'a' && character <= 'f') {
            digit = static_cast<unsigned>(character - 'a' + 10);
        } else if (character >= 'A' && character <= 'F') {
            digit = static_cast<unsigned>(character - 'A' + 10);
        } else {
            return false;
        }
        parsed = (parsed << 4) | digit;
        if (parsed > 0xFFFFU) {
            return false;
        }
    }
    value = static_cast<uint16_t>(parsed);
    return true;
}

bool is_grouped_ie_type(uint16_t type) {
    switch (type) {
        case kIeCreatePdr:
        case kIePdi:
        case kIeCreateFar:
        case kIeForwardingParameters:
        case kIeDuplicatingParameters:
        case kIeCreateUrr:
        case kIeCreateQer:
        case kIeCreatedPdr:
        case kIeCreatedFar:
        case kIeCreatedUrr:
        case kIeCreatedQer:
        case kIeUpdatePdr:
        case kIeUpdateFar:
        case kIeUpdateForwardingParameters:
        case kIeUpdateUrr:
        case kIeUpdateQer:
        case kIeRemovePdr:
        case kIeRemoveFar:
        case kIeRemoveUrr:
        case kIeRemoveQer:
            return true;
        default:
            return false;
    }
}

const IeNode* find_top_ie(const std::vector<IeNode>& ies, uint16_t type) {
    for (const IeNode& ie : ies) {
        if (!ie.vendor && ie.type == type) {
            return &ie;
        }
    }
    return nullptr;
}

bool read_exact_u16_child(const IeNode& group, uint16_t type, uint16_t& value) {
    const IeNode* child = group.find_child(type);
    if (child == nullptr || child->value.size != 2U) {
        return false;
    }
    value = read_be16(child->value.data);
    return true;
}

bool read_exact_u32_child(const IeNode& group, uint16_t type, uint32_t& value) {
    const IeNode* child = group.find_child(type);
    if (child == nullptr || child->value.size != 4U) {
        return false;
    }
    value = read_be32(child->value.data);
    return true;
}

bool parse_node_identity(const IeNode& node_ie,
                        std::string& identity,
                        Diagnostic& diagnostic) {
    const ByteSpan& value = node_ie.value;
    if (value.empty()) {
        diagnostic = make_diagnostic(DiagnosticCode::MalformedIeValue,
                                     "Node ID IE is empty",
                                     node_ie.header_offset,
                                     node_ie.type,
                                     node_ie.depth);
        return false;
    }

    const uint8_t node_type = static_cast<uint8_t>(value[0] & 0x0FU);
    if (node_type == 0U) {
        if (value.size < 5U) {
            diagnostic = make_diagnostic(DiagnosticCode::MalformedIeValue,
                                         "IPv4 Node ID is truncated",
                                         node_ie.header_offset,
                                         node_ie.type,
                                         node_ie.depth);
            return false;
        }
        IpAddress address;
        address.is_ipv6 = false;
        for (size_t index = 0; index < 4U; ++index) {
            address.bytes[index] = value[1U + index];
        }
        identity = address.to_string();
        return true;
    }

    if (node_type == 1U) {
        if (value.size < 17U) {
            diagnostic = make_diagnostic(DiagnosticCode::MalformedIeValue,
                                         "IPv6 Node ID is truncated",
                                         node_ie.header_offset,
                                         node_ie.type,
                                         node_ie.depth);
            return false;
        }
        IpAddress address;
        address.is_ipv6 = true;
        for (size_t index = 0; index < 16U; ++index) {
            address.bytes[index] = value[1U + index];
        }
        identity = address.to_string();
        return true;
    }

    if (node_type == 2U) {
        std::string fqdn;
        size_t position = 1;
        while (position < value.size) {
            const uint8_t label_length = value[position];
            ++position;
            if (label_length == 0U) {
                break;
            }
            if (position + static_cast<size_t>(label_length) > value.size) {
                diagnostic = make_diagnostic(DiagnosticCode::MalformedIeValue,
                                             "FQDN Node ID label is truncated",
                                             node_ie.header_offset,
                                             node_ie.type,
                                             node_ie.depth);
                return false;
            }
            if (!fqdn.empty()) {
                fqdn.push_back('.');
            }
            for (uint8_t index = 0; index < label_length; ++index) {
                const char character = static_cast<char>(value[position]);
                if (character >= 0x21 && character <= 0x7E) {
                    fqdn.push_back(character);
                } else {
                    fqdn.push_back('?');
                }
                ++position;
            }
        }
        if (fqdn.empty()) {
            diagnostic = make_diagnostic(DiagnosticCode::MalformedIeValue,
                                        "FQDN Node ID has no labels",
                                        node_ie.header_offset,
                                        node_ie.type,
                                        node_ie.depth);
            return false;
        }
        identity = fqdn;
        return true;
    }

    diagnostic = make_diagnostic(DiagnosticCode::UnsupportedNodeId,
                                 "Unsupported Node ID type " + std::to_string(node_type),
                                 node_ie.header_offset,
                                 node_ie.type,
                                 node_ie.depth);
    return false;
}

bool parse_outer_destination(const IeNode& outer_ie, FarRule& far_rule) {
    const ByteSpan& value = outer_ie.value;
    if (value.empty()) {
        return false;
    }

    far_rule.outer_flags = value[0];
    const uint8_t description = value[0];
    size_t cursor = 1;
    const bool has_gtp_teid = (description & 0x03U) != 0U;
    const bool has_ipv4 = (description & 0x15U) != 0U;
    const bool has_ipv6 = (description & 0x2AU) != 0U;

    if (has_gtp_teid) {
        if (value.size < 5U) {
            return false;
        }
        cursor += 4U;
    }

    if (has_ipv4) {
        if (value.size < cursor + 4U) {
            return false;
        }
        IpAddress address;
        address.is_ipv6 = false;
        for (size_t index = 0; index < 4U; ++index) {
            address.bytes[index] = value[cursor + index];
        }
        far_rule.outer_destination = address;
        far_rule.has_outer_destination = true;
        return true;
    }

    if (has_ipv6) {
        if (value.size < cursor + 16U) {
            return false;
        }
        IpAddress address;
        address.is_ipv6 = true;
        for (size_t index = 0; index < 16U; ++index) {
            address.bytes[index] = value[cursor + index];
        }
        far_rule.outer_destination = address;
        far_rule.has_outer_destination = true;
        return true;
    }

    return true;
}

enum class SequenceVerdict { Ok, Replay, Regression };

struct SequenceGuard {
    bool initialized = false;
    uint32_t last_sequence = 0;
    std::array<uint32_t, 128> recent{};
    size_t recent_count = 0;
    size_t recent_position = 0;

    bool contains_recent(uint32_t sequence) const {
        const size_t limit = std::min(recent_count, recent.size());
        for (size_t index = 0; index < limit; ++index) {
            if (recent[index] == sequence) {
                return true;
            }
        }
        return false;
    }

    SequenceVerdict check(uint32_t sequence, uint32_t max_step) const {
        if (initialized && contains_recent(sequence)) {
            return SequenceVerdict::Replay;
        }
        if (!initialized) {
            return SequenceVerdict::Ok;
        }

        const uint32_t delta = static_cast<uint32_t>(sequence - last_sequence) &
                               kSequenceMask;
        if (delta == 0U) {
            return SequenceVerdict::Replay;
        }
        if (delta <= max_step) {
            return SequenceVerdict::Ok;
        }
        if (sequence > last_sequence) {
            return SequenceVerdict::Ok;
        }
        return SequenceVerdict::Regression;
    }

    void accept(uint32_t sequence) {
        last_sequence = sequence;
        initialized = true;
        recent[recent_position] = sequence;
        recent_position = (recent_position + 1U) % recent.size();
        if (recent_count < recent.size()) {
            ++recent_count;
        }
    }

    void reset() {
        *this = SequenceGuard{};
    }
};

struct AssociationState {
    std::string node_id;
    uint32_t recovery_time_stamp = 0;
};

struct SessionState {
    uint64_t seid = 0;
    std::string node_id;
    std::string tenant_id;
    std::map<uint16_t, PdrRule> pdrs;
    std::map<uint32_t, FarRule> fars;
};

struct PdrCandidate {
    const IeNode* ie = nullptr;
    uint16_t pdr_id = 0;
    bool has_pdr_id = false;
    uint32_t far_id = 0;
    bool has_far_id = false;
};

struct FarCandidate {
    const IeNode* ie = nullptr;
    uint32_t far_id = 0;
    bool has_far_id = false;
    FarRule rule;
};

struct SessionBatch {
    std::vector<PdrCandidate> create_pdrs;
    std::vector<PdrCandidate> update_pdrs;
    std::vector<PdrCandidate> remove_pdrs;
    std::vector<FarCandidate> create_fars;
    std::vector<FarCandidate> update_fars;
    std::vector<FarCandidate> remove_fars;
};

bool parse_ie_region(ByteSpan region,
                     uint32_t depth,
                     uint32_t max_depth,
                     size_t base_offset,
                     std::vector<IeNode>& output,
                     Diagnostic& diagnostic) {
    if (depth > max_depth) {
        diagnostic = make_diagnostic(DiagnosticCode::IeDepthExceeded,
                                     "IE nesting depth exceeds hard limit",
                                     base_offset,
                                     0,
                                     depth);
        return false;
    }

    size_t position = 0;
    while (position < region.size) {
        const size_t available = region.size - position;
        if (available < 4U) {
            diagnostic = make_diagnostic(DiagnosticCode::IeHeaderTruncated,
                                         "Truncated IE header",
                                         base_offset + position);
            return false;
        }

        const uint8_t* header = region.data + position;
        const uint16_t raw_type = read_be16(header);
        const uint16_t declared_length = read_be16(header + 2);
        const size_t ie_offset = base_offset + position;
        const size_t total_size = static_cast<size_t>(declared_length) + 4U;

        if (total_size > available) {
            diagnostic = make_diagnostic(
                DiagnosticCode::IeLengthOutOfBounds,
                "IE declared length extends beyond its parent or message boundary",
                ie_offset,
                raw_type,
                depth);
            return false;
        }

        IeNode node;
        node.raw_type = raw_type;
        node.declared_length = declared_length;
        node.header_offset = ie_offset;
        node.value_offset = ie_offset + 4U;
        node.depth = depth;
        node.envelope = ByteSpan{header + 4, declared_length};

        if ((raw_type & 0x8000U) != 0U) {
            node.vendor = true;
            node.type = static_cast<uint16_t>(raw_type & 0x7FFFU);
            if (declared_length < 2U) {
                diagnostic = make_diagnostic(DiagnosticCode::VendorIeTruncated,
                                             "Vendor IE lacks Enterprise ID",
                                             ie_offset,
                                             raw_type,
                                             depth);
                return false;
            }
            node.enterprise_id = read_be16(node.envelope.data);
            node.value = ByteSpan{node.envelope.data + 2, declared_length - 2U};
        } else {
            node.type = raw_type;
            node.value = node.envelope;
        }

        output.push_back(std::move(node));
        IeNode& placed = output.back();

        if (!placed.vendor && is_grouped_ie_type(placed.type)) {
            if (!parse_ie_region(placed.value,
                                 depth + 1U,
                                 max_depth,
                                 placed.value_offset,
                                 placed.children,
                                 diagnostic)) {
                return false;
            }
        }

        position += total_size;
    }
    return true;
}

}  // namespace

MessageClass message_class(uint8_t message_type) {
    if (message_type >= kMessageHeartbeatRequest &&
        message_type <= kMessageVersionReportResponse) {
        return MessageClass::Node;
    }
    if (message_type >= kMessageSessionEstablishmentRequest &&
        message_type <= kMessageSessionReportResponse) {
        return MessageClass::Session;
    }
    return MessageClass::Unknown;
}

bool is_node_message(uint8_t message_type) {
    return message_class(message_type) == MessageClass::Node;
}

bool is_session_message(uint8_t message_type) {
    return message_class(message_type) == MessageClass::Session;
}

HeaderDecodeResult decode_header(ByteSpan packet) {
    HeaderDecodeResult result;
    if (packet.size < 4U || packet.data == nullptr) {
        result.diagnostic = make_diagnostic(DiagnosticCode::PacketTooShort,
                                            "PFCP header requires at least 4 bytes");
        return result;
    }

    const uint8_t* bytes = packet.data;
    const uint8_t flags = bytes[0];
    const uint8_t message_type = bytes[1];
    const uint16_t message_length = read_be16(bytes + 2);
    const size_t expected_size = static_cast<size_t>(4U) + message_length;

    if (packet.size != expected_size) {
        const DiagnosticCode code = packet.size < expected_size
                                        ? DiagnosticCode::LengthOverflow
                                        : DiagnosticCode::MessageLengthMismatch;
        std::ostringstream message;
        message << "Message Length=" << message_length
                << " implies total size " << expected_size
                << ", actual packet size " << packet.size;
        result.diagnostic = make_diagnostic(code, message.str(), 2U, message_type);
        return result;
    }

    PfcpHeader header;
    header.version = static_cast<uint8_t>((flags & kFlagVersionMask) >> 5);
    header.spare_bits = static_cast<uint8_t>((flags & kFlagSpareMask) >> 2);
    header.mp = (flags & kFlagMp) != 0U;
    header.s = (flags & kFlagS) != 0U;
    header.message_type = message_type;
    header.message_length = message_length;
    header.message_class = message_class(message_type);

    if (header.version != kPfcpVersion) {
        result.diagnostic = make_diagnostic(DiagnosticCode::InvalidVersion,
                                            "PFCP Version must be 1",
                                            0U,
                                            message_type);
        return result;
    }
    if (header.spare_bits != 0U) {
        result.diagnostic = make_diagnostic(DiagnosticCode::InvalidReservedBits,
                                            "Header spare bits must be zero",
                                            0U,
                                            message_type);
        return result;
    }

    if (header.s) {
        if (message_length < 12U) {
            result.diagnostic = make_diagnostic(DiagnosticCode::HeaderFieldTruncated,
                                                "Session header lacks SEID/sequence/trailer",
                                                4U,
                                                message_type);
            return result;
        }
        header.seid = read_be64(bytes + 4);
        header.sequence_number = read_be24(bytes + 12);
        header.priority_byte = bytes[15];
        header.message_priority = static_cast<uint8_t>((bytes[15] >> 4) & 0x0FU);
        header.header_size = 16U;
        header.payload_offset = 16U;
        header.sequence_offset = 12U;
        if (!header.mp && header.priority_byte != 0U) {
            result.diagnostic = make_diagnostic(DiagnosticCode::InvalidReservedBits,
                                                "Session header reserved/priority byte must be zero without MP",
                                                15U,
                                                message_type);
            return result;
        }
        if (header.mp && (header.priority_byte & 0x0FU) != 0U) {
            result.diagnostic = make_diagnostic(DiagnosticCode::InvalidReservedBits,
                                                "Message Priority low spare nibble must be zero",
                                                15U,
                                                message_type);
            return result;
        }
    } else {
        if (message_length < 4U) {
            result.diagnostic = make_diagnostic(DiagnosticCode::HeaderFieldTruncated,
                                                "Node header lacks sequence and spare",
                                                4U,
                                                message_type);
            return result;
        }
        header.sequence_number = read_be24(bytes + 4);
        header.priority_byte = bytes[7];
        header.header_size = 8U;
        header.payload_offset = 8U;
        header.sequence_offset = 4U;
        if (!header.mp && bytes[7] != 0U) {
            result.diagnostic = make_diagnostic(DiagnosticCode::InvalidReservedBits,
                                                "Node header trailing Spare octet must be zero",
                                                7U,
                                                message_type);
            return result;
        }
    }

    result.ok = true;
    result.header = header;
    return result;
}

IeParseResult parse_ies(ByteSpan region, uint32_t max_depth, size_t base_offset) {
    IeParseResult result;
    Diagnostic diagnostic;
    if (max_depth == 0U || max_depth > kHardMaxIeDepth) {
        max_depth = kHardMaxIeDepth;
    }
    if (!parse_ie_region(region, 1U, max_depth, base_offset, result.ies, diagnostic)) {
        result.ok = false;
        result.diagnostic = std::move(diagnostic);
        return result;
    }
    result.ok = true;
    return result;
}

const IeNode* IeNode::find_child(uint16_t ie_type) const {
    for (const IeNode& child : children) {
        if (!child.vendor && child.type == ie_type) {
            return &child;
        }
    }
    return nullptr;
}

std::vector<const IeNode*> IeNode::find_children(uint16_t ie_type) const {
    std::vector<const IeNode*> matches;
    for (const IeNode& child : children) {
        if (!child.vendor && child.type == ie_type) {
            matches.push_back(&child);
        }
    }
    return matches;
}

bool parse_ipv4(const std::string& text, IpAddress& address) {
    std::vector<std::string> parts;
    size_t start = 0;
    for (size_t index = 0; index <= text.size(); ++index) {
        if (index == text.size() || text[index] == '.') {
            parts.push_back(text.substr(start, index - start));
            start = index + 1;
            if (index == text.size()) {
                break;
            }
        }
    }
    if (parts.size() != 4U) {
        return false;
    }

    IpAddress parsed;
    parsed.is_ipv6 = false;
    for (size_t index = 0; index < 4U; ++index) {
        unsigned value = 0;
        const std::string& part = parts[index];
        if (part.empty() || part.size() > 3U) {
            return false;
        }
        for (char character : part) {
            if (character < '0' || character > '9') {
                return false;
            }
            value = value * 10U + static_cast<unsigned>(character - '0');
            if (value > 255U) {
                return false;
            }
        }
        parsed.bytes[index] = static_cast<uint8_t>(value);
    }
    address = parsed;
    return true;
}

bool parse_ipv6(const std::string& text, IpAddress& address) {
    std::vector<uint16_t> groups;
    const size_t double_colon = text.find("::");
    if (double_colon != std::string::npos) {
        const std::string left_text = text.substr(0, double_colon);
        const std::string right_text = text.substr(double_colon + 2U);
        std::vector<std::string> left = left_text.empty()
                                             ? std::vector<std::string>{}
                                             : split_colon(left_text);
        std::vector<std::string> right = right_text.empty()
                                             ? std::vector<std::string>{}
                                             : split_colon(right_text);
        if (left.size() + right.size() > 8U) {
            return false;
        }
        for (const std::string& group : left) {
            uint16_t value = 0;
            if (!parse_hex_group(group, value)) {
                return false;
            }
            groups.push_back(value);
        }
        const size_t missing = 8U - left.size() - right.size();
        groups.insert(groups.end(), missing, static_cast<uint16_t>(0));
        for (const std::string& group : right) {
            uint16_t value = 0;
            if (!parse_hex_group(group, value)) {
                return false;
            }
            groups.push_back(value);
        }
    } else {
        std::vector<std::string> parts = split_colon(text);
        if (parts.size() != 8U) {
            return false;
        }
        for (const std::string& part : parts) {
            uint16_t value = 0;
            if (!parse_hex_group(part, value)) {
                return false;
            }
            groups.push_back(value);
        }
    }
    if (groups.size() != 8U) {
        return false;
    }

    IpAddress parsed;
    parsed.is_ipv6 = true;
    for (size_t index = 0; index < 8U; ++index) {
        parsed.bytes[index * 2U] = static_cast<uint8_t>(groups[index] >> 8);
        parsed.bytes[index * 2U + 1U] = static_cast<uint8_t>(groups[index] & 0x00FFU);
    }
    address = parsed;
    return true;
}

bool parse_ip(const std::string& text, IpAddress& address) {
    if (parse_ipv4(text, address)) {
        return true;
    }
    return parse_ipv6(text, address);
}

bool parse_cidr(const std::string& text, Cidr& cidr) {
    const size_t slash = text.find('/');
    if (slash == std::string::npos || slash == 0U || slash + 1U >= text.size()) {
        return false;
    }
    const std::string address_text = text.substr(0, slash);
    const std::string prefix_text = text.substr(slash + 1U);
    IpAddress address;
    if (!parse_ip(address_text, address)) {
        return false;
    }
    unsigned prefix = 0;
    if (!parse_decimal_prefix(prefix_text, prefix)) {
        return false;
    }
    const unsigned maximum = address.is_ipv6 ? 128U : 32U;
    if (prefix > maximum) {
        return false;
    }
    cidr.network = address;
    cidr.prefix = static_cast<uint8_t>(prefix);
    return true;
}

bool Cidr::contains(const IpAddress& address) const {
    if (network.is_ipv6 != address.is_ipv6) {
        return false;
    }
    const unsigned maximum = network.is_ipv6 ? 128U : 32U;
    if (prefix > maximum) {
        return false;
    }
    for (unsigned bit = 0; bit < prefix; ++bit) {
        const size_t byte_index = static_cast<size_t>(bit / 8U);
        const uint8_t mask = static_cast<uint8_t>(0x80U >> (bit % 8U));
        if ((network.bytes[byte_index] & mask) != (address.bytes[byte_index] & mask)) {
            return false;
        }
    }
    return true;
}

std::string IpAddress::to_string() const {
    std::ostringstream output;
    if (!is_ipv6) {
        output << static_cast<unsigned>(bytes[0]) << '.'
               << static_cast<unsigned>(bytes[1]) << '.'
               << static_cast<unsigned>(bytes[2]) << '.'
               << static_cast<unsigned>(bytes[3]);
        return output.str();
    }
    for (size_t index = 0; index < 8U; ++index) {
        const uint16_t group = static_cast<uint16_t>(
            (static_cast<uint16_t>(bytes[index * 2U]) << 8) |
            static_cast<uint16_t>(bytes[index * 2U + 1U]));
        if (index != 0U) {
            output << ':';
        }
        output << std::hex << static_cast<unsigned>(group);
    }
    return output.str();
}

const Diagnostic* ValidationReport::first_error() const {
    if (diagnostics.empty()) {
        return nullptr;
    }
    return &diagnostics.front();
}

bool ValidationReport::has_code(DiagnosticCode code) const {
    for (const Diagnostic& diagnostic : diagnostics) {
        if (diagnostic.code == code) {
            return true;
        }
    }
    return false;
}

std::string Diagnostic::to_text() const {
    std::ostringstream output;
    output << '[' << code_name << ']';
    if (!message.empty()) {
        output << ' ' << message;
    }
    if (offset != 0U) {
        output << " at offset " << offset;
    }
    if (ie_type != 0U) {
        output << " IE type " << ie_type;
    }
    if (depth != 0U) {
        output << " depth " << depth;
    }
    if (!node_id.empty()) {
        output << " node=" << node_id;
    }
    if (seid != 0U) {
        output << " seid=0x" << std::hex << seid;
    }
    return output.str();
}

std::string Diagnostic::to_json() const {
    std::string escaped_message;
    append_json_escaped(escaped_message, message);
    std::string escaped_node;
    append_json_escaped(escaped_node, node_id);
    std::ostringstream output;
    output << "{\"code\":\"" << code_name << "\",\"message\":\"";
    output << escaped_message << '"';
    output << ",\"offset\":" << offset;
    output << ",\"depth\":" << depth;
    output << ",\"ie_type\":" << ie_type;
    if (enterprise_id != 0U) {
        output << ",\"enterprise_id\":" << enterprise_id;
    }
    output << ",\"seid\":" << seid;
    output << ",\"node_id\":\"";
    output << escaped_node << "\"}";
    return output.str();
}

std::string ValidationReport::to_text() const {
    std::ostringstream output;
    output << (accepted ? "ACCEPTED" : "REJECTED");
    if (!node_id.empty()) {
        output << " node=" << node_id;
    }
    if (seid != 0U) {
        output << " seid=0x" << std::hex << seid;
    }
    for (const Diagnostic& diagnostic : diagnostics) {
        output << '\n' << diagnostic.to_text();
    }
    return output.str();
}

std::string ValidationReport::to_json() const {
    std::string node;
    append_json_escaped(node, node_id);
    std::string tenant;
    append_json_escaped(tenant, tenant_id);
    std::ostringstream output;
    output << "{\"accepted\":" << (accepted ? "true" : "false");
    output << ",\"seid\":" << seid;
    output << ",\"node_id\":\"" << node << '"';
    output << ",\"tenant_id\":\"" << tenant << '"';
    output << ",\"diagnostics\":[";
    for (size_t index = 0; index < diagnostics.size(); ++index) {
        if (index != 0U) {
            output << ',';
        }
        output << diagnostics[index].to_json();
    }
    output << "]}";
    return output.str();
}

struct PfcpGuard::Impl {
    Policy policy;
    std::vector<Cidr> allowed_networks;
    std::vector<Cidr> denied_networks;
    std::string policy_error;
    std::map<std::string, AssociationState> associations;
    std::map<uint64_t, SessionState> sessions;
    std::map<std::string, SequenceGuard> sequences;
    std::map<std::string, std::string> tenants;

    explicit Impl(Policy configured_policy) : policy(std::move(configured_policy)) {
        if (policy.max_ie_depth == 0U) {
            policy.max_ie_depth = 1U;
        }
        if (policy.max_ie_depth > kHardMaxIeDepth) {
            policy.max_ie_depth = kHardMaxIeDepth;
        }
        for (const std::string& text : policy.allowed_destination_cidrs) {
            Cidr cidr;
            if (!parse_cidr(text, cidr)) {
                policy_error += "Invalid allowed CIDR: " + text + "; ";
            } else {
                allowed_networks.push_back(cidr);
            }
        }
        for (const std::string& text : policy.denied_destination_cidrs) {
            Cidr cidr;
            if (!parse_cidr(text, cidr)) {
                policy_error += "Invalid denied CIDR: " + text + "; ";
            } else {
                denied_networks.push_back(cidr);
            }
        }
    }

    bool interface_allowed(uint8_t interface_value) const {
        return std::find(policy.allowed_destination_interfaces.begin(),
                         policy.allowed_destination_interfaces.end(),
                         interface_value) != policy.allowed_destination_interfaces.end();
    }

    bool network_allowed(const IpAddress& address) const {
        return std::any_of(allowed_networks.begin(), allowed_networks.end(),
                           [&address](const Cidr& cidr) { return cidr.contains(address); });
    }

    bool network_denied(const IpAddress& address) const {
        return std::any_of(denied_networks.begin(), denied_networks.end(),
                           [&address](const Cidr& cidr) { return cidr.contains(address); });
    }

    void collect_pdr(const IeNode& group,
                      std::vector<PdrCandidate>& output,
                      ValidationReport& report) {
        PdrCandidate candidate;
        candidate.ie = &group;
        uint16_t pdr_id = 0;
        if (read_exact_u16_child(group, kIePdrId, pdr_id)) {
            candidate.pdr_id = pdr_id;
            candidate.has_pdr_id = true;
        } else {
            report_error(report, make_diagnostic(DiagnosticCode::MissingPdrId,
                                                 "PDR lacks a valid 16-bit PDR ID",
                                                 group.header_offset,
                                                 group.type,
                                                 group.depth));
        }

        uint32_t far_id = 0;
        if (read_exact_u32_child(group, kIeFarId, far_id)) {
            candidate.far_id = far_id;
            candidate.has_far_id = true;
        }
        output.push_back(candidate);
    }

    void collect_remove_pdr(const IeNode& group,
                           std::vector<PdrCandidate>& output,
                           ValidationReport& report) {
        PdrCandidate candidate;
        candidate.ie = &group;
        uint16_t pdr_id = 0;
        if (read_exact_u16_child(group, kIePdrId, pdr_id)) {
            candidate.pdr_id = pdr_id;
            candidate.has_pdr_id = true;
        } else {
            report_error(report, make_diagnostic(DiagnosticCode::MissingPdrId,
                                                 "Remove PDR lacks a valid PDR ID",
                                                 group.header_offset,
                                                 group.type,
                                                 group.depth));
        }
        output.push_back(candidate);
    }

    void collect_far(const IeNode& group,
                      std::vector<FarCandidate>& output,
                      ValidationReport& report) {
        FarCandidate candidate;
        candidate.ie = &group;
        uint32_t far_id = 0;
        if (read_exact_u32_child(group, kIeFarId, far_id)) {
            candidate.far_id = far_id;
            candidate.has_far_id = true;
            candidate.rule.far_id = far_id;
            candidate.rule.has_far_id = true;
        } else {
            report_error(report, make_diagnostic(DiagnosticCode::MissingFarId,
                                                 "FAR lacks a valid 32-bit FAR ID",
                                                 group.header_offset,
                                                 group.type,
                                                 group.depth));
        }

        if (const IeNode* action = group.find_child(kIeApplyAction); action != nullptr) {
            if (action->value.size >= 1U) {
                candidate.rule.apply_action = action->value[0];
                candidate.rule.has_apply_action = true;
            }
        }

        std::vector<const IeNode*> parameter_groups =
            group.find_children(kIeForwardingParameters);
        const std::vector<const IeNode*> update_groups =
            group.find_children(kIeUpdateForwardingParameters);
        parameter_groups.insert(parameter_groups.end(),
                                update_groups.begin(),
                                update_groups.end());

        for (const IeNode* parameters : parameter_groups) {
            if (const IeNode* interface_ie =
                    parameters->find_child(kIeDestinationInterface);
                interface_ie != nullptr) {
                if (interface_ie->value.size >= 1U) {
                    candidate.rule.destination_interface = interface_ie->value[0];
                    candidate.rule.has_destination_interface = true;
                } else {
                    report_error(report,
                                 make_diagnostic(DiagnosticCode::MalformedIeValue,
                                                 "Destination Interface is empty",
                                                 interface_ie->header_offset,
                                                 interface_ie->type,
                                                 interface_ie->depth));
                }
            }

            if (const IeNode* outer_ie =
                    parameters->find_child(kIeOuterHeaderCreation);
                outer_ie != nullptr) {
                if (!parse_outer_destination(*outer_ie, candidate.rule)) {
                    report_error(report,
                                 make_diagnostic(DiagnosticCode::InvalidOuterHeaderEncoding,
                                                 "Outer Header Creation has unsupported or truncated address fields",
                                                 outer_ie->header_offset,
                                                 outer_ie->type,
                                                 outer_ie->depth));
                }
            }
        }

        output.push_back(candidate);
    }

    void collect_batch(const std::vector<IeNode>& ies,
                       SessionBatch& batch,
                       ValidationReport& report) {
        for (const IeNode& ie : ies) {
            if (ie.vendor) {
                continue;
            }
            switch (ie.type) {
                case kIeCreatePdr:
                    collect_pdr(ie, batch.create_pdrs, report);
                    break;
                case kIeUpdatePdr:
                    collect_pdr(ie, batch.update_pdrs, report);
                    break;
                case kIeRemovePdr:
                    collect_remove_pdr(ie, batch.remove_pdrs, report);
                    break;
                case kIeCreateFar:
                    collect_far(ie, batch.create_fars, report);
                    break;
                case kIeUpdateFar:
                    collect_far(ie, batch.update_fars, report);
                    break;
                case kIeRemoveFar: {
                    FarCandidate candidate;
                    candidate.ie = &ie;
                    uint32_t far_id = 0;
                    if (read_exact_u32_child(ie, kIeFarId, far_id)) {
                        candidate.far_id = far_id;
                        candidate.has_far_id = true;
                    } else {
                        report_error(report,
                                     make_diagnostic(DiagnosticCode::MissingFarId,
                                                     "Remove FAR lacks a valid FAR ID",
                                                     ie.header_offset,
                                                     ie.type,
                                                     ie.depth));
                    }
                    batch.remove_fars.push_back(candidate);
                    break;
                }
                default:
                    break;
            }
        }
    }

    void validate_pdr_uniqueness(const std::vector<PdrCandidate>& candidates,
                                 bool create_operation,
                                 const SessionState* existing,
                                 ValidationReport& report) {
        std::map<uint16_t, bool> seen_in_batch;
        for (const PdrCandidate& candidate : candidates) {
            if (!candidate.has_pdr_id) {
                continue;
            }
            if (seen_in_batch[candidate.pdr_id]) {
                report_error(report,
                             make_diagnostic(DiagnosticCode::DuplicatePdrId,
                                             "Duplicate PDR ID in same session batch: " +
                                                 std::to_string(candidate.pdr_id),
                                             candidate.ie->header_offset,
                                             kIeCreatePdr,
                                             candidate.ie->depth));
            }
            seen_in_batch[candidate.pdr_id] = true;

            if (create_operation && existing != nullptr &&
                existing->pdrs.count(candidate.pdr_id) != 0U) {
                report_error(report,
                             make_diagnostic(DiagnosticCode::DuplicatePdrId,
                                             "PDR ID already exists in session: " +
                                                 std::to_string(candidate.pdr_id),
                                             candidate.ie->header_offset,
                                             kIeCreatePdr,
                                             candidate.ie->depth));
            }
            if (!create_operation && existing != nullptr &&
                existing->pdrs.count(candidate.pdr_id) == 0U) {
                report_error(report,
                             make_diagnostic(DiagnosticCode::SessionNotFound,
                                             "Update/Remove references unknown PDR ID: " +
                                                 std::to_string(candidate.pdr_id),
                                             candidate.ie->header_offset,
                                             kIeUpdatePdr,
                                             candidate.ie->depth));
            }
        }
    }

    void validate_far_uniqueness(const std::vector<FarCandidate>& candidates,
                                 bool create_operation,
                                 const SessionState* existing,
                                 ValidationReport& report) {
        std::map<uint32_t, bool> seen_in_batch;
        for (const FarCandidate& candidate : candidates) {
            if (!candidate.has_far_id) {
                continue;
            }
            if (seen_in_batch[candidate.far_id]) {
                report_error(report,
                             make_diagnostic(DiagnosticCode::DuplicateFarId,
                                             "Duplicate FAR ID in same session batch: " +
                                                 std::to_string(candidate.far_id),
                                             candidate.ie->header_offset,
                                             kIeCreateFar,
                                             candidate.ie->depth));
            }
            seen_in_batch[candidate.far_id] = true;

            if (create_operation && existing != nullptr &&
                existing->fars.count(candidate.far_id) != 0U) {
                report_error(report,
                             make_diagnostic(DiagnosticCode::DuplicateFarId,
                                             "FAR ID already exists in session: " +
                                                 std::to_string(candidate.far_id),
                                             candidate.ie->header_offset,
                                             kIeCreateFar,
                                             candidate.ie->depth));
            }
            if (!create_operation && existing != nullptr &&
                existing->fars.count(candidate.far_id) == 0U) {
                report_error(report,
                             make_diagnostic(DiagnosticCode::SessionNotFound,
                                             "Update/Remove references unknown FAR ID: " +
                                                 std::to_string(candidate.far_id),
                                             candidate.ie->header_offset,
                                             kIeUpdateFar,
                                             candidate.ie->depth));
            }
        }
    }

    void validate_references(const SessionBatch& batch,
                              const SessionState* existing,
                              ValidationReport& report) {
        std::set<uint32_t> available_far_ids;
        if (existing != nullptr) {
            for (const auto& entry : existing->fars) {
                available_far_ids.insert(entry.first);
            }
        }
        for (const FarCandidate& candidate : batch.create_fars) {
            if (candidate.has_far_id) {
                available_far_ids.insert(candidate.far_id);
            }
        }

        auto check_pdr = [&](const PdrCandidate& candidate) {
            if (!candidate.has_far_id) {
                return;
            }
            if (available_far_ids.count(candidate.far_id) != 0U) {
                return;
            }
            const IeNode* far_reference = candidate.ie->find_child(kIeFarId);
            report_error(report,
                         make_diagnostic(DiagnosticCode::MissingFarReference,
                                         "PDR " +
                                             (candidate.has_pdr_id
                                                  ? std::to_string(candidate.pdr_id)
                                                  : std::string("?")) +
                                             " references absent FAR ID " +
                                             std::to_string(candidate.far_id),
                                         far_reference != nullptr
                                             ? far_reference->header_offset
                                             : candidate.ie->header_offset,
                                         kIeFarId,
                                         candidate.ie->depth));
        };
        for (const PdrCandidate& candidate : batch.create_pdrs) {
            check_pdr(candidate);
        }
        for (const PdrCandidate& candidate : batch.update_pdrs) {
            check_pdr(candidate);
        }
    }

    void validate_far_targets(const SessionBatch& batch, ValidationReport& report) {
        auto check_far = [&](const FarCandidate& candidate) {
            const FarRule& rule = candidate.rule;
            const IeNode* parameters = candidate.ie->find_child(kIeForwardingParameters);
            if (parameters == nullptr) {
                parameters = candidate.ie->find_child(kIeUpdateForwardingParameters);
            }
            const IeNode* interface_ie =
                parameters != nullptr ? parameters->find_child(kIeDestinationInterface)
                                      : nullptr;
            const IeNode* outer_ie =
                parameters != nullptr ? parameters->find_child(kIeOuterHeaderCreation)
                                      : nullptr;

            if (rule.has_destination_interface &&
                !interface_allowed(rule.destination_interface)) {
                std::ostringstream message;
                message << "Destination Interface "
                        << static_cast<unsigned>(rule.destination_interface)
                        << " is not in the allowed interface whitelist";
                report_error(report,
                             make_diagnostic(DiagnosticCode::InvalidDestinationInterface,
                                             message.str(),
                                             interface_ie != nullptr
                                                 ? interface_ie->header_offset
                                                 : candidate.ie->header_offset,
                                             kIeDestinationInterface,
                                             interface_ie != nullptr
                                                 ? interface_ie->depth
                                                 : candidate.ie->depth));
            }

            if (rule.has_outer_destination) {
                if (network_denied(rule.outer_destination)) {
                    report_error(report,
                                 make_diagnostic(DiagnosticCode::DestinationNetworkDenied,
                                                 "Outer header destination " +
                                                     rule.outer_destination.to_string() +
                                                     " matches an explicitly denied network",
                                                 outer_ie != nullptr
                                                     ? outer_ie->header_offset
                                                     : candidate.ie->header_offset,
                                                 kIeOuterHeaderCreation,
                                                 outer_ie != nullptr ? outer_ie->depth
                                                                     : candidate.ie->depth));
                } else if (!network_allowed(rule.outer_destination)) {
                    report_error(report,
                                 make_diagnostic(DiagnosticCode::DestinationNetworkDenied,
                                                 "Outer header destination " +
                                                     rule.outer_destination.to_string() +
                                                     " is outside the allowed destination CIDR whitelist",
                                                 outer_ie != nullptr
                                                     ? outer_ie->header_offset
                                                     : candidate.ie->header_offset,
                                                 kIeOuterHeaderCreation,
                                                 outer_ie != nullptr ? outer_ie->depth
                                                                     : candidate.ie->depth));
                }
            }
        };
        for (const FarCandidate& candidate : batch.create_fars) {
            check_far(candidate);
        }
        for (const FarCandidate& candidate : batch.update_fars) {
            check_far(candidate);
        }
    }

    void validate_batch(const SessionBatch& batch,
                        const SessionState* existing,
                        ValidationReport& report) {
        validate_pdr_uniqueness(batch.create_pdrs, true, existing, report);
        validate_pdr_uniqueness(batch.update_pdrs, false, existing, report);
        validate_pdr_uniqueness(batch.remove_pdrs, false, existing, report);
        validate_far_uniqueness(batch.create_fars, true, existing, report);
        validate_far_uniqueness(batch.update_fars, false, existing, report);
        validate_far_uniqueness(batch.remove_fars, false, existing, report);
        validate_references(batch, existing, report);
        validate_far_targets(batch, report);
    }

    void accept_sequence(SequenceGuard* guard, uint32_t sequence) {
        if (guard != nullptr) {
            guard->accept(sequence);
        }
    }

    void handle_establish(ValidationReport& report,
                           const PfcpHeader& header,
                           const std::string& node_id,
                           SequenceGuard* sequence_guard) {
        if (policy.require_association && associations.count(node_id) == 0U) {
            report_error(report, make_diagnostic(DiagnosticCode::AssociationNotFound,
                                                 "Session message from unassociated Node ID",
                                                 0U,
                                                 header.message_type));
        }
        if (header.seid == 0U) {
            report_error(report, make_diagnostic(DiagnosticCode::InvalidSeid,
                                                 "Session SEID must be nonzero",
                                                 header.sequence_offset - 8U,
                                                 header.message_type));
        }

        const auto existing = sessions.find(header.seid);
        if (existing != sessions.end()) {
            if (existing->second.node_id != node_id) {
                report_error(report,
                             make_diagnostic(DiagnosticCode::CrossTenantSeidAccess,
                                              "Node " + node_id +
                                                  " attempted to establish existing SEID owned by " +
                                                  existing->second.node_id,
                                              header.payload_offset,
                                              header.message_type));
            } else if (policy.enforce_tenant_binding) {
                report_error(report,
                             make_diagnostic(DiagnosticCode::SessionAlreadyExists,
                                             "SEID is already bound to this Node ID",
                                             header.payload_offset,
                                             header.message_type));
            }
        }

        SessionBatch batch;
        collect_batch(report.ies, batch, report);
        validate_batch(batch, nullptr, report);

        if (!report.diagnostics.empty()) {
            return;
        }

        SessionState session;
        session.seid = header.seid;
        session.node_id = node_id;
        const auto tenant = tenants.find(node_id);
        session.tenant_id = tenant == tenants.end() ? node_id : tenant->second;
        for (const PdrCandidate& candidate : batch.create_pdrs) {
            if (candidate.has_pdr_id) {
                session.pdrs[candidate.pdr_id] =
                    PdrRule{candidate.pdr_id, true, candidate.far_id, candidate.has_far_id};
            }
        }
        for (const FarCandidate& candidate : batch.create_fars) {
            if (candidate.has_far_id) {
                session.fars[candidate.far_id] = candidate.rule;
            }
        }
        sessions.emplace(header.seid, std::move(session));
        accept_sequence(sequence_guard, header.sequence_number);
        report.accepted = true;
        report.tenant_id = sessions.at(header.seid).tenant_id;
        report.rules.pdrs = sessions.at(header.seid).pdrs;
        report.rules.fars = sessions.at(header.seid).fars;
    }

    void handle_modification(ValidationReport& report,
                             const PfcpHeader& header,
                             const std::string& node_id,
                             SequenceGuard* sequence_guard) {
        const auto session_it = sessions.find(header.seid);
        if (session_it == sessions.end()) {
            report_error(report, make_diagnostic(DiagnosticCode::SessionNotFound,
                                                 "Modification targets unknown SEID",
                                                 header.payload_offset,
                                                 header.message_type));
        } else if (policy.enforce_tenant_binding && session_it->second.node_id != node_id) {
            report_error(report,
                         make_diagnostic(DiagnosticCode::CrossTenantSeidAccess,
                                          "Node " + node_id +
                                              " attempted to modify SEID owned by " +
                                              session_it->second.node_id,
                                          header.payload_offset,
                                          header.message_type));
        }

        SessionBatch batch;
        collect_batch(report.ies, batch, report);
        validate_batch(batch,
                       session_it == sessions.end() ? nullptr : &session_it->second,
                       report);

        if (!report.diagnostics.empty() || session_it == sessions.end()) {
            return;
        }

        SessionState& session = session_it->second;
        for (const PdrCandidate& candidate : batch.remove_pdrs) {
            if (candidate.has_pdr_id) {
                session.pdrs.erase(candidate.pdr_id);
            }
        }
        for (const FarCandidate& candidate : batch.remove_fars) {
            if (candidate.has_far_id) {
                session.fars.erase(candidate.far_id);
            }
        }
        for (const PdrCandidate& candidate : batch.update_pdrs) {
            if (candidate.has_pdr_id) {
                session.pdrs[candidate.pdr_id] =
                    PdrRule{candidate.pdr_id, true, candidate.far_id, candidate.has_far_id};
            }
        }
        for (const PdrCandidate& candidate : batch.create_pdrs) {
            if (candidate.has_pdr_id) {
                session.pdrs[candidate.pdr_id] =
                    PdrRule{candidate.pdr_id, true, candidate.far_id, candidate.has_far_id};
            }
        }
        for (const FarCandidate& candidate : batch.update_fars) {
            if (candidate.has_far_id) {
                session.fars[candidate.far_id] = candidate.rule;
            }
        }
        for (const FarCandidate& candidate : batch.create_fars) {
            if (candidate.has_far_id) {
                session.fars[candidate.far_id] = candidate.rule;
            }
        }

        accept_sequence(sequence_guard, header.sequence_number);
        report.accepted = true;
        report.tenant_id = session.tenant_id;
        report.rules.pdrs = session.pdrs;
        report.rules.fars = session.fars;
    }

    void handle_deletion(ValidationReport& report,
                         const PfcpHeader& header,
                         const std::string& node_id,
                         SequenceGuard* sequence_guard) {
        const auto session_it = sessions.find(header.seid);
        if (session_it == sessions.end()) {
            report_error(report, make_diagnostic(DiagnosticCode::SessionNotFound,
                                                 "Deletion targets unknown SEID",
                                                 header.payload_offset,
                                                 header.message_type));
        } else if (policy.enforce_tenant_binding && session_it->second.node_id != node_id) {
            report_error(report,
                         make_diagnostic(DiagnosticCode::CrossTenantSeidAccess,
                                          "Node " + node_id +
                                              " attempted to delete SEID owned by " +
                                              session_it->second.node_id,
                                          header.payload_offset,
                                          header.message_type));
        }

        if (!report.diagnostics.empty()) {
            return;
        }
        sessions.erase(session_it);
        accept_sequence(sequence_guard, header.sequence_number);
        report.accepted = true;
    }

    ValidationReport inspect(ByteSpan packet, const std::string& peer_node_id) {
        ValidationReport report;
        if (!policy_error.empty()) {
            report_error(report, make_diagnostic(DiagnosticCode::InvalidPolicy, policy_error));
            return report;
        }
        if (packet.size > policy.max_packet_bytes) {
            report_error(report,
                         make_diagnostic(DiagnosticCode::LengthOverflow,
                                          "Packet exceeds configured maximum size",
                                          0U));
            return report;
        }

        HeaderDecodeResult header_result = decode_header(packet);
        if (!header_result.ok) {
            report.diagnostics.push_back(std::move(header_result.diagnostic));
            return report;
        }
        report.header = header_result.header;
        const PfcpHeader& header = report.header;
        report.seid = header.seid;

        bool header_class_failure = false;
        if (header.message_class == MessageClass::Node && header.s) {
            report_error(report,
                         make_diagnostic(DiagnosticCode::SFlagMismatch,
                                         "Node-related message type requires S=0 and an 8-byte header",
                                         0U,
                                         header.message_type));
            header_class_failure = true;
        }
        if (header.message_class == MessageClass::Session && !header.s) {
            report_error(report,
                         make_diagnostic(DiagnosticCode::SFlagMismatch,
                                         "Session-related message type requires S=1 and a 16-byte header",
                                         0U,
                                         header.message_type));
            header_class_failure = true;
        }
        if (header.message_class == MessageClass::Unknown) {
            report_error(report,
                         make_diagnostic(DiagnosticCode::UnknownMessageType,
                                         "Unsupported PFCP message type",
                                         1U,
                                         header.message_type));
            header_class_failure = true;
        }
        if (header_class_failure) {
            return report;
        }

        const ByteSpan ie_region =
            packet.subspan(header.payload_offset, packet.size - header.payload_offset);
        IeParseResult ie_result = parse_ies(ie_region,
                                             policy.max_ie_depth,
                                             header.payload_offset);
        if (!ie_result.ok) {
            report.diagnostics.push_back(std::move(ie_result.diagnostic));
            return report;
        }
        report.ies = std::move(ie_result.ies);

        std::string packet_node_id;
        if (const IeNode* node_ie = find_top_ie(report.ies, kIeNodeId);
            node_ie != nullptr) {
            Diagnostic node_diagnostic;
            if (!parse_node_identity(*node_ie, packet_node_id, node_diagnostic)) {
                report_error(report, std::move(node_diagnostic));
            }
            if (!peer_node_id.empty() && !packet_node_id.empty() &&
                peer_node_id != packet_node_id) {
                report_error(report,
                             make_diagnostic(DiagnosticCode::NodeIdentityMismatch,
                                             "Transport/association Node ID does not match IE Node ID",
                                             node_ie->header_offset,
                                             kIeNodeId,
                                             node_ie->depth));
            }
        }

        const std::string node_id = packet_node_id.empty() ? peer_node_id : packet_node_id;
        report.node_id = node_id;
        if (node_id.empty()) {
            report_error(report, make_diagnostic(DiagnosticCode::MissingNodeId,
                                                 "No Node ID IE or authenticated peer Node ID",
                                                 0U,
                                                 header.message_type));
        }

        bool has_recovery = false;
        uint32_t recovery_time_stamp = 0;
        if (const IeNode* recovery_ie = find_top_ie(report.ies, kIeRecoveryTimeStamp);
            recovery_ie != nullptr) {
            if (recovery_ie->value.size >= 4U) {
                recovery_time_stamp = read_be32(recovery_ie->value.data);
                has_recovery = true;
            } else {
                report_error(report,
                             make_diagnostic(DiagnosticCode::MalformedIeValue,
                                             "Recovery Time Stamp must be 4 octets",
                                             recovery_ie->header_offset,
                                             kIeRecoveryTimeStamp,
                                             recovery_ie->depth));
            }
        }

        SequenceGuard* sequence_guard = nullptr;
        if (policy.enforce_sequence && !node_id.empty()) {
            auto sequence_it = sequences.emplace(node_id, SequenceGuard{});
            sequence_guard = &sequence_it.first->second;
            const SequenceVerdict verdict =
                sequence_guard->check(header.sequence_number, policy.max_sequence_step);
            if (verdict == SequenceVerdict::Replay) {
                report_error(report,
                             make_diagnostic(DiagnosticCode::SequenceReplay,
                                             "Replayed or duplicate 24-bit Sequence Number: " +
                                                 std::to_string(header.sequence_number),
                                             header.sequence_offset,
                                             header.message_type));
            } else if (verdict == SequenceVerdict::Regression) {
                report_error(report,
                             make_diagnostic(DiagnosticCode::SequenceRegression,
                                             "24-bit Sequence Number moved backward outside a wrap: " +
                                                 std::to_string(header.sequence_number),
                                             header.sequence_offset,
                                             header.message_type));
            }
        }

        const auto association_it = associations.find(node_id);
        const bool associated = association_it != associations.end();

        switch (header.message_type) {
            case kMessageAssociationSetupRequest: {
                if (!has_recovery) {
                    report_error(report,
                                 make_diagnostic(DiagnosticCode::MissingRecoveryTimeStamp,
                                                 "Association Setup requires Recovery Time Stamp",
                                                 0U,
                                                 header.message_type));
                }
                if (associated && has_recovery &&
                    recovery_time_stamp < association_it->second.recovery_time_stamp) {
                    report_error(report,
                                 make_diagnostic(DiagnosticCode::RecoveryTimeStampRollback,
                                                 "Recovery Time Stamp moved backward for Node ID " + node_id,
                                                 0U,
                                                 header.message_type));
                }
                if (report.diagnostics.empty()) {
                    if (!associated) {
                        associations.emplace(node_id,
                                            AssociationState{node_id, recovery_time_stamp});
                    } else if (recovery_time_stamp >
                               association_it->second.recovery_time_stamp) {
                        association_it->second.recovery_time_stamp = recovery_time_stamp;
                        sequences[node_id].reset();
                    }
                    accept_sequence(sequence_guard, header.sequence_number);
                    report.accepted = true;
                    report.tenant_id = node_id;
                }
                break;
            }

            case kMessageAssociationReleaseRequest: {
                if (policy.require_association && !associated) {
                    report_error(report, make_diagnostic(DiagnosticCode::AssociationNotFound,
                                                         "Association Release for unknown Node ID",
                                                         0U,
                                                         header.message_type));
                }
                if (report.diagnostics.empty()) {
                    accept_sequence(sequence_guard, header.sequence_number);
                    associations.erase(node_id);
                    for (auto session_it = sessions.begin(); session_it != sessions.end();) {
                        if (session_it->second.node_id == node_id) {
                            session_it = sessions.erase(session_it);
                        } else {
                            ++session_it;
                        }
                    }
                    sequences.erase(node_id);
                    report.accepted = true;
                }
                break;
            }

            case kMessageHeartbeatRequest:
            case kMessageHeartbeatResponse: {
                if (policy.require_association && !associated) {
                    report_error(report, make_diagnostic(DiagnosticCode::AssociationNotFound,
                                                         "Heartbeat from unassociated Node ID",
                                                         header.sequence_offset,
                                                         header.message_type));
                }
                if (associated && has_recovery &&
                    recovery_time_stamp < association_it->second.recovery_time_stamp) {
                    report_error(report,
                                 make_diagnostic(DiagnosticCode::RecoveryTimeStampRollback,
                                                 "Heartbeat Recovery Time Stamp moved backward",
                                                 0U,
                                                 header.message_type));
                }
                if (report.diagnostics.empty()) {
                    accept_sequence(sequence_guard, header.sequence_number);
                    report.accepted = true;
                }
                break;
            }

            case kMessageSessionEstablishmentRequest:
                handle_establish(report, header, node_id, sequence_guard);
                break;

            case kMessageSessionModificationRequest:
                handle_modification(report, header, node_id, sequence_guard);
                break;

            case kMessageSessionDeletionRequest:
                handle_deletion(report, header, node_id, sequence_guard);
                break;

            default: {
                SessionBatch batch;
                collect_batch(report.ies, batch, report);
                validate_batch(batch, nullptr, report);
                if (report.diagnostics.empty()) {
                    accept_sequence(sequence_guard, header.sequence_number);
                    report.accepted = true;
                }
                break;
            }
        }

        return report;
    }

    bool establish_association(const std::string& node_id,
                               uint32_t recovery_time_stamp,
                               Diagnostic* error) {
        if (node_id.empty()) {
            Diagnostic diagnostic = make_diagnostic(DiagnosticCode::MissingNodeId,
                                                     "Association Node ID must not be empty");
            if (error != nullptr) {
                *error = std::move(diagnostic);
            }
            return false;
        }
        const auto existing = associations.find(node_id);
        if (existing != associations.end() &&
            recovery_time_stamp < existing->second.recovery_time_stamp) {
            Diagnostic diagnostic = make_diagnostic(
                DiagnosticCode::RecoveryTimeStampRollback,
                "Recovery Time Stamp moved backward for Node ID " + node_id);
            if (error != nullptr) {
                *error = std::move(diagnostic);
            }
            return false;
        }
        if (existing == associations.end()) {
            associations.emplace(node_id,
                                AssociationState{node_id, recovery_time_stamp});
        } else if (recovery_time_stamp > existing->second.recovery_time_stamp) {
            existing->second.recovery_time_stamp = recovery_time_stamp;
            sequences[node_id].reset();
        }
        return true;
    }

    bool release_association(const std::string& node_id) {
        associations.erase(node_id);
        sequences.erase(node_id);
        for (auto session_it = sessions.begin(); session_it != sessions.end();) {
            if (session_it->second.node_id == node_id) {
                session_it = sessions.erase(session_it);
            } else {
                ++session_it;
            }
        }
        return true;
    }

    GuardSnapshot snapshot() const {
        GuardSnapshot result;
        result.associations.reserve(associations.size());
        for (const auto& entry : associations) {
            result.associations.push_back(
                AssociationInfo{entry.second.node_id, entry.second.recovery_time_stamp});
        }
        result.sessions.reserve(sessions.size());
        for (const auto& entry : sessions) {
            const SessionState& session = entry.second;
            result.sessions.push_back(SessionInfo{session.seid,
                                                  session.node_id,
                                                  session.tenant_id,
                                                  session.pdrs.size(),
                                                  session.fars.size()});
        }
        return result;
    }

    void reset_state() {
        associations.clear();
        sessions.clear();
        sequences.clear();
        tenants.clear();
    }
};

PfcpGuard::PfcpGuard(Policy policy)
    : impl_(std::make_unique<Impl>(std::move(policy))) {}

PfcpGuard::~PfcpGuard() = default;
PfcpGuard::PfcpGuard(PfcpGuard&&) noexcept = default;
PfcpGuard& PfcpGuard::operator=(PfcpGuard&&) noexcept = default;

void PfcpGuard::set_tenant(const std::string& node_id, const std::string& tenant_id) {
    impl_->tenants[node_id] = tenant_id;
}

bool PfcpGuard::establish_association(const std::string& node_id,
                                      uint32_t recovery_time_stamp,
                                      Diagnostic* error) {
    return impl_->establish_association(node_id, recovery_time_stamp, error);
}

bool PfcpGuard::release_association(const std::string& node_id) {
    return impl_->release_association(node_id);
}

void PfcpGuard::reset() {
    impl_->reset_state();
}

ValidationReport PfcpGuard::inspect_span(ByteSpan packet,
                                         const std::string& peer_node_id) {
    return impl_->inspect(packet, peer_node_id);
}

ValidationReport PfcpGuard::inspect(const uint8_t* data,
                                   size_t size,
                                   const std::string& peer_node_id) {
    return impl_->inspect(ByteSpan{data, size}, peer_node_id);
}

ValidationReport PfcpGuard::inspect(const std::vector<uint8_t>& packet,
                                    const std::string& peer_node_id) {
    return impl_->inspect(ByteSpan{packet.data(), packet.size()}, peer_node_id);
}

GuardSnapshot PfcpGuard::snapshot() const {
    return impl_->snapshot();
}

const Policy& PfcpGuard::policy() const {
    return impl_->policy;
}

}  // namespace pfcp_verify
