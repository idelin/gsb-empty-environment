#include "gsb/rpc_audit.hpp"

#include <cstdio>
#include <cstring>
#include <utility>

namespace gsb::rpc {

const Uuid NDR32_SYNTAX = Uuid::parse("8a885d04-1ceb-11c9-9fe8-08002b104860");
const Uuid NDR64_SYNTAX = Uuid::parse("71710533-beba-4937-8319-b5dbef9ccc36");

namespace {

int hex_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool parse_hex_pair(const char* s, std::uint8_t& out) {
    int hi = hex_value(s[0]);
    int lo = hex_value(s[1]);
    if (hi < 0 || lo < 0) return false;
    out = static_cast<std::uint8_t>((hi << 4) | lo);
    return true;
}

}  // namespace

Uuid Uuid::parse(const char* canonical) {
    return parse(std::string(canonical ? canonical : ""));
}

Uuid Uuid::parse(const std::string& input) {
    Uuid result;
    std::string s = input;
    if (!s.empty() && s.front() == '{') s.erase(s.begin());
    if (!s.empty() && s.back() == '}') s.pop_back();

    // Canonical form: 8-4-4-4-12 hex digits (36 chars).  On the wire the
    // first three fields are little-endian (Data1 u32, Data2/Data3 u16) and
    // the final 8 bytes are plain big-endian bytes; callers normally build
    // Uuid from wire bytes directly, but parsing canonical text yields the
    // same wire ordering used by NDR.
    const std::size_t dash_positions[] = {8, 13, 18, 23};
    if (s.size() != 36) return result;
    for (std::size_t p : dash_positions) {
        if (s[p] != '-') return Uuid{};
    }

    std::uint8_t raw[16];
    std::size_t ri = 0;
    // Data1: 8 hex chars -> 4 wire bytes, reversed.
    std::uint8_t data1[4];
    for (int i = 0; i < 4; ++i) {
        if (!parse_hex_pair(s.data() + i * 2, data1[i])) return Uuid{};
    }
    raw[ri++] = data1[3];
    raw[ri++] = data1[2];
    raw[ri++] = data1[1];
    raw[ri++] = data1[0];
    // Data2: 4 hex -> 2 wire bytes reversed.
    std::uint8_t data2[2];
    for (int i = 0; i < 2; ++i) {
        if (!parse_hex_pair(s.data() + 9 + i * 2, data2[i])) return Uuid{};
    }
    raw[ri++] = data2[1];
    raw[ri++] = data2[0];
    // Data3: 4 hex -> 2 wire bytes reversed.
    std::uint8_t data3[2];
    for (int i = 0; i < 2; ++i) {
        if (!parse_hex_pair(s.data() + 14 + i * 2, data3[i])) return Uuid{};
    }
    raw[ri++] = data3[1];
    raw[ri++] = data3[0];
    // Data4 is the final 8 bytes of the UUID and spans the last two textual
    // groups: the 4-hex group at offset 19 ("89ab", 2 bytes) followed by the
    // 12-hex group at offset 24 ("cdef01234567", 6 bytes); the dash at
    // offset 23 is skipped.
    for (int i = 0; i < 2; ++i) {
        if (!parse_hex_pair(s.data() + 19 + i * 2, raw[ri++])) return Uuid{};
    }
    for (int i = 0; i < 6; ++i) {
        if (!parse_hex_pair(s.data() + 24 + i * 2, raw[ri++])) return Uuid{};
    }
    std::memcpy(result.bytes.data(), raw, 16);
    return result;
}

std::string Uuid::to_string() const {
    // Invert the wire ordering back to canonical text.
    char buf[64];
    std::snprintf(buf, sizeof(buf),
                  "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-"
                  "%02x%02x%02x%02x%02x%02x",
                  bytes[3], bytes[2], bytes[1], bytes[0],
                  bytes[5], bytes[4],
                  bytes[7], bytes[6],
                  bytes[8], bytes[9],
                  bytes[10], bytes[11], bytes[12], bytes[13], bytes[14], bytes[15]);
    return std::string(buf);
}

bool Uuid::is_nil() const {
    for (std::uint8_t b : bytes) {
        if (b != 0) return false;
    }
    return true;
}

std::size_t UuidHash::operator()(const Uuid& u) const noexcept {
    std::size_t h = 1469598103934665603ull;
    for (std::uint8_t b : u.bytes) {
        h ^= static_cast<std::size_t>(b);
        h *= 1099511628211ull;
    }
    return h;
}

bool syntax_from_uuid(const Uuid& syntax_uuid, NdrSyntax& out) {
    if (syntax_uuid == NDR32_SYNTAX) {
        out = NdrSyntax::Ndr32;
        return true;
    }
    if (syntax_uuid == NDR64_SYNTAX) {
        out = NdrSyntax::Ndr64;
        return true;
    }
    return false;
}

const char* ndr_syntax_name(NdrSyntax syntax) {
    return syntax == NdrSyntax::Ndr64 ? "NDR64" : "NDR32";
}

PduType pdu_type_from_byte(std::uint8_t value) {
    switch (value) {
        case 0: return PduType::Request;
        case 2: return PduType::Response;
        case 3: return PduType::Fault;
        case 11: return PduType::Bind;
        case 12: return PduType::BindAck;
        case 14: return PduType::AlterContext;
        default: return PduType::Unknown;
    }
}

const char* pdu_type_name(PduType type) {
    switch (type) {
        case PduType::Request: return "Request";
        case PduType::Response: return "Response";
        case PduType::Fault: return "Fault";
        case PduType::Bind: return "Bind";
        case PduType::BindAck: return "Bind_Ack";
        case PduType::AlterContext: return "Alter_Context";
        case PduType::Unknown: return "Unknown";
    }
    return "Unknown";
}

const char* pdu_type_name(std::uint8_t raw) {
    return pdu_type_name(pdu_type_from_byte(raw));
}

const char* auth_level_name(std::uint8_t level) {
    switch (level) {
        case 0: return "DEFAULT";
        case 1: return "NONE";
        case 2: return "CONNECT";
        case 3: return "CALL";
        case 4: return "PKT";
        case 5: return "PKT_INTEGRITY";
        case 6: return "PKT_PRIVACY";
        default: return "UNKNOWN";
    }
}

const char* severity_name(Severity severity) {
    switch (severity) {
        case Severity::Info: return "INFO";
        case Severity::Warning: return "WARNING";
        case Severity::Error: return "ERROR";
        case Severity::Critical: return "CRITICAL";
    }
    return "UNKNOWN";
}

const char* alert_code_name(AlertCode code) {
    switch (code) {
        case AlertCode::None: return "NONE";
        case AlertCode::PduTruncated: return "PDU_TRUNCATED";
        case AlertCode::BadRpcVersion: return "BAD_RPC_VERSION";
        case AlertCode::BadRpcMinorVersion: return "BAD_RPC_MINOR_VERSION";
        case AlertCode::UnknownPtype: return "UNKNOWN_PTYPE";
        case AlertCode::PfcReservedFlags: return "PFC_RESERVED_FLAGS";
        case AlertCode::FragLengthUnderflow: return "FRAG_LENGTH_UNDERFLOW";
        case AlertCode::FragLengthExceedsBuffer: return "FRAG_LENGTH_EXCEEDS_BUFFER";
        case AlertCode::AuthLengthInvalid: return "AUTH_LENGTH_INVALID";
        case AlertCode::AuthVerifierTruncated: return "AUTH_VERIFIER_TRUNCATED";
        case AlertCode::AuthLevelUnknown: return "AUTH_LEVEL_UNKNOWN";
        case AlertCode::AuthLevelFragmentMismatch: return "AUTH_LEVEL_FRAGMENT_MISMATCH";
        case AlertCode::PackedDrepMutation: return "PACKED_DREP_MUTATION";
        case AlertCode::DrepReservedBytesNonZero: return "DREP_RESERVED_BYTES_NONZERO";
        case AlertCode::FragmentWithoutFirst: return "FRAGMENT_WITHOUT_FIRST";
        case AlertCode::DuplicateFirstFragment: return "DUPLICATE_FIRST_FRAGMENT";
        case AlertCode::FragmentAfterLast: return "FRAGMENT_AFTER_LAST";
        case AlertCode::CallIdReuse: return "CALL_ID_REUSE";
        case AlertCode::CallIdInterleave: return "CALL_ID_INTERLEAVE";
        case AlertCode::ReassemblyBudgetExceeded: return "REASSEMBLY_BUDGET_EXCEEDED";
        case AlertCode::PduBodyTooShort: return "PDU_BODY_TOO_SHORT";
        case AlertCode::BindContextMalformed: return "BIND_CONTEXT_MALFORMED";
        case AlertCode::UnknownContextId: return "UNKNOWN_CONTEXT_ID";
        case AlertCode::AlterContextSyntaxSwitch: return "ALTER_CONTEXT_SYNTAX_SWITCH";
        case AlertCode::AuthDowngrade: return "AUTH_DOWNGRADE";
        case AlertCode::AuthLevelTooLow: return "AUTH_LEVEL_TOO_LOW";
        case AlertCode::ZeroUuid: return "ZERO_UUID";
        case AlertCode::BlockedInterfaceOpnum: return "BLOCKED_INTERFACE_OPNUM";
        case AlertCode::NdrSyntaxUnknown: return "NDR_SYNTAX_UNKNOWN";
        case AlertCode::SchemaDepthExceeded: return "SCHEMA_DEPTH_EXCEEDED";
        case AlertCode::AlignmentPaddingNonZero: return "ALIGNMENT_PADDING_NONZERO";
        case AlertCode::BufferOverrun: return "BUFFER_OVERRUN";
        case AlertCode::ArrayBoundsViolation: return "ARRAY_BOUNDS_VIOLATION";
        case AlertCode::CountSizeWrap: return "COUNT_SIZE_WRAP";
        case AlertCode::ArrayCountTooLarge: return "ARRAY_COUNT_TOO_LARGE";
        case AlertCode::StringMissingTerminator: return "STRING_MISSING_TERMINATOR";
        case AlertCode::BadDiscriminant: return "BAD_DISCRIMINANT";
        case AlertCode::InvalidEnumValue: return "INVALID_ENUM_VALUE";
        case AlertCode::TrailingBytes: return "TRAILING_BYTES";
        case AlertCode::PointerCycle: return "POINTER_CYCLE";
        case AlertCode::PointerAliasTypeMismatch: return "POINTER_ALIAS_TYPE_MISMATCH";
        case AlertCode::DagBombBudgetExceeded: return "DAG_BOMB_BUDGET_EXCEEDED";
        case AlertCode::ContextHandleReservedNonZero: return "CONTEXT_HANDLE_RESERVED_NONZERO";
        case AlertCode::ContextHandleZeroUuid: return "CONTEXT_HANDLE_ZERO_UUID";
        case AlertCode::ContextHandleCrossSession: return "CONTEXT_HANDLE_CROSS_SESSION";
    }
    return "UNKNOWN_ALERT";
}

Severity default_severity(AlertCode code) {
    switch (code) {
        case AlertCode::PduTruncated:
        case AlertCode::BadRpcVersion:
        case AlertCode::BadRpcMinorVersion:
        case AlertCode::AuthLengthInvalid:
        case AlertCode::AuthVerifierTruncated:
        case AlertCode::AuthLevelFragmentMismatch:
        case AlertCode::FragmentWithoutFirst:
        case AlertCode::DuplicateFirstFragment:
        case AlertCode::FragmentAfterLast:
        case AlertCode::CallIdReuse:
        case AlertCode::ReassemblyBudgetExceeded:
        case AlertCode::PduBodyTooShort:
        case AlertCode::BindContextMalformed:
        case AlertCode::UnknownContextId:
        case AlertCode::AlterContextSyntaxSwitch:
        case AlertCode::AuthLevelTooLow:
        case AlertCode::ZeroUuid:
        case AlertCode::NdrSyntaxUnknown:
        case AlertCode::SchemaDepthExceeded:
        case AlertCode::BufferOverrun:
        case AlertCode::ArrayBoundsViolation:
        case AlertCode::CountSizeWrap:
        case AlertCode::ArrayCountTooLarge:
        case AlertCode::StringMissingTerminator:
        case AlertCode::BadDiscriminant:
        case AlertCode::PointerAliasTypeMismatch:
        case AlertCode::ContextHandleReservedNonZero:
        case AlertCode::ContextHandleZeroUuid:
            return Severity::Error;
        case AlertCode::FragLengthUnderflow:
        case AlertCode::FragLengthExceedsBuffer:
        case AlertCode::PackedDrepMutation:
        case AlertCode::CallIdInterleave:
        case AlertCode::AuthDowngrade:
        case AlertCode::BlockedInterfaceOpnum:
        case AlertCode::PointerCycle:
        case AlertCode::DagBombBudgetExceeded:
        case AlertCode::ContextHandleCrossSession:
            return Severity::Critical;
        case AlertCode::UnknownPtype:
        case AlertCode::PfcReservedFlags:
        case AlertCode::DrepReservedBytesNonZero:
        case AlertCode::AuthLevelUnknown:
        case AlertCode::AlignmentPaddingNonZero:
        case AlertCode::InvalidEnumValue:
        case AlertCode::TrailingBytes:
            return Severity::Warning;
        case AlertCode::None:
            return Severity::Info;
    }
    return Severity::Warning;
}

bool AuditPolicy::is_blocked(const Uuid& interface_uuid, std::uint16_t opnum) const {
    for (const BlockedOperation& op : blocked_operations) {
        if (op.interface_uuid == interface_uuid && op.opnum == opnum) return true;
    }
    return false;
}

void AuditPolicy::block_operation(const Uuid& interface_uuid, std::uint16_t opnum,
                                 std::string reason) {
    blocked_operations.push_back(BlockedOperation{interface_uuid, opnum, std::move(reason)});
}

bool AuditReport::clean() const {
    for (const Alert& alert : alerts) {
        if (alert.is_error_or_worse()) return false;
    }
    return true;
}

bool AuditReport::has_code(AlertCode code) const {
    return count_code(code) != 0;
}

std::size_t AuditReport::count_code(AlertCode code) const {
    std::size_t n = 0;
    for (const Alert& alert : alerts) {
        if (alert.code == code) ++n;
    }
    return n;
}

std::vector<const Alert*> AuditReport::find(AlertCode code) const {
    std::vector<const Alert*> result;
    for (const Alert& alert : alerts) {
        if (alert.code == code) result.push_back(&alert);
    }
    return result;
}

}  // namespace gsb::rpc

namespace gsb::rpc::internal {

Alert make_alert(AlertCode code, std::string message, std::uint64_t offset,
                 std::string type, std::string path) {
    Alert alert;
    alert.code = code;
    alert.severity = default_severity(code);
    alert.code_name = alert_code_name(code);
    alert.message = std::move(message);
    alert.offset = offset;
    alert.type = std::move(type);
    alert.path = std::move(path);
    return alert;
}

void add_alert(std::vector<Alert>& out, AlertCode code, std::string message,
               std::uint64_t offset, std::string type, std::string path) {
    out.push_back(make_alert(code, std::move(message), offset,
                             std::move(type), std::move(path)));
}

}  // namespace gsb::rpc::internal
